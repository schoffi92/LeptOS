/*
 * libgit2's TLS, through lib/tls.c.
 *
 * libgit2 talks to the network through "streams": an object with connect,
 * read, write and close. It has its own for plain sockets; for TLS it
 * would use OpenSSL or an older Mbed TLS, but a program may register its
 * own (git_stream_register), and this file does: a socket plus lib/tls.c,
 * which checks the certificate against /etc/ssl/certs like curl and wget.
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <netdb.h>
#include <sys/socket.h>
#include <sys/time.h>

#include <git2/sys/stream.h>

#include "git.h"
#include "tls.h"

struct tls_stream {
    git_stream parent;          /* first: libgit2 sees only this part */
    char *host, *port;
    int fd;
    struct tls *tls;
};

static int insecure;            /* GIT_SSL_NO_VERIFY */

static int ts_connect(git_stream *s)
{
    struct tls_stream *st = (struct tls_stream *)s;
    struct addrinfo hints = { .ai_family = AF_UNSPEC, .ai_socktype = SOCK_STREAM }, *res, *p;
    int e = getaddrinfo(st->host, st->port, &hints, &res);
    if (e) {
        git_error_set(GIT_ERROR_NET, "cannot resolve %s: %s", st->host, gai_strerror(e));
        return -1;
    }
    int fd = -1;
    for (p = res; p; p = p->ai_next) {          /* each address in turn */
        fd = socket(p->ai_family, p->ai_socktype, p->ai_protocol);
        if (fd >= 0 && connect(fd, p->ai_addr, p->ai_addrlen) == 0) break;
        if (fd >= 0) close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    if (fd < 0) {
        git_error_set(GIT_ERROR_NET, "cannot connect to %s port %s: %s", st->host, st->port,
                      strerror(errno));
        return -1;
    }
    /* libgit2's timeout (ms, 0 = none); without one a dead server would
       hang the command for ever, so two minutes. */
    int ms = s->timeout > 0 ? s->timeout : 120000;
    struct timeval tv = { ms / 1000, (ms % 1000) * 1000 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);

    char err[256];
    st->tls = tls_connect_ex(fd, st->host, insecure ? TLS_INSECURE : 0, err, sizeof err);
    if (!st->tls) {
        close(fd);
        /* GIT_ECERTIFICATE lets libgit2 say "certificate" in its error;
           there is no callback to overrule it here. */
        git_error_set(GIT_ERROR_SSL, "%s", err);
        return strstr(err, "not trusted") ? GIT_ECERTIFICATE : -1;
    }
    st->fd = fd;
    return 0;
}

static int ts_certificate(git_cert **out, git_stream *s)
{
    (void)out;
    (void)s;
    git_error_set(GIT_ERROR_SSL, "the server's certificate is not available to callbacks");
    return -1;
}

static ssize_t ts_read(git_stream *s, void *buf, size_t len)
{
    struct tls_stream *st = (struct tls_stream *)s;
    ssize_t n = tls_read(st->tls, buf, len);
    if (n < 0) {
        git_error_set(GIT_ERROR_NET, "reading from %s: %s", st->host,
                      errno == EAGAIN ? "timed out" : strerror(errno));
        return -1;
    }
    return n;
}

static ssize_t ts_write(git_stream *s, const char *buf, size_t len, int flags)
{
    struct tls_stream *st = (struct tls_stream *)s;
    (void)flags;
    if (tls_write(st->tls, buf, len) < 0) {
        git_error_set(GIT_ERROR_NET, "writing to %s: %s", st->host, strerror(errno));
        return -1;
    }
    return (ssize_t)len;
}

static int ts_close(git_stream *s)
{
    struct tls_stream *st = (struct tls_stream *)s;
    if (st->tls) tls_close(st->tls);
    if (st->fd >= 0) close(st->fd);
    st->tls = NULL;
    st->fd = -1;
    return 0;
}

static void ts_free(git_stream *s)
{
    struct tls_stream *st = (struct tls_stream *)s;
    ts_close(s);
    free(st->host);
    free(st->port);
    free(st);
}

static int ts_init(git_stream **out, const char *host, const char *port)
{
    struct tls_stream *st = calloc(1, sizeof *st);
    if (!st) return -1;
    st->parent.version = GIT_STREAM_VERSION;
    st->parent.encrypted = 1;
    st->parent.connect = ts_connect;
    st->parent.certificate = ts_certificate;
    st->parent.read = ts_read;
    st->parent.write = ts_write;
    st->parent.close = ts_close;
    st->parent.free = ts_free;
    st->host = strdup(host);
    st->port = strdup(port);
    st->fd = -1;
    *out = &st->parent;
    return 0;
}

/* TLS over another stream: only for proxies, which we do not support. */
static int ts_wrap(git_stream **out, git_stream *in, const char *host)
{
    (void)out;
    (void)in;
    (void)host;
    git_error_set(GIT_ERROR_SSL, "TLS through a proxy is not supported");
    return -1;
}

int git_tls_register(void)
{
    const char *nv = getenv("GIT_SSL_NO_VERIFY");
    insecure = nv && *nv && strcmp(nv, "0") && strcmp(nv, "false");
    git_stream_registration reg = { .version = GIT_STREAM_VERSION, .init = ts_init, .wrap = ts_wrap };
    return git_stream_register(GIT_STREAM_TLS, &reg);
}
