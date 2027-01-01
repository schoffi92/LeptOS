/*
 * BSD sockets for POSIX programs, on top of netd (<rat/net.h>).
 *
 * A socket is a file descriptor whose "open file description" points to a
 * struct posix_sock here. Each call turns into one or more calls to netd:
 *
 *   socket            nothing yet (netd hears of it at bind/connect/listen)
 *   bind              NET_TCP_BIND, NET_UDP_OPEN: the port is ours from there
 *   connect           NET_TCP_CONNECT; for UDP only remembers the peer
 *   listen, accept    NET_TCP_LISTEN, NET_TCP_ACCEPT
 *   send, write       NET_TCP_SEND in pieces of NET_DATA_MAX / NET_UDP_SEND
 *   recv, read        NET_TCP_RECV / NET_UDP_RECV
 *   poll, select      NET_POLL
 *
 * Addresses cross here: POSIX keeps ports and addresses in network byte
 * order (struct sockaddr_in), netd in host order.
 *
 * Limits: IPv4 only; connect always waits for the handshake, even on a
 * non-blocking socket (it then returns 0 -- allowed, and what callers that
 * expect EINPROGRESS handle too); SO_SNDTIMEO works for send and sendto,
 * not for write.
 */

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/select.h>
#include <sys/time.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <ifaddrs.h>
#include <net/if.h>

#include <rat/net.h>
#include "callbufs.h"
#include "rat.h"
#include "posix.h"

struct posix_sock {
    int type;                   /* SOCK_STREAM, SOCK_DGRAM */
    int open;                   /* netd has a handle for it */
    uint32_t handle;
    int listening, connected;
    int nonblock;
    uint32_t rcvtimeo_ms, sndtimeo_ms;
    uint32_t lip;               /* bound address and port, host order */
    uint16_t lport;
    uint32_t rip;               /* the peer, host order */
    uint16_t rport;
    int shut_rd, shut_wr, eof;
    int error;                  /* SO_ERROR: an errno, cleared when read */
    uint32_t peek_len, peek_off;    /* data a MSG_PEEK fetched, not yet taken */
    uint8_t *peek;
};

/* ---- calls to netd ------------------------------------------------------- */

static int64_t net_srv = -1;
/* Each thread's own, and a signal handler's (lib/callbufs.h). */
struct net_buffers {
    union {
        struct net_request q;
        uint8_t bytes[sizeof(struct net_request) + NET_DATA_MAX];
    } rq_;
    union {
        struct net_reply a;
        uint8_t bytes[sizeof(struct net_reply) + NET_DATA_MAX];
    } rp_;
};
CALL_BUFFERS(buffers, struct net_buffers)
#define rq (buffers()->rq_)
#define rp (buffers()->rp_)

static void begin(uint32_t op, uint32_t handle)
{
    memset(&rq.q, 0, sizeof rq.q);
    rq.q.op = op;
    rq.q.handle = handle;
    memset(&rp.a, 0, sizeof rp.a);      /* a call that fails leaves no old answer to be read */
}

/* The call in rq (with `extra` bytes of data[]) -> its status, or the call
   error (RAT_ENOENT when netd does not run). */
static int64_t net_call(uint32_t extra)
{
    if (net_srv < 0) {
        net_srv = sys_lookup(NET_NAME);
        if (net_srv < 0)
            return RAT_ENOENT;
    }
    int64_t r;
    do {
        r = sys_call((uint64_t)net_srv, &rq, sizeof rq.q + extra, &rp, sizeof rp);
        if (r >= 0 && rp.a.status == RAT_EINTR) {   /* netd held it when the signal came */
            if (rp.a.len)
                break;                  /* a send, its data taken: tcp_send goes on */
            r = RAT_EINTR;
        }
        /* As many threads as netd can remember wait there: a moment. */
        while (r >= 0 && rp.a.status == RAT_EFULL && rq.q.op != NET_POLL) {
            sys_sleep(5);
            r = sys_call((uint64_t)net_srv, &rq, sizeof rq.q + extra, &rp, sizeof rp);
        }
    } while (rq.q.op == NET_TCP_CLOSE || rq.q.op == NET_UDP_CLOSE ? r == RAT_EINTR
             : rq.q.op != NET_POLL && rat_restartable(r));  /* poll never restarts */
    if (r == RAT_EINTR)
        return r;                       /* the server is fine: a signal came */
    if (r < 0) {
        net_srv = -1;
        return r;
    }
    return rp.a.status;
}

static int fail_net(int64_t e)
{
    errno = e == RAT_ENOENT ? ENETDOWN
          : e == RAT_EAGAIN ? EAGAIN
          : e == RAT_ETIMEOUT ? EAGAIN      /* a receive timeout is EAGAIN in POSIX */
          : posix_errno(e);
    return -1;
}

/* ---- addresses ------------------------------------------------------------ */

static int get_addr(const struct sockaddr *a, socklen_t len, uint32_t *ip, uint16_t *port)
{
    if (!a || len < sizeof(struct sockaddr_in)) {
        errno = EINVAL;
        return -1;
    }
    if (a->sa_family != AF_INET) {
        errno = EAFNOSUPPORT;
        return -1;
    }
    const struct sockaddr_in *in = (const struct sockaddr_in *)a;
    *ip = ntohl(in->sin_addr.s_addr);
    *port = ntohs(in->sin_port);
    return 0;
}

static void put_addr(struct sockaddr *a, socklen_t *len, uint32_t ip, uint16_t port)
{
    if (!a || !len)
        return;
    struct sockaddr_in in;
    memset(&in, 0, sizeof in);
    in.sin_family = AF_INET;
    in.sin_port = htons(port);
    in.sin_addr.s_addr = htonl(ip);
    socklen_t n = *len < sizeof in ? *len : (socklen_t)sizeof in;
    memcpy(a, &in, n);
    *len = sizeof in;
}

