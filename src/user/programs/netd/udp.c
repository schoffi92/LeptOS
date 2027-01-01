/*
 * udp.c - the User Datagram Protocol (RFC 768).
 *
 * IP gets a packet to a machine; UDP gets it to a program there, by a port
 * number (DNS servers listen on 53, DHCP on 67 and 68). It adds nothing
 * else: no connection, no order, no resending -- a datagram arrives whole,
 * or not at all. That makes it right for short questions and answers like
 * DHCP and DNS, where asking again is the simplest way to cope with loss.
 *
 * The header is 8 bytes: source port, destination port, length (header
 * included), checksum. The checksum also covers a "pseudo-header" (see
 * pseudo_checksum in ip.c). 0 means "not computed" (a sender may skip it);
 * we always compute ours.
 *
 * netd itself uses UDP for DHCP and DNS; programs open UDP sockets
 * (NET_UDP_OPEN): a port of their own, and a queue of the datagrams that
 * arrived for it until the program takes them. A full queue drops what
 * comes next -- UDP promises nothing, so a program must cope anyway.
 */

#include "netd.h"
#include "rat.h"
#include <rat/net.h>

#define SOCKS   16
#define QUEUED  32                      /* datagrams waiting, per socket (a game
                                           server takes in many between frames) */

static struct usock {
    int used;
    uint16_t gen;
    uint64_t owner;
    uint32_t owner_uid;                 /* its user (the firewall's per-user rules) */
    uint16_t port;
    uint32_t lip;                       /* takes only what is sent to this address; 0: any */
    struct dgram { uint32_t ip; uint16_t port; uint16_t len; uint8_t data[NET_UDP_MAX]; } q[QUEUED];
    uint32_t q_head, q_len;
    struct waiters receivers;           /* the NET_UDP_RECV calls waiting (netd.h) */
} socks[SOCKS];

static union {
    struct net_reply r;
    uint8_t bytes[sizeof(struct net_reply) + NET_UDP_MAX];
} out;

static uint16_t udp_checksum(uint32_t src, uint32_t dst, const uint8_t *u, uint32_t len)
{
    return pseudo_checksum(src, dst, IP_UDP, u, len);
}

int udp_send(uint32_t dst, uint16_t sport, uint16_t dport, const uint8_t *data, uint32_t len)
{
    static uint8_t u[IP_MTU];
    if (len > IP_MTU - 20 - 8)
        return RAT_EINVAL;
    put16(u, sport);
    put16(u + 2, dport);
    put16(u + 4, (uint16_t)(8 + len));
    put16(u + 6, 0);
    memcpy(u + 8, data, len);
    uint16_t c = udp_checksum(ip_source(dst), dst, u, 8 + len);
    put16(u + 6, c ? c : 0xFFFF);       /* a real 0 is sent as 0xFFFF: 0 means "none" */
    stats.udp_out++;
    return ip_send(dst, IP_UDP, u, 8 + len);
}

/* ---- sockets for programs ------------------------------------------------ */

static void sock_reply(int64_t client, int64_t status, uint32_t len)
{
    memset(&out.r, 0, sizeof out.r);
    out.r.status = status;
    out.r.len = len;
    sys_reply((uint64_t)client, &out, sizeof out.r + len);
}

/* Hand the oldest queued datagram to the waiting NET_UDP_RECV, if any. */
static void wake_recv(struct usock *k)
{
    while (k->receivers.n && k->q_len) {
        struct waiter w = waiter_next(&k->receivers);
        struct dgram *d = &k->q[k->q_head];
        uint32_t n = d->len < w.size ? d->len : w.size;     /* the rest is lost, as in POSIX */
        memset(&out.r, 0, sizeof out.r);
        out.r.len = n;
        out.r.ip = d->ip;
        out.r.port = d->port;
        memcpy(out.r.data, d->data, n);
        sys_reply((uint64_t)w.client, &out, sizeof out.r + n);
        k->q_head = (k->q_head + 1) % QUEUED;
        k->q_len--;
    }
}

