/*
 * audiod - the playback service ("audio").
 *
 * Programs open streams (any rate, mono or stereo, 16-bit); one driver
 * attaches and takes the mix. Whenever the driver says it has played
 * another period (AUDIO_MSG_CONSUMED), audiod makes the next blocks: enough
 * to have a little ready, as much as this driver needs (ahead()).
 *
 * The sound goes through a graph (lib/audiograph.h) in float samples, block
 * by block. Other programs may add nodes to it (nodes.c); its own two are
 * linked left to left, right to right, until somebody changes that:
 *
 *   "Programs"  every stream resampled to the device rate (linear
 *               interpolation), scaled by its volume, added up. A stream's
 *               volume is its program's own times its name's app volume
 *               (the user's, from the volume mixer).
 *   the card    named after its driver; there while one is attached. The
 *               master volume, the speaker protection (lib/speaker.h; root
 *               may switch it off), then 16 bits into the device ring.
 *
 * A third one, "Microphone", is there if the driver can record (mic.c). Nothing
 * is linked to it by itself, and the card records only while something is.
 *
 * See <rat/audio.h> for the rings and the protocol.
 */

#include <rat/audio.h>
#include "mic.h"
#include "nodes.h"
#include "fs.h"
#include "speaker.h"
#include "rat.h"

/* 32.32 fixed point: the resampler's position between two input frames. */
#define FRAC_ONE ((uint64_t)1 << 32)

#define BLOCK AUDIO_BLOCK       /* frames in one run of the graph */
#define DEFAULT_STREAM_RING 8192
#define DEFAULT_DEVICE_RING 4096
#define MIC_RING 8192

struct stream {
    int      used;
    uint64_t pid;               /* the program that opened it */
    char     name[AUDIO_NAME_MAX];
    struct audio_ring *ring;    /* our mapping of the shared ring */
    uint32_t frames, channels, rate;    /* our own copies: never the ring's */
    uint64_t rd;                /* frames taken (we write read_pos from this) */
    uint32_t volume;            /* the program's own */
    uint32_t app_volume;        /* its name's app volume (copied from apps[]) */
    float    peak;              /* loudest sample added, for AUDIO_LIST */
    uint64_t step;              /* input frames per output frame, 32.32 */
    uint64_t frac;              /* where we are between cur and nxt, 32.32 */
    float    cur[2], nxt[2];    /* the two input frames we interpolate between */
};

static struct stream streams[AUDIO_STREAMS_MAX];

static struct {
    int      attached;
    int      plugged;           /* a card the user plugged in */
    uint64_t pid;
    char     name[AUDIO_NAME_MAX];
    struct audio_ring *ring;
    uint32_t frames, rate;
    uint64_t wr;                /* frames written (we write write_pos from this) */
    uint64_t played;            /* the driver's read_pos, as last seen (clamped) */
    struct audio_ring *mic;     /* what its microphone hears, or 0 */
    int      recording;         /* we told it to */
    uint32_t xruns;             /* the ring's, as last seen */
    uint32_t dropouts;          /* times we saw it go up */
    uint32_t more;              /* frames to keep ready because of them */
    uint32_t lump;              /* the most the driver takes at once, lately, */
    uint32_t biggest, since;    /* ... in this second, and how much in all */
    int      learned;           /* a second has passed */
} dev;

/* Drivers that would like to be attached: another one is. */
#define WAITING_MAX 8
static struct { uint64_t pid; int null; } waiting[WAITING_MAX];
static int waiters;

static uint32_t master = AUDIO_VOLUME_UNITY;
static uint32_t peak;           /* of the mix, before the protection, 0..32768 */
static struct speaker speaker;
static int protect = 1;         /* the speaker protection: root's choice */

/* App volumes: names the user gave a volume other than unity. */
static struct {
    char     name[AUDIO_NAME_MAX];
    uint32_t volume;
} apps[AUDIO_APPS_MAX];
static int app_count;

/* The samples of our own two nodes. */
static float programs_out[2 * AG_BLOCK_MAX], card_in[2 * AG_BLOCK_MAX],
             card_out[2 * AG_BLOCK_MAX], mic_out[2 * AG_BLOCK_MAX];

