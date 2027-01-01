/*
 * lxstdio.c: stdio for LeptOS's programs in the simulator, on LeptOS's
 * descriptors (src/sim/posix/include/stdio.h).
 *
 * Built as part of LeptOS's POSIX layer for the host (mk/sim.mk): its
 * names, like the layer's, are renamed lx_*, and its read, write, lseek,
 * open and close are the layer's. So a program's stdin, stdout, stderr
 * and every file it opens are LeptOS's: the pty of LeptOS's Terminal, a
 * pipe of LeptOS's sh, a file on LeptOS's file system. The same code on
 * Linux and on Windows (whose C library has no way to put a FILE on
 * descriptors of someone else's).
 *
 * A small stdio: a buffer per stream, reads and writes on it, buffering
 * full, by line (stdout on a terminal) or none (stderr), as a C library
 * does. Formatting is the host's vsnprintf, into memory first.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define LX_BUF 8192                     /* a stream's buffer (BUFSIZ is newlib's 1024) */
#define BACK_MAX 8                      /* ungetc's room */

enum { F_READ = 1, F_WRITE = 2, F_EOF = 4, F_ERR = 8, F_FREE = 16 };

struct LX_FILE_TAG {
    int fd;
    int flags;
    int mode;                           /* _IOFBF, _IOLBF, _IONBF; -1: not decided yet */
    unsigned char *buf;
    size_t size;
    int own_buf;
    size_t rpos, rend;                  /* reading: what is in buf[rpos, rend) */
    size_t wlen;                        /* writing: buf[0, wlen) to write */
    unsigned char back[BACK_MAX];       /* ungetc: pushed back, last first */
    int nback;
    pthread_mutex_t lock;               /* flockfile: the owner may take it again */
    pthread_t owner;
    int depth;
    struct LX_FILE_TAG *next;
};

static struct LX_FILE_TAG s_in = { .fd = 0, .flags = F_READ, .mode = -1,
                                   .lock = PTHREAD_MUTEX_INITIALIZER };
static struct LX_FILE_TAG s_out = { .fd = 1, .flags = F_WRITE, .mode = -1,
                                    .lock = PTHREAD_MUTEX_INITIALIZER, .next = &s_in };
static struct LX_FILE_TAG s_err = { .fd = 2, .flags = F_WRITE, .mode = _IONBF,
                                    .lock = PTHREAD_MUTEX_INITIALIZER, .next = &s_out };
FILE *stdin = &s_in;
FILE *stdout = &s_out;
FILE *stderr = &s_err;

static FILE *streams = &s_err;          /* every open stream */
static pthread_mutex_t streams_lock = PTHREAD_MUTEX_INITIALIZER;

/* ---- locks -------------------------------------------------------------- */

void flockfile(FILE *f)
{
    if (f->depth && pthread_equal(f->owner, pthread_self())) {
        f->depth++;
        return;
    }
    pthread_mutex_lock(&f->lock);
    f->owner = pthread_self();
    f->depth = 1;
}

int ftrylockfile(FILE *f)
{
    if (f->depth && pthread_equal(f->owner, pthread_self())) {
        f->depth++;
        return 0;
    }
    if (pthread_mutex_trylock(&f->lock) != 0)
        return -1;
    f->owner = pthread_self();
    f->depth = 1;
    return 0;
}

void funlockfile(FILE *f)
{
    if (--f->depth == 0)
        pthread_mutex_unlock(&f->lock);
}

/* ---- the buffer --------------------------------------------------------- */

/* stdout: by line on a terminal, else full, decided at its first use. */
static void decide(FILE *f)
{
    if (f->mode < 0)
        f->mode = f->fd == 1 && isatty(1) ? _IOLBF : _IOFBF;
}

static int need_buf(FILE *f)
{
    decide(f);
    if (f->buf)
        return 0;
    f->size = f->mode == _IONBF ? 1 : LX_BUF;
    f->buf = malloc(f->size);
    f->own_buf = 1;
    if (!f->buf) {
        f->flags |= F_ERR;
        errno = ENOMEM;
        return -1;
    }
    return 0;
}

static int write_all(int fd, const unsigned char *p, size_t n)
{
    while (n) {
        ssize_t w = write(fd, p, n);
        if (w < 0 && errno == EINTR)
            continue;
        if (w <= 0)
            return -1;
        p += w;
        n -= (size_t)w;
    }
    return 0;
}