static void sock_input(uint32_t src, uint32_t dst, uint16_t sport, uint16_t dport, const uint8_t *data, uint32_t len)
{
    for (int i = 0; i < SOCKS; i++) {
        struct usock *k = &socks[i];
        if (!k->used || k->port != dport || (k->lip && k->lip != dst)) continue;
        if (k->q_len == QUEUED || len > NET_UDP_MAX) {      /* full: dropped */
            stats.udp_dropped++;
            return;
        }
        struct dgram *d = &k->q[(k->q_head + k->q_len++) % QUEUED];
        d->ip = src;
        d->port = sport;
        d->len = (uint16_t)len;
        memcpy(d->data, data, len);
        wake_recv(k);
        return;
    }
    /* Nobody listens there. (A real stack answers with an ICMP "port
       unreachable"; we stay quiet.) */
    stats.udp_no_port++;
}

uint32_t udp_list(struct net_sock_info *out, uint32_t max)
{
    uint32_t n = 0;
    static const uint16_t own[] = { DHCP_CLIENT_PORT, DNS_LOCAL_PORT };     /* netd's */
    for (int i = 0; i < 2 && n < max; i++) {
        memset(&out[n], 0, sizeof out[n]);
        out[n].proto = IP_UDP;
        out[n].lport = own[i];
        out[n].lip = i == 0 ? 0 : nif.ip;
        n++;
    }
    for (int i = 0; i < SOCKS && n < max; i++) {
        struct usock *k = &socks[i];
        if (!k->used) continue;
        memset(&out[n], 0, sizeof out[n]);
        out[n].proto = IP_UDP;
        out[n].lport = k->port;
        out[n].lip = k->lip;
        out[n].owner = (uint32_t)k->owner;
        out[n].recvq = k->q_len;
        n++;
    }
    return n;
}

static int port_taken(uint16_t port)
{
    if (port == DHCP_CLIENT_PORT || port == DNS_LOCAL_PORT) return 1;    /* netd's own */
    for (int i = 0; i < SOCKS; i++)
        if (socks[i].used && socks[i].port == port) return 1;
    return 0;
}

static struct usock *by_handle(uint64_t pid, uint32_t h)
{
    uint32_t i = h & 0xFF;
    if (h >> 24 != HANDLE_UDP || i >= SOCKS) return 0;
    struct usock *k = &socks[i];
    if (!k->used || k->gen != (uint16_t)(h >> 8) || k->owner != pid) return 0;
    return k;
}

static void release(struct usock *k)
{
    k->used = 0;
    k->gen++;
}

/* A signal came for the thread waiting as `client`. */
void udp_cancel(int64_t client)
{
    for (int i = 0; i < SOCKS; i++)
        if (socks[i].used && waiter_drop(&socks[i].receivers, client, 0))
            sock_reply(client, RAT_EINTR, 0);
}