static struct posix_sock *sock_of(int fd)
{
    return posix_fd_sock(fd);           /* sets errno when it is not one */
}

/* ---- creating -------------------------------------------------------------- */

int socket(int domain, int type, int protocol)
{
    int kind = type & ~(SOCK_NONBLOCK | SOCK_CLOEXEC);
    if (domain != AF_INET) {
        errno = EAFNOSUPPORT;
        return -1;
    }
    if ((kind != SOCK_STREAM && kind != SOCK_DGRAM) ||
        (protocol && protocol != (kind == SOCK_STREAM ? IPPROTO_TCP : IPPROTO_UDP))) {
        errno = EPROTONOSUPPORT;
        return -1;
    }
    struct posix_sock *s = calloc(1, sizeof *s);
    if (!s) {
        errno = ENOMEM;
        return -1;
    }
    s->type = kind;
    s->nonblock = (type & SOCK_NONBLOCK) != 0;
    int fd = posix_fd_new_socket(s);
    if (fd < 0)
        free(s);
    return fd;
}

/* A UDP socket gets its netd handle (and port) on first need. */
static int udp_open(struct posix_sock *s, uint16_t port)
{
    if (s->open)
        return 0;
    begin(NET_UDP_OPEN, 0);
    rq.q.ip = s->lip;
    rq.q.port = port;
    int64_t r = net_call(0);
    if (r < 0)
        return fail_net(r);
    s->open = 1;
    s->handle = rp.a.handle;
    s->lport = rp.a.local_port;
    return 0;
}

int bind(int fd, const struct sockaddr *addr, socklen_t len)
{
    struct posix_sock *s = sock_of(fd);
    uint32_t ip;
    uint16_t port;
    if (!s || get_addr(addr, len, &ip, &port) < 0)
        return -1;
    if (s->open || s->lport) {
        errno = EINVAL;                 /* bound already */
        return -1;
    }
    s->lip = ip;
    if (s->type == SOCK_DGRAM) {
        int r = udp_open(s, port);
        if (r < 0)
            s->lip = 0;                 /* still unbound */
        return r;
    }
    begin(NET_TCP_BIND, 0);
    rq.q.ip = ip;
    rq.q.port = port;
    int64_t r = net_call(0);
    if (r < 0) {
        s->lip = 0;
        return fail_net(r);
    }
    s->open = 1;
    s->handle = rp.a.handle;
    s->lport = rp.a.local_port;
    return 0;
}

int listen(int fd, int backlog)
{
    struct posix_sock *s = sock_of(fd);
    if (!s)
        return -1;
    if (s->type != SOCK_STREAM || s->connected) {
        errno = EOPNOTSUPP;
        return -1;
    }
    if (s->listening)
        return 0;
    begin(NET_TCP_LISTEN, s->open ? s->handle : 0);     /* bound, or any port */
    rq.q.size = backlog < 1 ? 1 : (uint32_t)backlog;
    int64_t r = net_call(0);
    if (r < 0)
        return fail_net(r);
    s->open = 1;
    s->listening = 1;
    s->handle = rp.a.handle;
    s->lport = rp.a.local_port;
    return 0;
}

int accept4(int fd, struct sockaddr *addr, socklen_t *len, int flags)
{
    struct posix_sock *s = sock_of(fd);
    if (!s)
        return -1;
    if (!s->listening) {
        errno = EINVAL;
        return -1;
    }
    struct posix_sock *n = calloc(1, sizeof *n);
    if (!n) {
        errno = ENOMEM;
        return -1;
    }
    begin(NET_TCP_ACCEPT, s->handle);
    rq.q.flags = s->nonblock ? NET_NOWAIT : 0;
    int64_t r = net_call(0);
    if (r < 0) {
        free(n);
        return fail_net(r);
    }
    n->type = SOCK_STREAM;
    n->open = n->connected = 1;
    n->handle = rp.a.handle;
    n->lip = s->lip;
    n->lport = rp.a.local_port;
    n->rip = rp.a.ip;
    n->rport = rp.a.port;
    n->nonblock = (flags & SOCK_NONBLOCK) != 0;
    int nfd = posix_fd_new_socket(n);
    if (nfd < 0) {
        begin(NET_TCP_CLOSE, n->handle);
        net_call(0);
        free(n);
        return -1;
    }
    put_addr(addr, len, n->rip, n->rport);
    return nfd;
}

int accept(int fd, struct sockaddr *addr, socklen_t *len)
{
    return accept4(fd, addr, len, 0);
}

int connect(int fd, const struct sockaddr *addr, socklen_t len)
{
    struct posix_sock *s = sock_of(fd);
    uint32_t ip;
    uint16_t port;
    if (!s || get_addr(addr, len, &ip, &port) < 0)
        return -1;
    if (s->type == SOCK_DGRAM) {        /* UDP: only where send() goes */
        if (udp_open(s, s->lport) < 0)
            return -1;
        s->rip = ip;
        s->rport = port;
        s->connected = 1;
        return 0;
    }
    if (s->connected || s->listening) {
        errno = EISCONN;
        return -1;
    }
    if (ip == INADDR_ANY)
        ip = INADDR_LOOPBACK;           /* as other systems do */
    begin(NET_TCP_CONNECT, s->open ? s->handle : 0);    /* from the bound port, or any */
    rq.q.ip = ip;
    rq.q.port = port;
    int64_t r = net_call(0);
    if (r < 0) {
        s->error = r == RAT_ENOENT ? ENETDOWN : r == RAT_EAGAIN ? ENETUNREACH : posix_errno(r);
        if (s->open) {                  /* the bound port goes with it */
            begin(NET_TCP_CLOSE, s->handle);
            net_call(0);
            s->open = 0;
            s->lport = 0;
            s->lip = 0;
        }
        errno = s->error;
        return -1;
    }
    s->open = s->connected = 1;
    s->handle = rp.a.handle;
    s->lport = rp.a.local_port;
    s->rip = ip;
    s->rport = port;
    return 0;
}

