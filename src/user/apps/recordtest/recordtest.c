/*
 * recordtest - boot test of record (docs/sound.md). It plays a ramp as a
 * node of its own, has /bin/record take it, reads the file with libaudiodec
 * and compares it sample by sample.
 *
 *   recordtest            as root
 *   recordtest stranger   as somebody outside the group audio: refused
 *   recordtest mic        the microphone, if the card has one: sound comes,
 *                         without gaps, and the card stops when nobody listens
 *   recordtest mic tone   ... and it is a sine: 1000 Hz left, 500 Hz right
 */
#include <signal.h>
#include <spawn.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "audio.h"
#include "audiodec.h"
#include "lsound.h"

const size_t posix_stack_size = 128 * 1024;
extern char **environ;
static int failures;

static void check(int ok, const char *what, long got)
{
    printf("recordtest: %s %s (got %ld)\n", ok ? "PASS" : "FAIL", what, got);
    fflush(stdout);
    failures += !ok;
}

/* Left: 1 to 4000 and again; right: the same below zero. */
static void ramp(const struct lsound_block *b, void *ud)
{
    (void)ud;
    for (uint32_t i = 0; i < b->frames; i++) {
        float v = (float)(1 + (b->frame + i) % 4000) / 32768;
        b->out[0][i] = v;
        b->out[1][i] = -v;
    }
}

static pid_t start(char *const args[])
{
    pid_t pid;
    return posix_spawn(&pid, "/bin/record", NULL, NULL, args, environ) ? -1 : pid;
}

static int end(pid_t pid)
{
    int st = -1;
    if (pid < 0 || waitpid(pid, &st, 0) < 0)
        return -1;
    return WIFEXITED(st) ? WEXITSTATUS(st) : 1000;
}

#define RECORD(...) end(start((char *[]){ "record", __VA_ARGS__, NULL }))

static struct audiodec_info info;

/* The frames of the file that carry on the ramp from the one before; -1: it
   is no sound file, -2: a wrong sample (silence is allowed, for a block that
   came late). sign: of the first channel. */
static long ramps(const char *path, int sign)
{
    static float buf[1024 * AUDIODEC_MAX_CHANNELS];
    int err;
    struct audiodec *d = audiodec_open(path, &err);
    memset(&info, 0, sizeof info);
    if (!d)
        return -1;
    audiodec_info(d, &info);
    long right = 0;
    int last = 0, wrong = 0;
    uint64_t n;
    while ((n = audiodec_read_f32(d, buf, 1024)) > 0)
        for (uint64_t i = 0; i < n; i++) {
            float *s = buf + i * info.channels;
            int v = (int)(s[0] * 32768 * sign);
            wrong += info.channels == 2 && s[1] != -s[0];
            wrong += s[0] * 32768 * sign != (float)v;
            if (v && last) {
                wrong += v != last % 4000 + 1;
                right += v == last % 4000 + 1;
            }
            last = v;
        }
    audiodec_close(d);
    return wrong ? -2 : right;
}

static void formats(uint32_t rate)
{
    long n = RECORD("-d", "1", "--from", "rt ramp", "/tmp/rt.wav");
    check(n == 0, "record -d 1 --from \"rt ramp\"", n);
    n = ramps("/tmp/rt.wav", 1);
    check(n > (long)rate * 8 / 10, "the file holds the ramp, sample by sample", n);
    check(info.rate == rate && info.channels == 2 && info.bits == 16 && info.frames == rate,
          "one second to the frame, 16 bits, stereo", (long)info.frames);
    struct stat st;
    check(stat("/tmp/rt.wav", &st) == 0 && st.st_size == 44 + rate * 4, "its size", (long)st.st_size);

    n = RECORD("-d", "0.5", "/tmp/rt.wav");
    check(n == 1 && ramps("/tmp/rt.wav", 1) > 0, "a file that is there is not replaced", n);
    n = RECORD("-f", "-b", "24", "-d", "0.5", "--from", "rt ramp:1", "/tmp/rt.wav");
    long r = ramps("/tmp/rt.wav", -1);
    check(n == 0 && r > (long)rate * 3 / 10 && info.bits == 24 && info.channels == 1 && info.frames == rate / 2,
          "-f, 24 bits, one output, half a second", r);
    n = RECORD("-f", "-b", "32", "-d", "0.5", "--from", "rt ramp", "/tmp/rt.wav");
    r = ramps("/tmp/rt.wav", 1);
    check(n == 0 && r > (long)rate * 3 / 10 && info.bits == 32, "32 bits, float", r);
}

static void refused(void)
{
    int r = RECORD("-d", "1", "--from", "nobody", "/tmp/rt2.wav");
    check(r == 1, "a node that is not there", r);
    r = RECORD("-d", "1", "--from", "rt ramp:7", "/tmp/rt2.wav");
    check(r == 1, "an output it does not have", r);
    r = RECORD("-d", "1", "/nowhere/rt2.wav");
    check(r == 1, "a folder that is not there", r);
    r = RECORD("-d", "0", "/tmp/rt2.wav");
    check(r == 2, "no time at all: usage", r);
    struct stat st;
    check(stat("/tmp/rt2.wav", &st) != 0, "none of them left a file", 0);
}

/* What is heard: the ramp on the card, with the volume at a quarter. */
static void heard(uint32_t ramp_id, uint32_t rate)
{
    static struct audio_graph g;
    struct audio_info i;
    lsound_graph(&g);
    uint32_t card = lsound_card(&g), programs = lsound_find(&g, "Programs");
    audio_peek_info(&i);
    audio_set_master(64);
    for (unsigned c = 0; c < 2; c++) {
        lsound_link(ramp_id, c, card, c);
        lsound_unlink(programs, c, card, c);    /* whatever else plays */
    }
    int n = RECORD("-f", "-d", "1", "/tmp/rt.wav");
    long r = ramps("/tmp/rt.wav", 1);
    check(n == 0 && r > (long)rate * 8 / 10, "what is heard, whatever the volume", r);
    audio_set_master(i.master_volume);
}                                       /* the ramp's end links Programs again */

