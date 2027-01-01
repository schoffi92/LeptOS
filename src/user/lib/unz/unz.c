/*
 * unz.c - gzip, bzip2 and xz behind one read function (unz.h).
 */

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <bzlib.h>
#include <zlib.h>
#include "xz.h"

#include "unz.h"

/* The biggest xz dictionary taken: that of xz -9. A file may ask for up to
   4 GiB, and it is allocated in one piece. */
#define XZ_DICT_MAX (64u << 20)

struct unz {
    int fd;
    enum unz_kind kind;
    const char *error;
    int in_end;                 /* fd has nothing more */
    int done;                   /* the last stream ended: only 0 from here */
    int between;                /* a stream ended: another may follow */
    size_t at, len;             /* what is unread of in[] */
    z_stream z;
    bz_stream b;
    struct xz_dec *x;
    unsigned char in[65536];
};

static ssize_t read_some(int fd, void *p, size_t n)
{
    ssize_t r;
    do
        r = read(fd, p, n);
    while (r < 0 && errno == EINTR);
    return r;
}

/* More input when in[] is used up; -1 on a read error. */
static int fill(struct unz *u)
{
    if (u->at < u->len || u->in_end)
        return 0;
    ssize_t r = read_some(u->fd, u->in, sizeof u->in);
    if (r < 0) {
        u->error = strerror(errno);
        return -1;
    }
    u->at = 0;
    u->len = (size_t)r;
    u->in_end = r == 0;
    return 0;
}

struct unz *unz_open(int fd)
{
    struct unz *u = calloc(1, sizeof *u);
    if (!u)
        return NULL;
    u->fd = fd;
    /* a pipe may give the first bytes one at a time */
    while (u->len < 6) {
        ssize_t r = read_some(fd, u->in + u->len, sizeof u->in - u->len);
        if (r < 0) {
            int e = errno;
            free(u);
            errno = e;
            return NULL;
        }
        if (r == 0) {
            u->in_end = 1;
            break;
        }
        u->len += (size_t)r;
    }
    int ok = 1;
    if (u->len >= 2 && u->in[0] == 0x1f && u->in[1] == 0x8b) {
        u->kind = UNZ_GZIP;
        ok = inflateInit2(&u->z, 15 + 16) == Z_OK;
    } else if (u->len >= 4 && !memcmp(u->in, "BZh", 3) && u->in[3] >= '1' && u->in[3] <= '9') {
        u->kind = UNZ_BZIP2;
        ok = BZ2_bzDecompressInit(&u->b, 0, 0) == BZ_OK;
    } else if (u->len >= 6 && !memcmp(u->in, "\xFD" "7zXZ", 6)) {
        xz_crc32_init();                /* tables: the same each time */
        xz_crc64_init();
        u->kind = UNZ_XZ;
        u->x = xz_dec_init(XZ_DYNALLOC, XZ_DICT_MAX);
        ok = u->x != NULL;
    }
    if (!ok) {
        free(u);
        errno = ENOMEM;
        return NULL;
    }
    return u;
}

enum unz_kind unz_kind(const struct unz *u)
{
    return u->kind;
}

const char *unz_error(const struct unz *u)
{
    return u->error ? u->error : "no error";
}

/* One step of each decoder: consumes from in[], fills p; the bytes made, or
   -1. u->between is set when a stream ends. */
static ssize_t step_gzip(struct unz *u, unsigned char *p, size_t n)
{
    u->z.next_in = u->in + u->at;
    u->z.avail_in = (uInt)(u->len - u->at);
    u->z.next_out = p;
    u->z.avail_out = (uInt)n;
    int rc = inflate(&u->z, Z_NO_FLUSH);
    u->at = u->len - u->z.avail_in;
    if (rc == Z_STREAM_END)
        u->between = 1;
    else if (rc != Z_OK && rc != Z_BUF_ERROR) {
        u->error = rc == Z_MEM_ERROR ? "out of memory" : "the compressed data is damaged";
        return -1;
    }
    return (ssize_t)(n - u->z.avail_out);
}