void udp_call(int64_t client, struct net_request *rq, uint64_t len)
{
    if (rq->op == NET_UDP_OPEN) {
        struct usock *k = 0;
        for (int i = 0; i < SOCKS && !k; i++)
            if (!socks[i].used) k = &socks[i];
        if (!k) { sock_reply(client, RAT_EAGAIN, 0); return; }
        uint16_t port = rq->port;
        /* (A broadcast address: it hears what is sent to all.) */
        if (rq->ip && !ip_is_local(rq->ip) && rq->ip != 0xFFFFFFFF &&
            !(nif.ip && rq->ip == (nif.ip | ~nif.netmask))) {
            sock_reply(client, RAT_EADDRNOTAVAIL, 0);
            return;
        }
        if (port && port < 1024 && caller_uid != RAT_ROOT_UID) {
            sock_reply(client, RAT_EACCES, 0);
            return;
        }
        if (!port) {                    /* an ephemeral one */
            static uint16_t next;
            if (!next) next = (uint16_t)(49200 + random32() % 11800);
            for (int t = 0; t < 11800 && !port; t++) {
                uint16_t p = next++;
                if (next > 60999) next = 49200;
                if (!port_taken(p)) port = p;
            }
        } else if (port_taken(port)) {
            sock_reply(client, RAT_EADDRINUSE, 0);
            return;
        }
        uint16_t gen = k->gen;
        k->q_head = k->q_len = 0;
        k->receivers.n = 0;
        k->gen = gen;
        k->used = 1;
        k->owner = caller_pid;
        k->owner_uid = caller_uid;
        k->port = port;
        k->lip = rq->ip;
        sys_watch(caller_pid);
        memset(&out.r, 0, sizeof out.r);
        out.r.handle = HANDLE_UDP << 24 | (uint32_t)k->gen << 8 | (uint32_t)(k - socks);
        out.r.local_port = port;
        sys_reply((uint64_t)client, &out, sizeof out.r);
        return;
    }
    struct usock *k = by_handle(caller_pid, rq->handle);
    if (!k) { sock_reply(client, RAT_EBADF, 0); return; }
    switch (rq->op) {
    case NET_UDP_SEND:
        if (rq->size > NET_UDP_MAX || len < sizeof *rq + rq->size || !rq->ip || !rq->port) {
            sock_reply(client, RAT_EINVAL, 0);
        } else if (!nif.ip && !ip_is_local(rq->ip)) {
            sock_reply(client, no_address(), 0);    /* none yet */
        } else {
            int fw = fw_out(IP_UDP, rq->ip, rq->port, k->port, -1, rq->size, caller_pid, caller_uid);
            if (fw != NET_FW_ALLOW) {
                sock_reply(client, fw_status_error(fw), 0);
                break;
            }
            udp_send(rq->ip, k->port, rq->port, rq->data, rq->size);
            sock_reply(client, 0, rq->size);
        }
        break;
    case NET_UDP_RECV:
        if (!k->q_len && (rq->flags & NET_NOWAIT)) { sock_reply(client, RAT_EAGAIN, 0); break; }
        if (!waiter_add(&k->receivers, client, rq->size < NET_UDP_MAX ? rq->size : NET_UDP_MAX,
                        rq->timeout_ms))
            sock_reply(client, RAT_EFULL, 0);
        else
            wake_recv(k);
        break;
    case NET_UDP_CLOSE:                 /* (another thread may still wait there) */
        while (k->receivers.n) sock_reply(waiter_next(&k->receivers).client, RAT_EBADF, 0);
        release(k);
        sock_reply(client, 0, 0);
        break;
    default:
        sock_reply(client, RAT_EINVAL, 0);
    }
}

int udp_poll(uint64_t pid, uint32_t handle, int events)
{
    struct usock *k = by_handle(pid, handle);
    if (!k) return NET_POLLNVAL;
    int r = NET_POLLOUT;                /* a datagram can always be sent */
    if (k->q_len) r |= NET_POLLIN;
    return r & (events | NET_POLLERR | NET_POLLHUP);
}

uint64_t udp_bound(uint16_t lport, uint32_t *uid)
{
    for (int i = 0; i < SOCKS; i++)
        if (socks[i].used && socks[i].port == lport && socks[i].owner) {
            *uid = socks[i].owner_uid;
            return socks[i].owner;
        }
    return 0;
}

void udp_owner_gone(uint64_t pid)
{
    for (int i = 0; i < SOCKS; i++)
        if (socks[i].used && socks[i].owner == pid) release(&socks[i]);
}

void udp_tick(void)
{
    uint64_t now = now_ms();
    for (int i = 0; i < SOCKS; i++) {
        struct usock *k = &socks[i];
        int64_t late;
        while (k->used && (late = waiter_late(&k->receivers, now)) >= 0)
            sock_reply(late, RAT_ETIMEOUT, 0);
    }
}

void udp_input(uint32_t src, uint32_t dst, const uint8_t *u, uint32_t len)
{
    if (len < 8)
        return;
    uint32_t ulen = get16(u + 4);
    if (ulen < 8 || ulen > len)
        return;
    if (get16(u + 6) && udp_checksum(src, dst, u, ulen) != 0)
        return;                         /* damaged */
    stats.udp_in++;
    uint16_t sport = get16(u), dport = get16(u + 2);
    if (dport == DHCP_CLIENT_PORT && sport == DHCP_SERVER_PORT)
        dhcp_input(src, u + 8, ulen - 8);
    else if (dport == DNS_LOCAL_PORT && sport == DNS_PORT)
        dns_input(src, sport, u + 8, ulen - 8);
    else
        sock_input(src, dst, sport, dport, u + 8, ulen - 8);
}
