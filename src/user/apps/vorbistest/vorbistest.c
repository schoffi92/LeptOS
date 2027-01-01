/*
 * vorbistest - boot checks of Ogg and Vorbis: libogg.so, libvorbis.so,
 * libvorbisenc.so and libvorbisfile.so, round trip, with no file:
 *
 *   encode  one second of a 440 Hz tone, 44.1 kHz mono, with the encoder
 *           in quality mode (vorbisenc), packed into Ogg pages (libogg)
 *           in memory, with a comment tag
 *   decode  the pages read back through vorbisfile's callbacks: the
 *           format, the length, the tag, the pitch (zero crossings), and
 *           the difference from the original
 *   seek    to half a second: the position reported, and the samples
 *           there against the original
 *
 * Prints PASS/FAIL lines.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <vorbis/codec.h>
#include <vorbis/vorbisenc.h>
#include <vorbis/vorbisfile.h>

#define RATE    44100
#define SAMPLES RATE                    /* one second */
#define FREQ    440.0
#define AMPL    0.5f
#define TWO_PI  6.28318530717958647692

static int failures;

static void check(int ok, const char *what)
{
    printf("vorbistest: %s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) failures++;
}

static float tone(long i) { return AMPL * (float)sin(TWO_PI * FREQ * (double)i / RATE); }

/* The encoded file, grown as pages come out. */
static unsigned char *file;
static size_t file_len, file_cap;

static void put(const unsigned char *p, long n)
{
    if (file_len + (size_t)n > file_cap) {
        file_cap = (file_len + (size_t)n) * 2;
        file = realloc(file, file_cap);
    }
    memcpy(file + file_len, p, (size_t)n);
    file_len += (size_t)n;
}

static void put_page(const ogg_page *og)
{
    put(og->header, og->header_len);
    put(og->body, og->body_len);
}

/* Encode the tone: as Xiph's examples/encoder_example.c does. */
static int encode(void)
{
    vorbis_info vi;
    vorbis_comment vc;
    vorbis_dsp_state vd;
    vorbis_block vb;
    ogg_stream_state os;
    ogg_page og;
    ogg_packet op, header, comments, codebooks;

    vorbis_info_init(&vi);
    if (vorbis_encode_init_vbr(&vi, 1, RATE, 0.4f)) {
        check(0, "encode: vorbis_encode_init_vbr (mono, 44.1 kHz, quality 0.4)");
        return 0;
    }
    vorbis_comment_init(&vc);
    vorbis_comment_add_tag(&vc, "TITLE", "LeptOS 440 Hz");
    vorbis_analysis_init(&vd, &vi);
    vorbis_block_init(&vd, &vb);
    ogg_stream_init(&os, 2027);

    vorbis_analysis_headerout(&vd, &vc, &header, &comments, &codebooks);
    ogg_stream_packetin(&os, &header);
    ogg_stream_packetin(&os, &comments);
    ogg_stream_packetin(&os, &codebooks);
    while (ogg_stream_flush(&os, &og))
        put_page(&og);

    /* The samples in blocks of 1024, then the end. */
    long done = 0;
    int eos = 0;
    while (!eos) {
        long n = SAMPLES - done < 1024 ? SAMPLES - done : 1024;
        if (n > 0) {
            float **buf = vorbis_analysis_buffer(&vd, (int)n);
            for (long i = 0; i < n; i++)
                buf[0][i] = tone(done + i);
            done += n;
        }
        vorbis_analysis_wrote(&vd, (int)n);     /* 0: the end of the stream */
        while (vorbis_analysis_blockout(&vd, &vb) == 1) {
            vorbis_analysis(&vb, NULL);
            vorbis_bitrate_addblock(&vb);
            while (vorbis_bitrate_flushpacket(&vd, &op)) {
                ogg_stream_packetin(&os, &op);
                while (!eos && ogg_stream_pageout(&os, &og)) {
                    put_page(&og);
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

    char what[120];
    snprintf(what, sizeof what, "encode: %d samples -> %zu bytes of Ogg Vorbis (%s)", SAMPLES, file_len,
             vorbis_version_string());
    check(file_len > 1000 && file_len < SAMPLES, what);
    return file_len > 0;
}

/* vorbisfile reads the file from memory through these. */
/* The datasource it passes them: it must not be NULL, which vorbisfile
   takes for "no data". */
struct memfile {
    const unsigned char *data;
    size_t len, pos;
};

static size_t mem_read(void *dst, size_t size, size_t n, void *src)
{
    struct memfile *m = src;
    size_t want = size * n, left = m->len - m->pos;
    if (want > left) want = left;
    memcpy(dst, m->data + m->pos, want);
    m->pos += want;
    return size ? want / size : 0;
}

static int mem_seek(void *src, ogg_int64_t off, int whence)
{
    struct memfile *m = src;
    ogg_int64_t to = whence == SEEK_SET ? off : whence == SEEK_CUR ? (ogg_int64_t)m->pos + off
                                                                   : (ogg_int64_t)m->len + off;
    if (to < 0 || to > (ogg_int64_t)m->len) return -1;
    m->pos = (size_t)to;
    return 0;
}

static long mem_tell(void *src) { return (long)((struct memfile *)src)->pos; }

/* Decode everything from the current position into out (at most max). */
static long decode_all(OggVorbis_File *vf, float *out, long max)
{
    long got = 0;
    int section;
    while (got < max) {
        float **pcm;
        long n = ov_read_float(vf, &pcm, (int)(max - got < 4096 ? max - got : 4096), &section);
        if (n <= 0) break;
        memcpy(out + got, pcm[0], (size_t)n * sizeof(float));
        got += n;
    }
    return got;
}

static void decode(void)
{
    ov_callbacks cb = { mem_read, mem_seek, NULL, mem_tell };
    OggVorbis_File vf;
    struct memfile m = { file, file_len, 0 };
    if (ov_open_callbacks(&m, &vf, NULL, 0, cb)) {
        check(0, "decode: ov_open_callbacks");
        return;
    }
    vorbis_info *vi = ov_info(&vf, -1);
    vorbis_comment *vc = ov_comment(&vf, -1);
    const char *title = vorbis_comment_query(vc, "TITLE", 0);
    ogg_int64_t total = ov_pcm_total(&vf, -1);
    char what[160];
    snprintf(what, sizeof what, "decode: %d channel, %ld Hz, %lld samples, TITLE=\"%s\"", vi->channels,
             vi->rate, (long long)total, title ? title : "(none)");
    check(vi->channels == 1 && vi->rate == RATE && total == SAMPLES && title &&
          !strcmp(title, "LeptOS 440 Hz"), what);

    static float out[SAMPLES];
    long got = decode_all(&vf, out, SAMPLES);

    /* The pitch: upward zero crossings in the middle 0.8 s (the edges have
       the codec's ramp), and the error against the tone. */
    int crossings = 0;
    double err = 0, sig = 0;
    for (long i = RATE / 10; i < got - RATE / 10; i++) {
        if (out[i - 1] < 0 && out[i] >= 0) crossings++;
        double d = out[i] - tone(i);
        err += d * d;
        sig += (double)tone(i) * tone(i);
    }
    double hz = crossings / 0.8, snr = err > 0 ? 10 * log10(sig / err) : 99;
    snprintf(what, sizeof what, "decode: %ld samples, %.0f Hz, signal to error %.1f dB", got, hz, snr);
    check(got == SAMPLES && hz > 430 && hz < 450 && snr > 20, what);

    /* Seek to half a second; what follows must still be the tone. */
    int ok = ov_pcm_seek(&vf, SAMPLES / 2) == 0;
    ogg_int64_t at = ov_pcm_tell(&vf);
    float part[1024];
    long n = ok ? decode_all(&vf, part, 1024) : 0;
    double perr = 0;
    for (long i = 0; i < n; i++) {
        double d = part[i] - tone(SAMPLES / 2 + i);
        perr += d * d;
    }
    snprintf(what, sizeof what, "seek: to sample %lld, %ld samples read, mean square error %.5f",
             (long long)at, n, n ? perr / n : 1.0);
    check(ok && at == SAMPLES / 2 && n == 1024 && perr / n < 0.001, what);
    ov_clear(&vf);
}

int main(void)
{
    if (encode())
        decode();
    free(file);
    if (!failures) printf("vorbistest: all checks passed\n");
    return failures ? 1 : 0;
}