static void copy_name(char *dst, const char *src)
{
    int i = 0;
    for (; i < AUDIO_NAME_MAX - 1 && src[i]; i++)
        dst[i] = src[i];
    dst[i] = 0;
}

static int find_app(const char *name)
{
    for (int i = 0; i < app_count; i++)
        if (strcmp(apps[i].name, name) == 0)
            return i;
    return -1;
}

static uint32_t app_volume(const char *name)
{
    int i = find_app(name);
    return i < 0 ? AUDIO_VOLUME_UNITY : apps[i].volume;
}

/* Set a name's app volume: kept in apps[] (unity: forgotten) and copied
   into its open streams at once. */
static int64_t set_app_volume(const char *name, uint32_t volume)
{
    if (!name[0] || volume > AUDIO_VOLUME_UNITY)
        return RAT_EINVAL;
    int i = find_app(name);
    if (volume == AUDIO_VOLUME_UNITY) {
        if (i >= 0)
            apps[i] = apps[--app_count];
    } else if (i >= 0) {
        apps[i].volume = volume;
    } else if (app_count == AUDIO_APPS_MAX) {
        return RAT_EFULL;
    } else {
        copy_name(apps[app_count].name, name);
        apps[app_count++].volume = volume;
    }
    for (int k = 0; k < AUDIO_STREAMS_MAX; k++)
        if (streams[k].used && strcmp(streams[k].name, name) == 0)
            streams[k].app_volume = volume;
    return 0;
}

static uint64_t step_for(uint32_t in_rate, uint32_t out_rate)
{
    return ((uint64_t)in_rate << 32) / out_rate;
}

/* ---- Mixing ---------------------------------------------------------------- */

#define FULL 32768.0f           /* 16-bit samples are -1.0 to 1.0 in the graph */

/* Read input frame number `n` of stream s, as stereo. */
static void read_frame(const struct stream *s, uint64_t n, float out[2])
{
    uint32_t slot = (uint32_t)(n & (s->frames - 1)) * s->channels;
    out[0] = (float)s->ring->data[slot] / FULL;
    out[1] = s->channels == 2 ? (float)s->ring->data[slot + 1] / FULL : out[0];
}

/*
 * Add `count` output frames of stream s to `out` (two ports: left, right).
 *
 * The resampler walks the input at `step` input frames per output frame.
 * Between two input frames cur and nxt, at fraction f (0 <= f < 1), the
 * output is cur + (nxt - cur) * f. Each output frame adds step to f; every
 * time f passes 1, the pair moves on by one input frame. With step < 1
 * (say 22050 Hz in, 48000 Hz out) a pair serves several outputs; with
 * step > 1 some input frames are skipped over.
 *
 * A new stream starts with cur = nxt = silence and f = 1, so the very first
 * output fetches the first real frame: a one-frame fade in, never a click.
 * When the input runs out, the stream adds nothing (silence), its frames
 * reset to silence, and f stays >= 1: when more samples come it starts
 * again just like a new stream.
 */
static void mix_stream(struct stream *s, float *out, uint32_t count)
{
    uint64_t w = __atomic_load_n(&s->ring->write_pos, __ATOMIC_ACQUIRE);
    uint64_t avail = w - s->rd;
    if (avail > s->frames)
        avail = 0;              /* nonsense from the program: play nothing */
    int starved = 0;
    /* The program's volume times the user's for this name. */
    float gain = (float)(s->volume * s->app_volume) / (AUDIO_VOLUME_UNITY * AUDIO_VOLUME_UNITY);

    for (uint32_t i = 0; i < count; i++) {
        while (s->frac >= FRAC_ONE) {
            if (avail == 0) {
                /* Starved: the rest of this pass is silence. Forget the
                   last frames too, so when samples come again the stream
                   fades in from silence like a new one, instead of first
                   jumping back to a stale sample (a click). */
                s->cur[0] = s->cur[1] = s->nxt[0] = s->nxt[1] = 0;
                starved = 1;
                goto out;
            }
            s->cur[0] = s->nxt[0];
            s->cur[1] = s->nxt[1];
            read_frame(s, s->rd, s->nxt);
            s->rd++;
            avail--;
            s->frac -= FRAC_ONE;
        }
        float between = (float)s->frac / (float)FRAC_ONE;
        for (int c = 0; c < 2; c++) {
            float v = (s->cur[c] + (s->nxt[c] - s->cur[c]) * between) * gain;
            out[c * AG_BLOCK_MAX + i] += v;
            if (v < 0)
                v = -v;
            if (v > s->peak)
                s->peak = v;
        }
        s->frac += s->step;
    }
out:;
    /* Tell the program how far we are. The last frame read sits in nxt and
       is mixed only on the way to it -- in the next pass, perhaps. Until
       then we count it as not taken yet, so "everything taken" (what
       audio_drain waits for) means everything is in the mix, not merely
       copied out of the ring. Once starved, nothing is held back. */
    uint64_t done = starved || s->rd == 0 ? s->rd : s->rd - 1;
    /* Release: we have finished reading those slots before the program may
       reuse them. */
    __atomic_store_n(&s->ring->read_pos, done, __ATOMIC_RELEASE);
}

