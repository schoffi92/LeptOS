/*
 * audiodectest - boot checks of libaudiodec.so (lib/audiodec.h):
 *
 *   MP3, FLAC  the test sounds in /usr/share/sounds (523 Hz, 784 Hz):
 *              format, rate, the pitch of what decodes, a seek
 *   WAV        24-bit stereo and 32-bit float, built in memory: the
 *              samples back as 16-bit and as float; screenshot.wav from a file
 *   Ogg Vorbis a 440 Hz tone encoded here (libvorbisenc), decoded from
 *              memory, then written to /tmp/tone.ogg (which launch.list
 *              plays next) and decoded from the file
 *   errors     a missing file, text, a cut-off WAV
 *   streams    (1.1) each of those files again through a read callback
 *              that hands out odd small pieces: the same samples as from
 *              memory, no length, seeking refused
 *
 * Prints PASS/FAIL lines.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <vorbis/vorbisenc.h>
#include "audiodec.h"

#define TWO_PI 6.28318530717958647692
#define SOUNDS "/usr/share/sounds/"
#define TONE_OGG "/tmp/tone.ogg"

static int failures;

static void check(int ok, const char *what)
{
    printf("audiodectest: %s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) failures++;
}

/* Decode everything as float; the frames in *n (malloc'd, NULL on error). */
static float *decode_all(struct audiodec *d, uint32_t channels, uint64_t *n)
{
    uint64_t cap = 65536, have = 0, got;
    float *all = malloc(cap * channels * sizeof *all);
    while (all && (got = audiodec_read_f32(d, all + have * channels, 4096)) > 0) {
        have += got;
        if (have + 4096 > cap) {
            float *more = realloc(all, (cap *= 2) * channels * sizeof *all);
            if (!more) { free(all); return NULL; }
            all = more;
        }
    }
    *n = have;
    return all;
}

/* The pitch of channel 0: upward zero crossings in the middle of it (a
   tenth off each end, where the encoders ramp). */
static double pitch(const float *s, uint64_t n, uint32_t ch, uint32_t rate)
{
    uint64_t from = n / 10, to = n - n / 10;
    int crossings = 0;
    for (uint64_t i = from + 1; i < to; i++)
        if (s[(i - 1) * ch] < 0 && s[i * ch] >= 0) crossings++;
    return to > from ? crossings * (double)rate / (double)(to - from) : 0;
}

/* Open, decode, check the pitch; then seek to the middle and read on. */
static void test_tone(struct audiodec *d, const char *name, const char *format, double hz)
{
    char what[200];
    struct audiodec_info in;
    audiodec_info(d, &in);
    uint64_t n = 0;
    float *all = decode_all(d, in.channels, &n);
    double got = all ? pitch(all, n, in.channels, in.rate) : 0;
    int seek = audiodec_seek(d, n / 2) == 0 && audiodec_tell(d) == n / 2;
    float after[256 * AUDIODEC_MAX_CHANNELS];
    uint64_t m = seek ? audiodec_read_f32(d, after, 256) : 0;
    double diff = 0;
    for (uint64_t i = 0; i < m * in.channels && all; i++)
        diff += fabs(after[i] - all[(n / 2) * in.channels + i]);
    snprintf(what, sizeof what, "%s: %s, %u Hz, %u ch, %llu frames (length said %llu), %.0f Hz; "
             "seek to %llu: %s", name, in.format, in.rate, in.channels, (unsigned long long)n,
             (unsigned long long)in.frames, got, (unsigned long long)(n / 2),
             seek && m == 256 ? (diff / (256.0 * in.channels) < 0.01 ? "same samples" : "different samples")
                              : "failed");
    check(!strcmp(in.format, format) && n > in.rate / 4 && (in.frames == 0 || in.frames == n) &&
          fabs(got - hz) < hz * 0.02 && seek && m == 256 && diff / (256.0 * in.channels) < 0.01, what);
    free(all);
}

static void test_file(const char *path, const char *format, double hz)
{
    int err;
    struct audiodec *d = audiodec_open(path, &err);
    if (!d) {
        char what[200];
        snprintf(what, sizeof what, "%s: %s", path, audiodec_strerror(err));
        check(0, what);
        return;
    }
    test_tone(d, path, format, hz);
    audiodec_close(d);
}

/* ---- WAV in memory --------------------------------------------------------- */

