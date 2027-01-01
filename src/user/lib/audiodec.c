/*
 * audiodec.c - decode sound files (audiodec.h): /lib/libaudiodec.so.
 *
 * A decoder is one of four kinds, chosen by the first bytes:
 *
 *   "RIFF....WAVE"  WAV: read here, through `struct io` (a file or memory)
 *   "fLaC"          FLAC: dr_flac (third_party/dr_libs), which opens the
 *                   file or memory itself
 *   "OggS"          Ogg: vorbisfile first (Vorbis), through `struct io`;
 *                   if it is not Vorbis, dr_flac (FLAC in Ogg)
 *   anything else   MP3, if dr_mp3 finds frames in it
 *
 * Every kind answers read_s16, read_f32 and seek; audiodec_* dispatch on
 * d->kind. The bytes come from a file, from memory, or (a stream, 1.1)
 * from the program's callback: then the first four bytes, read to tell the
 * format, are kept and handed out again, a seek forward reads and throws
 * away, and nothing goes back. The dr_libs implementations are compiled here, once, so the
 * library carries them and programs only include audiodec.h.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "audiodec.h"

/* For the whole file, not only the block below: with their API static,
   what dr_libs declares but does not use (or, with DR_FLAC_NO_WCHAR, does
   not define) is reported at the end of the file. */
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wimplicit-fallthrough"
#define DR_FLAC_NO_WCHAR
/* Their functions stay inside the library: only audiodec_* is exported,
   and a program with its own copy of dr_libs does not clash with ours. */
#define DRMP3_API static
#define DRFLAC_API static
#define DR_MP3_IMPLEMENTATION
#include "dr_mp3.h"
#define DR_FLAC_IMPLEMENTATION
#include "dr_flac.h"
#pragma GCC diagnostic pop

#include <vorbis/vorbisfile.h>

enum kind { WAV, FLAC, MP3, VORBIS };

/* A file, a block of memory or a stream, read like a file. */
struct io {
    FILE *f;                            /* NULL: memory or a stream */
    const unsigned char *mem;
    size_t len, pos;
    audiodec_read_fn rd;                /* a stream: its callback, */
    void *ctx;
    unsigned char peek[4];              /* the bytes read to tell the format, */
    size_t peek_len, peek_pos;
    uint64_t consumed;                  /* and how far it has come */
};

struct audiodec {
    enum kind kind;
    struct audiodec_info info;
    uint64_t pos;                       /* the next frame */
    struct io io;
    union {
        struct {                        /* WAV */
            uint16_t format;            /* 1 PCM, 3 float */
            uint32_t frame_bytes;
            long data_start;            /* where the samples begin */
        } wav;
        drflac *flac;
        drmp3 mp3;
        OggVorbis_File vf;
    } u;
};

/* ---- struct io ------------------------------------------------------------- */

/* A stream: the kept first bytes, then the callback until n are there
   (it may hand out less at a time) or it ends. */
static size_t stream_read(struct io *io, unsigned char *dst, size_t n)
{
    size_t done = 0;
    while (done < n && io->peek_pos < io->peek_len)
        dst[done++] = io->peek[io->peek_pos++];
    while (done < n) {
        size_t got = io->rd(io->ctx, dst + done, n - done);
        if (got == 0)
            break;
        done += got;
    }
    io->consumed += done;
    return done;
}

static size_t io_read(struct io *io, void *dst, size_t n)
{
    if (io->rd)
        return stream_read(io, dst, n);
    if (io->f)
        return fread(dst, 1, n, io->f);
    size_t left = io->len - io->pos;
    if (n > left) n = left;
    memcpy(dst, io->mem + io->pos, n);
    io->pos += n;
    return n;
}

static int io_seek(struct io *io, long long off, int whence)
{
    if (io->rd) {                       /* a stream: only forward, by reading */
        if (whence != SEEK_CUR || off < 0)
            return -1;
        unsigned char skip[512];
        while (off > 0) {
            size_t want = off > (long long)sizeof skip ? sizeof skip : (size_t)off;
            if (stream_read(io, skip, want) != want)
                return -1;
            off -= (long long)want;
        }
        return 0;
    }
    if (io->f)
        return fseek(io->f, (long)off, whence);
    long long to = whence == SEEK_SET ? off : whence == SEEK_CUR ? (long long)io->pos + off
                                                                 : (long long)io->len + off;
    if (to < 0 || to > (long long)io->len) return -1;
    io->pos = (size_t)to;
    return 0;
}

