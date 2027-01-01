/*
 * tcp.c - the Transmission Control Protocol (RFC 9293): reliable streams.
 *
 * IP may lose packets, deliver them twice, or out of order. TCP turns that
 * into a stream of bytes that arrives whole and in order, or the connection
 * breaks off and says so. The ideas:
 *
 *   Sequence numbers  every byte has a number. A segment says "these are
 *                     bytes 5000..6459"; the receiver puts them in place.
 *   Acknowledgements  the receiver says "I have everything before 6460".
 *                     What is not acknowledged in time is sent again.
 *   Window            the receiver also says how much more room it has: the
 *                     sender may have at most that much unacknowledged.
 *   Handshake         SYN, SYN-ACK, ACK: each side tells the other the
 *                     number its bytes start from (chosen at random, so an
 *                     old or forged segment does not fit).
 *   Closing           each direction ends with a FIN: "no more from me".
 *
 * A connection's life:
 *
 *   SYN_SENT -> ESTABLISHED -> FIN_WAIT_1 -> FIN_WAIT_2 -> TIME_WAIT  (we close first)
 *   (we connect)            -> CLOSE_WAIT -> LAST_ACK -> closed      (they close first)
 *   BOUND (NET_TCP_BIND: only a port, no traffic) -> SYN_SENT or LISTEN
 *   LISTEN: a SYN comes -> a new connection in SYN_RCVD -> ESTABLISHED,
 *   waiting there until the program accepts it (at most `backlog` wait)
 *
 * What we keep it simple with, and what it costs:
 *   - A segment that arrives out of order is dropped (and acknowledged with
 *     the number we still wait for); the sender sends it again. Correct,
 *     only slower on a lossy line.
 *   - Every segment with data is acknowledged at once (no delayed ACKs).
 *   - No window scaling: windows up to 64 KiB, plenty here.
 *
 * Congestion control (RFC 5681) is there, because a sender that ignores
 * the network's losses makes them worse: the congestion window (cwnd)
 * limits what is in flight. It grows by a segment per ACK at first (slow
 * start: doubling each round trip), by a segment per round trip later; a
 * timeout drops it to one segment, three duplicate ACKs halve it.
 *
 * The timeout itself follows the measured round-trip time (RFC 6298), and
 * doubles with each retry; after 8 the connection gives up.
 */

#include "netd.h"
#include "rat.h"
#include <rat/net.h>
#include "netconf.h"

#define CONNS       16
#define SBUF        (32 * 1024)         /* data we send, until acknowledged */
#define SBUF_SOFT   (16 * 1024)         /* a send waits while more than this is queued */
#define RBUF        (32 * 1024)         /* data received, until the program reads it */
#define OUR_MSS     (IP_MTU - 20 - 20)  /* 1460: the most data per segment, for us */
#define RTO_MIN     200
#define RTO_MAX     60000
#define RETRIES     8
#define TIME_WAIT_MS        (30 * 1000) /* RFC: 2 x MSL, minutes; shorter is enough here */
#define FIN_WAIT_2_MS       (60 * 1000)
#define SHUT_MS             (120 * 1000)    /* a closed connection waits this long for their window */
#define CONNECT_TIMEOUT_MS  (20 * 1000)

#define F_FIN 0x01
#define F_SYN 0x02
#define F_RST 0x04
#define F_PSH 0x08
#define F_ACK 0x10

enum { FREE, SYN_SENT, ESTABLISHED, FIN_WAIT_1, FIN_WAIT_2, CLOSE_WAIT, CLOSING,
       LAST_ACK, TIME_WAIT, CLOSED, LISTEN, SYN_RCVD,
       BOUND };                         /* a port is taken, for a listen or a connect */

static const char *const state_names[] = NET_TCP_STATE_NAMES;      /* the order above */
#define BACKLOG_MAX 8

struct conn {
    int state;
    uint16_t gen;                       /* the handle's other half: a stale one does not fit */
    uint64_t owner;                     /* the process; 0 once it has closed */
    uint32_t owner_uid;                 /* its user, when it opened it (the firewall) */
    uint32_t lip;                       /* BOUND, LISTEN: only to this address; 0: any */
    uint32_t rip;                       /* the other side */
    uint16_t lport, rport;
    int64_t error;                      /* why it broke off (CLOSED), for the program */
    int parent;                         /* the listener it came to, until accepted; else -1 */
    uint32_t backlog;                   /* LISTEN: how many may wait */

    /* Sending. Byte i of sbuf (from s_head) has sequence number snd_una + i. */
    uint32_t iss, snd_una, snd_nxt, snd_max, snd_wnd;
    uint8_t sbuf[SBUF];
    uint32_t s_head, s_len;
    int fin_queued, fin_sent, fin_acked;
    uint32_t mss, cwnd, ssthresh;
    int dupacks;
    uint32_t rto;                       /* ms */
    uint32_t srtt, rttvar;              /* ms, 0 = not measured yet */
    uint32_t rtt_seq;                   /* timing the segment that ends here */
    uint64_t rtt_start;                 /* 0: not timing one */
    uint64_t rtx_at;                    /* resend at, 0 = nothing in flight */
    int retries;
    uint64_t shut_since;                /* their window is shut, and probed: since when; else 0 */

    /* Receiving. */
    uint32_t irs, rcv_nxt, rcv_adv;     /* rcv_adv: the window we last told them */
    uint8_t rbuf[RBUF];
    uint32_t r_head, r_len;
    int fin_rcvd;
    uint64_t linger_until;              /* TIME_WAIT / FIN_WAIT_2 end */

    /* Calls answered later. Several threads may wait in one accept or
       recv: the first that came is served first. */
    int64_t c_connect;                  /* -1: none */
    struct waiters accepters, receivers, senders;   /* size: the most wanted; what is queued */
    uint64_t connect_deadline;
    uint64_t connect_started;           /* when connect_call sent the SYN */
};

static struct conn conns[CONNS];
static uint16_t next_port;

/* Testing only (netd --drop N): lose every Nth TCP segment, in and out, to
   see the resending work. 0: lose nothing. */
uint32_t tcp_drop_every;
static uint32_t drop_count;
static int lose(void) { return tcp_drop_every && ++drop_count % tcp_drop_every == 0; }

static union {                          /* replies: a header and up to NET_DATA_MAX bytes */
    struct net_reply r;
    uint8_t bytes[sizeof(struct net_reply) + NET_DATA_MAX];
} out;

