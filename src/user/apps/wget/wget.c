/*
 * wget - download files over HTTP.
 *
 *   wget [options] URL...
 *
 *   -O file        save as this file ("-": standard output); all URLs go there
 *   -P dir         save into this directory
 *   -q             quiet: no progress, no messages
 *   -S             show the server's response headers
 *   -T seconds     how long to wait for the server (default 30)
 *   -U agent       the User-Agent to send
 *   --max-redirect N   (default 20)
 *   --no-check-certificate   https: accept any certificate (dangerous:
 *                  anyone in between could read and change the download)
 *
 * With -O and several URLs, they all go into that one file, in turn.
 * Without -O the file is named after the last part of the URL's path
 * ("index.html" if there is none), and an existing file is never
 * overwritten: the new one becomes name.1, name.2, ... as GNU wget does.
 * Redirects are followed. A download that fails is removed.
 *
 * On a terminal it shows a progress bar; otherwise only a line at the end.
 * Exit codes as GNU wget: 0 ok, 1 generic, 2 usage, 3 file error,
 * 4 network failure, 5 TLS failure (the certificate is not trusted, or the
 * handshake failed), 8 the server answered with an error (4xx, 5xx).
 */

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>

#include "httpc.h"

struct job {
    int fd;
    int quiet, show_headers, tty;
    const char *name;               /* what is being written, for messages */
    long long total, got;
    int write_errno;                /* why a write failed */
    long long last_draw;            /* ms */
    struct timespec t0;
};

static long long now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static int insecure;                    /* --no-check-certificate */

static void human(char *out, size_t cap, long long n)
{
    if (n < 1024) snprintf(out, cap, "%dB", (int)n);
    else if (n < 1024 * 1024) snprintf(out, cap, "%.1fK", n / 1024.0);
    else if (n < 1024LL * 1024 * 1024) snprintf(out, cap, "%.1fM", n / 1048576.0);
    else snprintf(out, cap, "%.2fG", n / 1073741824.0);
}

static void head_cb(void *ctx, const char *head, size_t len)
{
    struct job *j = ctx;
    if (!j->show_headers || j->quiet) return;
    /* Like wget -S: each line indented, without the blank line. */
    const char *p = head, *end = head + len;
    while (p < end) {
        const char *nl = memchr(p, '\n', (size_t)(end - p));
        size_t n = nl ? (size_t)(nl - p) : (size_t)(end - p);
        if (n && p[n - 1] == '\r') n--;
        if (n) fprintf(stderr, "  %.*s\n", (int)n, p);
        p = nl ? nl + 1 : end;
    }
}

static int start_cb(void *ctx, const struct http_response *rs)
{
    struct job *j = ctx;
    if (rs->status >= 400) return 1;        /* an error page: not saved */
    j->total = rs->content_length;
    if (!j->quiet) {
        char size[16] = "unknown";
        if (rs->content_length >= 0) human(size, sizeof size, rs->content_length);
        fprintf(stderr, "Length: %s%s%s%s\nSaving to: '%s'\n", size,
                rs->content_type[0] ? " [" : "", rs->content_type,
                rs->content_type[0] ? "]" : "", j->name);
    }
    clock_gettime(CLOCK_MONOTONIC, &j->t0);
    return 0;
}

static int body_cb(void *ctx, const void *data, size_t len)
{
    struct job *j = ctx;
    const char *p = data;
    while (len) {
        ssize_t n = write(j->fd, p, len);
        if (n <= 0) {
            j->write_errno = n < 0 ? errno : ENOSPC;
            return 1;
        }
        p += n;
        len -= (size_t)n;
        j->got += n;
    }
    return 0;
}

static void draw(struct job *j, long long got, int final)
{
    long long ms = now_ms() - (j->t0.tv_sec * 1000LL + j->t0.tv_nsec / 1000000);
    double rate = ms > 0 ? got * 1000.0 / ms : 0;
    char g[16], r[16];
    human(g, sizeof g, got);
    human(r, sizeof r, (long long)rate);
    if (j->total > 0) {
        int pct = (int)(got * 100 / j->total);
        int fill = (int)(got * 30 / j->total);
        char bar[32];
        for (int i = 0; i < 30; i++) bar[i] = i < fill ? '=' : i == fill ? '>' : ' ';
        bar[30] = 0;
        long long eta = rate > 0 ? (long long)((j->total - got) / rate) : 0;
        fprintf(stderr, "\r%3d%% [%s] %8s %8s/s  %s%llds\033[K", pct, bar, g, r,
                final ? "in " : "eta ", final ? ms / 1000 : eta);
    } else {
        fprintf(stderr, "\r     [ <=> ] %8s %8s/s\033[K", g, r);
    }
    if (final) fputc('\n', stderr);
    fflush(stderr);
}

static void progress_cb(void *ctx, long long got, long long total)
{
    struct job *j = ctx;
    (void)total;
    if (j->quiet || !j->tty) return;
    long long t = now_ms();
    if (t - j->last_draw < 200 && got != j->total) return;     /* five times a second */
    j->last_draw = t;
    draw(j, got, 0);
}

/* The file name a URL saves as. */
static void name_from_url(const char *url, char *out, size_t cap)
{
    char host[256], path[HTTP_URL_MAX];
    unsigned port;
    if (http_parse_url(url, host, sizeof host, &port, path, sizeof path)) {
        snprintf(out, cap, "index.html");
        return;
    }
    path[strcspn(path, "?")] = 0;
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    snprintf(out, cap, "%s", *base ? base : "index.html");
}

static int exists(const char *p)
{
    struct stat st;
    return stat(p, &st) == 0;
}

