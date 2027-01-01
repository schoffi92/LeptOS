/*
 * record - sound into a WAV file.
 *
 *   record [-d SECONDS] [-b 16|24|32] [-f] [--from NODE[:PORT]] FILE.wav
 *
 * Without --from: what is heard, whatever the volume is set to (the card's
 * outputs in the audio graph give what comes to it, before the volume).
 * --from takes any node with outputs (soundctl nodes), by name or number:
 * all its outputs, or one. It stops after SECONDS or on Ctrl+C.
 *
 * It is a node itself (libsound): the library's thread puts each block into
 * a ring, and the main thread takes it from there into the file, so a slow
 * disk holds up nobody. A block that comes too late, or finds the ring full,
 * is silence of the same length: the rest stays in its place in time.
 *
 * The sizes in the file's header are brought up to date every two seconds:
 * what was recorded can be played even if the computer stops.
 */
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <lsound.h>

#include "wav.h"

const size_t posix_stack_size = 128 * 1024;

#define RING  (1u << 17)                /* frames: 2.7 seconds at 48 kHz */
#define PIECE 4096                      /* frames written at a time */

static struct {
    float *data;                        /* RING frames of `channels` samples */
    unsigned channels;
    uint64_t in, out;                   /* frames ever put in, taken out */
    uint32_t rate;
    int on;                             /* linked: from here on it counts */
    int other_rate;                     /* another card, another rate: the end */
    uint64_t next, owed;                /* the frame due; silence to put in */
    uint64_t lost;                      /* frames of silence for sound we missed */
} ring;

static struct wav_format format;
static int file = -1;
static uint64_t bytes;                  /* of samples, in the file */

static float *slot(uint64_t frame)
{
    return ring.data + (frame & (RING - 1)) * ring.channels;
}

/* In the library's thread. */
static void block(const struct lsound_block *b, void *ud)
{
    (void)ud;
    if (!__atomic_load_n(&ring.on, __ATOMIC_ACQUIRE) || ring.other_rate)
        return;
    /* The first may have been on its way while the channels were linked one
       by one: then it has not all of them. */
    static int begun;
    if (!begun) {
        begun = 1;
        return;
    }
    if (!ring.rate)
        __atomic_store_n(&ring.rate, b->rate, __ATOMIC_RELEASE);
    if (b->rate != ring.rate) {
        __atomic_store_n(&ring.other_rate, 1, __ATOMIC_RELEASE);
        return;
    }
    if (ring.next && b->frame > ring.next) {
        ring.owed += b->frame - ring.next;
        ring.lost += b->frame - ring.next;
    }
    ring.next = b->frame + b->frames;

    uint64_t in = ring.in, room = RING - (in - __atomic_load_n(&ring.out, __ATOMIC_ACQUIRE));
    for (; ring.owed && room; ring.owed--, room--)
        memset(slot(in++), 0, ring.channels * sizeof(float));
    if (room < b->frames) {
        ring.owed += b->frames;
        ring.lost += b->frames;
    } else {
        for (uint32_t i = 0; i < b->frames; i++, in++)
            for (unsigned c = 0; c < ring.channels; c++)
                slot(in)[c] = b->in[c][i];
    }
    __atomic_store_n(&ring.in, in, __ATOMIC_RELEASE);
}

/* ---- The file ---------------------------------------------------------------- */

static int put(const uint8_t *p, size_t n)
{
    while (n) {
        ssize_t w = write(file, p, n);
        if (w < 0 && errno == EINTR)
            continue;
        if (w <= 0)
            return -1;
        p += w;
        n -= (size_t)w;
    }
    return 0;
}

static int put_header(void)
{
    uint8_t h[WAV_HEADER];
    wav_header(h, &format, (uint32_t)bytes);
    if (lseek(file, 0, SEEK_SET) < 0 || put(h, sizeof h) < 0)
        return -1;
    return lseek(file, 0, SEEK_END) < 0 ? -1 : 0;
}