/* Sequence numbers wrap around at 2^32: compare by the signed difference. */
static int seq_lt(uint32_t a, uint32_t b) { return (int32_t)(a - b) < 0; }
static int seq_le(uint32_t a, uint32_t b) { return (int32_t)(a - b) <= 0; }

static uint32_t rwnd(const struct conn *c)              /* room we have left */
{
    uint32_t room = RBUF - c->r_len;
    return room > 65535 ? 65535 : room;
}

/* ---- segments out -------------------------------------------------------- */

static void send_raw(uint32_t dst, uint16_t sport, uint16_t dport, uint32_t seq, uint32_t ack,
                     uint8_t flags, uint16_t wnd, const uint8_t *opt, uint32_t optlen,
                     const struct conn *c, uint32_t off, uint32_t len)
{
    static uint8_t s[IP_MTU];
    uint32_t hlen = 20 + optlen;
    put16(s, sport);
    put16(s + 2, dport);
    put32(s + 4, seq);
    put32(s + 8, ack);
    s[12] = (uint8_t)(hlen / 4 << 4);   /* the header's length, in 32-bit words */
    s[13] = flags;
    put16(s + 14, wnd);
    put16(s + 16, 0);
    put16(s + 18, 0);                   /* urgent pointer: unused */
    memcpy(s + 20, opt, optlen);
    for (uint32_t i = 0; i < len; i++)  /* the data, out of the ring */
        s[hlen + i] = c->sbuf[(c->s_head + off + i) % SBUF];
    put16(s + 16, pseudo_checksum(ip_source(dst), dst, IP_TCP, s, hlen + len));
    if (lose()) return;
    stats.tcp_out++;
    if (flags & F_RST) stats.tcp_rst_out++;
    ip_send(dst, IP_TCP, s, hlen + len);
}

/* A segment of connection c: data from sbuf offset `off` (bytes after snd_una). */
static void send_seg(struct conn *c, uint32_t seq, uint8_t flags, uint32_t off, uint32_t len)
{
    uint8_t opt[4];
    uint32_t optlen = 0;
    if (flags & F_SYN) {                /* MSS option: the most we take per segment */
        opt[0] = 2; opt[1] = 4; put16(opt + 2, OUR_MSS);
        optlen = 4;
    }
    if (c->state != SYN_SENT)
        flags |= F_ACK;
    c->rcv_adv = c->rcv_nxt + rwnd(c);
    send_raw(c->rip, c->lport, c->rport, seq, c->rcv_nxt, flags, (uint16_t)rwnd(c),
             opt, optlen, c, off, len);
}

static void send_ack(struct conn *c) { send_seg(c, c->snd_nxt, 0, 0, 0); }

static void arm_rtx(struct conn *c)
{
    c->rtx_at = now_ms() + c->rto;
    want_timer(c->rtx_at);
}

/* Send what the windows allow: new data, then the FIN once all data is out. */
static void output(struct conn *c)
{
    if (c->state == SYN_SENT || c->state == CLOSED || c->state == FREE ||
        c->state == LISTEN || c->state == SYN_RCVD || c->state == BOUND)
        return;
    for (;;) {
        uint32_t sent = c->snd_nxt - c->snd_una;            /* in flight */
        if (c->fin_sent || c->fin_acked) return;
        uint32_t wnd = c->snd_wnd < c->cwnd ? c->snd_wnd : c->cwnd;
        uint32_t avail = c->s_len - sent;
        uint32_t room = wnd > sent ? wnd - sent : 0;
        if (!avail) break;
        if (!room) {
            /* Their window is shut: a timer will probe it with one byte. */
            if (!c->rtx_at) arm_rtx(c);
            return;
        }
        uint32_t n = avail < room ? avail : room;
        if (n > c->mss) n = c->mss;
        if (!c->rtt_start) {            /* time this segment's round trip */
            c->rtt_start = now_ms();
            c->rtt_seq = c->snd_nxt + n;
        }
        send_seg(c, c->snd_nxt, n == avail ? F_PSH : 0, sent, n);
        c->snd_nxt += n;
        if (seq_lt(c->snd_max, c->snd_nxt)) c->snd_max = c->snd_nxt;
        if (!c->rtx_at) arm_rtx(c);
    }
    if (c->fin_queued && c->snd_nxt - c->snd_una == c->s_len) {
        send_seg(c, c->snd_nxt, F_FIN, 0, 0);
        c->snd_nxt++;
        if (seq_lt(c->snd_max, c->snd_nxt)) c->snd_max = c->snd_nxt;
        c->fin_sent = 1;
        if (c->state == ESTABLISHED) c->state = FIN_WAIT_1;
        else if (c->state == CLOSE_WAIT) c->state = LAST_ACK;
        if (!c->rtx_at) arm_rtx(c);
    }
}

/* ---- calls answered later ----------------------------------------------------- */

static uint32_t handle_of(const struct conn *c)
{
    return HANDLE_TCP << 24 | (uint32_t)c->gen << 8 | (uint32_t)(c - conns);
}

static void reply(int64_t client, int64_t status, uint32_t len)
{
    memset(&out.r, 0, sizeof out.r);
    out.r.status = status;
    out.r.len = len;
    sys_reply((uint64_t)client, &out, sizeof out.r + len);
}

static void wake_connect(struct conn *c, int64_t status)
{
    if (c->c_connect < 0) return;
    memset(&out.r, 0, sizeof out.r);
    out.r.status = status;
    if (!status) {
        out.r.handle = handle_of(c);
        out.r.local_port = c->lport;
    }
    sys_reply((uint64_t)c->c_connect, &out, sizeof out.r);
    c->c_connect = -1;
}

/* The next connection to accept from listener l; NULL: none yet. */
static struct conn *to_accept(const struct conn *l)
{
    for (int i = 0; i < CONNS; i++)
        if (conns[i].state != FREE && conns[i].parent == l - conns && conns[i].state != SYN_RCVD)
            return &conns[i];
    return 0;
}

/* A connection waits to be accepted, and the program is waiting for one. */
static void wake_accept(struct conn *l)
{
    struct conn *c;
    while (l->accepters.n && (c = to_accept(l))) {
        c->parent = -1;                 /* the program's now */
        c->owner = l->owner;
        memset(&out.r, 0, sizeof out.r);
        out.r.handle = handle_of(c);
        out.r.ip = c->rip;
        out.r.port = c->rport;
        out.r.local_port = c->lport;
        sys_reply((uint64_t)waiter_next(&l->accepters).client, &out, sizeof out.r);
    }
}