/* ---- sending ------------------------------------------------------------------ */

static ssize_t tcp_send(struct posix_sock *s, const uint8_t *buf, size_t len, int nowait)
{
    if (!s->connected) {
        errno = ENOTCONN;
        return -1;
    }
    if (s->shut_wr) {
        errno = EPIPE;
        return -1;
    }
    size_t done = 0;
    while (done < len) {
        uint32_t n = len - done < NET_DATA_MAX ? (uint32_t)(len - done) : NET_DATA_MAX;
        begin(NET_TCP_SEND, s->handle);
        rq.q.size = n;
        rq.q.flags = nowait ? NET_NOWAIT : 0;
        memcpy(rq.q.data, buf + done, n);
        int64_t r = net_call(n);
        if (r == RAT_EINTR && rp.a.status == RAT_EINTR && rp.a.len) {
            done += rp.a.len;                 /* a handler ran while we waited for room */
            if (rat_restartable(r)) continue;
            break;
        }
        if (r < 0) {
            if (done) break;
            return fail_net(r);
        }
        done += rp.a.len;
        if (nowait && rp.a.len < n) break;  /* what fitted (else: on with the rest) */
    }
    return (ssize_t)done;
}

/* With SO_SNDTIMEO: what fits at once, then waiting for room, each time at
   most so long. */
static ssize_t tcp_send_timed(int fd, struct posix_sock *s, const uint8_t *buf, size_t len)
{
    size_t done = 0;
    while (done < len) {
        ssize_t r = tcp_send(s, buf + done, len - done, 1);
        if (r > 0) {
            done += (size_t)r;
            continue;
        }
        if (r < 0 && errno != EAGAIN)
            return done ? (ssize_t)done : -1;
        struct pollfd p = { .fd = fd, .events = POLLOUT };
        int n = poll(&p, 1, s->sndtimeo_ms > INT32_MAX ? INT32_MAX : (int)s->sndtimeo_ms);
        if (n > 0)
            continue;
        if (n == 0)
            errno = EAGAIN;
        return done ? (ssize_t)done : -1;
    }
    return (ssize_t)done;
}

static ssize_t udp_send(struct posix_sock *s, const void *buf, size_t len, uint32_t ip, uint16_t port)
{
    if (len > NET_UDP_MAX) {
        errno = EMSGSIZE;
        return -1;
    }
    if (udp_open(s, s->lport) < 0)
        return -1;
    begin(NET_UDP_SEND, s->handle);
    rq.q.ip = ip;
    rq.q.port = port;
    rq.q.size = (uint32_t)len;
    memcpy(rq.q.data, buf, len);
    int64_t r = net_call((uint32_t)len);
    return r < 0 ? fail_net(r) : (ssize_t)len;
}

ssize_t sendto(int fd, const void *buf, size_t len, int flags, const struct sockaddr *to,
               socklen_t tolen)
{
    struct posix_sock *s = sock_of(fd);
    if (!s)
        return -1;
    int nowait = s->nonblock || (flags & MSG_DONTWAIT);
    if (s->type == SOCK_STREAM && s->sndtimeo_ms && !nowait)
        return tcp_send_timed(fd, s, buf, len);
    if (s->type == SOCK_STREAM)
        return tcp_send(s, buf, len, nowait);
    uint32_t ip = s->rip;
    uint16_t port = s->rport;
    if (to && get_addr(to, tolen, &ip, &port) < 0)
        return -1;
    if (!to && !s->connected) {
        errno = EDESTADDRREQ;
        return -1;
    }
    return udp_send(s, buf, len, ip, port);
}

/* SIGPIPE as write() sends it (posix/syscalls.c), unless MSG_NOSIGNAL. */
ssize_t send(int fd, const void *buf, size_t len, int flags)
{
    ssize_t r = sendto(fd, buf, len, flags, NULL, 0);
    if (r < 0 && errno == EPIPE && !(flags & MSG_NOSIGNAL)) {
        raise(SIGPIPE);
        errno = EPIPE;
    }
    return r;
}

ssize_t posix_sock_write(struct posix_sock *s, const void *buf, size_t len)
{
    if (s->type == SOCK_STREAM)
        return tcp_send(s, buf, len, s->nonblock);
    if (!s->connected) {
        errno = EDESTADDRREQ;
        return -1;
    }
    return udp_send(s, buf, len, s->rip, s->rport);
}

ssize_t sendmsg(int fd, const struct msghdr *m, int flags)
{
    uint8_t buf[NET_DATA_MAX];
    size_t len = 0;
    for (int i = 0; i < m->msg_iovlen; i++) {
        if (len + m->msg_iov[i].iov_len > sizeof buf) {
            errno = EMSGSIZE;
            return -1;
        }
        memcpy(buf + len, m->msg_iov[i].iov_base, m->msg_iov[i].iov_len);
        len += m->msg_iov[i].iov_len;
    }
    return sendto(fd, buf, len, flags, m->msg_name, m->msg_namelen);
}

/* ---- receiving ------------------------------------------------------------- */