static void stopped(uint32_t rate)
{
    pid_t pid = start((char *[]){ "record", "-f", "--from", "rt ramp", "/tmp/rt.wav", NULL });
    sleep(2);
    kill(pid, SIGINT);
    int n = end(pid);
    long r = ramps("/tmp/rt.wav", 1);
    check(n == 0 && r > (long)rate && info.frames > rate, "Ctrl+C ends it, the file is whole", r);

    pid = start((char *[]){ "record", "-f", "--from", "rt ramp", "/tmp/rt.wav", NULL });
    sleep(5);
    kill(pid, SIGKILL);
    end(pid);
    r = ramps("/tmp/rt.wav", 1);
    check(r > (long)rate && info.frames >= 2 * rate, "killed: the first seconds are there", r);
}

static const struct audio_graph_node *mic_node(void)
{
    static struct audio_graph g;
    uint32_t id = lsound_graph(&g) == 0 ? lsound_find(&g, AUDIO_MIC_NAME) : 0;
    for (uint32_t i = 0; id && i < g.nodes; i++)
        if (g.node[i].id == id)
            return &g.node[i];
    return NULL;
}

/* The tone's frequency by the zeros it goes up through, and its biggest jump
   from one sample to the next, in per cent of the biggest a sine of that
   height and frequency has. */
static void tone(const char *path, int channel, long *hz, long *jump)
{
    static float buf[1024 * AUDIODEC_MAX_CHANNELS];
    int err;
    struct audiodec *d = audiodec_open(path, &err);
    float last = 0, most = 0, peak = 0;
    uint64_t n, at = 0, first = 0, end = 0;
    long ups = 0;
    *hz = *jump = 0;
    if (!d)
        return;
    audiodec_info(d, &info);
    while ((n = audiodec_read_f32(d, buf, 1024)) > 0)
        for (uint64_t i = 0; i < n; i++, at++) {
            float v = buf[i * info.channels + (uint32_t)channel];
            float step = v > last ? v - last : last - v;
            if (at < info.rate / 4) {               /* the start is silence, then a cut into the sine */
                last = v;
                continue;
            }
            if (step > most)
                most = step;
            if (v > peak)
                peak = v;
            if (last < 0 && v >= 0) {
                if (!ups++)
                    first = at;
                end = at;
            }
            last = v;
        }
    audiodec_close(d);
    if (ups > 1)
        *hz = (long)((double)(ups - 1) * info.rate / (double)(end - first) + 0.5);
    if (*hz && peak > 0.01f)
        *jump = (long)(100 * most * (float)info.rate / (6.2832f * (float)*hz * peak));
}

static void microphone(int with_tone)
{
    const struct audio_graph_node *m = mic_node();
    if (!m) {
        printf("recordtest: SKIP the card has no microphone\n");
        return;
    }
    check(m->ins == 0 && m->outs == 2 && m->uid == AUDIO_SYSTEM, "the microphone is a node", m->outs);
    struct audio_info i;
    audio_peek_info(&i);
    uint32_t late = m->late;
    int n = RECORD("-f", "-d", "3", "--from", AUDIO_MIC_NAME, "/tmp/rt-mic.wav");
    ramps("/tmp/rt-mic.wav", 1);
    check(n == 0 && info.rate == i.rate && info.channels == 2 && info.frames == 3 * i.rate,
          "three seconds of it", (long)info.frames);
    m = mic_node();
    /* A busy emulator may miss a block now and then; a dead recorder misses all. */
    check(m && m->late - late <= 5, "the card delivered in time", m ? (long)(m->late - late) : -1);
    if (with_tone) {
        long hz, jump;
        tone("/tmp/rt-mic.wav", 0, &hz, &jump);
        check(hz >= 995 && hz <= 1005, "1000 Hz on the left", hz);
        check(jump > 90 && jump < 115, "... without a gap", jump);
        tone("/tmp/rt-mic.wav", 1, &hz, &jump);
        check(hz >= 497 && hz <= 503, "500 Hz on the right", hz);
        check(jump > 90 && jump < 115, "... without a gap", jump);
    }
    n = RECORD("-f", "-d", "1", "--from", AUDIO_MIC_NAME, "/tmp/rt-mic.wav");
    m = mic_node();
    check(n == 0 && m && m->late - late <= 7, "stopped and started again", m ? (long)(m->late - late) : -1);
    unlink("/tmp/rt-mic.wav");
}

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "mic")) {
        microphone(argc > 2);
    } else if (argc > 1) {
        int r = RECORD("-d", "1", "/tmp/rt-stranger.wav");
        struct stat st;
        check(r == 1 && stat("/tmp/rt-stranger.wav", &st) != 0, "outside the group audio: refused, no file", r);
    } else {
        struct audio_info i;
        lsound *l = lsound_open("rt ramp", 0, 2, 0, ramp, NULL);
        check(l && audio_peek_info(&i) == 0 && i.rate, "a ramp to record", 0);
        if (l && i.rate) {
            formats(i.rate);
            refused();
            heard(lsound_id(l), i.rate);
            stopped(i.rate);
        }
        lsound_close(l);
        unlink("/tmp/rt.wav");
    }
    printf("recordtest: %s\n", failures ? "FAILED" : "all passed");
    return failures != 0;
}