static void put16(unsigned char *p, unsigned v) { p[0] = (unsigned char)v; p[1] = (unsigned char)(v >> 8); }
static void put32(unsigned char *p, unsigned long v) { put16(p, (unsigned)(v & 0xFFFF)); put16(p + 2, (unsigned)(v >> 16)); }

/* A WAV of `frames` stereo frames of a 1 kHz tone at 48 kHz: left the
   tone, right its negative. bits 24 (PCM) or 32 (float). */
static unsigned char *make_wav(int bits, unsigned frames, size_t *len)
{
    unsigned bps = (unsigned)bits / 8, data = frames * 2 * bps;
    unsigned char *w = calloc(1, 44 + data);
    memcpy(w, "RIFF", 4); put32(w + 4, 36 + data); memcpy(w + 8, "WAVEfmt ", 8);
    put32(w + 16, 16); put16(w + 20, bits == 32 ? 3 : 1); put16(w + 22, 2);
    put32(w + 24, 48000); put32(w + 28, 48000 * 2 * bps); put16(w + 32, 2 * bps); put16(w + 34, (unsigned)bits);
    memcpy(w + 36, "data", 4); put32(w + 40, data);
    for (unsigned i = 0; i < frames; i++) {
        double v = 0.5 * sin(TWO_PI * 1000.0 * i / 48000.0);
        for (int c = 0; c < 2; c++) {
            unsigned char *p = w + 44 + (i * 2 + (unsigned)c) * bps;
            double s = c ? -v : v;
            if (bits == 32) {
                float f = (float)s;
                memcpy(p, &f, 4);
            } else {
                long x = lround(s * 8388607.0);
                p[0] = (unsigned char)x; p[1] = (unsigned char)(x >> 8); p[2] = (unsigned char)(x >> 16);
            }
        }
    }
    *len = 44 + data;
    return w;
}

static void test_wav_memory(int bits)
{
    size_t len;
    unsigned char *w = make_wav(bits, 4800, &len);
    int err;
    char what[200];
    struct audiodec *d = audiodec_open_memory(w, len, &err);
    if (!d) {
        snprintf(what, sizeof what, "WAV %d-bit in memory: %s", bits, audiodec_strerror(err));
        check(0, what);
        free(w);
        return;
    }
    struct audiodec_info in;
    audiodec_info(d, &in);
    static int16_t s[4800 * 2];
    uint64_t n = audiodec_read_s16(d, s, 4800);
    /* As 16-bit: the left channel is the tone at half scale, the right
       its negative; one sample off at most. */
    int worst = 0;
    for (uint64_t i = 0; i < n; i++) {
        int want = (int)lround(0.5 * sin(TWO_PI * 1000.0 * (double)i / 48000.0) * 32768.0);
        int dl = abs(s[i * 2] - want), dr = abs(s[i * 2 + 1] + want);
        if (dl > worst) worst = dl;
        if (dr > worst) worst = dr;
    }
    /* Again as float, after a seek back to the start. */
    float f[64];
    int fl = audiodec_seek(d, 0) == 0 && audiodec_read_f32(d, f, 32) == 32 &&
             fabsf(f[10 * 2] - (float)(0.5 * sin(TWO_PI * 1000.0 * 10 / 48000.0))) < 1e-4f;
    snprintf(what, sizeof what, "WAV %d-bit %s in memory: %u Hz, %u ch, %llu frames, 16-bit within %d, "
             "float %s", bits, bits == 32 ? "float" : "PCM", in.rate, in.channels, (unsigned long long)n,
             worst, fl ? "right" : "wrong");
    check(in.rate == 48000 && in.channels == 2 && in.bits == (uint32_t)bits && n == 4800 && worst <= 1 && fl,
          what);
    audiodec_close(d);
    free(w);
}

/* ---- Ogg Vorbis ------------------------------------------------------------ */

static unsigned char *ogg;
static size_t ogg_len, ogg_cap;

static void put(const unsigned char *p, long n)
{
    if (ogg_len + (size_t)n > ogg_cap)
        ogg = realloc(ogg, ogg_cap = (ogg_len + (size_t)n) * 2);
    memcpy(ogg + ogg_len, p, (size_t)n);
    ogg_len += (size_t)n;
}