/* One NET_TCP_RECV, into buf. 0 at the end; -1 with errno. */
static ssize_t tcp_fetch(struct posix_sock *s, uint8_t *buf, size_t len, int nowait)
{
    begin(NET_TCP_RECV, s->handle);
    rq.q.size = len < NET_DATA_MAX ? (uint32_t)len : NET_DATA_MAX;
    rq.q.timeout_ms = s->rcvtimeo_ms;
    rq.q.flags = nowait ? NET_NOWAIT : 0;
    int64_t r = net_call(0);
    if (r < 0)
        return fail_net(r);
    memcpy(buf, rp.a.data, rp.a.len);
    return (ssize_t)rp.a.len;
}

static ssize_t tcp_recv(struct posix_sock *s, uint8_t *buf, size_t len, int flags)
{
    if (!s->connected) {
        errno = ENOTCONN;
        return -1;
    }
    if (!len || s->shut_rd)
        return 0;
    int nowait = s->nonblock || (flags & MSG_DONTWAIT);
    if (flags & MSG_PEEK) {             /* look, and keep it for the next read */
        if (!s->peek_len && !s->eof) {
            if (!s->peek && !(s->peek = malloc(NET_DATA_MAX))) {
                errno = ENOMEM;
                return -1;
            }
            ssize_t n = tcp_fetch(s, s->peek, NET_DATA_MAX, nowait);
            if (n < 0) return -1;
            if (n == 0) s->eof = 1;
            s->peek_len = (uint32_t)n;
            s->peek_off = 0;
        }
        size_t n = len < s->peek_len ? len : s->peek_len;
        memcpy(buf, s->peek + s->peek_off, n);
        return (ssize_t)n;
    }
    size_t done = 0;
    if (s->peek_len) {                  /* what a peek fetched comes first */
        done = len < s->peek_len ? len : s->peek_len;
        memcpy(buf, s->peek + s->peek_off, done);
        s->peek_off += (uint32_t)done;
        s->peek_len -= (uint32_t)done;
        if (!(flags & MSG_WAITALL) || done == len)
            return (ssize_t)done;
    }
    if (s->eof)
        return (ssize_t)done;
    do {
        ssize_t n = tcp_fetch(s, buf + done, len - done, nowait && !done);
        if (n < 0)
            return done ? (ssize_t)done : -1;
        if (n == 0) {
            s->eof = 1;
            break;
        }
        done += (size_t)n;
    } while ((flags & MSG_WAITALL) && done < len);
    return (ssize_t)done;
}

static ssize_t udp_recv(struct posix_sock *s, void *buf, size_t len, int flags,
                        struct sockaddr *from, socklen_t *fromlen)
{
    if (!s->open) {                     /* nothing bound: nothing can arrive */
        if (udp_open(s, 0) < 0)
            return -1;
    }
    begin(NET_UDP_RECV, s->handle);
    rq.q.size = len < NET_UDP_MAX ? (uint32_t)len : NET_UDP_MAX;
    rq.q.timeout_ms = s->rcvtimeo_ms;
    rq.q.flags = (s->nonblock || (flags & MSG_DONTWAIT)) ? NET_NOWAIT : 0;
    int64_t r = net_call(0);
    if (r < 0)
        return fail_net(r);
    memcpy(buf, rp.a.data, rp.a.len);
    put_addr(from, fromlen, rp.a.ip, rp.a.port);
    return (ssize_t)rp.a.len;
}

ssize_t recvfrom(int fd, void *buf, size_t len, int flags, struct sockaddr *from,
                 socklen_t *fromlen)
{
    struct posix_sock *s = sock_of(fd);
    if (!s)
        return -1;
    if (s->type == SOCK_DGRAM)
        return udp_recv(s, buf, len, flags, from, fromlen);
    ssize_t n = tcp_recv(s, buf, len, flags);
    if (n >= 0)
        put_addr(from, fromlen, s->rip, s->rport);
    return n;
}

ssize_t recv(int fd, void *buf, size_t len, int flags)
{
    return recvfrom(fd, buf, len, flags, NULL, NULL);
}

ssize_t posix_sock_read(struct posix_sock *s, void *buf, size_t len)
{
    if (s->type == SOCK_DGRAM)
        return udp_recv(s, buf, len, 0, NULL, NULL);
    return tcp_recv(s, buf, len, 0);
}

ssize_t recvmsg(int fd, struct msghdr *m, int flags)
{
    uint8_t buf[NET_DATA_MAX];
    size_t want = 0;
    for (int i = 0; i < m->msg_iovlen; i++)
        want += m->msg_iov[i].iov_len;
    ssize_t n = recvfrom(fd, buf, want < sizeof buf ? want : sizeof buf, flags, m->msg_name,
                         &m->msg_namelen);
    if (n < 0)
        return -1;
    size_t off = 0;
    for (int i = 0; i < m->msg_iovlen && off < (size_t)n; i++) {
        size_t k = m->msg_iov[i].iov_len < (size_t)n - off ? m->msg_iov[i].iov_len : (size_t)n - off;
        memcpy(m->msg_iov[i].iov_base, buf + off, k);
        off += k;
    }
    m->msg_controllen = 0;
    m->msg_flags = 0;
    return n;
}

/* ---- the rest ------------------------------------------------------------------ */

int shutdown(int fd, int how)
{
    struct posix_sock *s = sock_of(fd);
    if (!s)
        return -1;
    if (!s->connected || s->type != SOCK_STREAM) {
        errno = ENOTCONN;
        return -1;
    }
    if (how == SHUT_RD || how == SHUT_RDWR)
        s->shut_rd = 1;
    if ((how == SHUT_WR || how == SHUT_RDWR) && !s->shut_wr) {
        begin(NET_TCP_SHUTDOWN, s->handle);
        int64_t r = net_call(0);
        if (r < 0)
            return fail_net(r);
        s->shut_wr = 1;
    }
    return 0;
}

