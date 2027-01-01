/*
 * curl - transfer a URL (HTTP or HTTPS), the way curl does.
 *
 *   curl [options] URL
 *
 *   -o file        write the body to a file instead of standard output
 *   -O             ... to a file named after the URL
 *   -L             follow redirects
 *   -i             show the response headers before the body
 *   -I             only the headers (a HEAD request)
 *   -X method      the request method (GET, POST, PUT, DELETE, ...)
 *   -H "N: v"      an extra request header (more than one may be given)
 *   -d data        send data (POST); "-d @file" sends a file's content
 *   -A agent       the User-Agent
 *   -f             fail on an HTTP error (4xx, 5xx): no body, exit code 22
 *   -s             silent: no progress or error messages
 *   -S             with -s: still show errors
 *   -v             verbose: the request and response headers, on stderr
 *                  (for https also the TLS version and the certificate)
 *   -k             https: do not check the server's certificate. Anyone
 *                  in between could then read and change everything.
 *   -m seconds     how long to wait for the server
 *   -w '%{http_code}\n'   after the transfer, print this (http_code,
 *                  size_download, url_effective, content_type, num_redirects)
 *
 * Exit codes as curl's: 0 ok, 1 unsupported protocol, 2 usage, 3 bad URL,
 * 6 host not found, 7 could not connect, 22 HTTP error with -f, 23 write
 * error, 26 read error (-d @file), 28 timeout, 35 TLS handshake failed,
 * 47 too many redirects, 56 the connection broke off, 60 the server's
 * certificate is not trusted.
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

#define MAX_HEADERS 32

struct job {
    int fd;
    int verbose, show_headers, head_only, fail_on_error, silent;
    int failed_http;
    int write_errno;
    long long got;
};

static void print_lines(FILE *f, const char *prefix, const char *text, size_t len)
{
    const char *p = text, *end = text + len;
    while (p < end) {
        const char *nl = memchr(p, '\n', (size_t)(end - p));
        size_t n = nl ? (size_t)(nl - p) : (size_t)(end - p);
        if (n && p[n - 1] == '\r') n--;
        fprintf(f, "%s%.*s\n", prefix, (int)n, p);
        p = nl ? nl + 1 : end;
    }
}

static void tls_cb(void *ctx, const char *version, const char *cipher, const char *subject)
{
    struct job *j = ctx;
    if (j->verbose) {
        fprintf(stderr, "* %s, %s\n", version, cipher);
        fprintf(stderr, "* Server certificate: %s\n", subject[0] ? subject : "(none)");
    }
}

static void sent_cb(void *ctx, const char *head, size_t len)
{
    struct job *j = ctx;
    if (j->verbose) print_lines(stderr, "> ", head, len);
}

static int write_all(int fd, const void *data, size_t len)
{
    const char *p = data;
    while (len) {
        ssize_t n = write(fd, p, len);
        if (n <= 0) return 1;
        p += n;
        len -= (size_t)n;
    }
    return 0;
}

static void head_cb(void *ctx, const char *head, size_t len)
{
    struct job *j = ctx;
    if (j->verbose) print_lines(stderr, "< ", head, len);
    if (j->show_headers || j->head_only)
        write_all(j->fd, head, len);    /* as received, with the blank line */
}

static int start_cb(void *ctx, const struct http_response *rs)
{
    struct job *j = ctx;
    if (j->fail_on_error && rs->status >= 400) {
        j->failed_http = 1;
        return 1;
    }
    return 0;
}

static int body_cb(void *ctx, const void *data, size_t len)
{
    struct job *j = ctx;
    j->got += (long long)len;
    if (write_all(j->fd, data, len)) {
        j->write_errno = errno ? errno : ENOSPC;
        return 1;
    }
    return 0;
}

static char *read_file(const char *path, size_t *len)
{
    int fd = strcmp(path, "-") ? open(path, O_RDONLY) : STDIN_FILENO;
    if (fd < 0) return NULL;
    size_t cap = 4096, n = 0;
    char *buf = malloc(cap);
    for (;;) {
        if (n == cap) {
            char *b = realloc(buf, cap *= 2);
            if (!b) { free(buf); return NULL; }
            buf = b;
        }
        ssize_t r = read(fd, buf + n, cap - n);
        if (r < 0) { free(buf); buf = NULL; break; }
        if (r == 0) break;
        n += (size_t)r;
    }
    if (fd != STDIN_FILENO) close(fd);
    *len = n;
    return buf;
}