/* What the ring holds, up to `most` frames, into the file. -1: it failed. */
static int64_t save(uint64_t most, float *peak)
{
    static float piece[PIECE];          /* samples; a whole number of frames of them */
    static uint8_t raw[PIECE * 4];
    uint64_t have = __atomic_load_n(&ring.in, __ATOMIC_ACQUIRE) - ring.out, done = 0;
    if (have > most)
        have = most;
    while (done < have) {
        uint64_t n = have - done, fit = PIECE / ring.channels;
        if (n > fit)
            n = fit;
        for (uint64_t i = 0; i < n; i++)
            memcpy(piece + i * ring.channels, slot(ring.out + i), ring.channels * sizeof(float));
        __atomic_store_n(&ring.out, ring.out + n, __ATOMIC_RELEASE);
        for (uint64_t i = 0; i < n * ring.channels; i++) {
            float v = piece[i] < 0 ? -piece[i] : piece[i];
            if (v > *peak)
                *peak = v;
        }
        size_t size = wav_samples(raw, &format, piece, n * ring.channels);
        if (put(raw, size) < 0)
            return -1;
        bytes += size;
        done += n;
    }
    return (int64_t)done;
}

/* ---- The node to listen to ------------------------------------------------- */

static struct audio_graph graph;

/* "NAME", "NUMBER", with ":PORT" or not. NULL and a message: no such one. */
static const struct audio_graph_node *source(const char *text, int *port)
{
    char name[AUDIO_NAME_MAX + 8], *colon, *end;
    const struct audio_graph_node *found = NULL;
    *port = -1;
    if (!text) {
        uint32_t card = lsound_card(&graph);
        for (uint32_t i = 0; i < graph.nodes; i++)
            if (graph.node[i].id == card)
                return &graph.node[i];
        fprintf(stderr, "record: there is no sound card (soundctl nodes)\n");
        return NULL;
    }
    snprintf(name, sizeof name, "%s", text);
    if ((colon = strchr(name, ':'))) {
        *colon = 0;
        long p = strtol(colon + 1, &end, 10);
        if (end == colon + 1 || *end || p < 0 || p >= AUDIO_PORTS_MAX) {
            fprintf(stderr, "record: %s: not a port\n", colon + 1);
            return NULL;
        }
        *port = (int)p;
    }
    unsigned long id = strtoul(name, &end, 10);
    int number = end != name && !*end;
    for (uint32_t i = 0; i < graph.nodes; i++) {
        const struct audio_graph_node *n = &graph.node[i];
        if (number ? n->id != id : strcmp(n->name, name) != 0)
            continue;
        if (found) {
            fprintf(stderr, "record: %s: several nodes have this name; use the number (soundctl nodes)\n", name);
            return NULL;
        }
        found = n;
    }
    if (!found)
        fprintf(stderr, "record: %s: no such node (soundctl nodes)\n", name);
    else if (!found->outs || *port >= (int)found->outs)
        fprintf(stderr, "record: %s: it has %s\n", text, found->outs ? "no such output" : "no outputs");
    else
        return found;
    return NULL;
}

/* ---- */

static volatile sig_atomic_t stop;
static void on_signal(int sig)
{
    (void)sig;
    stop = 1;
}

static int usage(void)
{
    fprintf(stderr, "usage: record [-d SECONDS] [-b 16|24|32] [-f] [--from NODE[:PORT]] FILE.wav\n"
                    "  -d SECONDS          stop after that long (without: Ctrl+C)\n"
                    "  -b BITS             of a sample: 16, 24, or 32 (float); 16 if not given\n"
                    "  -f                  replace FILE if there is one\n"
                    "  --from NODE[:PORT]  not what is heard but this node (soundctl nodes)\n");
    return 2;
}

/* Until it is stopped. NULL, or why it ended before. */
static const char *run(const lsound *l, double seconds)
{
    int show = isatty(1);
    uint64_t frames = 0, most = UINT64_MAX, headed = 0, shown = 0;
    float peak = 0;
    unsigned frame_bytes = format.channels * format.bits / 8;
    for (;;) {
        /* First whether it is the end, then what came before that. */
        int end = stop || lsound_lost(l) || __atomic_load_n(&ring.other_rate, __ATOMIC_ACQUIRE);
        uint32_t rate = __atomic_load_n(&ring.rate, __ATOMIC_ACQUIRE);
        if (rate && !format.rate) {
            format.rate = rate;
            most = WAV_MAX / frame_bytes;
            if (seconds > 0 && seconds * rate < (double)most)
                most = (uint64_t)(seconds * rate + 0.5);
            headed = shown = 0;
        }
        if (rate) {
            int64_t n = save(most - frames, &peak);
            if (n < 0)
                return strerror(errno);
            frames += (uint64_t)n;
            if (frames >= headed + 2ull * rate) {
                headed = frames;
                if (put_header() < 0)
                    return strerror(errno);
            }
            if (show && frames >= shown + rate / 4) {
                shown = frames;
                printf("\r  %u:%02u  level %3d%% ", (unsigned)(frames / rate / 60),
                       (unsigned)(frames / rate % 60), (int)(peak * 100 + 0.5f));
                fflush(stdout);
                peak = 0;
            }
        }
        if (frames >= most) {
            if (seconds > 0 && seconds * rate <= (double)most)
                return NULL;
            return "the file has the most a WAV file can hold";
        }
        if (end)
            return stop ? NULL : lsound_lost(l) ? "the sound service has ended"
                                                : "the sound card now has another rate";
        usleep(40000);
    }
}