void posix_sock_close(struct posix_sock *s)
{
    if (s->open) {
        begin(s->type == SOCK_STREAM ? NET_TCP_CLOSE : NET_UDP_CLOSE, s->handle);
        net_call(0);
    }
    free(s->peek);
    free(s);
}

int posix_sock_datagrams(const struct posix_sock *s)
{
    return s->type == SOCK_DGRAM;
}

int posix_sock_nonblock(struct posix_sock *s, int set)
{
    if (set >= 0)
        s->nonblock = set;
    return s->nonblock;
}

/* Our own address: the one netd has (DHCP's), unless bound to another. */
static uint32_t local_ip(const struct posix_sock *s)
{
    if (s->lip)
        return s->lip;
    if (s->rip >> 24 == 127)
        return s->rip;
    if (!s->connected)
        return 0;
    begin(NET_INFO, 0);
    return net_call(0) == 0 ? rp.a.ip : 0;
}

int getsockname(int fd, struct sockaddr *addr, socklen_t *len)
{
    struct posix_sock *s = sock_of(fd);
    if (!s)
        return -1;
    put_addr(addr, len, local_ip(s), s->lport);
    return 0;
}

int getpeername(int fd, struct sockaddr *addr, socklen_t *len)
{
    struct posix_sock *s = sock_of(fd);
    if (!s)
        return -1;
    if (!s->connected) {
        errno = ENOTCONN;
        return -1;
    }
    put_addr(addr, len, s->rip, s->rport);
    return 0;
}

int setsockopt(int fd, int level, int name, const void *value, socklen_t len)
{
    struct posix_sock *s = sock_of(fd);
    if (!s)
        return -1;
    if (level == SOL_SOCKET && (name == SO_RCVTIMEO || name == SO_SNDTIMEO)) {
        if (len < sizeof(struct timeval)) {
            errno = EINVAL;
            return -1;
        }
        const struct timeval *tv = value;
        uint64_t ms = (uint64_t)tv->tv_sec * 1000 + (uint64_t)tv->tv_usec / 1000;
        uint32_t *t = name == SO_RCVTIMEO ? &s->rcvtimeo_ms : &s->sndtimeo_ms;
        *t = ms > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)ms;
        if (!*t && (tv->tv_sec || tv->tv_usec))
            *t = 1;
        return 0;
    }
    if (level == SOL_SOCKET || level == IPPROTO_TCP || level == IPPROTO_IP)
        return 0;                       /* accepted; nothing to change */
    errno = ENOPROTOOPT;
    return -1;
}

int getsockopt(int fd, int level, int name, void *value, socklen_t *len)
{
    struct posix_sock *s = sock_of(fd);
    if (!s)
        return -1;
    int v = 0;
    if (level == SOL_SOCKET) {
        switch (name) {
        case SO_ERROR:      v = s->error; s->error = 0; break;
        case SO_TYPE:       v = s->type; break;
        case SO_ACCEPTCONN: v = s->listening; break;
        case SO_RCVBUF:     v = 32 * 1024; break;
        case SO_SNDBUF:     v = 16 * 1024; break;
        case SO_RCVTIMEO:
        case SO_SNDTIMEO:
            if (*len >= sizeof(struct timeval)) {
                uint32_t ms = name == SO_RCVTIMEO ? s->rcvtimeo_ms : s->sndtimeo_ms;
                struct timeval tv = { ms / 1000, (ms % 1000) * 1000 };
                memcpy(value, &tv, sizeof tv);
                *len = sizeof tv;
                return 0;
            }
            break;
        default:            v = 0;
        }
    }
    if (*len >= sizeof v) {
        memcpy(value, &v, sizeof v);
        *len = sizeof v;
    }
    return 0;
}

int socketpair(int domain, int type, int protocol, int fds[2])
{
    (void)domain; (void)type; (void)protocol; (void)fds;
    errno = EOPNOTSUPP;
    return -1;
}

/* ---- poll and select ------------------------------------------------------------ */

/* While a terminal may still get input, poll waits for sockets in slices
   of this many milliseconds and asks the terminal again in between: netd
   can wait for sockets, but knows nothing of terminals. */
#define POLL_SLICE_MS 20
/* It begins with short ones: a pipe somebody works at is ready again soon,
   and a program that polls between writes would crawl. */