static void wake_send(struct conn *c)
{
    while (c->senders.n && (c->state == CLOSED || c->s_len <= SBUF_SOFT)) {
        struct waiter w = waiter_next(&c->senders);
        if (c->state == CLOSED) reply(w.client, c->error, 0);
        else reply(w.client, 0, w.size);
    }                                   /* else: still too much queued: they wait on */
}

static void window_update(struct conn *c);

/* Has NET_TCP_RECV something to say at once: data, the end, an error? */
static int can_recv(const struct conn *c) { return c->r_len || c->fin_rcvd || c->state == CLOSED; }

static void wake_recv(struct conn *c)
{
    while (c->receivers.n && can_recv(c)) {
        struct waiter w = waiter_next(&c->receivers);
        if (!c->r_len) {                /* the end of the stream, or it broke off */
            reply(w.client, c->fin_rcvd ? 0 : c->error, 0);
            continue;
        }
        uint32_t n = c->r_len < w.size ? c->r_len : w.size;
        for (uint32_t i = 0; i < n; i++)
            out.r.data[i] = c->rbuf[(c->r_head + i) % RBUF];
        c->r_head = (c->r_head + n) % RBUF;
        c->r_len -= n;
        reply(w.client, 0, n);          /* reply() leaves data[] alone */
        window_update(c);
    }
}

/* The program read: if that opened the window a good deal, say so now
   (otherwise a sender stopped by a full window would wait for a timer). */
static void window_update(struct conn *c)
{
    if (c->state == CLOSED || c->state == SYN_SENT) return;
    if (c->fin_rcvd) return;            /* they send no more, and may be gone: a reset would come */
    uint32_t told = c->rcv_adv - c->rcv_nxt;
    if (rwnd(c) >= told + 2 * c->mss || (told < c->mss && rwnd(c) >= c->mss))
        send_ack(c);
}

/* ---- the end of a connection ---------------------------------------------- */

static void release(struct conn *c)
{
    if (c->state != LISTEN && c->state != FREE && c->rip)
        fw_tcp_closed(c->rip, c->rport, c->lport);  /* its stragglers still get a reset */
    c->state = FREE;
    c->gen++;
}

/* A place for a new connection. When all are taken: that of the finished one
   that has waited longest for stragglers, or many short connections in a row
   would keep everybody out for TIME_WAIT_MS. NULL: all are in use. */
static struct conn *free_conn(void)
{
    struct conn *oldest = 0;
    for (int i = 0; i < CONNS; i++) {
        struct conn *c = &conns[i];
        if (c->state == FREE) return c;
        if (c->state == TIME_WAIT && !c->owner && (!oldest || c->linger_until < oldest->linger_until))
            oldest = c;
    }
    if (oldest) release(oldest);
    return oldest;
}

/* Both sides are done. A program that has not closed its handle yet keeps
   the connection: it may still have data to read, and then sees the end. */
static void finished(struct conn *c)
{
    if (!c->owner) {
        release(c);
        return;
    }
    c->state = CLOSED;
    c->error = RAT_EPIPE;               /* for sending; reading ends with 0 (fin_rcvd) */
    c->rtx_at = 0;
}

/* It broke off (reset, gave up): wake whoever waits; free it if the program
   has closed its handle already, else keep it until it does. */
static void broken(struct conn *c, int64_t error)
{
    int unborn = c->c_connect >= 0 || c->parent >= 0;  /* the program never got a handle */
    c->state = CLOSED;
    c->error = error;
    c->rtx_at = 0;
    wake_connect(c, error);
    wake_send(c);
    wake_recv(c);
    if (!c->owner || unborn)
        release(c);
}

static void reset(struct conn *c)        /* we break it off: tell them */
{
    send_raw(c->rip, c->lport, c->rport, c->snd_nxt, c->rcv_nxt, F_RST | F_ACK, 0, 0, 0, c, 0, 0);
}

/* ---- segments in ------------------------------------------------------------- */

static struct conn *find(uint32_t rip, uint16_t rport, uint16_t lport)
{
    for (int i = 0; i < CONNS; i++) {
        struct conn *c = &conns[i];
        if (c->state != FREE && c->state != LISTEN && c->rip == rip && c->rport == rport &&
            c->lport == lport)
            return c;
    }
    return 0;
}

/* Our FIN has been acknowledged. */
static void fin_was_acked(struct conn *c)
{
    c->fin_acked = 1;
    if (c->state == FIN_WAIT_1) {
        c->state = FIN_WAIT_2;          /* they may still send; but not for ever */
        if (!c->owner) {                /* (a program that only shut down may wait long) */
            c->linger_until = now_ms() + FIN_WAIT_2_MS;
            want_timer(c->linger_until);
        }
    } else if (c->state == CLOSING) {
        c->state = TIME_WAIT;
        c->linger_until = now_ms() + TIME_WAIT_MS;
        want_timer(c->linger_until);
    } else if (c->state == LAST_ACK) {
        finished(c);
    }
}