static long io_tell(struct io *io)
{
    return io->rd ? (long)io->consumed : io->f ? ftell(io->f) : (long)io->pos;
}

/* vorbisfile's callbacks, on struct io. */
static size_t vf_read(void *dst, size_t size, size_t n, void *src)
{
    return size ? io_read(src, dst, size * n) / size : 0;
}
static int vf_seek(void *src, ogg_int64_t off, int whence) { return io_seek(src, off, whence); }
static long vf_tell(void *src) { return io_tell(src); }

/* dr_mp3's and dr_flac's reads on a stream; dr_flac's seek can only skip. */
static size_t dr_read(void *src, void *dst, size_t n) { return io_read(src, dst, n); }
static drflac_bool32 flac_skip(void *src, int off, drflac_seek_origin origin)
{
    return origin == DRFLAC_SEEK_CUR && off >= 0 && io_seek(src, off, SEEK_CUR) == 0;
}

/* ---- WAV ------------------------------------------------------------------- */

static uint32_t le32(const unsigned char *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t le16(const unsigned char *p) { return (uint16_t)(p[0] | p[1] << 8); }

/* The chunks: "fmt " says what the samples are, "data" holds them. */
static int wav_open(struct audiodec *d)
{
    unsigned char hdr[12];
    if (io_read(&d->io, hdr, 12) != 12 || memcmp(hdr, "RIFF", 4) || memcmp(hdr + 8, "WAVE", 4))
        return AUDIODEC_EFORMAT;
    uint16_t format = 0, bits = 0, channels = 0;
    uint32_t rate = 0;
    for (;;) {
        unsigned char ch[8];
        if (io_read(&d->io, ch, 8) != 8)
            return AUDIODEC_EDAMAGED;               /* no data chunk */
        uint32_t len = le32(ch + 4);
        if (!memcmp(ch, "fmt ", 4)) {
            unsigned char fmt[40];
            uint32_t take = len < sizeof fmt ? len : sizeof fmt;
            if (take < 16 || io_read(&d->io, fmt, take) != take)
                return AUDIODEC_EDAMAGED;
            format = le16(fmt);
            channels = le16(fmt + 2);
            rate = le32(fmt + 4);
            bits = le16(fmt + 14);
            if (format == 0xFFFE && take >= 26)     /* WAVE_FORMAT_EXTENSIBLE: the real tag */
                format = le16(fmt + 24);
            io_seek(&d->io, (long long)(len - take + (len & 1)), SEEK_CUR);
        } else if (!memcmp(ch, "data", 4)) {
            int pcm = format == 1 && (bits == 8 || bits == 16 || bits == 24 || bits == 32);
            int flt = format == 3 && bits == 32;
            if (!pcm && !flt)
                return AUDIODEC_EUNSUPPORTED;       /* ADPCM, mu-law, 64-bit float, ... */
            if (channels < 1 || channels > AUDIODEC_MAX_CHANNELS || rate == 0)
                return channels > AUDIODEC_MAX_CHANNELS ? AUDIODEC_EUNSUPPORTED : AUDIODEC_EDAMAGED;
            d->u.wav.format = format;
            d->u.wav.frame_bytes = channels * bits / 8u;
            d->u.wav.data_start = io_tell(&d->io);
            d->info.format = "WAV";
            d->info.rate = rate;
            d->info.channels = channels;
            d->info.bits = bits;
            d->info.frames = len / d->u.wav.frame_bytes;
            return 0;
        } else {
            io_seek(&d->io, (long long)(len + (len & 1)), SEEK_CUR);  /* chunks are padded to even */
        }
    }
}

/* One sample at p, as float -1 .. 1. */
static float wav_sample(const struct audiodec *d, const unsigned char *p)
{
    switch (d->info.bits) {
    case 8:  return (p[0] - 128) / 128.0f;
    case 16: return (int16_t)le16(p) / 32768.0f;
    case 24: return (int32_t)((uint32_t)p[0] << 8 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 24) / 2147483648.0f;
    default:
        if (d->u.wav.format == 3) {
            uint32_t u = le32(p);
            float f;
            memcpy(&f, &u, sizeof f);
            return f < -1.0f ? -1.0f : f > 1.0f ? 1.0f : f;
        }
        return (int32_t)le32(p) / 2147483648.0f;
    }
}

/* Read raw frames in pieces and convert each sample: as float into fout,
   or as 16-bit into sout. */
static uint64_t wav_read(struct audiodec *d, int16_t *sout, float *fout, uint64_t frames)
{
    unsigned char raw[4096];
    uint32_t fb = d->u.wav.frame_bytes, ch = d->info.channels, bps = d->info.bits / 8;
    uint64_t left = d->info.frames - d->pos, done = 0;
    if (frames > left) frames = left;
    while (done < frames) {
        uint64_t n = frames - done;
        if (n > sizeof raw / fb) n = sizeof raw / fb;
        size_t got = io_read(&d->io, raw, (size_t)(n * fb)) / fb;
        for (size_t i = 0; i < got * ch; i++) {
            const unsigned char *p = raw + i * bps;
            size_t at = (size_t)done * ch + i;
            if (fout)
                fout[at] = wav_sample(d, p);
            else if (d->info.bits == 16)
                sout[at] = (int16_t)le16(p);
            else {
                float f = wav_sample(d, p) * 32768.0f;
                sout[at] = (int16_t)(f > 32767.0f ? 32767 : f < -32768.0f ? -32768 : f);
            }
        }
        done += got;
        if (got < n) break;
    }
    return done;
}

/* ---- Opening --------------------------------------------------------------- */

static void set_err(int *err, int e) { if (err) *err = e; }

/* Ogg: Vorbis through vorbisfile, else FLAC through dr_flac. A stream is
   opened unseekable (no seek, no tell): vorbisfile then reads on and does
   not look for the end. */
static int ogg_open(struct audiodec *d, const char *path)
{
    ov_callbacks cb = { vf_read, vf_seek, NULL, vf_tell };
    if (d->io.rd)
        cb.seek_func = NULL, cb.tell_func = NULL;
    if (ov_open_callbacks(&d->io, &d->u.vf, NULL, 0, cb) == 0) {
        vorbis_info *vi = ov_info(&d->u.vf, -1);
        if (vi->channels < 1 || vi->channels > AUDIODEC_MAX_CHANNELS) {
            ov_clear(&d->u.vf);
            return AUDIODEC_EUNSUPPORTED;
        }
        ogg_int64_t total = ov_pcm_total(&d->u.vf, -1);
        d->kind = VORBIS;
        d->info.format = "Ogg Vorbis";
        d->info.rate = (uint32_t)vi->rate;
        d->info.channels = (uint32_t)vi->channels;
        d->info.bits = 16;
        d->info.frames = total > 0 ? (uint64_t)total : 0;
        return 0;
    }
    if (d->io.rd)
        return AUDIODEC_EUNSUPPORTED;           /* vorbisfile read the start: no way back */
    d->u.flac = path ? drflac_open_file(path, NULL) : drflac_open_memory(d->io.mem, d->io.len, NULL);
    if (!d->u.flac)
        return AUDIODEC_EDAMAGED;               /* Ogg, but neither Vorbis nor FLAC */
    d->kind = FLAC;
    d->info.format = "Ogg FLAC";
    return 1;                                   /* the FLAC fields: filled by the caller */
}

static struct audiodec *open_common(struct audiodec *d, const char *path, int *err)
{
    unsigned char magic[4] = { 0 };
    size_t got = io_read(&d->io, magic, 4);
    if (d->io.rd) {                         /* a stream: hand them out again */
        memcpy(d->io.peek, magic, got);
        d->io.peek_len = got;
        d->io.peek_pos = 0;
        d->io.consumed = 0;
    } else {
        io_seek(&d->io, 0, SEEK_SET);
    }
    int e;

    if (got == 4 && !memcmp(magic, "RIFF", 4)) {
        d->kind = WAV;
        e = wav_open(d);
    } else if (got == 4 && !memcmp(magic, "OggS", 4)) {
        e = ogg_open(d, path);
    } else if (got == 4 && !memcmp(magic, "fLaC", 4)) {
        d->u.flac = d->io.rd ? drflac_open(dr_read, flac_skip, NULL, &d->io, NULL)
                  : path     ? drflac_open_file(path, NULL)
                             : drflac_open_memory(d->io.mem, d->io.len, NULL);
        d->kind = FLAC;
        d->info.format = "FLAC";
        e = d->u.flac ? 1 : AUDIODEC_EDAMAGED;
    } else {
        int ok = d->io.rd ? drmp3_init(&d->u.mp3, dr_read, NULL, NULL, NULL, &d->io, NULL)
               : path     ? drmp3_init_file(&d->u.mp3, path, NULL)
                          : drmp3_init_memory(&d->u.mp3, d->io.mem, d->io.len, NULL);
        if (ok && (d->u.mp3.channels < 1 || d->u.mp3.channels > 2 || d->u.mp3.sampleRate == 0)) {
            drmp3_uninit(&d->u.mp3);
            ok = 0;
        }
        if (ok) {
            d->kind = MP3;
            d->info.format = "MP3";
            d->info.rate = d->u.mp3.sampleRate;
            d->info.channels = d->u.mp3.channels;
            d->info.bits = 16;
            d->info.frames = 0;             /* known only after decoding it all */
        }
        e = ok ? 0 : AUDIODEC_EFORMAT;
    }

    if (e == 1) {                           /* FLAC, plain or in Ogg */
        drflac *fl = d->u.flac;
        if (fl->channels < 1 || fl->channels > AUDIODEC_MAX_CHANNELS) {
            drflac_close(fl);
            e = AUDIODEC_EUNSUPPORTED;
        } else {
            d->info.rate = fl->sampleRate;
            d->info.channels = fl->channels;
            d->info.bits = fl->bitsPerSample;
            d->info.frames = fl->totalPCMFrameCount;
            e = 0;
        }
    }
    /* dr_flac and dr_mp3 read the file themselves: ours is only needed
       for WAV and Vorbis. */
    if (e == 0 && (d->kind == FLAC || d->kind == MP3) && d->io.f) {
        fclose(d->io.f);
        d->io.f = NULL;
    }
    if (e < 0) {
        if (d->io.f) fclose(d->io.f);
        free(d);
        set_err(err, e);
        return NULL;
    }
    set_err(err, 0);
    return d;
}

struct audiodec *audiodec_open(const char *path, int *err)
{
    struct audiodec *d = calloc(1, sizeof *d);
    if (!d) {
        set_err(err, AUDIODEC_ENOMEM);
        return NULL;
    }
    d->io.f = fopen(path, "rb");
    if (!d->io.f) {
        free(d);
        set_err(err, AUDIODEC_EOPEN);
        return NULL;
    }
    return open_common(d, path, err);
}

struct audiodec *audiodec_open_callbacks(audiodec_read_fn read, void *ctx, int *err)
{
    struct audiodec *d = calloc(1, sizeof *d);
    if (!d) {
        set_err(err, AUDIODEC_ENOMEM);
        return NULL;
    }
    d->io.rd = read;
    d->io.ctx = ctx;
    return open_common(d, NULL, err);
}

struct audiodec *audiodec_open_memory(const void *data, size_t len, int *err)
{
    struct audiodec *d = calloc(1, sizeof *d);
    if (!d) {
        set_err(err, AUDIODEC_ENOMEM);
        return NULL;
    }
    d->io.mem = data;
    d->io.len = len;
    return open_common(d, NULL, err);
}

void audiodec_info(const struct audiodec *d, struct audiodec_info *out) { *out = d->info; }

/* ---- Reading and seeking --------------------------------------------------- */

/* Vorbis: ov_read gives 16-bit little-endian bytes, ov_read_float one array
   per channel; both may return less than asked, so loop. */
static uint64_t vorbis_read(struct audiodec *d, int16_t *sout, float *fout, uint64_t frames)
{
    uint32_t ch = d->info.channels;
    uint64_t done = 0;
    int section;
    while (done < frames) {
        long n;
        if (fout) {
            float **pcm;
            uint64_t want = frames - done;
            n = ov_read_float(&d->u.vf, &pcm, want > 4096 ? 4096 : (int)want, &section);
            for (long i = 0; i < n; i++)
                for (uint32_t c = 0; c < ch; c++)
                    fout[(done + (uint64_t)i) * ch + c] = pcm[c][i];
        } else {
            uint64_t want = (frames - done) * ch * 2;
            n = ov_read(&d->u.vf, (char *)(sout + done * ch), want > 32768 ? 32768 : (int)want, 0, 2, 1,
                        &section);
            if (n > 0) n /= (long)(ch * 2);
        }
        if (n == OV_HOLE) continue;         /* a gap in the stream: go on */
        if (n <= 0) break;
        done += (uint64_t)n;
    }
    return done;
}

static uint64_t read_any(struct audiodec *d, int16_t *sout, float *fout, uint64_t frames)
{
    uint64_t n = 0;
    switch (d->kind) {
    case WAV:    n = wav_read(d, sout, fout, frames); break;
    case VORBIS: n = vorbis_read(d, sout, fout, frames); break;
    case FLAC:   n = fout ? drflac_read_pcm_frames_f32(d->u.flac, frames, fout)
                          : drflac_read_pcm_frames_s16(d->u.flac, frames, sout); break;
    case MP3:    n = fout ? drmp3_read_pcm_frames_f32(&d->u.mp3, frames, fout)
                          : drmp3_read_pcm_frames_s16(&d->u.mp3, frames, sout); break;
    }
    d->pos += n;
    return n;
}

uint64_t audiodec_read_s16(struct audiodec *d, int16_t *out, uint64_t frames)
{
    return read_any(d, out, NULL, frames);
}

uint64_t audiodec_read_f32(struct audiodec *d, float *out, uint64_t frames)
{
    return read_any(d, NULL, out, frames);
}

int audiodec_seek(struct audiodec *d, uint64_t frame)
{
    if (d->io.rd)
        return -1;                          /* a stream goes only on */
    int ok = 0;
    switch (d->kind) {
    case WAV:
        ok = frame <= d->info.frames &&
             io_seek(&d->io, d->u.wav.data_start + (long long)(frame * d->u.wav.frame_bytes), SEEK_SET) == 0;
        break;
    case VORBIS: ok = ov_pcm_seek(&d->u.vf, (ogg_int64_t)frame) == 0; break;
    case FLAC:   ok = drflac_seek_to_pcm_frame(d->u.flac, frame); break;
    case MP3:    ok = drmp3_seek_to_pcm_frame(&d->u.mp3, frame); break;
    }
    if (!ok)
        return -1;
    d->pos = frame;
    return 0;
}

uint64_t audiodec_tell(const struct audiodec *d) { return d->pos; }

void audiodec_close(struct audiodec *d)
{
    if (!d) return;
    switch (d->kind) {
    case WAV:    break;
    case VORBIS: ov_clear(&d->u.vf); break;
    case FLAC:   drflac_close(d->u.flac); break;
    case MP3:    drmp3_uninit(&d->u.mp3); break;
    }
    if (d->io.f) fclose(d->io.f);
    free(d);
}

const char *audiodec_strerror(int err)
{
    switch (err) {
    case 0:                     return "no error";
    case AUDIODEC_EOPEN:        return "cannot open the file";
    case AUDIODEC_EFORMAT:      return "not a WAV, MP3, FLAC or Ogg Vorbis file";
    case AUDIODEC_EDAMAGED:     return "damaged file";
    case AUDIODEC_EUNSUPPORTED: return "a kind of this format that is not decoded";
    case AUDIODEC_ENOMEM:       return "out of memory";
    default:                    return "unknown error";
    }
}

const char *audiodec_version(void)
{
    static char v[96];
    if (!v[0])
        snprintf(v, sizeof v, "audiodec 1.1 (dr_mp3 %s, dr_flac %s, %s)", DRMP3_VERSION_STRING,
                 DRFLAC_VERSION_STRING, vorbis_version_string());
    return v;
}