static ssize_t step_bzip2(struct unz *u, unsigned char *p, size_t n)
{
    u->b.next_in = (char *)u->in + u->at;
    u->b.avail_in = (unsigned)(u->len - u->at);
    u->b.next_out = (char *)p;
    u->b.avail_out = (unsigned)n;
    int rc = BZ2_bzDecompress(&u->b);
    u->at = u->len - u->b.avail_in;
    if (rc == BZ_STREAM_END)
        u->between = 1;
    else if (rc != BZ_OK) {
        u->error = rc == BZ_MEM_ERROR ? "out of memory" : "the compressed data is damaged";
        return -1;
    }
    return (ssize_t)(n - u->b.avail_out);
}

/* xz_dec_catrun goes from stream to stream itself, and says so only when
   told that the input is over. */
static ssize_t step_xz(struct unz *u, unsigned char *p, size_t n)
{
    struct xz_buf b = { .in = u->in, .in_pos = u->at, .in_size = u->len, .out = p, .out_pos = 0, .out_size = n };
    enum xz_ret rc = xz_dec_catrun(u->x, &b, u->in_end);
    u->at = b.in_pos;
    switch (rc) {
    case XZ_OK:
        break;
    case XZ_STREAM_END:
        u->done = 1;
        break;
    case XZ_MEM_ERROR:
        u->error = "out of memory";
        return -1;
    case XZ_MEMLIMIT_ERROR:
        u->error = "it needs a dictionary over 64 MiB to expand";
        return -1;
    case XZ_OPTIONS_ERROR:
        u->error = "it uses an xz filter or check that is not known here";
        return -1;
    case XZ_BUF_ERROR:
        u->error = "unexpected end of the compressed data";
        return -1;
    default:
        u->error = "the compressed data is damaged";
        return -1;
    }
    return (ssize_t)b.out_pos;
}

/* After a gzip or bzip2 stream: on to the next, or the end. What follows
   and is no stream (padding) is ignored, as gzip and bzip2 do. */
static int next_stream(struct unz *u)
{
    u->between = 0;
    if (fill(u) < 0)
        return -1;
    if (u->in_end || u->in[u->at] != (u->kind == UNZ_GZIP ? 0x1f : 'B')) {
        u->done = 1;
        return 0;
    }
    if (u->kind == UNZ_GZIP) {
        inflateReset(&u->z);
        return 0;
    }
    BZ2_bzDecompressEnd(&u->b);
    memset(&u->b, 0, sizeof u->b);
    if (BZ2_bzDecompressInit(&u->b, 0, 0) != BZ_OK) {
        u->kind = UNZ_PLAIN;            /* nothing left to end in unz_close */
        u->error = "out of memory";
        return -1;
    }
    return 0;
}

ssize_t unz_read(struct unz *u, void *buf, size_t n)
{
    unsigned char *p = buf;
    size_t got = 0;
    if (u->error)
        return -1;
    while (got < n && !u->done) {
        if (u->between) {
            if (next_stream(u) < 0)
                return -1;
            continue;
        }
        if (fill(u) < 0)
            return -1;
        size_t k = n - got < (1u << 30) ? n - got : 1u << 30;
        size_t before = u->at;
        ssize_t r;
        if (u->kind == UNZ_PLAIN) {
            if (u->at == u->len) {
                u->done = 1;
                break;
            }
            if (k > u->len - u->at)
                k = u->len - u->at;
            memcpy(p + got, u->in + u->at, k);
            u->at += k;
            r = (ssize_t)k;
        } else {
            r = u->kind == UNZ_GZIP ? step_gzip(u, p + got, k) :
                u->kind == UNZ_BZIP2 ? step_bzip2(u, p + got, k) : step_xz(u, p + got, k);
            if (r < 0)
                return -1;
            if (r == 0 && u->at == before && u->in_end && !u->between && !u->done && u->kind != UNZ_XZ) {
                u->error = "unexpected end of the compressed data";
                return -1;
            }
        }
        got += (size_t)r;
    }
    return (ssize_t)got;
}