static void got_ack(struct conn *c, uint32_t ack, uint32_t wnd, int has_data)
{
    if (seq_lt(c->snd_max, ack))        /* acknowledges what we never sent */
        return;
    if (seq_le(ack, c->snd_una)) {
        /* A duplicate: the same number again, from a segment without data.
           Three in a row: a segment was lost and later ones arrived. */
        if (ack == c->snd_una && !has_data && wnd == c->snd_wnd && c->snd_max != c->snd_una &&
            ++c->dupacks == 3) {
            uint32_t flight = c->snd_max - c->snd_una;
            c->ssthresh = flight / 2 > 2 * c->mss ? flight / 2 : 2 * c->mss;
            c->cwnd = c->ssthresh;
            uint32_t n = c->s_len < c->mss ? c->s_len : c->mss;     /* fast retransmit */
            if (n) {
                stats.tcp_resent++;
                send_seg(c, c->snd_una, 0, 0, n);
            }
            c->rtt_start = 0;           /* Karn: never time a resent segment */
        }
        if (!wnd) c->retries = 0;       /* alive, only full: not a failure */
        if (wnd && c->shut_since) {     /* open again: the probes' long waits end */
            c->shut_since = 0;
            c->retries = 0;
            c->rto = c->srtt + 4 * c->rttvar < RTO_MIN ? RTO_MIN : c->srtt + 4 * c->rttvar;
            if (c->rtx_at) arm_rtx(c);
        }
        c->snd_wnd = wnd;
        return;
    }
    uint32_t acked = ack - c->snd_una;
    c->dupacks = 0;
    if (c->rtt_start && seq_le(c->rtt_seq, ack)) {      /* a round trip measured */
        uint32_t m = (uint32_t)(now_ms() - c->rtt_start);
        if (!c->srtt) {
            c->srtt = m ? m : 1;
            c->rttvar = m / 2;
        } else {
            uint32_t d = m > c->srtt ? m - c->srtt : c->srtt - m;
            c->rttvar = (3 * c->rttvar + d) / 4;
            c->srtt = (7 * c->srtt + m) / 8;
        }
        c->rto = c->srtt + 4 * c->rttvar;
        if (c->rto < RTO_MIN) c->rto = RTO_MIN;
        if (c->rto > RTO_MAX) c->rto = RTO_MAX;
        c->rtt_start = 0;
    }
    uint32_t data = acked < c->s_len ? acked : c->s_len;
    c->s_head = (c->s_head + data) % SBUF;
    c->s_len -= data;
    c->snd_una = ack;
    if (seq_lt(c->snd_nxt, c->snd_una)) c->snd_nxt = c->snd_una;
    c->snd_wnd = wnd;
    if (wnd) c->shut_since = 0;
    if (c->cwnd < c->ssthresh)          /* slow start */
        c->cwnd += acked < c->mss ? acked : c->mss;
    else                                /* congestion avoidance */
        c->cwnd += c->mss * c->mss / c->cwnd + 1;
    c->retries = 0;
    c->rtx_at = 0;
    if (c->snd_una != c->snd_max) arm_rtx(c);           /* more still in flight */
    if (acked > data && c->fin_queued && !c->fin_acked) {
        c->fin_sent = 1;                /* (a timeout may have taken it back, to send it again) */
        fin_was_acked(c);
    }
}

/* Their SYN's options: we only look for the MSS (the most they take per segment). */
static void read_mss(struct conn *c, const uint8_t *opts, uint32_t optlen)
{
    c->mss = 536;                       /* the default when they say nothing */
    for (uint32_t i = 0; i < optlen; ) {
        uint8_t kind = opts[i];
        if (kind == 0) break;
        if (kind == 1) { i++; continue; }
        if (i + 1 >= optlen || opts[i + 1] < 2 || i + opts[i + 1] > optlen) break;
        if (kind == 2 && opts[i + 1] == 4) c->mss = get16(opts + i + 2);
        i += opts[i + 1];
    }
    if (c->mss > OUR_MSS) c->mss = OUR_MSS;
    if (c->mss < 64) c->mss = 64;
}

/* The handshake is done: start the windows, and take the SYN's round trip
   as the first estimate. */
static void established(struct conn *c)
{
    c->cwnd = 10 * c->mss < 14600 ? 10 * c->mss : (14600 > 2 * c->mss ? 14600 : 2 * c->mss);
    c->ssthresh = 1u << 30;
    c->retries = 0;
    c->rtx_at = 0;
    if (c->rtt_start) {
        uint32_t m = (uint32_t)(now_ms() - c->rtt_start);
        c->srtt = m ? m : 1;
        c->rttvar = m / 2;
        c->rto = c->srtt + 4 * c->rttvar < RTO_MIN ? RTO_MIN : c->srtt + 4 * c->rttvar;
        c->rtt_start = 0;
    }
    c->state = ESTABLISHED;
}

static void conn_input(struct conn *c, uint32_t seq, uint32_t ack, uint8_t flags, uint32_t wnd,
                       const uint8_t *opts, uint32_t optlen, const uint8_t *data, uint32_t len)
{
    if (c->state == SYN_SENT) {
        if ((flags & F_ACK) && ack != c->iss + 1) {     /* not about our SYN */
            if (!(flags & F_RST))
                send_raw(c->rip, c->lport, c->rport, ack, 0, F_RST, 0, 0, 0, c, 0, 0);
            return;
        }
        if (flags & F_RST) {
            stats.tcp_rst_in++;
            if (flags & F_ACK) broken(c, RAT_ECONNREFUSED);    /* nobody listens there */
            return;
        }
        if (!(flags & F_SYN) || !(flags & F_ACK))
            return;                     /* (both sides opening at once: not supported) */
        c->irs = seq;
        c->rcv_nxt = seq + 1;           /* their SYN takes one number */
        c->snd_una = ack;
        c->snd_wnd = wnd;
        read_mss(c, opts, optlen);
        established(c);
        send_ack(c);                    /* the handshake's third message */
        wake_connect(c, 0);
        return;
    }

    if (c->state == SYN_RCVD) {         /* we answered their SYN; now their ACK */
        if (flags & F_RST) {
            release(c);                 /* they changed their mind */
            return;
        }
        if (flags & F_SYN) {            /* their SYN again: our SYN-ACK was lost */
            send_seg(c, c->iss, F_SYN, 0, 0);
            return;
        }
        if (!(flags & F_ACK)) return;
        if (ack != c->iss + 1) {
            send_raw(c->rip, c->lport, c->rport, ack, 0, F_RST, 0, 0, 0, c, 0, 0);
            return;
        }
        c->snd_una = ack;
        c->snd_wnd = wnd;
        established(c);
        if (c->parent >= 0) wake_accept(&conns[c->parent]);
        if (!len && !(flags & F_FIN)) return;
        /* data with the ACK: on, as in any established connection */
    }

    if (c->state == CLOSED) return;

    if (flags & F_RST) {                /* only believed if it fits where we are */
        if (seq_le(c->rcv_nxt, seq) && seq_lt(seq, c->rcv_nxt + (rwnd(c) ? rwnd(c) : 1))) {
            stats.tcp_rst_in++;
            if (c->state == TIME_WAIT || c->state == LAST_ACK) finished(c);
            else broken(c, RAT_ECONNRESET);
        }
        return;
    }
    if (flags & F_SYN) {                /* their SYN again: our ACK was lost */
        send_ack(c);
        return;
    }
    if (!(flags & F_ACK)) return;
    got_ack(c, ack, wnd, len > 0);
    if (c->state == FREE || c->state == CLOSED) return; /* LAST_ACK, done */

    /* Data and FIN. Only what starts at rcv_nxt is taken; what we have
       already is cut off the front, what is ahead of a gap is dropped. */
    int fin = flags & F_FIN;
    if (len || fin) {
        if (seq_lt(seq, c->rcv_nxt)) {
            uint32_t dup = c->rcv_nxt - seq;
            if (dup >= len + (fin ? 1u : 0u)) {         /* all old: they missed our ACK */
                send_ack(c);
                return;
            }
            if (dup > len) dup = len;
            data += dup;
            len -= dup;
            seq += dup;
        }
        if (seq != c->rcv_nxt || c->fin_rcvd) {         /* a gap before it: drop */
            send_ack(c);
            return;
        }
        if (!c->owner) {                /* closed: nobody will read it, but take it */
            c->rcv_nxt += len;
        } else {
            uint32_t room = RBUF - c->r_len;
            if (len > room) { len = room; fin = 0; }    /* beyond the window */
            for (uint32_t i = 0; i < len; i++)
                c->rbuf[(c->r_head + c->r_len + i) % RBUF] = data[i];
            c->r_len += len;
            c->rcv_nxt += len;
        }
        if (fin) {
            c->rcv_nxt++;               /* the FIN takes one number too */
            c->fin_rcvd = 1;
            if (c->state == ESTABLISHED) {
                c->state = CLOSE_WAIT;
            } else if (c->state == FIN_WAIT_1) {
                c->state = c->fin_acked ? TIME_WAIT : CLOSING;
            } else if (c->state == FIN_WAIT_2) {
                c->state = TIME_WAIT;
            }
            if (c->state == TIME_WAIT) {
                c->rtx_at = 0;
                c->linger_until = now_ms() + TIME_WAIT_MS;
                want_timer(c->linger_until);
            }
        }
        send_ack(c);
        wake_recv(c);
    } else if (seq_lt(seq, c->rcv_nxt)) {
        send_ack(c);                    /* an old number and no data: are we still here? (keepalive) */
    }
    output(c);                          /* the ACK may have opened the window */
    wake_send(c);
}

