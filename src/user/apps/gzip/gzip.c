/*
 * gzip - compress or expand files (.gz), with zlib.
 *
 *   gzip [-cdfk19] [file...]   each file becomes file.gz (the original goes)
 *   gunzip [-cfk] file.gz...   each file.gz becomes file  (= gzip -d)
 *   zcat file.gz...            expanded to standard output (= gzip -dc)
 *
 *   -c  to standard output, the files stay     -d  expand
 *   -k  keep the original                      -f  replace what is there
 *   -1 (fast) ... -9 (small)                   -t  test: expand, keep nothing
 *   -l  sizes and ratio of .gz files
 *
 * Without a file: standard input to standard output. When expanding,
 * concatenated .gz members are all read, as gzip does.
 */

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>

#include "tool.h"

static int opt_c, opt_d, opt_f, opt_k, opt_t, opt_l, level = 6;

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

static int compress_fd(int in, int out)
{
    z_stream z;
    memset(&z, 0, sizeof z);
    if (deflateInit2(&z, level, Z_DEFLATED, 15 + 16, 8, Z_DEFAULT_STRATEGY) != Z_OK)
        return -1;
    unsigned char ibuf[32768], obuf[32768];
    int flush;
    do {
        ssize_t got = read(in, ibuf, sizeof ibuf);
        if (got < 0) {
            deflateEnd(&z);
            return -1;
        }
        flush = got == 0 ? Z_FINISH : Z_NO_FLUSH;
        z.next_in = ibuf;
        z.avail_in = (uInt)got;
        do {
            z.next_out = obuf;
            z.avail_out = sizeof obuf;
            deflate(&z, flush);
            if (write_all(out, obuf, sizeof obuf - z.avail_out) < 0) {
                deflateEnd(&z);
                return -1;
            }
        } while (z.avail_out == 0);
    } while (flush != Z_FINISH);
    deflateEnd(&z);
    return 0;
}

/* Expand; out < 0: only check. The sizes in and out for -l. */
static int expand_fd(int in, int out, const char *name, unsigned long long *in_size, unsigned long long *out_size)
{
    z_stream z;
    memset(&z, 0, sizeof z);
    if (inflateInit2(&z, 15 + 16) != Z_OK)
        return -1;
    unsigned char ibuf[32768], obuf[32768];
    int finished = 0;       /* the last member read to its end */
    int full = 0;           /* the last inflate filled obuf: more may be waiting */
    *in_size = *out_size = 0;
    for (;;) {
        if (z.avail_in == 0 && !full) {
            ssize_t got = read(in, ibuf, sizeof ibuf);
            if (got < 0)
                goto bad;
            if (got == 0)
                break;
            *in_size += (unsigned long long)got;
            z.next_in = ibuf;
            z.avail_in = (uInt)got;
        }
        if (finished) {
            /* another member (cat a.gz b.gz > c.gz), or padding: ignored */
            if (z.next_in[0] != 0x1f)
                break;
            inflateReset(&z);
            finished = 0;
        }
        z.next_out = obuf;
        z.avail_out = sizeof obuf;
        int rc = inflate(&z, Z_NO_FLUSH);
        if (rc != Z_OK && rc != Z_STREAM_END && !(rc == Z_BUF_ERROR && z.avail_in == 0))
            goto bad;
        *out_size += sizeof obuf - z.avail_out;
        if (out >= 0 && write_all(out, obuf, sizeof obuf - z.avail_out) < 0)
            goto bad;
        full = z.avail_out == 0 && rc != Z_STREAM_END;
        if (rc == Z_STREAM_END)
            finished = 1;
    }
    if (!finished)
        goto bad;               /* empty, or cut short */
    inflateEnd(&z);
    return 0;
bad:
    fprintf(stderr, "gzip: %s: not in gzip format, or damaged\n", name);
    inflateEnd(&z);
    return -1;
}

static int ends_with(const char *s, const char *suffix)
{
    size_t n = strlen(s), m = strlen(suffix);
    return n > m && !strcmp(s + n - m, suffix);
}

