/*
 * zcmd.c - the bzip2 and xz commands (zcmd.h): each file is replaced by its
 * compressed or expanded self, or goes to standard output.
 */

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "zcmd.h"

static const struct zcmd *cmd;
static int opt_c, opt_d, opt_f, opt_k, opt_t, level = 9;

static int say(const char *name, const char *what)
{
    fprintf(stderr, "%s: %s: %s\n", cmd->name, name, what);
    return 1;
}

static int copy_out(int out, const char *p, size_t n)
{
    while (n) {
        ssize_t w = write(out, p, n);
        if (w < 0 && errno == EINTR)
            continue;
        if (w <= 0)
            return -1;
        p += w;
        n -= (size_t)w;
    }
    return 0;
}

static char buf[65536];

/* Expand in to out (out < 0: only check). */
static int expand(int in, int out, const char *name)
{
    struct unz *u = unz_open(in);
    if (!u)
        return say(name, strerror(errno));
    int rc = 0;
    if (unz_kind(u) != cmd->kind) {
        char what[40];
        snprintf(what, sizeof what, "not in %s format", cmd->name);
        rc = say(name, what);
    }
    while (!rc) {
        ssize_t r = unz_read(u, buf, sizeof buf);
        if (r < 0)
            rc = say(name, unz_error(u));
        if (r <= 0)
            break;
        if (out >= 0 && copy_out(out, buf, (size_t)r) < 0)
            rc = say(name, strerror(errno));
    }
    unz_close(u);
    return rc;
}

static int compress_fd(int in, int out, const char *name)
{
    struct zw *w = zw_open(out, cmd->kind, level);
    if (!w)
        return say(name, strerror(errno));
    ssize_t r;
    int rc = 0;
    while ((r = read(in, buf, sizeof buf)) != 0) {
        if (r < 0 && errno == EINTR)
            continue;
        if (r < 0 || zw_write(w, buf, (size_t)r) < 0) {
            rc = say(name, strerror(errno));
            break;
        }
    }
    if (zw_close(w) < 0 && !rc)
        rc = say(name, strerror(errno));
    return rc;
}

static int ends_with(const char *s, const char *suffix)
{
    size_t n = strlen(s), m = strlen(suffix);
    return n > m && !strcmp(s + n - m, suffix);
}

/* The name a file's result gets; 0 if there is none (told). */
static int result_name(const char *name, char *out, size_t size)
{
    int n;
    if (!opt_d) {
        if (ends_with(name, cmd->suffix)) {
            say(name, "already has the suffix: unchanged");
            return 0;
        }
        n = snprintf(out, size, "%s%s", name, cmd->suffix);
    } else if (ends_with(name, cmd->suffix)) {
        n = snprintf(out, size, "%.*s", (int)(strlen(name) - strlen(cmd->suffix)), name);
    } else {
        const char *t = NULL;
        for (int i = 0; i < 2 && !t; i++)
            if (cmd->tar_suffix[i] && ends_with(name, cmd->tar_suffix[i]))
                t = cmd->tar_suffix[i];
        if (!t) {
            say(name, "unknown suffix: left alone");
            return 0;
        }
        n = snprintf(out, size, "%.*s.tar", (int)(strlen(name) - strlen(t)), name);
    }
    if (n < 0 || (size_t)n >= size) {
        say(name, "the name is too long");
        return 0;
    }
    return 1;
}

static int one(const char *name)
{
    int std = !strcmp(name, "-");
    int in = std ? STDIN_FILENO : open(name, O_RDONLY);
    if (in < 0)
        return say(name, strerror(errno));
    struct stat st;
    if (!std && (fstat(in, &st) != 0 || S_ISDIR(st.st_mode))) {
        close(in);
        return say(name, "is a directory");
    }
    int rc;
    if (opt_t) {
        rc = expand(in, -1, name);
    } else if (opt_c || std) {
        rc = opt_d ? expand(in, STDOUT_FILENO, name) : compress_fd(in, STDOUT_FILENO, name);
    } else {
        char to[1100];
        if (!result_name(name, to, sizeof to)) {
            close(in);
            return 1;
        }
        int out = open(to, O_WRONLY | O_CREAT | (opt_f ? O_TRUNC : O_EXCL), st.st_mode & 0777);
        if (out < 0) {
            int e = errno;
            close(in);
            return say(to, e == EEXIST ? "is there already (-f replaces it)" : strerror(e));
        }
        rc = opt_d ? expand(in, out, name) : compress_fd(in, out, name);
        if (close(out) != 0 && !rc)
            rc = say(to, strerror(errno));
        if (rc)
            unlink(to);
        else if (!opt_k)
            unlink(name);
    }
    if (!std)
        close(in);
    return rc;
}

int zcmd_main(const struct zcmd *c, int argc, char **argv)
{
    cmd = c;
    const char *me = strrchr(argv[0], '/');
    me = me ? me + 1 : argv[0];
    if (!strcmp(me, c->un))
        opt_d = 1;
    if (!strcmp(me, c->cat))
        opt_d = opt_c = 1;
    int o;
    while ((o = getopt(argc, argv, "cdzfktqvT:0123456789")) != -1) {
        switch (o) {
        case 'c': opt_c = 1; break;
        case 'd': opt_d = 1; break;
        case 'z': opt_d = 0; break;
        case 'f': opt_f = 1; break;
        case 'k': opt_k = 1; break;
        case 't': opt_t = opt_d = 1; break;
        case 'q': case 'v': case 'T': break;
        default:
            if (o >= '0' && o <= '9') {
                level = o == '0' ? 1 : o - '0';
                break;
            }
            fprintf(stderr, "usage: %s [-cdfkt%s] [file...]\n", c->name, c->can_compress ? "1-9" : "");
            return 1;
        }
    }
    if (!opt_d && !c->can_compress) {
        fprintf(stderr, "%s: files are only expanded here (-d): gzip and bzip2 compress\n", c->name);
        return 1;
    }
    if (!opt_d && !opt_f && (opt_c || optind == argc) && isatty(STDOUT_FILENO)) {
        fprintf(stderr, "%s: compressed data is not written to a terminal\n", c->name);
        return 1;
    }
    if (optind == argc)
        return one("-");
    int status = 0;
    for (int i = optind; i < argc; i++)
        status |= one(argv[i]);
    return status;
}