/* A SYN to a port somebody listens on: a new connection, if there is room
   in the backlog. We answer SYN-ACK and wait for their ACK (SYN_RCVD).
   Returns NULL when nobody listens there (the caller answers with a reset). */
static struct conn *listener_syn(uint32_t src, uint32_t dst, uint16_t sport, uint16_t dport,
                                 uint32_t seq, uint32_t wnd, const uint8_t *opts, uint32_t optlen)
{
    struct conn *l = 0;
    for (int i = 0; i < CONNS && !l; i++)
        if (conns[i].state == LISTEN && conns[i].lport == dport &&
            (!conns[i].lip || conns[i].lip == dst))     /* (bound to 127.0.0.1: only us) */
            l = &conns[i];
    if (!l) return 0;
    uint32_t waiting = 0;
    for (int i = 0; i < CONNS; i++)
        if (conns[i].state != FREE && conns[i].parent == l - conns) waiting++;
    struct conn *c = waiting < l->backlog ? free_conn() : 0;
    if (!c)
        return l;                       /* full: ignore it; they will try again */
    uint16_t gen = c->gen;
    memset(c, 0, sizeof *c);
    c->gen = gen;
    c->parent = (int)(l - conns);
    c->owner = l->owner;
    c->owner_uid = l->owner_uid;
    c->rip = src;
    c->rport = sport;
    c->lport = dport;
    c->irs = seq;
    c->rcv_nxt = seq + 1;
    c->iss = random32();
    c->snd_una = c->iss;
    c->snd_nxt = c->snd_max = c->iss + 1;
    c->snd_wnd = wnd;
    read_mss(c, opts, optlen);
    c->rto = 1000;
    c->c_connect = -1;
    c->state = SYN_RCVD;
    stats.tcp_passive++;
    c->rtt_start = now_ms();
    send_seg(c, c->iss, F_SYN, 0, 0);   /* SYN-ACK: in SYN_RCVD, send_seg adds the ACK */
    arm_rtx(c);
    return c;
}

void tcp_input(uint32_t src, uint32_t dst, const uint8_t *s, uint32_t len)
{
    if (len < 20 || pseudo_checksum(src, dst, IP_TCP, s, len) != 0) {
        stats.tcp_bad++;
        return;
    }
    if (lose()) return;
    stats.tcp_in++;
    uint32_t hlen = (uint32_t)(s[12] >> 4) * 4;
    if (hlen < 20 || hlen > len) return;
    uint16_t sport = get16(s), dport = get16(s + 2);
    uint32_t seq = get32(s + 4), ack = get32(s + 8);
    uint8_t flags = s[13];
    uint32_t wnd = get16(s + 14);
    struct conn *c = find(src, sport, dport);
    if (!c && (flags & (F_SYN | F_ACK | F_RST)) == F_SYN && ip_is_local(dst)) {
        c = listener_syn(src, dst, sport, dport, seq, wnd, s + 20, hlen - 20);
        if (c) return;
    }
    if (!c) {
        tcp_refuse(src, dst, s, len);   /* nobody here: say so */
        return;
    }
    conn_input(c, seq, ack, flags, wnd, s + 20, hlen - 20, s + hlen, len - hlen);
}

/* A reset for a segment nobody takes: nobody listens there, or the
   firewall rejects it (never answer a reset). */
void tcp_refuse(uint32_t src, uint32_t dst, const uint8_t *s, uint32_t len)
{
    uint32_t hlen = len >= 20 ? (uint32_t)(s[12] >> 4) * 4 : 0;
    if (hlen < 20 || hlen > len) return;
    uint8_t flags = s[13];
    if (flags & F_RST || !ip_is_local(dst)) return;
    uint16_t sport = get16(s), dport = get16(s + 2);
    uint32_t seq = get32(s + 4), ack = get32(s + 8);
    uint32_t dlen = len - hlen + (flags & F_SYN ? 1u : 0u) + (flags & F_FIN ? 1u : 0u);
    static const struct conn none;
    if (flags & F_ACK)
        send_raw(src, dport, sport, ack, 0, F_RST, 0, 0, 0, &none, 0, 0);
    else
        send_raw(src, dport, sport, 0, seq + dlen, F_RST | F_ACK, 0, 0, 0, &none, 0, 0);
}