/* ---- The nodes ------------------------------------------------------------- */

/* "Programs": all streams, added up. */
static void run_programs(void *context, const float *in, float *out, uint32_t frames)
{
    (void)context;
    (void)in;
    for (int c = 0; c < 2; c++)
        memset(out + c * AG_BLOCK_MAX, 0, frames * sizeof *out);
    for (int i = 0; i < AUDIO_STREAMS_MAX; i++)
        if (streams[i].used)
            mix_stream(&streams[i], out, frames);
}

/* A sample for the card: the nearest of its 65536 steps. (Written so that a
   NaN, which no comparison is true for, becomes silence.) */
static int16_t to_16_bit(float v)
{
    v *= FULL;
    if (v >= 32767.0f)
        return 32767;
    if (v <= -32768.0f)
        return -32768;
    if (v >= 0)
        return (int16_t)(v + 0.5f);
    return v < 0 ? (int16_t)(v - 0.5f) : 0;
}

/* The card: its inputs go through the protection into the device ring. */
static void run_card(void *context, const float *in, float *out, uint32_t frames)
{
    static float mixed[2][AG_BLOCK_MAX];
    (void)context;
    memcpy(out, in, 2 * AG_BLOCK_MAX * sizeof(float));      /* to listen to: whatever the volume is */
    float gain = (float)master / AUDIO_VOLUME_UNITY;
    for (int c = 0; c < 2; c++)
        for (uint32_t i = 0; i < frames; i++) {
            mixed[c][i] = in[c * AG_BLOCK_MAX + i] * gain;
            int32_t v = to_16_bit(mixed[c][i]);
            uint32_t a = (uint32_t)(v < 0 ? -v : v);
            if (a > peak)
                peak = a;
        }
    speaker_run(&speaker, mixed[0], mixed[1], frames);
    for (uint32_t i = 0; i < frames; i++) {
        uint32_t slot = (uint32_t)((dev.wr + i) & (dev.frames - 1)) * 2;
        for (int c = 0; c < 2; c++)
            dev.ring->data[slot + c] = to_16_bit(mixed[c][i]);
    }
    dev.wr += frames;
    __atomic_store_n(&dev.ring->write_pos, dev.wr, __ATOMIC_RELEASE);
}

/* The card's node comes with its driver, and the programs are heard on it. */
static int add_card(void)
{
    speaker_init(&speaker, dev.rate);
    speaker_switch(&speaker, protect);
    return nodes_card_add(dev.name, card_in, card_out, run_card, dev.rate);
}

/* When the next block's first frame is heard: what the driver has not taken
   yet comes before it. The driver takes a period at a time, and we hear of it
   a little later each time, so that jumps about; but blocks follow each other
   at the card's pace. Go by that, and correct it by a part of the difference. */
static int64_t next_heard(void)
{
    static int64_t next;
    int64_t seen = sys_clock() + (int64_t)((dev.wr - dev.played) * 1000000000 / dev.rate);
    int64_t off = seen - next;
    if (off > 50000000 || off < -50000000)
        next = seen;                /* the start, or the card stood still */
    else
        next += off / 16;
    int64_t now = next;
    next += (int64_t)BLOCK * 1000000000 / dev.rate;
    return now;
}