static int flush_writes(FILE *f)
{
    if (!f->wlen)
        return 0;
    int r = write_all(f->fd, f->buf, f->wlen);
    f->wlen = 0;
    if (r < 0)
        f->flags |= F_ERR;
    return r;
}

/* Reads buffered but not used: the file position goes back over them. */
static void drop_reads(FILE *f)
{
    size_t ahead = f->rend - f->rpos + (size_t)f->nback;
    if (ahead)
        lseek(f->fd, -(off_t)ahead, SEEK_CUR);  /* a pipe cannot: fine */
    f->rpos = f->rend = 0;
    f->nback = 0;
}

/* What is waiting to go to a terminal goes before the program waits for
   input, as C libraries do with a line-buffered stdout. */
static void flush_line_output(FILE *reading)
{
    if (reading != stdout && s_out.mode == _IOLBF && s_out.wlen &&
        ftrylockfile(stdout) == 0) {
        flush_writes(stdout);
        funlockfile(stdout);
    }
}

/* More to read: the count, 0 at the end, -1 on an error. */
static long fill(FILE *f)
{
    if (!(f->flags & F_READ)) {
        f->flags |= F_ERR;
        errno = EBADF;
        return -1;
    }
    if (f->wlen && flush_writes(f) < 0)
        return -1;
    if (need_buf(f) < 0)
        return -1;
    flush_line_output(f);
    for (;;) {
        ssize_t n = read(f->fd, f->buf, f->size);
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0) {
            f->flags |= F_ERR;
            return -1;
        }
        if (n == 0) {
            f->flags |= F_EOF;
            return 0;
        }
        f->rpos = 0;
        f->rend = (size_t)n;
        return n;
    }
}

static int put_bytes(FILE *f, const void *p, size_t n)
{
    if (!(f->flags & F_WRITE)) {
        f->flags |= F_ERR;
        errno = EBADF;
        return -1;
    }
    if (f->rend > f->rpos || f->nback)
        drop_reads(f);
    if (need_buf(f) < 0)
        return -1;
    if (f->mode == _IONBF || n >= f->size) {
        if (flush_writes(f) < 0)
            return -1;
        if (write_all(f->fd, p, n) < 0) {
            f->flags |= F_ERR;
            return -1;
        }
        return 0;
    }
    if (f->wlen + n > f->size && flush_writes(f) < 0)
        return -1;
    memcpy(f->buf + f->wlen, p, n);
    f->wlen += n;
    if (f->mode == _IOLBF && memchr(p, '\n', n))
        return flush_writes(f);
    return 0;
}

static int get_byte(FILE *f)
{
    if (f->nback)
        return f->back[--f->nback];
    if (f->rpos == f->rend && fill(f) <= 0)
        return EOF;
    return f->buf[f->rpos++];
}

/* ---- opening and closing ------------------------------------------------ */

static int mode_flags(const char *mode, int *rw)
{
    int plus = strchr(mode, '+') != NULL, flags;
    switch (mode[0]) {
    case 'r': flags = plus ? O_RDWR : O_RDONLY; break;
    case 'w': flags = (plus ? O_RDWR : O_WRONLY) | O_CREAT | O_TRUNC; break;
    case 'a': flags = (plus ? O_RDWR : O_WRONLY) | O_CREAT | O_APPEND; break;
    default: errno = EINVAL; return -1;
    }
    if (strchr(mode, 'x'))
        flags |= O_EXCL;
    if (strchr(mode, 'e'))
        flags |= O_CLOEXEC;
    *rw = plus ? F_READ | F_WRITE : mode[0] == 'r' ? F_READ : F_WRITE;
    return flags;
}

FILE *fdopen(int fd, const char *mode)
{
    int rw;
    if (mode_flags(mode, &rw) < 0)
        return NULL;
    if (fcntl(fd, F_GETFL) < 0) {
        errno = EBADF;
        return NULL;
    }
    FILE *f = calloc(1, sizeof(*f));
    if (!f) {
        errno = ENOMEM;
        return NULL;
    }
    f->fd = fd;
    f->flags = rw | F_FREE;
    f->mode = _IOFBF;
    pthread_mutex_init(&f->lock, NULL);
    pthread_mutex_lock(&streams_lock);
    f->next = streams;
    streams = f;
    pthread_mutex_unlock(&streams_lock);
    return f;
}

