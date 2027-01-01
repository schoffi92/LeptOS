/*
 * httpc - a small HTTP/1.1 client (see httpc.h).
 *
 * An HTTP exchange is text, then bytes:
 *
 *   GET /path HTTP/1.1            the request line
 *   Host: example.com             headers, one per line, CR LF each
 *   Connection: close
 *                                 an empty line: the end of the headers
 *
 *   HTTP/1.1 200 OK               the status line
 *   Content-Length: 1256          headers
 *
 *   <1256 bytes of body>
 *
 * How long the body is, the response says in one of three ways:
 *   Content-Length: N          exactly N bytes
 *   Transfer-Encoding: chunked pieces, each "<size in hex>\r\n<data>\r\n",
 *                              ending with a piece of size 0
 *   neither                    until the server closes the connection
 * (and a HEAD request, or the statuses 1xx, 204 and 304, have none).
 *
 * https:// is the same exchange inside a TLS connection (lib/tls.c): the
 * server proves with its certificate that it is who the URL names, and
 * nobody in between can read or change what is said.
 *
 * A redirect (301, 302, 303, 307, 308) names the new place in Location,
 * maybe relative to the old URL. 303 -- and, as browsers do, 301 and 302
 * after a POST -- turn the next request into a GET without a body.
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <sys/time.h>
#include <netdb.h>
#include <sys/socket.h>
#include <netinet/in.h>

#include "httpc.h"
#include "tls.h"

#define HEAD_MAX 16384                  /* the most header bytes we take */

/* ---- URLs ---------------------------------------------------------------- */

int http_url_is_https(const char *url)
{
    return !strncasecmp(url, "https://", 8);
}

/* Where "://" begins, if the URL starts with a scheme; NULL: it does not
   ("example.com/?to=http://x"). */