int main(int argc, char **argv)
{
    const char *from = NULL, *path = NULL;
    double seconds = 0;
    int replace = 0;
    format.bits = 16;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i], *value = i + 1 < argc ? argv[i + 1] : NULL;
        char *end;
        if (!strcmp(a, "-f")) {
            replace = 1;
        } else if (!strcmp(a, "-d") && value) {
            seconds = strtod(value, &end);
            if (end == value || *end || !(seconds > 0) || seconds > 1e7)
                return usage();
            i++;
        } else if (!strcmp(a, "-b") && value) {
            format.bits = (uint32_t)strtoul(value, &end, 10);
            if (*end || (format.bits != 16 && format.bits != 24 && format.bits != 32))
                return usage();
            i++;
        } else if (!strcmp(a, "--from") && value) {
            from = value;
            i++;
        } else if (a[0] == '-' || path) {
            return usage();
        } else {
            path = a;
        }
    }
    if (!path)
        return usage();

    int port;
    if (lsound_graph(&graph) < 0) {
        fprintf(stderr, "record: there is no sound service\n");
        return 1;
    }
    const struct audio_graph_node *node = source(from, &port);
    if (!node)
        return 1;
    format.channels = ring.channels = port < 0 ? node->outs : 1;
    ring.data = malloc((size_t)RING * ring.channels * sizeof(float));
    if (!ring.data) {
        perror("record");
        return 1;
    }
    lsound *l = lsound_open("record", ring.channels, 0, 0, block, NULL);
    if (!l) {
        if (errno == EPERM)
            fprintf(stderr, "record: you are not in the group audio (sudo usermod -s NAME)\n");
        else
            perror("record");
        return 1;
    }
    for (unsigned c = 0; c < ring.channels; c++)
        if (lsound_link(node->id, port < 0 ? c : (unsigned)port, lsound_id(l), c) < 0) {
            fprintf(stderr, "record: %s: %s\n", node->name,
                    errno == EPERM ? "it is another user's" : strerror(errno));
            lsound_close(l);
            return 1;
        }

    file = open(path, O_WRONLY | O_CREAT | (replace ? O_TRUNC : O_EXCL), 0644);
    if (file < 0 || put_header() < 0) {
        fprintf(stderr, "record: %s: %s\n", path,
                errno == EEXIST ? "there is such a file already (-f replaces it)" : strerror(errno));
        lsound_close(l);
        return 1;
    }
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    signal(SIGHUP, on_signal);
    printf("record: %s%s%s into %s%s\n", from ? node->name : "what is heard",
           port < 0 ? "" : ":", port < 0 ? "" : strchr(from, ':') + 1, path,
           seconds > 0 ? "" : ", until Ctrl+C");
    fflush(stdout);

    __atomic_store_n(&ring.on, 1, __ATOMIC_RELEASE);
    const char *trouble = run(l, seconds);
    if (isatty(1))
        printf("\n");
    lsound_close(l);

    if ((bytes & 1) && put((const uint8_t *)"", 1) < 0 && !trouble)
        trouble = strerror(errno);
    if (put_header() < 0 && !trouble)
        trouble = strerror(errno);
    if (close(file) < 0 && !trouble)
        trouble = strerror(errno);
    if (trouble)
        fprintf(stderr, "record: %s: %s\n", path, trouble);
    uint64_t frames = bytes / (format.channels * format.bits / 8);
    uint32_t rate = format.rate ? format.rate : 1;
    printf("record: %u.%02u s, %u Hz, %u-bit, %u channel%s\n", (unsigned)(frames / rate),
           (unsigned)(frames % rate * 100 / rate), (unsigned)format.rate, (unsigned)format.bits,
           (unsigned)format.channels, format.channels == 1 ? "" : "s");
    if (ring.lost)
        printf("record: %u ms of it are silence: the computer was too slow\n",
               (unsigned)(ring.lost * 1000 / rate));
    return trouble != NULL;
}