FILE *fopen(const char *path, const char *mode)
{
    int rw, flags = mode_flags(mode, &rw);
    if (flags < 0)
        return NULL;
    int fd = open(path, flags, 0666);
    if (fd < 0)
        return NULL;
    FILE *f = fdopen(fd, mode);
    if (!f)
        close(fd);
    return f;
}

/* Another file under the same FILE, and the same descriptor (stdin stays
   0). Without a path: the same file, another mode. */
FILE *freopen(const char *path, const char *mode, FILE *f)
{
    int rw, flags = mode_flags(mode, &rw);
    if (flags < 0)
        return NULL;
    flockfile(f);
    flush_writes(f);
    f->rpos = f->rend = 0;
    f->nback = 0;
    f->flags = (f->flags & F_FREE) | rw;
    if (path) {
        int nfd = open(path, flags, 0666);
        if (nfd < 0) {
            funlockfile(f);
            return NULL;
        }
        if (f->fd >= 0 && nfd != f->fd) {
            dup2(nfd, f->fd);
            close(nfd);
        } else {
            f->fd = nfd;
        }
    }
    funlockfile(f);
    return f;
}

int fclose(FILE *f)
{
    flockfile(f);
    int r = flush_writes(f);
    if (f->fd >= 0 && close(f->fd) < 0)
        r = -1;
    f->fd = -1;
    f->flags &= F_FREE;
    if (f->own_buf)
        free(f->buf);
    f->buf = NULL;
    f->rpos = f->rend = f->wlen = 0;
    f->nback = 0;
    funlockfile(f);
    if (f->flags & F_FREE) {
        pthread_mutex_lock(&streams_lock);
        for (FILE **l = &streams; *l; l = &(*l)->next)
            if (*l == f) {
                *l = f->next;
                break;
            }
        pthread_mutex_unlock(&streams_lock);
        pthread_mutex_destroy(&f->lock);
        free(f);
    }
    return r ? EOF : 0;
}

int fflush(FILE *f)
{
    if (!f) {
        int r = 0;
        pthread_mutex_lock(&streams_lock);
        for (FILE *s = streams; s; s = s->next)
            if (s->wlen && ftrylockfile(s) == 0) {
                r |= flush_writes(s);
                funlockfile(s);
            }
        pthread_mutex_unlock(&streams_lock);
        return r ? EOF : 0;
    }
    flockfile(f);
    int r = flush_writes(f);
    if (!r && (f->rend > f->rpos || f->nback))
        drop_reads(f);                  /* POSIX: an input stream's position */
    funlockfile(f);
    return r ? EOF : 0;
}

int setvbuf(FILE *f, char *buf, int mode, size_t size)
{
    if (mode != _IOFBF && mode != _IOLBF && mode != _IONBF)
        return -1;
    flockfile(f);
    flush_writes(f);
    if (f->own_buf)
        free(f->buf);
    f->buf = NULL;
    f->own_buf = 0;
    f->mode = mode;
    if (mode != _IONBF && buf && size) {
        f->buf = (unsigned char *)buf;
        f->size = size;
    } else if (mode != _IONBF && size) {
        f->buf = malloc(size);
        f->size = size;
        f->own_buf = f->buf != NULL;
    }
    funlockfile(f);
    return 0;
}

void setbuf(FILE *f, char *buf)
{
    setvbuf(f, buf, buf ? _IOFBF : _IONBF, BUFSIZ);
}

void setlinebuf(FILE *f)
{
    setvbuf(f, NULL, _IOLBF, 0);
}

/* At the end, what is still in a buffer is written. */
static void flush_at_exit(void)
{
    fflush(NULL);
}

__attribute__((constructor)) static void lx_stdio_start(void)
{
    atexit(flush_at_exit);
}

/* ---- reading ------------------------------------------------------------ */

size_t fread(void *p, size_t size, size_t n, FILE *f)
{
    size_t want = size * n, got = 0;
    if (!want)
        return 0;
    unsigned char *out = p;
    flockfile(f);
    while (got < want && f->nback)
        out[got++] = f->back[--f->nback];
    while (got < want) {
        size_t have = f->rend - f->rpos;
        if (have) {
            size_t k = have < want - got ? have : want - got;
            memcpy(out + got, f->buf + f->rpos, k);
            f->rpos += k;
            got += k;
            continue;
        }
        if (fill(f) <= 0)
            break;
    }
    funlockfile(f);
    return got / size;
}