static int one(const char *name)
{
    int in = strcmp(name, "-") ? open(name, O_RDONLY) : STDIN_FILENO;
    if (in < 0) {
        fprintf(stderr, "gzip: %s: %s\n", name, strerror(errno));
        return 1;
    }
    struct stat st;
    fstat(in, &st);
    if (in != STDIN_FILENO && S_ISDIR(st.st_mode)) {
        fprintf(stderr, "gzip: %s: is a directory\n", name);
        close(in);
        return 1;
    }
    unsigned long long isz, osz;
    if (opt_l) {
        int rc = expand_fd(in, -1, name, &isz, &osz);
        if (in != STDIN_FILENO)
            close(in);
        if (rc)
            return 1;
        char base[1024];
        snprintf(base, sizeof base, "%s", name);
        if (ends_with(base, ".gz"))
            base[strlen(base) - 3] = '\0';
        printf("%20llu %20llu %5.1f%% %s\n", isz, osz, osz ? 100.0 - 100.0 * (double)isz / (double)osz : 0.0, base);
        return 0;
    }
    if (opt_t) {
        int rc = expand_fd(in, -1, name, &isz, &osz);
        if (in != STDIN_FILENO)
            close(in);
        return rc ? 1 : 0;
    }
    int to_stdout = opt_c || in == STDIN_FILENO;
    char outname[1100] = "";
    int out = STDOUT_FILENO;
    if (!to_stdout) {
        if (opt_d) {
            if (ends_with(name, ".gz"))
                snprintf(outname, sizeof outname, "%.*s", (int)(strlen(name) - 3), name);
            else if (ends_with(name, ".tgz"))
                snprintf(outname, sizeof outname, "%.*s.tar", (int)(strlen(name) - 4), name);
            else {
                fprintf(stderr, "gzip: %s: unknown suffix -- ignored\n", name);
                close(in);
                return 1;
            }
        } else {
            if (ends_with(name, ".gz")) {
                fprintf(stderr, "gzip: %s already has .gz suffix -- unchanged\n", name);
                close(in);
                return 1;
            }
            snprintf(outname, sizeof outname, "%s.gz", name);
        }
        struct stat ost;
        if (!opt_f && stat(outname, &ost) == 0) {
            fprintf(stderr, "gzip: %s already exists (-f replaces it)\n", outname);
            close(in);
            return 1;
        }
        out = open(outname, O_WRONLY | O_CREAT | O_TRUNC, st.st_mode & 0777);
        if (out < 0) {
            fprintf(stderr, "gzip: %s: %s\n", outname, strerror(errno));
            close(in);
            return 1;
        }
    }
    int rc = opt_d ? expand_fd(in, out, name, &isz, &osz) : compress_fd(in, out);
    if (in != STDIN_FILENO)
        close(in);
    if (out != STDOUT_FILENO) {
        if (close(out) != 0)
            rc = -1;
        if (rc) {
            unlink(outname);
        } else if (!opt_k) {
            unlink(name);
        }
    }
    if (rc && !opt_d)
        fprintf(stderr, "gzip: %s: %s\n", name, strerror(errno));
    return rc ? 1 : 0;
}

int main(int argc, char **argv)
{
    tool_name = "gzip";
    const char *me = strrchr(argv[0], '/');
    me = me ? me + 1 : argv[0];
    if (!strcmp(me, "gunzip"))
        opt_d = 1;
    if (!strcmp(me, "zcat"))
        opt_d = opt_c = 1;
    int c;
    while ((c = getopt(argc, argv, "cdfkntlqv123456789")) != -1) {
        switch (c) {
        case 'c': opt_c = 1; break;
        case 'd': opt_d = 1; break;
        case 'f': opt_f = 1; break;
        case 'k': opt_k = 1; break;
        case 't': opt_t = opt_d = 1; break;
        case 'l': opt_l = 1; break;
        case 'n': case 'q': case 'v': break;
        default:
            if (c >= '1' && c <= '9') {
                level = c - '0';
                break;
            }
            fprintf(stderr, "usage: gzip [-cdfkt1-9] [file...]\n");
            return 1;
        }
    }
    if (opt_l)
        printf("%20s %20s %6s %s\n", "compressed", "uncompressed", "ratio", "uncompressed_name");
    if (optind == argc) {
        if (!opt_d && !opt_l && isatty(STDOUT_FILENO)) {
            fprintf(stderr, "gzip: compressed data not written to a terminal (-f is not enough here)\n");
            return 1;
        }
        return one("-");
    }
    int status = 0;
    for (int i = optind; i < argc; i++)
        status |= one(argv[i]);
    return status;
}