/* The driver records while somebody listens, and only then. */
static void switch_mic(void)
{
    uint32_t heard = dev.mic && nodes_mic_heard();
    if (heard == (uint32_t)dev.recording)
        return;
    struct rat_message m;
    memset(&m, 0, sizeof m);
    m.type = AUDIO_MSG_MIC;
    memcpy(m.data, &heard, sizeof heard);
    if (sys_send(dev.pid, &m) < 0)
        return;                             /* its mailbox is full: again next time */
    dev.recording = (int)heard;
    mic_listen((int)heard);
    rat_printf("audiod: the microphone is %s\n", heard ? "on" : "off");
}

/*
 * How many frames to keep ready in the device ring. The driver takes them in
 * lumps: a period at a time, or several where nobody lets it run more often
 * (an emulated card may work every 10 ms only). So audiod watches how big the
 * lumps are, and keeps two of them ready, and the block at work. Until it has
 * seen enough, and after a big one, it is careful and keeps more; and where
 * the card runs dry all the same, one block more from then on, up to half the
 * ring.
 *
 * The two lumps may need more than half the ring, and must have it: a driver
 * without timely interrupts takes 1536 frames at once. With less, every lump
 * leaves so little that refill() does not wait for the nodes any more, and
 * the same blocks of theirs are lost each time.
 */
static uint32_t ahead(void)
{
    uint32_t half = dev.frames / 2, most = dev.frames - BLOCK;
    uint32_t lumps = 2 * dev.lump + BLOCK, want = lumps + dev.more;
    if (!dev.learned || want > half)
        want = lumps > half ? lumps : half;
    return want > most ? most : want;
}

/* The driver has taken `lump` frames since the last look. */
static void learn(uint32_t lump)
{
    if (lump > dev.biggest)
        dev.biggest = lump;
    if (lump > dev.lump)
        dev.lump = lump;
    dev.since += lump;
    if (dev.since >= dev.rate) {            /* every second: forget slowly */
        uint32_t less = dev.lump - dev.lump / 8;
        dev.lump = dev.biggest > less ? dev.biggest : less;
        dev.biggest = dev.since = 0;
        dev.learned = 1;
    }
    uint32_t xruns = __atomic_load_n(&dev.ring->xruns, __ATOMIC_RELAXED);
    if (xruns == dev.xruns)
        return;
    dev.xruns = xruns;
    dev.dropouts++;
    nodes_dropout();
    if (ahead() < dev.frames / 2)
        dev.more += BLOCK;
}

/* Fill the device ring up to ahead(), block by block. */
static void refill(void)
{
    if (!dev.attached)
        return;
    switch_mic();
    uint64_t r = __atomic_load_n(&dev.ring->read_pos, __ATOMIC_ACQUIRE);
    uint64_t fill = dev.wr - r;
    if (fill > dev.frames)
        fill = 0;               /* the driver says nonsense: start over from here */
    else {
        learn((uint32_t)(r - dev.played > dev.frames ? dev.frames : r - dev.played));
        dev.played = r;
    }
    /* While there is time, wait for the nodes that are still at work: their
       AUDIO_MSG_DONE brings us back here. */
    uint32_t target = ahead(), urgent = target / 2 > BLOCK ? target / 2 : BLOCK;
    for (; fill < target; fill += BLOCK) {
        if (fill >= urgent && nodes_busy())
            break;
        nodes_run(next_heard());
    }
}

/* ---- Streams --------------------------------------------------------------- */

static uint32_t round_ring(uint32_t want, uint32_t dflt)
{
    if (want == 0)
        want = dflt;
    if (want < AUDIO_RING_MIN)
        want = AUDIO_RING_MIN;
    if (want > AUDIO_RING_MAX)
        want = AUDIO_RING_MAX;
    uint32_t p = AUDIO_RING_MIN;
    while (p < want)
        p <<= 1;
    return p;
}