int getc_unlocked(FILE *f)
{
    return get_byte(f);
}

int fgetc(FILE *f)
{
    flockfile(f);
    int c = get_byte(f);
    funlockfile(f);
    return c;
}

int getc(FILE *f)
{
    return fgetc(f);
}

int getchar(void)
{
    return fgetc(stdin);
}

int getchar_unlocked(void)
{
    return get_byte(stdin);
}

int ungetc(int c, FILE *f)
{
    if (c == EOF)
        return EOF;
    flockfile(f);
    int r = EOF;
    if (f->nback < BACK_MAX) {
        f->back[f->nback++] = (unsigned char)c;
        f->flags &= ~F_EOF;
        r = (unsigned char)c;
    }
    funlockfile(f);
    return r;
}

char *fgets(char *s, int n, FILE *f)
{
    if (n <= 0)
        return NULL;
    int i = 0;
    flockfile(f);
    while (i < n - 1) {
        int c = get_byte(f);
        if (c == EOF)
            break;
        s[i++] = (char)c;
        if (c == '\n')
            break;
    }
    funlockfile(f);
    if (i == 0)
        return NULL;
    s[i] = 0;
    return s;
}

ssize_t getdelim(char **line, size_t *cap, int delim, FILE *f)
{
    if (!line || !cap) {
        errno = EINVAL;
        return -1;
    }
    size_t n = 0;
    flockfile(f);
    for (;;) {
        int c = get_byte(f);
        if (c == EOF)
            break;
        if (n + 2 > *cap) {
            size_t more = *cap ? *cap * 2 : 128;
            char *p = realloc(*line, more);
            if (!p) {
                funlockfile(f);
                errno = ENOMEM;
                return -1;
            }
            *line = p;
            *cap = more;
        }
        (*line)[n++] = (char)c;
        if (c == delim)
            break;
    }
    funlockfile(f);
    if (n == 0)
        return -1;
    (*line)[n] = 0;
    return (ssize_t)n;
}

ssize_t getline(char **line, size_t *cap, FILE *f)
{
    return getdelim(line, cap, '\n', f);
}

/* ---- writing ------------------------------------------------------------ */

size_t fwrite(const void *p, size_t size, size_t n, FILE *f)
{
    size_t want = size * n;
    if (!want)
        return 0;
    flockfile(f);
    int r = put_bytes(f, p, want);
    funlockfile(f);
    return r < 0 ? 0 : n;
}

int putc_unlocked(int c, FILE *f)
{
    unsigned char b = (unsigned char)c;
    return put_bytes(f, &b, 1) < 0 ? EOF : b;
}

int fputc(int c, FILE *f)
{
    flockfile(f);
    int r = putc_unlocked(c, f);
    funlockfile(f);
    return r;
}

int putc(int c, FILE *f)
{
    return fputc(c, f);
}

int putchar(int c)
{
    return fputc(c, stdout);
}

int putchar_unlocked(int c)
{
    return putc_unlocked(c, stdout);
}

int fputs(const char *s, FILE *f)
{
    flockfile(f);
    int r = put_bytes(f, s, strlen(s));
    funlockfile(f);
    return r < 0 ? EOF : 0;
}

int puts(const char *s)
{
    flockfile(stdout);
    int r = put_bytes(stdout, s, strlen(s));
    if (r == 0)
        r = put_bytes(stdout, "\n", 1);
    funlockfile(stdout);
    return r < 0 ? EOF : 0;
}

/* Formatted into memory by the host's vsnprintf, then written. */
static char *format(char *small, size_t room, const char *fmt, va_list ap, int *len)
{
    va_list aq;
    va_copy(aq, ap);
    int n = vsnprintf(small, room, fmt, aq);
    va_end(aq);
    *len = n;
    if (n < 0 || (size_t)n < room)
        return small;
    char *big = malloc((size_t)n + 1);
    if (big)
        vsnprintf(big, (size_t)n + 1, fmt, ap);
    else
        *len = -1;
    return big;
}