/* One second of 440 Hz, 44.1 kHz stereo, quality 0.3 (as vorbistest). */
static void encode_tone(void)
{
    vorbis_info vi;
    vorbis_comment vc;
    vorbis_dsp_state vd;
    vorbis_block vb;
    ogg_stream_state os;
    ogg_page og;
    ogg_packet op, h1, h2, h3;
    vorbis_info_init(&vi);
    vorbis_encode_init_vbr(&vi, 2, 44100, 0.3f);
    vorbis_comment_init(&vc);
    vorbis_analysis_init(&vd, &vi);
    vorbis_block_init(&vd, &vb);
    ogg_stream_init(&os, 440);
    vorbis_analysis_headerout(&vd, &vc, &h1, &h2, &h3);
    ogg_stream_packetin(&os, &h1);
    ogg_stream_packetin(&os, &h2);
    ogg_stream_packetin(&os, &h3);
    while (ogg_stream_flush(&os, &og)) { put(og.header, og.header_len); put(og.body, og.body_len); }
    long done = 0;
    int eos = 0;
    while (!eos) {
        long n = 44100 - done < 1024 ? 44100 - done : 1024;
        if (n > 0) {
            float **b = vorbis_analysis_buffer(&vd, (int)n);
            for (long i = 0; i < n; i++)
                b[0][i] = b[1][i] = 0.5f * (float)sin(TWO_PI * 440.0 * (double)(done + i) / 44100.0);
            done += n;
        }
        vorbis_analysis_wrote(&vd, (int)n);
        while (vorbis_analysis_blockout(&vd, &vb) == 1) {
            vorbis_analysis(&vb, NULL);
            vorbis_bitrate_addblock(&vb);
            while (vorbis_bitrate_flushpacket(&vd, &op)) {
                ogg_stream_packetin(&os, &op);
                while (!eos && ogg_stream_pageout(&os, &og)) {
                    put(og.header, og.header_len);
                    put(og.body, og.body_len);
                    eos = ogg_page_eos(&og);
                }
            }
        }
    }
    ogg_stream_clear(&os);
    vorbis_block_clear(&vb);
    vorbis_dsp_clear(&vd);
    vorbis_comment_clear(&vc);
    vorbis_info_clear(&vi);
}

static void test_vorbis(void)
{
    encode_tone();
    int err;
    struct audiodec *d = audiodec_open_memory(ogg, ogg_len, &err);
    if (!d) {
        char what[120];
        snprintf(what, sizeof what, "Ogg Vorbis in memory (%zu bytes): %s", ogg_len, audiodec_strerror(err));
        check(0, what);
        return;
    }
    test_tone(d, "Ogg Vorbis in memory", "Ogg Vorbis", 440);
    audiodec_close(d);

    FILE *f = fopen(TONE_OGG, "wb");
    int wrote = f && fwrite(ogg, 1, ogg_len, f) == ogg_len;
    if (f) fclose(f);
    check(wrote, "wrote " TONE_OGG);
    if (wrote)
        test_file(TONE_OGG, "Ogg Vorbis", 440);
    free(ogg);
}

/* ---- Errors ---------------------------------------------------------------- */

/* ---- Streams (audiodec_open_callbacks) ---------------------------------- */

struct pieces {
    const unsigned char *data;
    size_t len, pos;
    unsigned turn;
};

/* Hands out 1, 7, 113, 2000, 1, 7, ... bytes at a time, as a slow
   network would. */
static size_t give_pieces(void *ctx, void *buf, size_t len)
{
    static const size_t sizes[] = { 1, 7, 113, 2000 };
    struct pieces *p = ctx;
    size_t n = sizes[p->turn++ % 4];
    if (n > len) n = len;
    if (n > p->len - p->pos) n = p->len - p->pos;
    memcpy(buf, p->data + p->pos, n);
    p->pos += n;
    return n;
}

static int16_t *decode_s16(struct audiodec *d, uint32_t channels, uint64_t *n)
{
    uint64_t cap = 65536, have = 0, got;
    int16_t *all = malloc(cap * channels * sizeof *all);
    while (all && (got = audiodec_read_s16(d, all + have * channels, 4096)) > 0) {
        have += got;
        if (have + 4096 > cap) {
            int16_t *more = realloc(all, (cap *= 2) * channels * sizeof *all);
            if (!more) { free(all); return NULL; }
            all = more;
        }
    }
    *n = have;
    return all;
}

