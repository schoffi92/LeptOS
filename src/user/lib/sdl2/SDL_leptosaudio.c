/*
 * SDL_leptosaudio.c - SDL2's audio driver for LeptOS (docs/sdl2.md): one
 * audiod stream per opened device (lib/audio.h).
 *
 * SDL's own audio thread calls the program's callback into our buffer
 * (GetDeviceBuf), then PlayDevice writes it to the stream; audio_write
 * waits while the stream's ring is full, which paces the thread. audiod
 * takes 16-bit samples, mono or stereo, at the program's rate: SDL
 * converts anything else for us. The stream's name -- what the volume
 * mixer lists -- is SDL_HINT_AUDIO_DEVICE_APP_NAME, else the program's.
 *
 * Recording is a node in audiod's graph (libsound, docs/sound.md) that hears
 * the microphone, or any other node with outputs. libsound's thread puts each
 * block into a ring, and SDL's capture thread takes it from there. The node
 * is linked only while the device is not paused: until then the microphone
 * is off, and the tray does not say that somebody listens.
 *
 * This file fills SDL's place for the "dummy" audio driver (SDL_config.h).
 */
#include "SDL_internal.h"

#include "SDL_audio.h"
#include "SDL_hints.h"
#include "SDL_loadso.h"
#include "SDL_timer.h"
#include "audio/SDL_audio_c.h"
#include "audio/SDL_sysaudio.h"

#define _THIS SDL_AudioDevice *_this    /* as each of SDL's audio drivers has it */

#include <errno.h>
#include <lsound.h>

#include "audio.h"

extern char *program_invocation_short_name;     /* libc: argv[0]'s last part */

/* What a capture device hears. The card and the microphone may go and come
   again as other nodes (a USB headset): they are looked up anew. */
struct source {
    enum { MICROPHONE, HEARD, NODE } kind;
    char name[AUDIO_NAME_MAX];          /* a NODE's */
};

#define RING (1u << 15)                 /* frames: 0.7 s at 48 kHz */

struct SDL_PrivateAudioData {
    struct audio_stream stream;
    int open;                           /* stream is audiod's */
    Uint8 *mixbuf;                      /* one period: spec.size bytes */

    /* Recording. */
    struct source source;
    lsound *node;
    uint32_t from;                      /* the node it is linked to, 0: none */
    Uint32 looked;                      /* when, SDL_GetTicks */
    SDL_sem *more;                      /* the ring has something new */
    float *ring;                        /* RING frames of `channels` samples */
    unsigned channels;
    uint32_t rate;                      /* the device's, whatever the card's is now */
    uint32_t in, out;                   /* frames ever put in, taken out */
    int on;                             /* linked: what comes counts ... */
    int skip;                           /* ... but for the first block: see record_block */
    /* Only libsound's thread uses these. */
    uint64_t next;                      /* the frame due; 0: just begun */
    double at;                          /* another rate: the next frame's place in the block */
    float last[2];                      /* ... and the last frame of the block before */
};

/* ---- libsound, loaded when a program first asks for sound to record --------- */

static struct {
    void *so;
    lsound *(*open)(const char *, unsigned, unsigned, unsigned, lsound_process, void *);
    void (*close)(lsound *);
    uint32_t (*id)(const lsound *);
    int (*lost)(const lsound *);
    int (*graph)(struct audio_graph *);
    uint32_t (*find)(const struct audio_graph *, const char *);
    uint32_t (*card)(const struct audio_graph *);
    int (*link)(uint32_t, unsigned, uint32_t, unsigned);
    int (*unlink)(uint32_t, unsigned, uint32_t, unsigned);
} ls;

static int load_libsound(void)
{
    if (ls.so)
        return 0;
    void *so = SDL_LoadObject("libsound.so.1");
    if (!so)
        return -1;
#define GET(f) if (!(*(void **)&ls.f = SDL_LoadFunction(so, "lsound_" #f))) { SDL_UnloadObject(so); return -1; }
    GET(open) GET(close) GET(id) GET(lost) GET(graph) GET(find) GET(card) GET(link) GET(unlink)
#undef GET
    ls.so = so;
    return 0;
}

/* ---- Recording --------------------------------------------------------------- */

static void put_frame(struct SDL_PrivateAudioData *h, uint32_t *in, const float *f)
{
    if (*in - __atomic_load_n(&h->out, __ATOMIC_ACQUIRE) >= RING)
        return;                         /* the program does not take it */
    for (unsigned c = 0; c < h->channels; c++)
        h->ring[(*in & (RING - 1)) * h->channels + c] = f[c];
    ++*in;
}