/* Make a ring in shared memory and let `pid` map it. */
static int64_t make_ring(uint64_t pid, uint32_t frames, uint32_t channels, uint32_t rate,
                         struct audio_ring **ring, uint64_t *shm_id)
{
    struct rat_shm shm;
    uint64_t size = sizeof(struct audio_ring) + (uint64_t)frames * channels * sizeof(int16_t);
    int64_t st = sys_shm_create(size, &shm);
    if (st < 0)
        return st;
    struct audio_ring *r = (struct audio_ring *)shm.address;
    memset(r, 0, sizeof *r);    /* the samples are zero already: fresh pages */
    r->frames = frames;
    r->channels = channels;
    r->rate = rate;
    st = sys_shm_grant(shm.id, pid, 0);
    if (st < 0) {
        sys_shm_unmap(shm.address);
        return st;
    }
    *ring = r;
    *shm_id = shm.id;
    return 0;
}

static void open_stream(uint64_t pid, const struct audio_request *rq, struct audio_reply *rp)
{
    if (rq->rate < AUDIO_RATE_MIN || rq->rate > AUDIO_RATE_MAX ||
        (rq->channels != 1 && rq->channels != 2)) {
        rp->status = RAT_EINVAL;
        return;
    }
    int idx = -1;
    for (int i = 0; i < AUDIO_STREAMS_MAX && idx < 0; i++)
        if (!streams[i].used)
            idx = i;
    if (idx < 0) {
        rp->status = RAT_EFULL;
        return;
    }

    struct stream *s = &streams[idx];
    memset(s, 0, sizeof *s);
    s->frames = round_ring(rq->frames, DEFAULT_STREAM_RING);
    s->channels = rq->channels;
    s->rate = rq->rate;
    int64_t st = make_ring(pid, s->frames, s->channels, s->rate, &s->ring, &rp->shm_id);
    if (st < 0) {
        rp->status = st;
        return;
    }
    s->used = 1;
    s->pid = pid;
    copy_name(s->name, rq->name);
    s->volume = AUDIO_VOLUME_UNITY;
    s->app_volume = app_volume(s->name);
    s->step = step_for(s->rate, dev.attached ? dev.rate : 48000);
    s->frac = FRAC_ONE;         /* fetch the first frame on the first output */
    sys_watch(pid);             /* close it if the program ends without closing */

    rp->status = 0;
    rp->stream = (uint32_t)idx;
    rp->frames = s->frames;
}

static void close_stream(struct stream *s)
{
    sys_shm_unmap((uint64_t)s->ring);
    s->used = 0;
}

static struct stream *client_stream(uint64_t pid, uint32_t id)
{
    if (id >= AUDIO_STREAMS_MAX || !streams[id].used || streams[id].pid != pid)
        return 0;
    return &streams[id];
}

/* ---- Drivers --------------------------------------------------------------- */

static int is_null(const char *name)
{
    return strcmp(name, "null") == 0;
}

static void detach(void)
{
    if (!dev.attached)
        return;
    nodes_card_remove();
    sys_shm_unmap((uint64_t)dev.ring);
    if (dev.mic) {
        nodes_mic_remove();
        mic_close();
        sys_shm_unmap((uint64_t)dev.mic);
        dev.mic = 0;
        dev.recording = 0;
    }
    dev.attached = 0;
    dev.name[0] = 0;
}

static void not_waiting(uint64_t pid)
{
    for (int i = 0; i < waiters; i++)
        if (waiting[i].pid == pid)
            waiting[i--] = waiting[--waiters];
}

static void wait_for_card(uint64_t pid, int null)
{
    not_waiting(pid);
    if (waiters < WAITING_MAX) {
        waiting[waiters].pid = pid;
        waiting[waiters++].null = null;
    }
}

/* The card is gone: ask the drivers that wait, a real one before the null
   driver. (It may have ended meanwhile: then the next. Its mailbox may be
   full, any program can send to it: then again soon, from main.) */
static int ask_again;

static void next_card(void)
{
    ask_again = 0;
    struct rat_message m;
    memset(&m, 0, sizeof m);
    m.type = AUDIO_MSG_ATTACH;
    for (int null = 0; null <= 1; null++)
        for (int i = 0; i < waiters; i++) {
            if (waiting[i].null != null)
                continue;
            uint64_t pid = waiting[i].pid;
            int64_t r = sys_send(pid, &m);
            if (r >= 0)
                return;                     /* it stays in the list until it attaches */
            if (r == RAT_EFULL) {
                ask_again = 1;
                return;
            }
            not_waiting(pid);
            i--;
        }
}