int tcp_known(uint32_t rip, uint16_t rport, uint16_t lport) { return find(rip, rport, lport) != 0; }

uint64_t tcp_listener(uint16_t lport, uint32_t *uid)
{
    for (int i = 0; i < CONNS; i++)
        if (conns[i].state == LISTEN && conns[i].lport == lport && conns[i].owner) {
            *uid = conns[i].owner_uid;
            return conns[i].owner;
        }
    return 0;
}

/* ---- timers -------------------------------------------------------------------- */

/* A connection we started got no answer: say so, and whether the
   firewall dropped anything from them meanwhile (it should not: their
   answer belongs to the connection). */
static void say_no_answer(const struct conn *c)
{
    char ip[16];
    netconf_ip_text(c->rip, ip);
    rat_printf("netd: no answer from %s:%u to our connection attempt from port %u\n", ip, c->rport, c->lport);
    uint32_t n = fw_dropped_from(c->rip, c->connect_started);
    if (n)
        rat_printf("netd:   the firewall dropped %u segments from it meanwhile\n", n);
}

static void timeout(struct conn *c)
{
    c->rtx_at = 0;
    if (c->state == SYN_SENT || c->state == SYN_RCVD) {
        if (++c->retries > 5) {
            if (c->state == SYN_RCVD) release(c);
            else { say_no_answer(c); broken(c, RAT_ETIMEOUT); }
            return;
        }
        c->rto = c->rto * 2 > RTO_MAX ? RTO_MAX : c->rto * 2;
        c->rtt_start = 0;
        stats.tcp_resent++;
        send_seg(c, c->iss, F_SYN, 0, 0);
        arm_rtx(c);
        return;
    }
    if (c->s_len && !c->snd_wnd) {
        /* Their window is shut: probe it with one byte, in case the update
           that opens it was lost. Not a failure as long as they answer
           (got_ack) -- but nobody waits for ever for a program that has
           closed its end. The byte stays to be sent: once the window opens,
           output() starts with it. */
        uint64_t now = now_ms();
        if (!c->shut_since) c->shut_since = now;
        if (++c->retries > RETRIES || (!c->owner && now - c->shut_since > SHUT_MS)) {
            reset(c);
            broken(c, RAT_ETIMEOUT);
            return;
        }
        send_seg(c, c->snd_una, 0, 0, 1);
        if (seq_lt(c->snd_max, c->snd_una + 1)) c->snd_max = c->snd_una + 1;
        c->snd_nxt = c->snd_una;
        if (c->fin_sent && !c->fin_acked) c->fin_sent = 0;
        c->rtt_start = 0;
        c->rto = c->rto * 2 > RTO_MAX ? RTO_MAX : c->rto * 2;
        arm_rtx(c);
        return;
    }
    if (c->snd_una == c->snd_max) return;               /* all acknowledged meanwhile */
    if (++c->retries > RETRIES) {       /* they are gone */
        reset(c);
        broken(c, RAT_ETIMEOUT);
        return;
    }
    /* A loss: start again from the first unacknowledged byte, one segment
       at a time (go-back-N), and slow down. */
    uint32_t flight = c->snd_max - c->snd_una;
    c->ssthresh = flight / 2 > 2 * c->mss ? flight / 2 : 2 * c->mss;
    c->cwnd = c->mss;
    c->rto = c->rto * 2 > RTO_MAX ? RTO_MAX : c->rto * 2;
    c->rtt_start = 0;
    c->snd_nxt = c->snd_una;
    stats.tcp_resent++;
    if (c->fin_sent && !c->fin_acked) c->fin_sent = 0;  /* to be sent again too */
    output(c);
    if (!c->rtx_at) arm_rtx(c);
}

void tcp_tick(void)
{
    uint64_t now = now_ms();
    for (int i = 0; i < CONNS; i++) {
        struct conn *c = &conns[i];
        if (c->state == FREE) continue;
        if (c->rtx_at && now >= c->rtx_at) timeout(c);
        if (c->state == FREE) continue;
        if (c->c_connect >= 0 && now >= c->connect_deadline) {
            if (c->state == SYN_SENT) say_no_answer(c);
            reset(c);
            broken(c, RAT_ETIMEOUT);
            continue;
        }
        int64_t late;
        while ((late = waiter_late(&c->receivers, now)) >= 0) reply(late, RAT_ETIMEOUT, 0);
        while ((late = waiter_late(&c->accepters, now)) >= 0) reply(late, RAT_ETIMEOUT, 0);
        int lingers = c->state == TIME_WAIT || (c->state == FIN_WAIT_2 && !c->owner);
        if (lingers && now >= c->linger_until) {
            finished(c);
            continue;
        }
        if (c->rtx_at) want_timer(c->rtx_at);
        if (c->c_connect >= 0) want_timer(c->connect_deadline);
        if (lingers) want_timer(c->linger_until);
    }
}

/* ---- calls from programs -------------------------------------------------------- */

static void do_close(struct conn *c)
{
    /* Another thread of the program may still wait on the handle: it is gone. */
    while (c->accepters.n) reply(waiter_next(&c->accepters).client, RAT_EBADF, 0);
    while (c->receivers.n) reply(waiter_next(&c->receivers).client, RAT_EBADF, 0);
    while (c->senders.n) reply(waiter_next(&c->senders).client, RAT_EBADF, 0);
    c->owner = 0;
    if (c->state == BOUND) {
        release(c);
        return;
    }
    if (c->state == LISTEN) {           /* and the connections nobody accepted */
        for (int i = 0; i < CONNS; i++) {
            struct conn *k = &conns[i];
            if (k->state == FREE || k->parent != c - conns) continue;
            if (k->state != CLOSED) reset(k);
            release(k);
        }
        release(c);
        return;
    }
    if (c->state == CLOSED || c->state == SYN_SENT || c->state == SYN_RCVD) {
        if (c->state != CLOSED) reset(c);
        release(c);
        return;
    }
    if (c->r_len) {
        /* Data arrived that the program will never read: the other side
           should know its message was not taken (RFC 2525). */
        reset(c);
        release(c);
        return;
    }
    if (c->state == FIN_WAIT_2) {       /* shut down before: they have this long to end too */
        c->linger_until = now_ms() + FIN_WAIT_2_MS;
        want_timer(c->linger_until);
    }
    c->fin_queued = 1;
    output(c);
}