/* In libsound's thread, for every block. */
static void record_block(const struct lsound_block *b, void *ud)
{
    static const float silence[2];
    struct SDL_PrivateAudioData *h = ud;
    if (!__atomic_load_n(&h->on, __ATOMIC_ACQUIRE)) {
        h->next = 0;
        return;
    }
    /* This one may have been on its way while the channels were linked one
       by one: then it has the left one only. */
    if (h->skip) {
        h->skip = 0;
        h->next = 0;
        return;
    }
    if (!h->next) {
        h->at = 0;
        h->last[0] = h->last[1] = 0;
    }
    uint32_t in = h->in;
    double step = (double)b->rate / h->rate;
    /* Blocks that came too late are silence: what follows keeps its time. */
    if (h->next && b->frame > h->next) {
        double n = (double)(b->frame - h->next) / step;
        for (uint32_t i = n < RING ? (uint32_t)n : RING; i; i--)
            put_frame(h, &in, silence);
    }
    h->next = b->frame + b->frames;
    if (b->rate == h->rate) {
        for (uint32_t i = 0; i < b->frames; i++)
            put_frame(h, &in, (float[2]){ b->in[0][i], h->channels > 1 ? b->in[1][i] : 0 });
        h->at = 0;
    } else {
        /* The card was changed for one with another rate: a line from each
           frame to the next. Place 0 is the last frame of the block before. */
        for (; h->at < b->frames; h->at += step) {
            uint32_t i = (uint32_t)h->at;
            float part = (float)(h->at - i), f[2] = { 0, 0 };
            for (unsigned c = 0; c < h->channels; c++) {
                float a = i ? b->in[c][i - 1] : h->last[c];
                f[c] = a + (b->in[c][i] - a) * part;
            }
            put_frame(h, &in, f);
        }
        h->at -= b->frames;
    }
    for (unsigned c = 0; c < h->channels; c++)
        h->last[c] = b->in[c][b->frames - 1];
    __atomic_store_n(&h->in, in, __ATOMIC_RELEASE);
    if (!SDL_SemValue(h->more))
        SDL_SemPost(h->more);
}

/* The source's node in the graph now, or NULL. */
static const struct audio_graph_node *find_source(const struct audio_graph *g, const struct source *s)
{
    uint32_t id = s->kind == HEARD ? ls.card(g) : ls.find(g, s->kind == NODE ? s->name : AUDIO_MIC_NAME);
    for (uint32_t i = 0; id && i < g->nodes; i++)
        if (g->node[i].id == id)
            return g->node[i].outs ? &g->node[i] : NULL;
    return NULL;
}

/* Link the node to its source, also when that came anew. -1 with errno. */
static int listen_to(struct SDL_PrivateAudioData *h)
{
    struct audio_graph *g = SDL_malloc(sizeof *g);
    int r = -1;
    if (!g) {
        errno = ENOMEM;
        return -1;
    }
    h->looked = SDL_GetTicks();
    if (ls.graph(g) == 0) {
        const struct audio_graph_node *n = find_source(g, &h->source);
        uint32_t from = n ? n->id : 0;
        r = 0;
        for (unsigned c = 0; from && from != h->from && c < h->channels; c++)
            if (ls.link(from, c < n->outs ? c : n->outs - 1, ls.id(h->node), c) < 0 && errno != EEXIST)
                r = -1;
        h->from = r ? 0 : from;
    }
    SDL_free(g);
    return r;
}

static void stop_listening(struct SDL_PrivateAudioData *h)
{
    __atomic_store_n(&h->on, 0, __ATOMIC_RELEASE);
    for (unsigned c = 0; h->from && c < h->channels; c++)
        for (unsigned o = 0; o < 2; o++)
            ls.unlink(h->from, o, ls.id(h->node), c);
    h->from = 0;
}

static const char *app_name(void)
{
    const char *name = SDL_GetHint(SDL_HINT_AUDIO_DEVICE_APP_NAME);
    if (!name || !*name)
        name = *program_invocation_short_name ? program_invocation_short_name : "sdl";
    return name;
}