static void attach(uint64_t pid, uint32_t uid, const struct audio_request *rq,
                   struct audio_reply *rp)
{
    char name[AUDIO_NAME_MAX];
    copy_name(name, rq->name);
    if (uid != RAT_ROOT_UID) {
        rp->status = RAT_EPERM;
        return;
    }
    if (rq->rate < AUDIO_RATE_MIN || rq->rate > AUDIO_RATE_MAX) {
        rp->status = RAT_EINVAL;
        return;
    }
    if (dev.attached) {
        /* A real card displaces the null driver, one that was plugged in a
           built-in one; anything else waits. */
        if (dev.pid == pid || is_null(name) ||
            (!is_null(dev.name) && (dev.plugged || !(rq->stream & AUDIO_PLUGGED)))) {
            if (dev.pid != pid) {
                wait_for_card(pid, is_null(name));
                sys_watch(pid);
            }
            rp->status = RAT_EEXIST;
            return;
        }
        struct rat_message m;
        memset(&m, 0, sizeof m);
        m.type = AUDIO_MSG_DETACH;
        sys_send(dev.pid, &m);
        rat_printf("audiod: '%s' replaces '%s'\n", name, dev.name);
        wait_for_card(dev.pid, is_null(dev.name));
        detach();
    }

    uint32_t frames = round_ring(rq->frames, DEFAULT_DEVICE_RING);
    int64_t st = make_ring(pid, frames, 2, rq->rate, &dev.ring, &rp->shm_id);
    if (st < 0) {
        rp->status = st;
        return;
    }
    dev.attached = 1;
    dev.pid = pid;
    dev.plugged = (rq->stream & AUDIO_PLUGGED) != 0;
    not_waiting(pid);
    copy_name(dev.name, name);
    dev.frames = frames;
    dev.rate = rq->rate;
    dev.wr = 0;
    dev.played = 0;
    dev.xruns = dev.dropouts = dev.more = 0;
    dev.lump = dev.biggest = dev.since = 0;
    dev.learned = 0;
    if (add_card() < 0) {
        detach();
        rp->status = RAT_EFULL;
        return;
    }
    sys_watch(pid);

    /* The device rate may have changed: every stream needs a new step. */
    for (int i = 0; i < AUDIO_STREAMS_MAX; i++)
        if (streams[i].used)
            streams[i].step = step_for(streams[i].rate, dev.rate);

    rat_printf("audiod: driver '%s' attached, %u Hz, %u-frame ring\n",
               dev.name, dev.rate, dev.frames);
    rp->status = 0;
    rp->frames = frames;
    refill();                   /* give it something to play right away */
}

/* AUDIO_LEAVE: a driver's card was unplugged. */
static void leave(uint64_t pid)
{
    not_waiting(pid);
    if (!dev.attached || dev.pid != pid)
        return;
    rat_printf("audiod: '%s' was unplugged\n", dev.name);
    detach();
    next_card();
}

/* AUDIO_MIC: the driver can record. The ring holds the longest wait of mic.c. */
static void add_mic(uint64_t pid, struct audio_reply *rp)
{
    rp->status = RAT_EPERM;
    if (!dev.attached || dev.pid != pid)
        return;
    rp->status = RAT_EEXIST;
    if (dev.mic)
        return;
    rp->status = make_ring(pid, MIC_RING, 2, dev.rate, &dev.mic, &rp->shm_id);
    if (rp->status < 0)
        return;
    if (nodes_mic_add(mic_out, mic_run) < 0) {
        sys_shm_unmap((uint64_t)dev.mic);
        dev.mic = 0;
        rp->status = RAT_EFULL;
        return;
    }
    mic_open(dev.mic, MIC_RING);
    rp->frames = MIC_RING;
}

/* ---- The speaker protection's switch --------------------------------------- */

static void set_protection(int on)
{
    if (on != protect)
        rat_printf("audiod: speaker protection %s\n", on ? "on" : "OFF");
    protect = on;
    speaker_switch(&speaker, on);
}