void unz_close(struct unz *u)
{
    if (!u)
        return;
    if (u->kind == UNZ_GZIP)
        inflateEnd(&u->z);
    else if (u->kind == UNZ_BZIP2)
        BZ2_bzDecompressEnd(&u->b);
    xz_dec_end(u->x);
    free(u);
}

/* ---- writing ------------------------------------------------------------ */

struct zw {
    int fd;
    enum unz_kind kind;
    z_stream z;
    bz_stream b;
    unsigned char out[65536];
};

static int put(int fd, const unsigned char *p, size_t n)
{
    while (n) {
        ssize_t w = write(fd, p, n);
        if (w < 0 && errno == EINTR)
            continue;
        if (w <= 0) {
            if (w == 0)
                errno = EIO;
            return -1;
        }
        p += w;
        n -= (size_t)w;
    }
    return 0;
}

struct zw *zw_open(int fd, enum unz_kind kind, int level)
{
    struct zw *w = kind == UNZ_XZ ? NULL : calloc(1, sizeof *w);
    if (!w) {
        errno = kind == UNZ_XZ ? ENOSYS : ENOMEM;
        return NULL;
    }
    w->fd = fd;
    w->kind = kind;
    if ((kind == UNZ_GZIP && deflateInit2(&w->z, level, Z_DEFLATED, 15 + 16, 8, Z_DEFAULT_STRATEGY) != Z_OK) ||
        (kind == UNZ_BZIP2 && BZ2_bzCompressInit(&w->b, level, 0, 0) != BZ_OK)) {
        free(w);
        errno = ENOMEM;
        return NULL;
    }
    return w;
}

/* Run the compressor over the input set; to its end if last. */
static int pump(struct zw *w, int last)
{
    for (;;) {
        size_t made;
        int end;
        if (w->kind == UNZ_GZIP) {
            w->z.next_out = w->out;
            w->z.avail_out = sizeof w->out;
            end = deflate(&w->z, last ? Z_FINISH : Z_NO_FLUSH) == Z_STREAM_END;
            made = sizeof w->out - w->z.avail_out;
            if (!last)
                end = w->z.avail_in == 0 && w->z.avail_out != 0;
        } else {
            w->b.next_out = (char *)w->out;
            w->b.avail_out = sizeof w->out;
            end = BZ2_bzCompress(&w->b, last ? BZ_FINISH : BZ_RUN) == BZ_STREAM_END;
            made = sizeof w->out - w->b.avail_out;
            if (!last)
                end = w->b.avail_in == 0;
        }
        if (put(w->fd, w->out, made) < 0)
            return -1;
        if (end)
            return 0;
    }
}

int zw_write(struct zw *w, const void *buf, size_t n)
{
    if (w->kind == UNZ_PLAIN)
        return put(w->fd, buf, n);
    const unsigned char *p = buf;
    while (n) {
        size_t k = n < (1u << 30) ? n : 1u << 30;
        if (w->kind == UNZ_GZIP) {
            w->z.next_in = (unsigned char *)p;
            w->z.avail_in = (uInt)k;
        } else {
            w->b.next_in = (char *)p;
            w->b.avail_in = (unsigned)k;
        }
        if (pump(w, 0) < 0)
            return -1;
        p += k;
        n -= k;
    }
    return 0;
}

int zw_close(struct zw *w)
{
    int rc = w->kind == UNZ_PLAIN ? 0 : pump(w, 1);
    int e = errno;
    if (w->kind == UNZ_GZIP)
        deflateEnd(&w->z);
    else if (w->kind == UNZ_BZIP2)
        BZ2_bzCompressEnd(&w->b);
    free(w);
    errno = e;
    return rc;
}