static int open_capture(_THIS)
{
    struct SDL_PrivateAudioData *h = _this->hidden;
    if (load_libsound() < 0)
        return -1;
    if (_this->handle)
        h->source = *(const struct source *)_this->handle;

    struct audio_graph *g = SDL_malloc(sizeof *g);
    if (!g)
        return SDL_OutOfMemory();
    int st = ls.graph(g);
    const struct audio_graph_node *n = st < 0 ? NULL : find_source(g, &h->source);
    h->channels = n && n->outs == 1 ? 1 : 2;
    SDL_free(g);
    if (st < 0)
        return SDL_SetError("LeptOS: no sound service");
    if (!n)
        return SDL_SetError(h->source.kind == MICROPHONE ? "LeptOS: there is no microphone"
                                                         : "LeptOS: what it records from is gone");
    struct audio_info info;
    if (audio_peek_info(&info) < 0 || !info.rate)
        info.rate = 48000;
    h->rate = info.rate;

    _this->spec.freq = (int)h->rate;
    _this->spec.format = AUDIO_F32SYS;
    _this->spec.channels = (Uint8)h->channels;
    SDL_CalculateAudioSpec(&_this->spec);
    h->ring = SDL_calloc(RING * h->channels, sizeof(float));
    h->more = SDL_CreateSemaphore(0);
    if (!h->ring || !h->more)
        return SDL_OutOfMemory();

    char name[AUDIO_NAME_MAX];          /* no digit first, no ':' */
    SDL_strlcpy(name, app_name(), sizeof name);
    for (char *p = name; *p; p++)
        if (*p == ':' || (p == name && SDL_isdigit(*p)))
            *p = '_';
    h->node = ls.open(name, h->channels, 0, 0, record_block, h);
    if (!h->node)
        return SDL_SetError(errno == EPERM ? "LeptOS: only users in the group audio may record"
                                             " (sudo usermod -s NAME)"
                                           : "LeptOS: no node to record with (%d)", errno);
    /* Another user's node refuses: say so now, not with silence later. */
    if (h->source.kind == NODE) {
        if (listen_to(h) < 0)
            return SDL_SetError("LeptOS: %s cannot be recorded (%d)", h->source.name, errno);
        stop_listening(h);
    }
    return 0;
}

/* Waits until there is something; the bytes, or -1: audiod has ended. */
static int LEPTOS_CaptureFromDevice(_THIS, void *buffer, int buflen)
{
    struct SDL_PrivateAudioData *h = _this->hidden;
    const uint32_t size = h->channels * sizeof(float);
    if (!h->on) {
        listen_to(h);
        h->skip = 1;
        __atomic_store_n(&h->on, 1, __ATOMIC_RELEASE);
    } else if (SDL_GetTicks() - h->looked >= 1000) {
        listen_to(h);
    }
    uint32_t have;
    for (int tries = 0; !(have = __atomic_load_n(&h->in, __ATOMIC_ACQUIRE) - h->out); tries++) {
        if (ls.lost(h->node))
            return -1;
        if (tries == 4) {               /* no blocks: silence, so that SDL can close us */
            SDL_memset(buffer, 0, (size_t)buflen);
            return buflen;
        }
        SDL_SemWaitTimeout(h->more, 100);
    }
    uint32_t want = (uint32_t)buflen / size, first = RING - (h->out & (RING - 1));
    if (have > want)
        have = want;
    if (first > have)
        first = have;
    SDL_memcpy(buffer, h->ring + (h->out & (RING - 1)) * h->channels, first * size);
    SDL_memcpy((Uint8 *)buffer + first * size, h->ring, (have - first) * size);
    __atomic_store_n(&h->out, h->out + have, __ATOMIC_RELEASE);
    return (int)(have * size);
}

/* The device is paused (called again and again) or closed. */
static void LEPTOS_FlushCapture(_THIS)
{
    struct SDL_PrivateAudioData *h = _this->hidden;
    if (h->on)
        stop_listening(h);
    __atomic_store_n(&h->out, __atomic_load_n(&h->in, __ATOMIC_ACQUIRE), __ATOMIC_RELEASE);
}

/* ---- The devices ------------------------------------------------------------- */

static void add_source(int kind, const char *shown, const struct audio_graph_node *n, uint32_t rate)
{
    struct source *s = SDL_calloc(1, sizeof *s);
    SDL_AudioSpec spec;
    if (!s)
        return;
    s->kind = kind;
    SDL_strlcpy(s->name, n->name, sizeof s->name);
    SDL_zero(spec);
    spec.freq = (int)rate;
    spec.format = AUDIO_F32SYS;
    spec.channels = n->outs == 1 ? 1 : 2;
    SDL_AddAudioDevice(SDL_TRUE, shown, &spec, s);
}