static int one(const char *url, const char *out_name, const char *dir, int quiet, int show,
               const char *agent, int timeout, int max_redir, int append, int *net_fail)
{
    char name[HTTP_URL_MAX], path[HTTP_URL_MAX + 512];
    if (out_name) {
        snprintf(path, sizeof path, "%s", out_name);
    } else {
        name_from_url(url, name, sizeof name);
        snprintf(path, sizeof path, "%s%s%s", dir ? dir : "", dir ? "/" : "", name);
        if (exists(path)) {             /* never overwrite: name.1, name.2, ... */
            char alt[sizeof path + 8];
            for (int i = 1; i < 1000; i++) {
                snprintf(alt, sizeof alt, "%s.%d", path, i);
                if (!exists(alt)) break;
            }
            memcpy(path, alt, sizeof path - 1);    /* the name.N found, or the last tried */
            path[sizeof path - 1] = 0;
        }
    }
    int to_stdout = !strcmp(path, "-");
    struct job j = { .quiet = quiet, .show_headers = show, .tty = isatty(STDERR_FILENO),
                     .name = to_stdout ? "STDOUT" : path, .total = -1 };
    if (!quiet) fprintf(stderr, "--> %s\n", url);
    struct http_request rq = { .url = url, .follow = 1, .max_redirects = max_redir,
                               .timeout_s = timeout, .user_agent = agent ? agent : "Wget/1.21 (LeptOS)",
                               .insecure = insecure };
    struct http_response rs;
    struct http_callbacks cb = { .ctx = &j, .head = head_cb, .start = start_cb, .body = body_cb,
                                 .progress = progress_cb };
    if (to_stdout) {
        j.fd = STDOUT_FILENO;
    } else {
        /* -O with several URLs: one file, each download after the other. */
        j.fd = open(path, O_WRONLY | O_CREAT | (append && out_name ? O_APPEND : O_TRUNC), 0644);
        if (j.fd < 0) {
            fprintf(stderr, "wget: %s: %s\n", path, strerror(errno));
            return 3;
        }
    }
    char err[256];
    long long t_start = now_ms();
    int e = http_fetch(&rq, &rs, &cb, err, sizeof err);
    int saved = e == HTTP_OK && rs.status < 400;
    long long got = j.got;
    if (!to_stdout) {
        close(j.fd);
        if (!saved && !(append && out_name)) unlink(path);  /* nothing half done stays behind */
    }
    if (e != HTTP_OK) {
        if (j.tty && !quiet) fputc('\n', stderr);
        if (e == HTTP_E_WRITE) {
            fprintf(stderr, "wget: %s: %s\n", j.name, strerror(j.write_errno));
            return 3;
        }
        fprintf(stderr, "wget: %s\n", err);
        if (e == HTTP_E_TLS) {
            if (strstr(err, "not trusted"))
                fprintf(stderr, "wget: (--no-check-certificate would skip the check: unsafe)\n");
            return 5;
        }
        *net_fail = 1;
        return 4;
    }
    if (rs.status >= 400) {
        if (!quiet) fprintf(stderr, "wget: %s: server says %d %s\n", rs.url, rs.status, rs.reason);
        return 8;
    }
    if (!quiet) {
        if (j.tty) draw(&j, got, 1);
        long long ms = now_ms() - t_start;
        char g[16], r[16];
        human(g, sizeof g, got);
        human(r, sizeof r, ms > 0 ? got * 1000 / ms : 0);
        fprintf(stderr, "'%s' saved [%lld bytes, %s, %s/s]\n", j.name, got, g, r);
    }
    return 0;
}

static void usage(void)
{
    fprintf(stderr, "usage: wget [-q] [-S] [-O file] [-P dir] [-T seconds] [-U agent] "
                    "[--max-redirect N] [--no-check-certificate] URL...\n");
}

int main(int argc, char **argv)
{
    const char *out = NULL, *dir = NULL, *agent = NULL;
    int quiet = 0, show = 0, timeout = 30, max_redir = 20, nurls = 0;
    const char *urls[64];
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "-O") && i + 1 < argc) out = argv[++i];
        else if (!strcmp(a, "-P") && i + 1 < argc) dir = argv[++i];
        else if (!strcmp(a, "-U") && i + 1 < argc) agent = argv[++i];
        else if (!strcmp(a, "-T") && i + 1 < argc) timeout = atoi(argv[++i]);
        else if (!strcmp(a, "--max-redirect") && i + 1 < argc) max_redir = atoi(argv[++i]);
        else if (!strcmp(a, "--no-check-certificate")) insecure = 1;
        else if (!strcmp(a, "-q")) quiet = 1;
        else if (!strcmp(a, "-S")) show = 1;
        else if (!strcmp(a, "-h") || !strcmp(a, "--help")) { usage(); return 0; }
        else if (a[0] == '-' && a[1]) { usage(); return 2; }
        else if (nurls < 64) urls[nurls++] = a;
    }
    if (!nurls) {
        usage();
        return 2;
    }
    /* stderr is unbuffered: each piece of a printf would be a write of its
       own. Buffered by lines (and flushed after a progress line), each
       message goes out whole. */
    static char errbuf[1024];
    setvbuf(stderr, errbuf, _IOLBF, sizeof errbuf);
    int rc = 0, net_fail = 0;
    for (int i = 0; i < nurls; i++) {
        int r = one(urls[i], out, dir, quiet, show, agent, timeout, max_redir, i > 0, &net_fail);
        if (r && (!rc || r < rc)) rc = r;   /* GNU wget: the lower code wins */
    }
    return rc;
}
