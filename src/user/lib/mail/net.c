/*
 * net.c - a connection to a server: TCP, with TLS from the start or later,
 * read by lines.
 */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include "mail_in.h"
#include "tls.h"

#define SILENCE 60                      /* seconds without an answer */

struct net {
    int fd;
    struct tls *tls;
    char in[16384];                     /* a whole TLS record: none is left waiting out of poll's sight */
    size_t at, n;
    volatile int woken;
};

int mail_host_local(const char *h)
{
    struct in_addr a;                   /* (a name may begin with 127. too, and be anywhere) */
    return !strcasecmp(h, "localhost") || !strcmp(h, "::1") || (inet_pton(AF_INET, h, &a) == 1 && ntohl(a.s_addr) >> 24 == 127);
}

static void patience(int fd, int seconds)
{
    struct timeval t = { seconds, 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &t, sizeof t);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &t, sizeof t);
}
void net_patience(struct net *c, int seconds) { patience(c->fd, seconds); }
void net_abort(struct net *c)
{
    c->woken = 1;
    shutdown(c->fd, SHUT_RDWR);
}

struct net *net_open(const MailServer *s, int tls_now, char *why, size_t nwhy)
{
    struct addrinfo hints = { .ai_family = AF_UNSPEC, .ai_socktype = SOCK_STREAM }, *list = NULL;
    char port[12];
    int fd = -1;
    snprintf(port, sizeof port, "%d", s->port);
    if (getaddrinfo(s->host, port, &hints, &list) != 0 || !list) {
        snprintf(why, nwhy, "the server %.100s was not found", s->host);
        return NULL;
    }
    int e = 0;
    for (struct addrinfo *a = list; a && fd < 0; a = a->ai_next) {
        fd = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
        if (fd < 0) {
            e = errno;
            continue;
        }
        fcntl(fd, F_SETFD, FD_CLOEXEC); /* not for the browser or whatever is started meanwhile */
        patience(fd, SILENCE);
        if (connect(fd, a->ai_addr, a->ai_addrlen) != 0) {
            e = errno;
            close(fd);
            fd = -1;
        }
    }
    freeaddrinfo(list);
    if (fd < 0) {
        snprintf(why, nwhy, "no connection to %.100s: %s", s->host, strerror(e));
        return NULL;
    }
    struct net *c = calloc(1, sizeof *c);
    if (!c) {
        close(fd);
        snprintf(why, nwhy, "out of memory");
        return NULL;
    }
    c->fd = fd;
    if (tls_now && net_tls(c, s->host, why, nwhy) != 0) {
        net_close(c);
        return NULL;
    }
    return c;
}

int net_tls(struct net *c, const char *host, char *why, size_t n)
{
    char err[160] = "";
    if (c->at < c->n) {                 /* said before the encryption: somebody between us may have */
        snprintf(why, n, "the server spoke before the encryption began");
        return -1;
    }
    c->tls = tls_connect(c->fd, host, err, sizeof err);
    if (!c->tls)
        snprintf(why, n, "no safe connection to %.100s: %s", host, err);
    return c->tls ? 0 : -1;
}

void net_close(struct net *c)
{
    if (!c)
        return;
    if (c->tls) tls_close(c->tls);
    close(c->fd);
    memset(c, 0, sizeof *c);
    free(c);
}

int net_write(struct net *c, const char *s, size_t n)
{
    while (n) {
        size_t k = n > 16384 ? 16384 : n;
        ssize_t r = c->tls ? tls_write(c->tls, s, k) : send(c->fd, s, k, MSG_NOSIGNAL);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            return -1;
        s += r;
        n -= (size_t)r;
    }
    return 0;
}

static int more(struct net *c)
{
    ssize_t r;
    do
        r = c->tls ? tls_read(c->tls, c->in, sizeof c->in) : recv(c->fd, c->in, sizeof c->in, 0);
    while (r < 0 && errno == EINTR);
    c->at = 0;
    c->n = r > 0 ? (size_t)r : 0;
    return r > 0 ? 0 : -1;
}

long net_line(struct net *c, struct buf *out)
{
    size_t from = out->n;
    for (;;) {
        if (c->at == c->n && more(c) != 0)
            return -1;
        char *a = c->in + c->at, *e = memchr(a, '\n', c->n - c->at);
        size_t n = e ? (size_t)(e - a) : c->n - c->at;
        put(out, a, n);
        c->at += n + (e != NULL);
        if (out->failed || out->n - from > 16u << 20)
            return -2;
        if (e) {
            if (out->n > from && out->s[out->n - 1] == '\r') out->s[--out->n] = '\0';
            return (long)(out->n - from);
        }
    }
}

int net_read(struct net *c, char *to, size_t n)
{
    while (n) {
        if (c->at == c->n && more(c) != 0)
            return -1;
        size_t k = c->n - c->at < n ? c->n - c->at : n;
        memcpy(to, c->in + c->at, k);
        c->at += k;
        to += k;
        n -= k;
    }
    return 0;
}

int net_wait(struct net *c, int ms, int wake)
{
    if (wake) {
        c->woken = 1;
        return 0;
    }
    while (c->at == c->n) {
        struct pollfd p = { .fd = c->fd, .events = POLLIN };
        if (c->woken) {
            c->woken = 0;
            return 2;
        }
        if (ms <= 0)
            return 0;
        int t = ms > 300 ? 300 : ms, r = poll(&p, 1, t);
        if (r > 0)
            return 1;
        if (r < 0 && errno != EINTR)
            return -1;
        ms -= t;
    }
    return 1;
}