/* A line of /etc/audio.conf that says "protect off", and nothing else on it? */
static int says_off(const char *line)
{
    static const char *words[] = { "protect", "off" };
    for (int w = 0; w < 2; w++) {
        while (*line == ' ' || *line == '\t')
            line++;
        for (const char *c = words[w]; *c; c++)
            if (*line++ != *c)
                return 0;               /* at the end of the text at the latest */
        if (w == 0 && *line != ' ' && *line != '\t')
            return 0;
    }
    while (*line == ' ' || *line == '\t' || *line == '\r')
        line++;
    return *line == '\n' || *line == 0;
}

/* Off only if the file says so clearly: without the file, or with one that
   makes no sense, the protection stays on. */
static void read_conf(void)
{
    static char text[2048];
    int64_t h = fs_open(AUDIO_CONF_PATH, FS_READ_ACCESS, 0, 0);
    if (h < 0)
        return;
    int64_t n = fs_read((uint32_t)h, 0, text, sizeof text - 1);
    fs_close((uint32_t)h);
    if (n <= 0 || n == (int64_t)sizeof text - 1)
        return;
    text[n] = 0;
    int off = 0;
    for (int64_t i = 0; i < n; i++)
        if ((i == 0 || text[i - 1] == '\n') && says_off(text + i))
            off = 1;
    if (off)
        set_protection(0);
}

/* ---- Main loop ------------------------------------------------------------- */

static void handle_call(uint64_t client, uint32_t uid, const struct audio_request *rq,
                        struct audio_reply *rp)
{
    struct stream *s;
    switch (rq->op) {
    case AUDIO_OPEN:
        open_stream(client, rq, rp);
        break;
    case AUDIO_CLOSE:
        s = client_stream(client, rq->stream);
        if (s) {
            close_stream(s);
            rp->status = 0;
        } else {
            rp->status = RAT_EINVAL;
        }
        break;
    case AUDIO_VOLUME:
        if (rq->volume > AUDIO_VOLUME_UNITY) {
            rp->status = RAT_EINVAL;
        } else if (rq->stream == AUDIO_MASTER) {
            master = rq->volume;            /* anyone may: it is the user's machine */
            rp->status = 0;
        } else if ((s = client_stream(client, rq->stream))) {
            s->volume = rq->volume;
            rp->status = 0;
        } else {
            rp->status = RAT_EINVAL;
        }
        break;
    case AUDIO_INFO:
    case AUDIO_PEEK:
        copy_name(rp->info.device, dev.name);
        rp->info.rate = dev.attached ? dev.rate : 0;
        for (int i = 0; i < AUDIO_STREAMS_MAX; i++)
            rp->info.streams += streams[i].used ? 1 : 0;
        rp->info.frames_played = dev.played;
        rp->info.peak = peak;
        rp->info.master_volume = master;
        rp->info.xruns = dev.attached ? dev.ring->xruns : 0;
        rp->info.protection = (uint32_t)protect;
        if (rq->op == AUDIO_INFO)
            peak = 0;
        rp->status = 0;
        break;
    case AUDIO_LEAVE:
        leave(client);
        rp->status = 0;
        break;
    case AUDIO_ATTACH:
        attach(client, uid, rq, rp);
        break;
    case AUDIO_MIC:
        add_mic(client, rp);
        break;
    case AUDIO_APP_VOLUME:
        rp->status = set_app_volume(rq->name, rq->volume);
        break;
    case AUDIO_PROTECT:
        if (uid != RAT_ROOT_UID) {
            rp->status = RAT_EPERM;
        } else if (rq->volume > 1) {
            rp->status = RAT_EINVAL;
        } else {
            set_protection((int)rq->volume);
            rp->status = 0;
        }
        break;
    case AUDIO_RESET:                       /* a new session: the user's own */
        app_count = 0;
        for (int i = 0; i < AUDIO_STREAMS_MAX; i++)
            streams[i].app_volume = AUDIO_VOLUME_UNITY;
        master = AUDIO_VOLUME_UNITY;
        rp->status = 0;
        break;
    default:
        rp->status = RAT_EINVAL;
    }
}

/* AUDIO_LIST: the names with an app volume, then any other name playing.
   Each entry's peak is the loudest of its streams since the last list,
   scaled by the master volume as the mix is. */
static struct audio_list list;