static void test_stream(const char *path)
{
    char what[200];
    FILE *f = fopen(path, "rb");
    unsigned char *data = NULL;
    size_t len = 0;
    if (f) {
        fseek(f, 0, SEEK_END);
        len = (size_t)ftell(f);
        fseek(f, 0, SEEK_SET);
        data = malloc(len ? len : 1);
        if (data && fread(data, 1, len, f) != len) { free(data); data = NULL; }
        fclose(f);
    }
    if (!data) {
        snprintf(what, sizeof what, "stream %s: read the file", path);
        check(0, what);
        return;
    }
    int e1, e2;
    struct audiodec *m = audiodec_open_memory(data, len, &e1);
    struct pieces pc = { data, len, 0, 0 };
    struct audiodec *s = audiodec_open_callbacks(give_pieces, &pc, &e2);
    if (!m || !s) {
        snprintf(what, sizeof what, "stream %s: opens (%s)", path, audiodec_strerror(m ? e2 : e1));
        check(0, what);
    } else {
        struct audiodec_info mi, si;
        audiodec_info(m, &mi);
        audiodec_info(s, &si);
        uint64_t mn = 0, sn = 0;
        int16_t *ma = decode_s16(m, mi.channels, &mn);
        int16_t *sa = decode_s16(s, si.channels, &sn);
        /* An MP3 from memory knows its end and drops the encoder's
           padding; a stream cannot know it, so it may play up to two MP3
           frames more. Everything else: the very same. */
        uint64_t slack = !strcmp(mi.format, "MP3") ? 2304 : 0;
        uint64_t common = mn < sn ? mn : sn;
        int same = ma && sa && !strcmp(mi.format, si.format) && mi.rate == si.rate &&
                   mi.channels == si.channels && sn + slack >= mn && sn <= mn + slack &&
                   memcmp(ma, sa, (size_t)(common * mi.channels * sizeof *ma)) == 0;
        snprintf(what, sizeof what, "stream %s: %s, %llu frames as from memory (%llu)", path, si.format,
                 (unsigned long long)sn, (unsigned long long)mn);
        check(same, what);
        snprintf(what, sizeof what, "stream %s: seeking refused", path);
        check(audiodec_seek(s, 0) == -1, what);
        free(ma);
        free(sa);
    }
    audiodec_close(m);
    audiodec_close(s);
    free(data);
}

static void test_errors(void)
{
    int e1, e2, e3;
    static const char text[] = "This is not a sound file at all, only some words.\n";
    size_t wlen;
    unsigned char *w = make_wav(24, 100, &wlen);
    struct audiodec *a = audiodec_open("/no/such/file.ogg", &e1);
    struct audiodec *b = audiodec_open_memory(text, sizeof text - 1, &e2);
    struct audiodec *c = audiodec_open_memory(w, 30, &e3);    /* the header cut off */
    char what[200];
    snprintf(what, sizeof what, "errors: missing file \"%s\", text \"%s\", cut-off WAV \"%s\"",
             audiodec_strerror(e1), audiodec_strerror(e2), audiodec_strerror(e3));
    check(!a && !b && !c && e1 == AUDIODEC_EOPEN && e2 == AUDIODEC_EFORMAT && e3 == AUDIODEC_EDAMAGED, what);
    audiodec_close(a);
    audiodec_close(b);
    audiodec_close(c);
    free(w);
}

int main(void)
{
    printf("audiodectest: %s\n", audiodec_version());
    test_file(SOUNDS "test-523hz.mp3", "MP3", 523.25);
    test_file(SOUNDS "test-784hz.flac", "FLAC", 783.99);
    test_wav_memory(24);
    test_wav_memory(32);

    int err;
    struct audiodec *d = audiodec_open(SOUNDS "screenshot.wav", &err);
    if (d) {
        struct audiodec_info in;
        audiodec_info(d, &in);
        static int16_t buf[4096 * AUDIODEC_MAX_CHANNELS];
        uint64_t total = 0, n;
        while ((n = audiodec_read_s16(d, buf, 4096)) > 0)
            total += n;
        char what[160];
        snprintf(what, sizeof what, "screenshot.wav: %s, %u Hz, %u-bit, %u ch, %llu of %llu frames", in.format,
                 in.rate, in.bits, in.channels, (unsigned long long)total, (unsigned long long)in.frames);
        check(!strcmp(in.format, "WAV") && total == in.frames && total > 0, what);
        audiodec_close(d);
    } else {
        check(0, "screenshot.wav: open");
    }

    test_vorbis();
    test_errors();
    test_stream(SOUNDS "test-523hz.mp3");
    test_stream(SOUNDS "test-784hz.flac");
    test_stream(SOUNDS "screenshot.wav");
    test_stream(TONE_OGG);
    if (!failures) printf("audiodectest: all checks passed\n");
    return failures ? 1 : 0;
}