static struct conn *by_handle(uint64_t pid, uint32_t h)
{
    uint32_t i = h & 0xFF;
    if (h >> 24 != HANDLE_TCP || i >= CONNS) return 0;
    struct conn *c = &conns[i];
    if (c->state == FREE || c->gen != (uint16_t)(h >> 8) || c->owner != pid)
        return 0;
    return c;
}

/* An "ephemeral" port nobody uses, 49200..60999; 0: all are taken. */
static uint16_t free_port(void)
{
    if (!next_port) next_port = (uint16_t)(49200 + random32() % 11800);
    for (int tries = 0; tries < 11800; tries++) {
        uint16_t p = next_port++;
        if (next_port > 60999) next_port = 49200;
        int used = 0;
        for (int i = 0; i < CONNS; i++)
            if (conns[i].state != FREE && conns[i].lport == p) used = 1;
        if (!used) return p;
    }
    return 0;
}

static void connect_call(int64_t client, const struct net_request *rq)
{
    if (!nif.ip && !ip_is_local(rq->ip)) { reply(client, no_address(), 0); return; }
    if (!rq->ip || !rq->port) { reply(client, RAT_EINVAL, 0); return; }
    /* From the port a NET_TCP_BIND took, or any. */
    struct conn *c = rq->handle ? by_handle(caller_pid, rq->handle) : free_conn();
    if (!c) { reply(client, rq->handle ? RAT_EBADF : RAT_EAGAIN, 0); return; }
    if (rq->handle && c->state != BOUND) { reply(client, RAT_EINVAL, 0); return; }
    uint16_t lport = rq->handle ? c->lport : free_port();
    if (find(rq->ip, rq->port, lport)) { reply(client, RAT_EADDRINUSE, 0); return; }
    int fw = fw_out(IP_TCP, rq->ip, rq->port, lport, -1, 0, caller_pid, caller_uid);
    if (fw != NET_FW_ALLOW) { reply(client, fw_status_error(fw), 0); return; }

    uint16_t gen = c->gen;
    memset(c, 0, sizeof *c);
    c->gen = gen;
    c->lport = lport;
    c->parent = -1;
    c->owner = caller_pid;
    c->owner_uid = caller_uid;
    c->rip = rq->ip;
    c->rport = rq->port;
    c->iss = random32();                /* where our numbers start: not guessable */
    c->snd_una = c->iss;
    c->snd_nxt = c->snd_max = c->iss + 1;   /* the SYN takes one number */
    c->mss = 536;
    c->rto = 1000;                      /* until a round trip is measured */
    c->c_connect = client;
    c->connect_started = now_ms();
    c->connect_deadline = c->connect_started + (rq->timeout_ms ? rq->timeout_ms : CONNECT_TIMEOUT_MS);
    c->state = SYN_SENT;
    stats.tcp_active++;
    sys_watch(caller_pid);        /* to close what it leaves open */
    c->rtt_start = now_ms();
    send_seg(c, c->iss, F_SYN, 0, 0);
    arm_rtx(c);
    want_timer(c->connect_deadline);
}

/* NET_TCP_BIND and NET_TCP_LISTEN: take a port. One program has it, whatever
   the address (the firewall asks whose a port is). */
static void listen_call(int64_t client, const struct net_request *rq)
{
    uint32_t backlog = rq->size < 1 ? 1 : rq->size > BACKLOG_MAX ? BACKLOG_MAX : rq->size;
    struct conn *c;
    if (rq->op == NET_TCP_LISTEN && rq->handle) {   /* on the port it has */
        c = by_handle(caller_pid, rq->handle);
        if (!c || c->state != BOUND) { reply(client, c ? RAT_EINVAL : RAT_EBADF, 0); return; }
        c->state = LISTEN;
        c->backlog = backlog;
        memset(&out.r, 0, sizeof out.r);
        out.r.handle = handle_of(c);
        out.r.local_port = c->lport;
        sys_reply((uint64_t)client, &out, sizeof out.r);
        return;
    }
    uint16_t port = rq->port;
    if (port && port < 1024 && caller_uid != RAT_ROOT_UID) { reply(client, RAT_EACCES, 0); return; }
    if (rq->ip && !ip_is_local(rq->ip)) { reply(client, RAT_EADDRNOTAVAIL, 0); return; }
    for (int i = 0; i < CONNS; i++) {
        if ((conns[i].state == LISTEN || conns[i].state == BOUND) && conns[i].lport == port && port) {
            reply(client, RAT_EADDRINUSE, 0);
            return;
        }
    }
    c = free_conn();
    if (!c || (!port && !(port = free_port()))) { reply(client, RAT_EAGAIN, 0); return; }
    uint16_t gen = c->gen;
    memset(c, 0, sizeof *c);
    c->gen = gen;
    c->state = rq->op == NET_TCP_BIND ? BOUND : LISTEN;
    c->lport = port;
    c->lip = rq->ip;
    c->owner = caller_pid;
    c->owner_uid = caller_uid;
    c->parent = -1;
    c->backlog = backlog;
    c->c_connect = -1;
    sys_watch(caller_pid);
    memset(&out.r, 0, sizeof out.r);
    out.r.handle = handle_of(c);
    out.r.local_port = port;
    sys_reply((uint64_t)client, &out, sizeof out.r);
}