int poll(struct pollfd *fds, nfds_t n, int timeout_ms)
{
    if (n > NET_POLL_MAX) {
        errno = EINVAL;
        return -1;
    }
    int64_t start = sys_clock();
    int patience = 1;                   /* the next slice, ms */
    unsigned handlers = posix_handlers_run();
    for (;;) {
        int ready = 0, later = 0, given = 0;
        uint32_t asked = 0;
        int map[NET_POLL_MAX];          /* poll entry -> fds index */
        struct net_poll e[NET_POLL_MAX];
        for (nfds_t i = 0; i < n; i++) {
            struct pollfd *p = &fds[i];
            p->revents = 0;
            if (p->fd < 0)
                continue;
            given++;
            if (!posix_fd_valid(p->fd)) {
                p->revents = POLLNVAL;
                ready++;
                continue;
            }
            int want_in = p->events & (POLLIN | POLLRDNORM), want_out = p->events & (POLLOUT | POLLWRNORM);
            struct posix_sock *s = posix_fd_sock(p->fd);
            if (!s) {                   /* a file, a terminal, a pipe */
                p->revents = (short)posix_fd_local_ready(p->fd, p->events, &later);
                if (p->revents) ready++;
                continue;
            }
            if (s->peek_len || s->eof) {    /* data already here, or the end */
                p->revents = (short)want_in;
                if (p->revents) { ready++; continue; }
            }
            if (!s->open) {             /* nothing yet: a new UDP socket can send */
                p->revents = (short)(s->type == SOCK_DGRAM ? want_out : POLLHUP);
                if (p->revents) ready++;
                continue;
            }
            e[asked].handle = s->handle;
            e[asked].events = (uint16_t)((want_in ? NET_POLLIN : 0) | (want_out ? NET_POLLOUT : 0));
            e[asked].revents = 0;
            map[asked++] = (int)i;
        }

        /* How long this round may wait: -1 for ever, 0 not at all. */
        int64_t spent = (sys_clock() - start) / 1000000;
        int left = timeout_ms < 0 ? -1 : spent >= timeout_ms ? 0 : timeout_ms - (int)spent;
        int slice = ready ? 0 : left;
        if (later && slice != 0 && (slice < 0 || slice > patience)) {
            slice = patience;
            patience = patience * 2 > POLL_SLICE_MS ? POLL_SLICE_MS : patience * 2;
        }

        if (asked) {
            begin(NET_POLL, 0);
            rq.q.size = asked;
            rq.q.flags = slice == 0 ? NET_NOWAIT : 0;
            rq.q.timeout_ms = slice > 0 ? (uint32_t)slice : 0;
            memcpy(rq.q.data, e, asked * sizeof *e);
            int64_t r = net_call(asked * sizeof *e);
            if (r == RAT_EFULL) {       /* too many wait there: we do it ourselves */
                sys_sleep(slice < 0 || slice > POLL_SLICE_MS ? POLL_SLICE_MS : (uint64_t)slice);
                if (posix_handlers_run() != handlers) {
                    errno = EINTR;
                    return -1;
                }
                continue;
            }
            if (r < 0)
                return fail_net(r);
            const struct net_poll *got = (const struct net_poll *)rp.a.data;
            for (uint32_t k = 0; k < asked && k < rp.a.len; k++) {
                struct pollfd *p = &fds[map[k]];
                int rv = got[k].revents;
                short out = 0;
                if (rv & NET_POLLIN) out |= (short)(p->events & (POLLIN | POLLRDNORM));
                if (rv & NET_POLLOUT) out |= (short)(p->events & (POLLOUT | POLLWRNORM));
                if (rv & NET_POLLERR) out |= POLLERR;
                if (rv & NET_POLLHUP) out |= POLLHUP;
                if (rv & NET_POLLNVAL) out |= POLLNVAL;
                p->revents = out;
                if (out) ready++;
            }
        } else if (!later && given) {
            return ready;               /* nothing that could change: done */
        } else if (slice != 0) {        /* no descriptor at all: just a sleep */
            sys_sleep(slice < 0 || slice > 60000 ? 60000 : (uint64_t)slice);
        }
        /* A handler ran: EINTR, whatever its SA_RESTART says. */
        if (!ready && posix_handlers_run() != handlers) {
            errno = EINTR;
            return -1;
        }
        if (!given && left != 0)
            continue;                   /* until the time is up */
        if (ready || slice == left)     /* something, or the time is up */
            return ready;
    }
}

int select(int n, fd_set *rd, fd_set *wr, fd_set *ex, struct timeval *tv)
{
    struct pollfd p[NET_POLL_MAX];
    nfds_t count = 0;
    for (int fd = 0; fd < n; fd++) {
        short ev = 0;
        if (rd && FD_ISSET(fd, rd)) ev |= POLLIN;
        if (wr && FD_ISSET(fd, wr)) ev |= POLLOUT;
        if (ex && FD_ISSET(fd, ex)) ev |= POLLPRI;
        if (!ev) continue;
        if (count == NET_POLL_MAX) {
            errno = EINVAL;
            return -1;
        }
        p[count].fd = fd;
        p[count].events = ev;
        count++;
    }
    int timeout = tv ? (int)(tv->tv_sec * 1000 + tv->tv_usec / 1000) : -1;
    if (tv && !timeout && (tv->tv_sec || tv->tv_usec))
        timeout = 1;
    int r = poll(p, count, timeout);
    if (r < 0)
        return -1;
    if (rd) FD_ZERO(rd);
    if (wr) FD_ZERO(wr);
    if (ex) FD_ZERO(ex);
    int bits = 0;
    for (nfds_t i = 0; i < count; i++) {
        if (p[i].revents & POLLNVAL) {
            errno = EBADF;
            return -1;
        }
        if (rd && (p[i].revents & (POLLIN | POLLHUP | POLLERR)) && (p[i].events & POLLIN)) {
            FD_SET(p[i].fd, rd);
            bits++;
        }
        if (wr && (p[i].revents & (POLLOUT | POLLERR)) && (p[i].events & POLLOUT)) {
            FD_SET(p[i].fd, wr);
            bits++;
        }
    }
    return bits;
}

/* ---- text addresses ------------------------------------------------------------- */

int inet_aton(const char *t, struct in_addr *out)
{
    uint32_t ip = 0;
    for (int part = 0; part < 4; part++) {
        if (*t < '0' || *t > '9') return 0;
        uint32_t v = 0;
        while (*t >= '0' && *t <= '9') {
            v = v * 10 + (uint32_t)(*t++ - '0');
            if (v > 255) return 0;
        }
        ip = ip << 8 | v;
        if (part < 3 && *t++ != '.') return 0;
    }
    if (*t) return 0;
    if (out) out->s_addr = htonl(ip);
    return 1;
}

in_addr_t inet_addr(const char *t)
{
    struct in_addr a;
    return inet_aton(t, &a) ? a.s_addr : INADDR_NONE;
}