/* -w: the format, with %{name} and \n filled in. */
static void write_out(const char *fmt, const struct http_response *rs, long long got)
{
    for (const char *p = fmt; *p; p++) {
        if (p[0] == '\\' && p[1] == 'n') { putchar('\n'); p++; continue; }
        if (p[0] == '\\' && p[1] == 't') { putchar('\t'); p++; continue; }
        if (p[0] == '%' && p[1] == '{') {
            const char *e = strchr(p, '}');
            if (e) {
                size_t n = (size_t)(e - p - 2);
                const char *k = p + 2;
                if (n == 9 && !strncmp(k, "http_code", n)) printf("%03d", rs->status);
                else if (n == 13 && !strncmp(k, "size_download", n)) printf("%lld", got);
                else if (n == 13 && !strncmp(k, "url_effective", n)) printf("%s", rs->url);
                else if (n == 12 && !strncmp(k, "content_type", n)) printf("%s", rs->content_type);
                else if (n == 13 && !strncmp(k, "num_redirects", n)) printf("%d", rs->redirects);
                p = e;
                continue;
            }
        }
        putchar(*p);
    }
    fflush(stdout);
}

static void usage(void)
{
    fprintf(stderr, "usage: curl [-LiIfsSvk] [-o file | -O] [-X method] [-H header]... "
                    "[-d data | -d @file] [-A agent] [-m seconds] [-w format] URL\n");
}