/* As they are when SDL starts: the microphone first, then what is heard, then
   the nodes of programs that give sound out (SACL's, say). */
static void LEPTOS_DetectDevices(void)
{
    SDL_AddAudioDevice(SDL_FALSE, "System audio output device", NULL, (void *)1);
    struct audio_graph *g = SDL_malloc(sizeof *g);
    struct audio_info info;
    if (g && load_libsound() == 0 && ls.graph(g) == 0) {
        uint32_t rate = audio_peek_info(&info) == 0 && info.rate ? info.rate : 48000;
        uint32_t mic = ls.find(g, AUDIO_MIC_NAME), card = ls.card(g);
        for (int kind = MICROPHONE; kind <= NODE; kind++)
            for (uint32_t i = 0; i < g->nodes; i++) {
                const struct audio_graph_node *n = &g->node[i];
                if (!n->outs || (kind == MICROPHONE ? n->id != mic : kind == HEARD ? n->id != card
                                                                   : n->uid == AUDIO_SYSTEM))
                    continue;
                add_source(kind, kind == HEARD ? "What is heard" : n->name, n, rate);
            }
    }
    SDL_free(g);
    SDL_ClearError();
}

static void LEPTOS_FreeDeviceHandle(void *handle)
{
    if (handle != (void *)1)
        SDL_free(handle);
}

static int LEPTOS_OpenDevice(_THIS, const char *devname)
{
    (void)devname;
    struct SDL_PrivateAudioData *h = SDL_calloc(1, sizeof(*h));
    if (!h)
        return SDL_OutOfMemory();
    _this->hidden = h;
    if (_this->iscapture)
        return open_capture(_this);

    _this->spec.format = AUDIO_S16SYS;
    if (_this->spec.channels > 2)
        _this->spec.channels = 2;
    SDL_CalculateAudioSpec(&_this->spec);
    h->mixbuf = SDL_malloc(_this->spec.size);
    if (!h->mixbuf)
        return SDL_OutOfMemory();
    SDL_memset(h->mixbuf, _this->spec.silence, _this->spec.size);

    int st = audio_open(&h->stream, (uint32_t)_this->spec.freq, _this->spec.channels, app_name());
    if (st < 0)
        return SDL_SetError("LeptOS: no audio stream (%d)", st);
    h->open = 1;
    return 0;
}

static Uint8 *LEPTOS_GetDeviceBuf(_THIS)
{
    return _this->hidden->mixbuf;
}

static void LEPTOS_PlayDevice(_THIS)
{
    struct SDL_PrivateAudioData *h = _this->hidden;
    uint32_t frames = _this->spec.size / (2 * _this->spec.channels);
    if (audio_write(&h->stream, (const int16_t *)h->mixbuf, frames) < (int64_t)frames)
        SDL_OpenedAudioDeviceDisconnected(_this);   /* audiod has gone: SDL goes on without */
}

static void LEPTOS_CloseDevice(_THIS)
{
    struct SDL_PrivateAudioData *h = _this->hidden;
    if (!h)
        return;
    if (h->open)
        audio_close(&h->stream);
    if (h->node)
        ls.close(h->node);              /* with its links; record_block runs no more */
    if (h->more)
        SDL_DestroySemaphore(h->more);
    SDL_free(h->ring);
    SDL_free(h->mixbuf);
    SDL_free(h);
    _this->hidden = NULL;
}

static SDL_bool LEPTOS_Init(SDL_AudioDriverImpl *impl)
{
    impl->OpenDevice = LEPTOS_OpenDevice;
    impl->GetDeviceBuf = LEPTOS_GetDeviceBuf;
    impl->PlayDevice = LEPTOS_PlayDevice;
    impl->CloseDevice = LEPTOS_CloseDevice;
    impl->OnlyHasDefaultOutputDevice = SDL_TRUE;
    impl->DetectDevices = LEPTOS_DetectDevices;
    impl->FreeDeviceHandle = LEPTOS_FreeDeviceHandle;
    impl->HasCaptureSupport = SDL_TRUE;
    impl->CaptureFromDevice = LEPTOS_CaptureFromDevice;
    impl->FlushCapture = LEPTOS_FlushCapture;
    return SDL_TRUE;
}

AudioBootStrap DUMMYAUDIO_bootstrap = {
    "leptos", "LeptOS audiod stream", LEPTOS_Init, SDL_FALSE
};