const char *inet_ntop(int family, const void *addr, char *out, socklen_t size)
{
    if (family != AF_INET) {
        errno = EAFNOSUPPORT;
        return NULL;
    }
    uint32_t ip = ntohl(((const struct in_addr *)addr)->s_addr);
    char buf[INET_ADDRSTRLEN];
    snprintf(buf, sizeof buf, "%u.%u.%u.%u", ip >> 24, ip >> 16 & 255, ip >> 8 & 255, ip & 255);
    if (strlen(buf) >= size) {
        errno = ENOSPC;
        return NULL;
    }
    strcpy(out, buf);
    return out;
}

char *inet_ntoa(struct in_addr a)
{
    static char buf[INET_ADDRSTRLEN];
    inet_ntop(AF_INET, &a, buf, sizeof buf);
    return buf;
}

int inet_pton(int family, const char *text, void *out)
{
    if (family != AF_INET) {
        errno = EAFNOSUPPORT;
        return -1;
    }
    return inet_aton(text, out);
}

/* ---- names ---------------------------------------------------------------------- */

int h_errno;

static const struct { const char *name; uint16_t port; } services[] = {
    { "ftp", 21 }, { "ssh", 22 }, { "telnet", 23 }, { "smtp", 25 }, { "domain", 53 },
    { "gopher", 70 }, { "finger", 79 }, { "http", 80 }, { "www", 80 }, { "pop3", 110 },
    { "ntp", 123 }, { "imap", 143 }, { "https", 443 }, { "irc", 6667 },
};

static int service_port(const char *serv, int numeric_only, uint16_t *port)
{
    if (!serv || !*serv) { *port = 0; return 0; }
    char *end;
    long v = strtol(serv, &end, 10);
    if (!*end && v >= 0 && v <= 65535) { *port = (uint16_t)v; return 0; }
    if (numeric_only) return EAI_NONAME;
    for (size_t i = 0; i < sizeof services / sizeof services[0]; i++)
        if (!strcmp(services[i].name, serv)) { *port = services[i].port; return 0; }
    return EAI_SERVICE;
}

/* A host name -> an address (host order), by netd's DNS. 0 or EAI_*. */
static int resolve(const char *host, uint32_t *ip)
{
    struct in_addr a;
    if (inet_aton(host, &a)) { *ip = ntohl(a.s_addr); return 0; }
    if (!strcasecmp(host, "localhost")) { *ip = INADDR_LOOPBACK; return 0; }
    if (strlen(host) >= NET_HOST_MAX) return EAI_NONAME;
    begin(NET_RESOLVE, 0);
    strcpy(rq.q.name, host);
    int64_t r = net_call(0);
    if (r == 0) { *ip = rp.a.ip; return 0; }
    if (r == RAT_ENOENT && net_srv >= 0) return EAI_NONAME;
    if (r == RAT_ETIMEOUT || r == RAT_EAGAIN) return EAI_AGAIN;
    return EAI_FAIL;
}

int getaddrinfo(const char *node, const char *service, const struct addrinfo *hints,
                struct addrinfo **res)
{
    int flags = hints ? hints->ai_flags : 0;
    int family = hints ? hints->ai_family : AF_UNSPEC;
    int socktype = hints ? hints->ai_socktype : 0;
    *res = NULL;
    if (family != AF_UNSPEC && family != AF_INET) return EAI_FAMILY;
    if (socktype && socktype != SOCK_STREAM && socktype != SOCK_DGRAM) return EAI_SOCKTYPE;
    if (!node && !service) return EAI_NONAME;
    uint16_t port;
    int e = service_port(service, flags & AI_NUMERICSERV, &port);
    if (e) return e;
    uint32_t ip;
    if (!node) {
        ip = (flags & AI_PASSIVE) ? INADDR_ANY : INADDR_LOOPBACK;
    } else {
        struct in_addr a;
        if (inet_aton(node, &a)) ip = ntohl(a.s_addr);
        else if (flags & AI_NUMERICHOST) return EAI_NONAME;
        else if ((e = resolve(node, &ip))) return e;
    }
    static const int types[] = { SOCK_STREAM, SOCK_DGRAM };
    struct addrinfo *head = NULL, **tail = &head;
    for (int i = 0; i < 2; i++) {
        if (socktype && socktype != types[i]) continue;
        struct addrinfo *ai = calloc(1, sizeof *ai + sizeof(struct sockaddr_in));
        if (!ai) {
            freeaddrinfo(head);
            return EAI_MEMORY;
        }
        struct sockaddr_in *in = (struct sockaddr_in *)(ai + 1);
        in->sin_family = AF_INET;
        in->sin_port = htons(port);
        in->sin_addr.s_addr = htonl(ip);
        ai->ai_family = AF_INET;
        ai->ai_socktype = types[i];
        ai->ai_protocol = types[i] == SOCK_STREAM ? IPPROTO_TCP : IPPROTO_UDP;
        ai->ai_addrlen = sizeof *in;
        ai->ai_addr = (struct sockaddr *)in;
        if ((flags & AI_CANONNAME) && !head && node)
            ai->ai_canonname = strdup(node);
        *tail = ai;
        tail = &ai->ai_next;
    }
    *res = head;
    return 0;
}

void freeaddrinfo(struct addrinfo *ai)
{
    while (ai) {
        struct addrinfo *next = ai->ai_next;
        free(ai->ai_canonname);
        free(ai);
        ai = next;
    }
}

const char *gai_strerror(int e)
{
    switch (e) {
    case 0:             return "Success";
    case EAI_BADFLAGS:  return "Bad flags";
    case EAI_NONAME:    return "No such host or service";
    case EAI_AGAIN:     return "The name server did not answer";
    case EAI_FAIL:      return "Name lookup failed";
    case EAI_FAMILY:    return "Address family not supported";
    case EAI_SOCKTYPE:  return "Socket type not supported";
    case EAI_SERVICE:   return "Unknown service";
    case EAI_MEMORY:    return "Out of memory";
    case EAI_OVERFLOW:  return "Buffer too small";
    default:            return "Unknown error";
    }
}