static void make_list(void)
{
    memset(&list, 0, sizeof list);
    list.master_volume = master;
    for (int i = 0; i < app_count; i++) {
        copy_name(list.app[i].name, apps[i].name);
        list.app[i].volume = apps[i].volume;
    }
    list.count = (uint32_t)app_count;
    for (int k = 0; k < AUDIO_STREAMS_MAX; k++) {
        struct stream *s = &streams[k];
        if (!s->used)
            continue;
        uint32_t e = 0;
        while (e < list.count && strcmp(list.app[e].name, s->name) != 0)
            e++;
        if (e == list.count) {              /* playing at unity: a new entry */
            copy_name(list.app[e].name, s->name);
            list.app[e].volume = AUDIO_VOLUME_UNITY;
            list.count++;
        }
        list.app[e].streams++;
        uint32_t p = (uint32_t)to_16_bit(s->peak * (float)master / AUDIO_VOLUME_UNITY);
        if (p > list.app[e].peak)
            list.app[e].peak = p;
        s->peak = 0;
    }
}

static void handle_message(const struct rat_message *m)
{
    if (m->sender == RAT_KERNEL_PID && m->type == RAT_MSG_EXITED) {
        uint64_t pid;
        memcpy(&pid, m->data, sizeof pid);
        if (dev.attached && dev.pid == pid) {
            rat_printf("audiod: driver '%s' ended\n", dev.name);
            detach();
            next_card();
        }
        not_waiting(pid);
        for (int i = 0; i < AUDIO_STREAMS_MAX; i++)
            if (streams[i].used && streams[i].pid == pid)
                close_stream(&streams[i]);
        nodes_ended(pid);
    } else if (m->sender == RAT_KERNEL_PID && m->type == RAT_MSG_CANCEL) {
        uint64_t tid;
        memcpy(&tid, m->data, sizeof tid);
        nodes_cancel(tid);
    } else if ((m->type == AUDIO_MSG_CONSUMED && m->sender == dev.pid) || m->type == AUDIO_MSG_DONE) {
        refill();
    }
}

int main(void)
{
    if (sys_register("audio") < 0) {
        print("audiod: the name 'audio' is taken\n");
        return 1;
    }
    nodes_init(run_programs, programs_out);
    read_conf();
    sys_procctl(RAT_PROC_SETRT, 0, AUDIO_RT_AUDIOD);
    print("audiod: playback service ready\n");

    for (;;) {
        union {
            struct audio_request rq;
            struct audio_graph_request graph;
        } call;
        struct audio_request rq;
        struct rat_accept a = { .buffer = (uint64_t)&call, .buffer_len = sizeof call,
                                .flags = RAT_ACCEPT_MESSAGES | RAT_ACCEPT_TID,
                                .timeout_ms = ask_again ? 50 : 0 };
        if (ask_again && !dev.attached)
            next_card();
        int64_t client = syscall2(SYS_ACCEPT, (uint64_t)&a, 0);
        uint64_t len = a.request_len;
        uint32_t uid = a.client_uid;
        rq = call.rq;
        if (client == RAT_EMSG) {
            struct rat_message m;
            if (sys_receive(&m) >= 0)
                handle_message(&m);
            continue;
        }
        if (client < 0)
            continue;

        if (len >= sizeof call.graph && rq.op == AUDIO_TOP) {
            static struct audio_top top;
            nodes_top(&top);
            top.ahead = dev.attached ? ahead() : 0;
            top.dropouts = dev.dropouts;
            sys_reply((uint64_t)client, &top, sizeof top);
            continue;
        }
        if (len >= sizeof call.graph && rq.op >= AUDIO_NODE_ADD) {
            call.graph.name[AUDIO_NAME_MAX - 1] = 0;
            if (nodes_call((uint64_t)client, a.client_tid, uid, &call.graph))
                refill();
            continue;
        }
        if (len >= sizeof rq && rq.op == AUDIO_LIST) {
            make_list();                    /* its own, bigger reply */
            sys_reply((uint64_t)client, &list, sizeof list);
            continue;
        }
        struct audio_reply rp;
        memset(&rp, 0, sizeof rp);
        if (len < sizeof rq) {
            rp.status = RAT_EINVAL;
        } else {
            rq.name[AUDIO_NAME_MAX - 1] = 0;
            handle_call((uint64_t)client, uid, &rq, &rp);
        }
        sys_reply((uint64_t)client, &rp, sizeof rp);
    }
}