void tcp_call(int64_t client, struct net_request *rq, uint64_t len)
{
    if (rq->op == NET_TCP_CONNECT) {
        connect_call(client, rq);
        return;
    }
    if (rq->op == NET_TCP_LISTEN || rq->op == NET_TCP_BIND) {
        listen_call(client, rq);
        return;
    }
    struct conn *c = by_handle(caller_pid, rq->handle);
    if (!c) {
        reply(client, RAT_EBADF, 0);
        return;
    }
    int nowait = rq->flags & NET_NOWAIT;
    if ((c->state == LISTEN || c->state == BOUND) && rq->op != NET_TCP_ACCEPT && rq->op != NET_TCP_CLOSE) {
        reply(client, RAT_EINVAL, 0);
        return;
    }
    switch (rq->op) {
    case NET_TCP_ACCEPT:
        if (c->state != LISTEN)
            reply(client, RAT_EINVAL, 0);
        else if (nowait && !to_accept(c))
            reply(client, RAT_EAGAIN, 0);
        else if (!waiter_add(&c->accepters, client, 0, rq->timeout_ms))
            reply(client, RAT_EFULL, 0);
        else
            wake_accept(c);
        break;
    case NET_TCP_SHUTDOWN:
        if (c->state == CLOSED) {
            reply(client, c->error, 0);
        } else {
            c->fin_queued = 1;
            output(c);
            reply(client, 0, 0);
        }
        break;
    case NET_TCP_SEND:
        if (rq->size > NET_DATA_MAX || len < sizeof *rq + rq->size) {
            reply(client, RAT_EINVAL, 0);
        } else if (c->state == CLOSED) {
            reply(client, c->error, 0);
        } else if (c->fin_queued || (c->state != ESTABLISHED && c->state != CLOSE_WAIT)) {
            reply(client, RAT_EINVAL, 0);
        } else if (nowait) {
            /* Only what fits under the soft limit, and no waiting. */
            uint32_t room = c->s_len < SBUF_SOFT ? SBUF_SOFT - c->s_len : 0;
            uint32_t n = rq->size < room ? rq->size : room;
            if (!n) {
                reply(client, RAT_EAGAIN, 0);
                break;
            }
            for (uint32_t i = 0; i < n; i++)
                c->sbuf[(c->s_head + c->s_len + i) % SBUF] = rq->data[i];
            c->s_len += n;
            output(c);
            reply(client, 0, n);
        } else {
            /* Mostly taken whole (the ring has room for SBUF_SOFT plus one
               call's worth); the reply waits while too much is queued. After
               sends that a signal cut short, or with several threads sending,
               the ring can be fuller: then what fits, maybe nothing, and the
               reply says how much. */
            if (c->senders.n == WAITERS_MAX) { reply(client, RAT_EFULL, 0); break; }
            uint32_t n = rq->size < SBUF - c->s_len ? rq->size : SBUF - c->s_len;
            for (uint32_t i = 0; i < n; i++)
                c->sbuf[(c->s_head + c->s_len + i) % SBUF] = rq->data[i];
            c->s_len += n;
            waiter_add(&c->senders, client, n, 0);
            output(c);
            wake_send(c);
        }
        break;
    case NET_TCP_RECV:
        if (!rq->size)
            reply(client, RAT_EINVAL, 0);
        else if (nowait && !can_recv(c))
            reply(client, RAT_EAGAIN, 0);
        else if (!waiter_add(&c->receivers, client,
                             rq->size < NET_DATA_MAX ? rq->size : NET_DATA_MAX, rq->timeout_ms))
            reply(client, RAT_EFULL, 0);
        else
            wake_recv(c);
        break;
    case NET_TCP_CLOSE:
        do_close(c);
        reply(client, 0, 0);
        break;
    default:
        reply(client, RAT_EINVAL, 0);
    }
}

/* A signal came for the thread waiting as `client` (RAT_MSG_CANCEL): answer
   it RAT_EINTR. What a send had to say is in the ring already: its answer
   says so (len), or the program would send it again. A connect is given up:
   the program has no handle to ask about it later. */
void tcp_cancel(int64_t client)
{
    for (int i = 0; i < CONNS; i++) {
        struct conn *c = &conns[i];
        if (c->state == FREE) continue;
        uint32_t queued;
        if (waiter_drop(&c->accepters, client, &queued) ||
            waiter_drop(&c->receivers, client, &queued)) {
            reply(client, RAT_EINTR, 0);
        } else if (waiter_drop(&c->senders, client, &queued)) {
            memset(&out.r, 0, sizeof out.r);
            out.r.status = RAT_EINTR;
            out.r.len = queued;
            sys_reply((uint64_t)client, &out, sizeof out.r);
        } else if (c->c_connect == client) {
            c->c_connect = -1;
            reply(client, RAT_EINTR, 0);
            release(c);                 /* a late SYN-ACK gets a reset */
        }
    }
}

/* What poll() should see: can the program read, or send, without waiting? */
int tcp_poll(uint64_t pid, uint32_t handle, int events)
{
    struct conn *c = by_handle(pid, handle);
    if (!c) return NET_POLLNVAL;
    int r = 0;
    if (c->state == BOUND) {
        r = NET_POLLHUP;                /* neither connected nor listening */
    } else if (c->state == LISTEN) {
        if (to_accept(c)) r |= NET_POLLIN;      /* a connection to accept */
    } else if (c->state == CLOSED) {
        r = NET_POLLIN | NET_POLLHUP;
        if (!c->fin_rcvd || !c->fin_acked) r |= NET_POLLERR;    /* not a proper end */
    } else {
        if (c->r_len || c->fin_rcvd) r |= NET_POLLIN;
        if ((c->state == ESTABLISHED || c->state == CLOSE_WAIT) && !c->fin_queued &&
            c->s_len < SBUF_SOFT)
            r |= NET_POLLOUT;
        if (c->fin_rcvd && c->fin_queued) r |= NET_POLLHUP;
    }
    return r & (events | NET_POLLERR | NET_POLLHUP);
}

uint32_t tcp_list(struct net_sock_info *out, uint32_t max)
{
    uint32_t n = 0;
    for (int i = 0; i < CONNS && n < max; i++) {
        struct conn *c = &conns[i];
        if (c->state == FREE) continue;
        memset(&out[n], 0, sizeof out[n]);
        out[n].proto = IP_TCP;
        out[n].state = (uint8_t)c->state;
        out[n].lport = c->lport;
        out[n].lip = c->state == LISTEN || c->state == BOUND ? c->lip : ip_source(c->rip);
        out[n].rip = c->rip;
        out[n].rport = c->rport;
        out[n].owner = (uint32_t)c->owner;
        out[n].sendq = c->s_len;
        out[n].recvq = c->r_len;
        n++;
    }
    return n;
}

/* A process ended: close what it left open, as if it had. */
void tcp_owner_gone(uint64_t pid)
{
    for (int i = 0; i < CONNS; i++) {
        struct conn *c = &conns[i];
        if (c->state == FREE || c->owner != pid || c->parent >= 0) continue;
        c->c_connect = -1;               /* nobody to answer */
        c->senders.n = c->receivers.n = c->accepters.n = 0;
        rat_printf("netd: pid %lu ended with a connection open (%s), closing it\n",
                   (unsigned long)pid, state_names[c->state]);
        do_close(c);
    }
}