int getnameinfo(const struct sockaddr *addr, socklen_t addrlen, char *host, socklen_t hostlen,
                char *serv, socklen_t servlen, int flags)
{
    uint32_t ip;
    uint16_t port;
    if (get_addr(addr, addrlen, &ip, &port) < 0) return EAI_FAMILY;
    if (host && hostlen) {
        if (flags & NI_NAMEREQD) return EAI_NONAME;     /* no reverse lookups */
        struct in_addr a = { htonl(ip) };
        if (!inet_ntop(AF_INET, &a, host, hostlen)) return EAI_OVERFLOW;
    }
    if (serv && servlen) {
        if ((socklen_t)snprintf(serv, servlen, "%u", port) >= servlen) return EAI_OVERFLOW;
    }
    return 0;
}

struct hostent *gethostbyname(const char *name)
{
    static struct in_addr addr;
    static char *addrs[2] = { (char *)&addr, NULL };
    static char *aliases[1] = { NULL };
    static char hname[NET_HOST_MAX];
    static struct hostent h = { hname, aliases, AF_INET, 4, addrs };
    uint32_t ip;
    int e = resolve(name, &ip);
    if (e) {
        h_errno = e == EAI_AGAIN ? TRY_AGAIN : e == EAI_NONAME ? HOST_NOT_FOUND : NO_RECOVERY;
        return NULL;
    }
    addr.s_addr = htonl(ip);
    snprintf(hname, sizeof hname, "%s", name);
    return &h;
}

struct servent *getservbyname(const char *name, const char *proto)
{
    static char *aliases[1] = { NULL };
    static char sname[16], sproto[4];
    static struct servent sv = { sname, aliases, 0, sproto };
    uint16_t port;
    if (service_port(name, 0, &port) || !port) return NULL;
    snprintf(sname, sizeof sname, "%s", name);
    snprintf(sproto, sizeof sproto, "%s", proto ? proto : "tcp");
    sv.s_port = htons(port);
    return &sv;
}

const char *hstrerror(int e)
{
    switch (e) {
    case HOST_NOT_FOUND: return "Unknown host";
    case TRY_AGAIN:      return "Host name lookup failure (try again)";
    case NO_RECOVERY:    return "Unknown server error";
    case NO_DATA:        return "No address for that name";
    default:             return "Unknown resolver error";
    }
}

/* ---- interfaces: getifaddrs, if_nametoindex ------------------------------ */

/* The list in one block: the entries, then their addresses, then names. */
struct ifa_block {
    struct ifaddrs ifa[2];
    struct sockaddr_in addr[2], mask[2], bcast[2];
    char name[2][IF_NAMESIZE];
};

static struct sockaddr *ifa_sin(struct sockaddr_in *sin, uint32_t ip)
{
    memset(sin, 0, sizeof *sin);
    sin->sin_family = AF_INET;
    sin->sin_addr.s_addr = htonl(ip);
    return (struct sockaddr *)sin;
}

int getifaddrs(struct ifaddrs **list)
{
    struct ifa_block *b = calloc(1, sizeof *b);
    if (!b) {
        errno = ENOMEM;
        return -1;
    }
    /* lo, always */
    strcpy(b->name[0], "lo");
    b->ifa[0].ifa_name = b->name[0];
    b->ifa[0].ifa_flags = IFF_UP | IFF_LOOPBACK | IFF_RUNNING;
    b->ifa[0].ifa_addr = ifa_sin(&b->addr[0], 0x7F000001);
    b->ifa[0].ifa_netmask = ifa_sin(&b->mask[0], 0xFF000000);
    /* eth0, once netd has an address */
    begin(NET_INFO, 0);
    if (net_call(0) == 0 && rp.a.ip) {
        uint32_t ip = rp.a.ip, mask = rp.a.netmask;
        strcpy(b->name[1], "eth0");
        b->ifa[1].ifa_name = b->name[1];
        b->ifa[1].ifa_flags = IFF_UP | IFF_BROADCAST | (rp.a.link_up ? IFF_RUNNING : 0);
        b->ifa[1].ifa_addr = ifa_sin(&b->addr[1], ip);
        b->ifa[1].ifa_netmask = ifa_sin(&b->mask[1], mask);
        b->ifa[1].ifa_broadaddr = ifa_sin(&b->bcast[1], ip | ~mask);
        b->ifa[0].ifa_next = &b->ifa[1];
    }
    *list = &b->ifa[0];
    return 0;
}

void freeifaddrs(struct ifaddrs *list)
{
    free(list);                         /* the block starts with the first entry */
}

static const char *const if_names[] = { NULL, "lo", "eth0" };

unsigned int if_nametoindex(const char *name)
{
    for (unsigned i = 1; i < sizeof if_names / sizeof if_names[0]; i++)
        if (name && strcmp(name, if_names[i]) == 0)
            return i;
    return 0;
}

char *if_indextoname(unsigned int index, char *name)
{
    if (index == 0 || index >= sizeof if_names / sizeof if_names[0]) {
        errno = ENXIO;
        return NULL;
    }
    strcpy(name, if_names[index]);
    return name;
}

struct if_nameindex *if_nameindex(void)
{
    struct if_nameindex *l = calloc(3, sizeof *l);
    if (!l) {
        errno = ENOMEM;
        return NULL;
    }
    for (unsigned i = 1; i < 3; i++) {
        l[i - 1].if_index = i;
        l[i - 1].if_name = (char *)if_names[i];
    }
    return l;
}

void if_freenameindex(struct if_nameindex *list)
{
    free(list);
}