int main(int argc, char **argv)
{
    const char *url = NULL, *out = NULL, *method = NULL, *agent = NULL, *data = NULL, *wfmt = NULL;
    const char *headers[MAX_HEADERS + 1];
    int nh = 0, follow = 0, remote_name = 0, timeout = 0, show_errors = 0, insecure = 0;
    struct job j = { .fd = STDOUT_FILENO };
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (a[0] != '-' || !a[1]) {
            url = a;
            continue;
        }
        if (a[1] == '-') {              /* the long names of the common ones */
            if (!strcmp(a, "--location")) follow = 1;
            else if (!strcmp(a, "--include")) j.show_headers = 1;
            else if (!strcmp(a, "--head")) j.head_only = 1;
            else if (!strcmp(a, "--fail")) j.fail_on_error = 1;
            else if (!strcmp(a, "--silent")) j.silent = 1;
            else if (!strcmp(a, "--show-error")) show_errors = 1;
            else if (!strcmp(a, "--verbose")) j.verbose = 1;
            else if (!strcmp(a, "--insecure")) insecure = 1;
            else if (!strcmp(a, "--remote-name")) remote_name = 1;
            else if (!strcmp(a, "--output") && i + 1 < argc) out = argv[++i];
            else if (!strcmp(a, "--request") && i + 1 < argc) method = argv[++i];
            else if (!strcmp(a, "--header") && i + 1 < argc && nh < MAX_HEADERS) headers[nh++] = argv[++i];
            else if (!strcmp(a, "--data") && i + 1 < argc) data = argv[++i];
            else if (!strcmp(a, "--user-agent") && i + 1 < argc) agent = argv[++i];
            else if (!strcmp(a, "--max-time") && i + 1 < argc) timeout = atoi(argv[++i]);
            else if (!strcmp(a, "--write-out") && i + 1 < argc) wfmt = argv[++i];
            else if (!strcmp(a, "--help")) { usage(); return 0; }
            else { usage(); return 2; }
            continue;
        }
        for (const char *f = a + 1; *f; f++) {  /* -sSL and the like */
            int takes = strchr("oXHdAmw", *f) != NULL;
            if (takes && (f[1] || i + 1 >= argc)) { usage(); return 2; }
            switch (*f) {
            case 'L': follow = 1; break;
            case 'i': j.show_headers = 1; break;
            case 'I': j.head_only = 1; break;
            case 'f': j.fail_on_error = 1; break;
            case 's': j.silent = 1; break;
            case 'S': show_errors = 1; break;
            case 'v': j.verbose = 1; break;
            case 'k': insecure = 1; break;
            case 'O': remote_name = 1; break;
            case 'o': out = argv[++i]; break;
            case 'X': method = argv[++i]; break;
            case 'H': if (nh < MAX_HEADERS) headers[nh++] = argv[++i]; else ++i; break;
            case 'd': data = argv[++i]; break;
            case 'A': agent = argv[++i]; break;
            case 'm': timeout = atoi(argv[++i]); break;
            case 'w': wfmt = argv[++i]; break;
            case 'h': usage(); return 0;
            default: usage(); return 2;
            }
        }
    }
    headers[nh] = NULL;
    static char errbuf[1024];               /* stderr in whole lines, not pieces */
    setvbuf(stderr, errbuf, _IOLBF, sizeof errbuf);
    if (!url) {
        usage();
        return 2;
    }
    int errors = !j.silent || show_errors;

    char *body = NULL;
    size_t body_len = 0;
    if (data) {
        if (data[0] == '@') {
            body = read_file(data + 1, &body_len);
            if (!body) {
                if (errors) fprintf(stderr, "curl: (26) cannot read %s\n", data + 1);
                return 26;
            }
        } else {
            body = strdup(data);
            body_len = strlen(data);
        }
    }
    if (remote_name) {
        static char name[256];
        char host[256], path[HTTP_URL_MAX];
        unsigned port;
        if (http_parse_url(url, host, sizeof host, &port, path, sizeof path) == HTTP_OK) {
            path[strcspn(path, "?")] = 0;
            const char *b = strrchr(path, '/');
            snprintf(name, sizeof name, "%s", b && b[1] ? b + 1 : "");
        }
        if (!name[0]) {
            if (errors) fprintf(stderr, "curl: (23) the URL has no file name for -O\n");
            return 23;
        }
        out = name;
    }
    if (out && strcmp(out, "-")) {
        j.fd = open(out, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (j.fd < 0) {
            if (errors) fprintf(stderr, "curl: (23) %s: %s\n", out, strerror(errno));
            return 23;
        }
    }

    struct http_request rq = {
        .method = method ? method : j.head_only ? "HEAD" : NULL,
        .url = url, .headers = headers, .body = body, .body_len = body_len,
        .user_agent = agent ? agent : "curl/8.0 (LeptOS)", .follow = follow,
        .timeout_s = timeout, .insecure = insecure,
    };
    struct http_response rs;
    struct http_callbacks cb = { .ctx = &j, .sent = sent_cb, .head = head_cb, .start = start_cb,
                                 .body = body_cb, .tls = tls_cb };
    char err[256];
    int e = http_fetch(&rq, &rs, &cb, err, sizeof err);
    if (j.fd != STDOUT_FILENO) close(j.fd);
    free(body);

    static const int codes[] = {
        [HTTP_OK] = 0, [HTTP_E_URL] = 3, [HTTP_E_SCHEME] = 1, [HTTP_E_RESOLVE] = 6,
        [HTTP_E_CONNECT] = 7, [HTTP_E_TIMEOUT] = 28, [HTTP_E_PROTOCOL] = 8,
        [HTTP_E_REDIRECTS] = 47, [HTTP_E_WRITE] = 23, [HTTP_E_NETWORK] = 56,
        [HTTP_E_TLS] = 35,
    };
    if (e == HTTP_E_WRITE && j.write_errno) {
        if (errors) fprintf(stderr, "curl: (23) %s: %s\n", out ? out : "stdout", strerror(j.write_errno));
        return 23;
    }
    if (e != HTTP_OK) {
        int code = codes[e];
        if (e == HTTP_E_TLS && strstr(err, "not trusted")) code = 60;  /* curl's own split */
        if (errors) fprintf(stderr, "curl: (%d) %s\n", code, err);
        return code;
    }
    if (wfmt) write_out(wfmt, &rs, j.got);
    if (j.failed_http) {
        if (errors) fprintf(stderr, "curl: (22) The requested URL returned error: %d\n", rs.status);
        return 22;
    }
    return 0;
}