static const char *after_scheme(const char *url)
{
    size_t n = strspn(url, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+-.");
    return n && !strncmp(url + n, "://", 3) ? url + n : NULL;
}

int http_parse_url(const char *url, char *host, size_t hostlen, unsigned *port,
                   char *path, size_t pathlen)
{
    /* No spaces or control characters: they would end up inside the
       request line, and a CR LF there could add headers of the URL
       writer's choosing ("CRLF injection"). As curl, refuse them. */
    for (const char *q = url; *q; q++)
        if ((unsigned char)*q <= ' ' || *q == 0x7F)
            return HTTP_E_URL;
    const char *p = after_scheme(url);
    int secure = 0;
    if (p) {
        size_t n = (size_t)(p - url);
        if (n == 5 && !strncasecmp(url, "https", 5)) secure = 1;
        else if (n != 4 || strncasecmp(url, "http", 4)) return HTTP_E_SCHEME;
        p += 3;
    } else {
        p = url;                        /* "example.com/x": http:// is meant */
    }
    const char *end = p + strcspn(p, "/?#");
    const char *at = memchr(p, '@', (size_t)(end - p));
    if (at) p = at + 1;                 /* user:password@ -- not supported, skipped */
    const char *colon = memchr(p, ':', (size_t)(end - p));
    const char *hend = colon ? colon : end;
    if (hend == p || (size_t)(hend - p) >= hostlen) return HTTP_E_URL;
    memcpy(host, p, (size_t)(hend - p));
    host[hend - p] = 0;
    *port = secure ? 443 : 80;
    if (colon) {
        char *e;
        long v = strtol(colon + 1, &e, 10);
        if (e != end || v <= 0 || v > 65535) return HTTP_E_URL;
        *port = (unsigned)v;
    }
    const char *rest = *end == '#' ? "" : end;
    size_t rl = strcspn(rest, "#");     /* the fragment never goes to the server */
    if (rl + 2 > pathlen) return HTTP_E_URL;
    if (*rest != '/') path[0] = '/', path[1] = 0, memcpy(path + 1, rest, rl), path[rl + 1] = 0;
    else memcpy(path, rest, rl), path[rl] = 0;
    return HTTP_OK;
}

/* A Location (absolute, "//host/x", "/x" or "x") against the URL it came
   from. 0, or -1 if the result does not fit (it is not used then). */
static int resolve_location(const char *base, const char *loc, char *out, size_t outlen)
{
    int n;
    const char *scheme_end = after_scheme(base);
    size_t slen = scheme_end ? (size_t)(scheme_end - base) : 4;
    const char *scheme = scheme_end ? base : "http";
    const char *authority = scheme_end ? scheme_end + 3 : base;
    size_t alen = strcspn(authority, "/?#");
    if (after_scheme(loc)) {
        n = snprintf(out, outlen, "%s", loc);
    } else if (loc[0] == '/' && loc[1] == '/') {
        n = snprintf(out, outlen, "%.*s:%s", (int)slen, scheme, loc);
    } else if (loc[0] == '/') {
        n = snprintf(out, outlen, "%.*s://%.*s%s", (int)slen, scheme, (int)alen, authority, loc);
    } else {
        /* Relative: replace what follows the last '/' of the base's path. */
        const char *path = authority + alen;
        size_t keep = strcspn(path, "?#");
        while (keep && path[keep - 1] != '/') keep--;
        n = snprintf(out, outlen, "%.*s://%.*s%s%.*s%s", (int)slen, scheme, (int)alen, authority,
                     keep ? "" : "/", (int)keep, path, loc);
    }
    return n < 0 || (size_t)n >= outlen ? -1 : 0;
}

/* ---- one connection ------------------------------------------------------- */

struct conn {
    int fd;
    struct tls *tls;                    /* https; NULL for http */
    char buf[8192];                     /* read ahead */
    size_t pos, len;
};

static void conn_close(struct conn *c)
{
    tls_close(c->tls);                  /* (nothing for http) */
    close(c->fd);
    free(c);
}

static int fill(struct conn *c)         /* >0 bytes, 0 end, -1 error (errno) */
{
    ssize_t n = c->tls ? tls_read(c->tls, c->buf, sizeof c->buf)
                       : recv(c->fd, c->buf, sizeof c->buf, 0);
    if (n < 0) return -1;
    c->pos = 0;
    c->len = (size_t)n;
    return (int)n;
}

/* One line, without its CR LF. -1 error, 0 end before a line, 1 ok. */
static int read_line(struct conn *c, char *out, size_t cap)
{
    size_t n = 0;
    for (;;) {
        if (c->pos == c->len) {
            int r = fill(c);
            if (r <= 0) return r < 0 ? -1 : (n ? 1 : 0);
        }
        char ch = c->buf[c->pos++];
        if (ch == '\n') break;
        if (n + 1 < cap) out[n++] = ch;
    }
    if (n && out[n - 1] == '\r') n--;
    out[n] = 0;
    return 1;
}

static int send_all(struct conn *c, const void *p, size_t len)
{
    if (c->tls)
        return tls_write(c->tls, p, len) < 0 ? -1 : 0;
    const char *b = p;
    while (len) {
        ssize_t n = send(c->fd, b, len, 0);
        if (n <= 0) return -1;
        b += n;
        len -= (size_t)n;
    }
    return 0;
}

static int fail(char *err, size_t errlen, int code, const char *fmt, const char *arg)
{
    snprintf(err, errlen, fmt, arg);
    return code;
}

static int net_error(char *err, size_t errlen, const char *what)
{
    int timeout = errno == EAGAIN || errno == ETIMEDOUT;
    snprintf(err, errlen, "%s: %s", what, timeout ? "no answer in time" : strerror(errno));
    return timeout ? HTTP_E_TIMEOUT : HTTP_E_NETWORK;
}

static int body_none(int status, const char *method)
{
    return !strcmp(method, "HEAD") || (status >= 100 && status < 200) || status == 204 ||
           status == 304;
}

/* Deliver n body bytes to the sink, with progress. */
static int deliver(const struct http_callbacks *cb, const void *p, size_t n, long long *got,
                   long long total)
{
    if (!n) return 0;
    if (cb->body && cb->body(cb->ctx, p, n)) return -1;
    *got += (long long)n;
    if (cb->progress) cb->progress(cb->ctx, *got, total);
    return 0;
}

/* One request on a new connection. *redirect is set when the answer is a
   redirect that should be followed (rs->location holds the target). */
static int exchange(const struct http_request *rq, const char *method, const char *url,
                    const void *body, size_t body_len, struct http_response *rs, const struct http_callbacks *cb,
                    int *redirect, char *err, size_t errlen)
{
    char host[256], path[HTTP_URL_MAX];
    unsigned port;
    int e = http_parse_url(url, host, sizeof host, &port, path, sizeof path);
    if (e == HTTP_E_SCHEME)
        return fail(err, errlen, e, "%s: only http:// and https:// are supported", url);
    int secure = http_url_is_https(url);
    if (e)
        return fail(err, errlen, e, "%s: not a URL", url);

    struct addrinfo hints = { .ai_family = AF_INET, .ai_socktype = SOCK_STREAM }, *ai;
    char portstr[8];
    snprintf(portstr, sizeof portstr, "%u", port);
    int g = getaddrinfo(host, portstr, &hints, &ai);
    if (g) {
        snprintf(err, errlen, "%s: %s", host, g == EAI_NONAME ? "host not found" : gai_strerror(g));
        return g == EAI_AGAIN ? HTTP_E_TIMEOUT : HTTP_E_RESOLVE;
    }
    struct conn *c = malloc(sizeof *c);
    if (!c) {
        freeaddrinfo(ai);
        return fail(err, errlen, HTTP_E_NETWORK, "%s", "out of memory");
    }
    c->pos = c->len = 0;
    c->tls = NULL;
    c->fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
    int ok = c->fd >= 0 && connect(c->fd, ai->ai_addr, ai->ai_addrlen) == 0;
    freeaddrinfo(ai);
    if (!ok) {
        int code = errno == ETIMEDOUT ? HTTP_E_TIMEOUT : errno == ENETDOWN ? HTTP_E_NETWORK
                                                                            : HTTP_E_CONNECT;
        snprintf(err, errlen, "%s port %u: %s", host, port, strerror(errno));
        if (c->fd >= 0) close(c->fd);
        free(c);
        return code;
    }
    struct timeval tv = { rq->timeout_s > 0 ? rq->timeout_s : 30, 0 };
    setsockopt(c->fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);

    /* https: the TLS handshake, and the certificate check, before a word
       of HTTP. */
    if (secure) {
        c->tls = tls_connect_ex(c->fd, host, rq->insecure ? TLS_INSECURE : 0, err, errlen);
        if (!c->tls) {
            int code = errno == ETIMEDOUT ? HTTP_E_TIMEOUT : HTTP_E_TLS;
            close(c->fd);
            free(c);
            return code;
        }
        if (cb->tls) {
            char subject[256] = "";
            tls_peer_subject(c->tls, subject, sizeof subject);
            cb->tls(cb->ctx, tls_version(c->tls), tls_cipher(c->tls), subject);
        }
    }

    /* The request. */
    char *head = malloc(HEAD_MAX);
    if (!head) {
        conn_close(c);
        return fail(err, errlen, HTTP_E_NETWORK, "%s", "out of memory");
    }
    int n = snprintf(head, HEAD_MAX, "%s %s HTTP/1.1\r\nHost: %s", method, path, host);
    if (port != (secure ? 443u : 80u)) n += snprintf(head + n, HEAD_MAX - (size_t)n, ":%u", port);
    n += snprintf(head + n, HEAD_MAX - (size_t)n, "\r\nUser-Agent: %s\r\nAccept: */*\r\n",
                  rq->user_agent ? rq->user_agent : "LeptOS-httpc/1.0");
    int has_ctype = 0;
    for (const char *const *h = rq->headers; h && *h && n < HEAD_MAX - 256; h++) {
        if (!strncasecmp(*h, "Content-Type:", 13)) has_ctype = 1;
        n += snprintf(head + n, HEAD_MAX - (size_t)n, "%s\r\n", *h);
    }
    if (body) {
        if (!has_ctype)
            n += snprintf(head + n, HEAD_MAX - (size_t)n,
                          "Content-Type: application/x-www-form-urlencoded\r\n");
        n += snprintf(head + n, HEAD_MAX - (size_t)n, "Content-Length: %lu\r\n",
                      (unsigned long)body_len);
    }
    n += snprintf(head + n, HEAD_MAX - (size_t)n, "Connection: close\r\n\r\n");
    if (n >= HEAD_MAX) {
        conn_close(c); free(head);
        return fail(err, errlen, HTTP_E_URL, "%s", "the request is too long");
    }
    if (cb->sent) cb->sent(cb->ctx, head, (size_t)n);
    if (send_all(c, head, (size_t)n) < 0 || (body && send_all(c, body, body_len) < 0)) {
        int code = net_error(err, errlen, "sending the request");
        conn_close(c); free(head);
        return code;
    }

    /* The answer's head: the status line and headers. 1xx answers
       (100 Continue) are only "wait": skip them. */
    char line[HTTP_URL_MAX + 256];
    size_t hlen;
    int chunked, keep_going, too_long;
    do {
        memset(rs->reason, 0, sizeof rs->reason);
        rs->content_length = -1;
        rs->content_type[0] = 0;
        rs->location[0] = 0;
        chunked = too_long = 0;
        hlen = 0;
        int r = read_line(c, line, sizeof line);
        if (r <= 0) {
            int code = r < 0 ? net_error(err, errlen, "reading the answer")
                             : fail(err, errlen, HTTP_E_PROTOCOL, "%s", "the server closed the connection without answering");
            conn_close(c); free(head);
            return code;
        }
        int major = 0, minor = 0, status = 0, used = 0;
        if (sscanf(line, "HTTP/%d.%d %d%n", &major, &minor, &status, &used) < 3 || status < 100 ||
            status > 999) {
            snprintf(err, errlen, "not an HTTP answer: \"%.60s\"", line);
            conn_close(c); free(head);
            return HTTP_E_PROTOCOL;
        }
        rs->status = status;
        const char *reason = line + used;
        while (*reason == ' ') reason++;
        snprintf(rs->reason, sizeof rs->reason, "%s", reason);
        hlen = (size_t)snprintf(head, HEAD_MAX, "%s\r\n", line);
        for (;;) {
            r = read_line(c, line, sizeof line);
            if (r <= 0) {
                int code = r < 0 ? net_error(err, errlen, "reading the headers")
                                 : fail(err, errlen, HTTP_E_PROTOCOL, "%s", "the headers were cut off");
                conn_close(c); free(head);
                return code;
            }
            if (!line[0]) break;
            if (hlen + strlen(line) + 3 < HEAD_MAX)
                hlen += (size_t)snprintf(head + hlen, HEAD_MAX - hlen, "%s\r\n", line);
            char *colon = strchr(line, ':');
            if (!colon) continue;
            *colon = 0;
            char *v = colon + 1;
            while (*v == ' ' || *v == '\t') v++;
            if (!strcasecmp(line, "Content-Length")) rs->content_length = strtoll(v, NULL, 10);
            else if (!strcasecmp(line, "Content-Type")) snprintf(rs->content_type, sizeof rs->content_type, "%s", v);
            else if (!strcasecmp(line, "Location"))
                too_long = snprintf(rs->location, sizeof rs->location, "%s", v) >= (int)sizeof rs->location;
            else if (!strcasecmp(line, "Transfer-Encoding") && strstr(v, "chunked")) chunked = 1;
        }
        hlen += (size_t)snprintf(head + hlen, HEAD_MAX - hlen, "\r\n");
        if (cb->head) cb->head(cb->ctx, head, hlen);
        keep_going = rs->status >= 100 && rs->status < 200;
    } while (keep_going);
    free(head);

    int s = rs->status;
    *redirect = rs->location[0] && rq->follow &&
                (s == 301 || s == 302 || s == 303 || s == 307 || s == 308);
    if (*redirect && too_long) {
        conn_close(c);
        return fail(err, errlen, HTTP_E_URL, "%s", "a redirect to a URL that is too long");
    }
    if (*redirect || body_none(s, method)) {   /* the body of a redirect: not wanted */
        conn_close(c);
        return HTTP_OK;
    }
    if (cb->start && cb->start(cb->ctx, rs)) {
        conn_close(c);
        return HTTP_OK;
    }

    /* The body. */
    long long got = 0, total = chunked ? -1 : rs->content_length;
    int result = HTTP_OK;
    if (cb->progress) cb->progress(cb->ctx, 0, total);
    if (chunked) {
        for (;;) {
            int r = read_line(c, line, sizeof line);
            if (r <= 0) { result = r < 0 ? net_error(err, errlen, "reading the body")
                                         : fail(err, errlen, HTTP_E_PROTOCOL, "%s", "the body was cut off"); break; }
            char *e;
            unsigned long long size = strtoull(line, &e, 16);  /* ";extensions" may follow */
            if (e == line) { result = fail(err, errlen, HTTP_E_PROTOCOL, "%s", "a broken chunk"); break; }
            if (!size) {                                        /* the last; trailers follow */
                while (read_line(c, line, sizeof line) > 0 && line[0]) {}
                break;
            }
            while (size) {
                if (c->pos == c->len) {
                    int f = fill(c);
                    if (f <= 0) { result = f < 0 ? net_error(err, errlen, "reading the body")
                                                 : fail(err, errlen, HTTP_E_PROTOCOL, "%s", "the body was cut off"); goto done; }
                }
                size_t k = c->len - c->pos < size ? c->len - c->pos : (size_t)size;
                if (deliver(cb, c->buf + c->pos, k, &got, total)) {
                    result = fail(err, errlen, HTTP_E_WRITE, "%s", "could not write the data"); goto done;
                }
                c->pos += k;
                size -= k;
            }
            read_line(c, line, sizeof line);                    /* the CR LF after the data */
        }
    } else {
        for (;;) {
            if (total >= 0 && got >= total) break;
            if (c->pos == c->len) {
                int f = fill(c);
                if (f < 0) { result = net_error(err, errlen, "reading the body"); break; }
                if (f == 0) {
                    if (total >= 0) result = fail(err, errlen, HTTP_E_PROTOCOL, "%s", "the body was cut off");
                    break;
                }
            }
            size_t k = c->len - c->pos;
            if (total >= 0 && (long long)k > total - got) k = (size_t)(total - got);
            if (deliver(cb, c->buf + c->pos, k, &got, total)) {
                result = fail(err, errlen, HTTP_E_WRITE, "%s", "could not write the data"); break;
            }
            c->pos += k;
        }
    }
done:
    conn_close(c);
    return result;
}

int http_fetch(const struct http_request *rq, struct http_response *rs,
               const struct http_callbacks *cb, char *err, size_t errlen)
{
    static const struct http_callbacks none;
    if (!cb) cb = &none;
    memset(rs, 0, sizeof *rs);
    err[0] = 0;
    const char *method = rq->method ? rq->method : rq->body ? "POST" : "GET";
    const void *body = rq->body;
    size_t body_len = rq->body_len;
    int max = rq->max_redirects > 0 ? rq->max_redirects : 20;
    char url[HTTP_URL_MAX];
    if (snprintf(url, sizeof url, "%s", rq->url) >= (int)sizeof url)
        return fail(err, errlen, HTTP_E_URL, "%s", "the URL is too long");
    for (int hop = 0;; hop++) {
        int redirect = 0;
        snprintf(rs->url, sizeof rs->url, "%s", url);
        int e = exchange(rq, method, url, body, body_len, rs, cb, &redirect, err, errlen);
        if (e || !redirect)
            return e;
        if (hop == max)
            return fail(err, errlen, HTTP_E_REDIRECTS, "%s", "too many redirects");
        char next[HTTP_URL_MAX];
        if (resolve_location(url, rs->location, next, sizeof next) < 0)
            return fail(err, errlen, HTTP_E_URL, "%s", "a redirect to a URL that is too long");
        snprintf(url, sizeof url, "%s", next);
        rs->redirects = hop + 1;
        int s = rs->status;
        if (s == 303 || ((s == 301 || s == 302) && !strcmp(method, "POST"))) {
            method = "GET";             /* the new place is to be fetched, not posted to */
            body = NULL;
            body_len = 0;
        }
    }
}