int vfprintf(FILE *f, const char *fmt, va_list ap)
{
    char small[1024];
    int n;
    char *s = format(small, sizeof small, fmt, ap, &n);
    if (n < 0) {
        f->flags |= F_ERR;
        return -1;
    }
    flockfile(f);
    int r = put_bytes(f, s, (size_t)n);
    funlockfile(f);
    if (s != small)
        free(s);
    return r < 0 ? -1 : n;
}

int fprintf(FILE *f, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = vfprintf(f, fmt, ap);
    va_end(ap);
    return n;
}

int vprintf(const char *fmt, va_list ap)
{
    return vfprintf(stdout, fmt, ap);
}

int printf(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = vfprintf(stdout, fmt, ap);
    va_end(ap);
    return n;
}

int vdprintf(int fd, const char *fmt, va_list ap)
{
    char small[1024];
    int n;
    char *s = format(small, sizeof small, fmt, ap, &n);
    if (n < 0)
        return -1;
    int r = write_all(fd, (const unsigned char *)s, (size_t)n);
    if (s != small)
        free(s);
    return r < 0 ? -1 : n;
}

int dprintf(int fd, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = vdprintf(fd, fmt, ap);
    va_end(ap);
    return n;
}

void perror(const char *s)
{
    const char *e = strerror(errno);
    if (s && *s)
        fprintf(stderr, "%s: %s\n", s, e);
    else
        fprintf(stderr, "%s\n", e);
}

/* ---- the position, the state -------------------------------------------- */

int fseeko(FILE *f, off_t off, int whence)
{
    flockfile(f);
    if (flush_writes(f) < 0) {
        funlockfile(f);
        return -1;
    }
    if (whence == SEEK_CUR)             /* from where the program is, not the buffer */
        off -= (off_t)(f->rend - f->rpos + (size_t)f->nback);
    f->rpos = f->rend = 0;
    f->nback = 0;
    off_t r = lseek(f->fd, off, whence);
    if (r >= 0)
        f->flags &= ~F_EOF;
    funlockfile(f);
    return r < 0 ? -1 : 0;
}

int fseek(FILE *f, long off, int whence)
{
    return fseeko(f, (off_t)off, whence);
}

off_t ftello(FILE *f)
{
    flockfile(f);
    off_t pos = lseek(f->fd, 0, SEEK_CUR);
    if (pos >= 0)
        pos += (off_t)f->wlen - (off_t)(f->rend - f->rpos) - (off_t)f->nback;
    funlockfile(f);
    return pos;
}

long ftell(FILE *f)
{
    return (long)ftello(f);
}

void rewind(FILE *f)
{
    fseeko(f, 0, SEEK_SET);
    clearerr(f);
}

int fgetpos(FILE *f, fpos_t *pos)
{
    off_t p = ftello(f);
    if (p < 0)
        return -1;
    *pos = p;
    return 0;
}

int fsetpos(FILE *f, const fpos_t *pos)
{
    return fseeko(f, (off_t)*pos, SEEK_SET);
}

int feof(FILE *f)
{
    return (f->flags & F_EOF) != 0;
}

int ferror(FILE *f)
{
    return (f->flags & F_ERR) != 0;
}

void clearerr(FILE *f)
{
    f->flags &= ~(F_EOF | F_ERR);
}

int fileno(FILE *f)
{
    if (f->fd < 0)
        errno = EBADF;
    return f->fd;
}

/* ---- temporary files, removing ------------------------------------------ */

/* A name in /tmp that no file has (on LeptOS's file system, not the PC's). */
char *tmpnam(char *buf)
{
    static char own[L_tmpnam];
    char *out = buf ? buf : own;
    static const char abc[] = "abcdefghijklmnopqrstuvwxyz0123456789";
    for (int tries = 0; tries < 100; tries++) {
        char name[] = "/tmp/tmp.XXXXXX";
        for (int i = 0; i < 6; i++)
            name[9 + i] = abc[(unsigned)rand() % 36];
        struct stat st;
        if (lstat(name, &st) != 0 && errno == ENOENT) {
            memcpy(out, name, sizeof name);
            return out;
        }
    }
    return NULL;
}

FILE *tmpfile(void)
{
    char name[] = "/tmp/tmpfile.XXXXXX";
    int fd = mkstemp(name);
    if (fd < 0)
        return NULL;
    unlink(name);                       /* gone once closed, as LeptOS's */
    FILE *f = fdopen(fd, "w+");
    if (!f)
        close(fd);
    return f;
}
