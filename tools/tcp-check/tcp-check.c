/*
 * tcp-check - netd's TCP (src/user/programs/netd/tcp.c) on the build machine,
 * with a clock of our own and the other side played by hand: make tcp-check.
 * What takes minutes on a real connection (a window that stays shut, a peer
 * that has gone) takes no time here.
 */
#include <stdlib.h>
#include "../../src/user/programs/netd/tcp.c"

struct netif nif = { .ip = 0x0A000201 };
struct net_counters stats;
uint64_t caller_pid = 7;
uint32_t caller_uid = 1000;

static uint64_t clock_ms = 1000;
uint64_t now_ms(void) { return clock_ms; }
void want_timer(uint64_t at) { (void)at; }
uint32_t random32(void) { return 5000; }
int64_t no_address(void) { return RAT_EAGAIN; }
int ip_is_local(uint32_t a) { return a == nif.ip; }
uint32_t ip_source(uint32_t d) { (void)d; return nif.ip; }
uint16_t pseudo_checksum(uint32_t s, uint32_t d, uint8_t p, const uint8_t *b, uint32_t n)
{
    (void)s, (void)d, (void)p, (void)b, (void)n;
    return 0;
}
int fw_out(uint8_t p, uint32_t i, uint16_t r, uint16_t l, int t, uint32_t n, uint64_t pid, uint32_t uid)
{
    (void)p, (void)i, (void)r, (void)l, (void)t, (void)n, (void)pid, (void)uid;
    return NET_FW_ALLOW;
}
int64_t fw_status_error(int a) { return a; }
void fw_tcp_closed(uint32_t i, uint16_t r, uint16_t l) { (void)i, (void)r, (void)l; }
uint32_t fw_dropped_from(uint32_t i, uint64_t s) { (void)i, (void)s; return 0; }
void netconf_ip_text(uint32_t ip, char *out) { (void)ip; out[0] = 0; }

/* What went out last, and all the data the other side has taken, in order. */
static struct { uint32_t seq, ack, len; uint8_t flags; uint16_t sport; } last;
static int sent, resets, answered;
static int peer_deaf;                   /* takes no data: its window is shut */
static uint32_t peer_next;              /* what the other side waits for */
static uint8_t got[1 << 20];
static uint32_t ngot;
int ip_send(uint32_t dst, uint8_t proto, const uint8_t *s, uint32_t len)
{
    (void)dst, (void)proto;
    uint32_t h = (uint32_t)(s[12] >> 4) * 4;
    last.sport = get16(s), last.seq = get32(s + 4), last.ack = get32(s + 8);
    last.flags = s[13], last.len = len - h;
    sent++;
    if (last.flags & F_RST) resets++;
    if (!peer_deaf && last.seq == peer_next && last.len) {
        memcpy(got + ngot, s + h, last.len);
        ngot += last.len;
        peer_next += last.len;
    }
    return 0;
}

static struct { uint64_t client; int64_t status; uint32_t len, handle; } ans;
int64_t sys_reply(uint64_t client, const void *reply_, size_t len)
{
    const struct net_reply *r = reply_;
    (void)len;
    ans.client = client, ans.status = r->status, ans.len = r->len, ans.handle = r->handle;
    answered++;
    return 0;
}

static int n, failed;
static void check(int ok, const char *what)
{
    n++;
    failed += !ok;
    printf("tcp-check: %s %s\n", ok ? "PASS" : "FAIL", what);
}

#define PEER 0x0A000202
static uint32_t peer_seq;               /* our next number, as the other side */

static void in(uint32_t seq, uint32_t ack, uint8_t flags, uint16_t wnd, const void *data, uint32_t len)
{
    uint8_t s[2048] = { 0 };
    put16(s, 80), put16(s + 2, conns[0].lport), put32(s + 4, seq), put32(s + 8, ack);
    s[12] = 5 << 4, s[13] = flags, put16(s + 14, wnd);
    if (len) memcpy(s + 20, data, len);
    tcp_input(PEER, nif.ip, s, 20 + len);
}

static union { struct net_request q; uint8_t b[sizeof(struct net_request) + NET_DATA_MAX]; } rq;
static void call(uint32_t op, int64_t client, uint32_t size, uint32_t flags)
{
    uint32_t h = rq.q.handle;
    memset(&rq.q, 0, sizeof rq.q);
    rq.q.op = op, rq.q.handle = h, rq.q.size = size, rq.q.flags = flags;
    rq.q.ip = PEER, rq.q.port = 80;
    tcp_call(client, &rq.q, sizeof rq.q + size);
}

/* A new connection in slot 0, open. */
static void open_one(void)
{
    memset(conns, 0, sizeof conns);
    sent = resets = answered = peer_deaf = 0;
    ngot = 0;
    rq.q.handle = 0;                    /* not from a bound port */
    call(NET_TCP_CONNECT, 1, 0, 0);
    peer_next = last.seq + 1;
    peer_seq = 900;
    in(peer_seq++, peer_next, F_SYN | F_ACK, 1000, 0, 0);
    rq.q.handle = ans.handle;
}

static void pass(uint64_t ms)            /* time goes by, 50 ms at a time */
{
    for (uint64_t end = clock_ms + ms; clock_ms < end; clock_ms += 50)
        tcp_tick();
}

int main(void)
{
    open_one();
    check(ans.status == 0 && conns[0].state == ESTABLISHED, "a connection opens");

    /* The window shuts while data is on its way, and stays shut for five minutes. */
    memset(rq.q.data, 'a', 3000);
    call(NET_TCP_SEND, 2, 3000, 0);
    check(ngot == 1000, "no more goes out than the window lets");
    in(peer_seq, peer_next, F_ACK, 0, 0, 0);
    peer_deaf = 1;
    for (int i = 0; i < 300; i++) {      /* each probe is answered: nothing taken, still shut */
        int was = sent;
        pass(1000);
        if (sent != was) in(peer_seq, peer_next, F_ACK, 0, 0, 0);
    }
    check(conns[0].state == ESTABLISHED && !resets, "a window shut for five minutes: still connected");
    peer_deaf = 0;
    for (int i = 0; i < 6; i++)
        in(peer_seq, peer_next, F_ACK, 4000, 0, 0);
    check(ngot == 3000, "it opens: the rest at once");
    int right = 1;
    for (uint32_t i = 0; i < ngot; i++) right &= got[i] == 'a';
    check(right, "... the right bytes");

    /* The window shuts behind a segment that is lost, so that data is in flight. */
    open_one();
    memset(rq.q.data, 'b', 2000);
    call(NET_TCP_SEND, 2, 2000, 0);      /* 1000 in flight */
    in(peer_seq, conns[0].snd_una, F_ACK, 0, 0, 0);
    peer_deaf = 1;
    uint32_t una = conns[0].snd_una;
    for (int i = 0; i < 300; i++) {
        int was = sent;
        pass(1000);
        if (sent != was) in(peer_seq, una, F_ACK, 0, 0, 0);
    }
    check(conns[0].state == ESTABLISHED && !resets, "shut with data in flight: still connected");

    /* A peer that answers no probe is gone. */
    pass(12 * 60 * 1000);
    check(conns[0].state == CLOSED && resets, "shut and no answer any more: given up");

    /* The program closed; the other side answers for ever, but never reads. */
    open_one();
    call(NET_TCP_SEND, 2, 2000, 0);
    in(peer_seq, peer_next, F_ACK, 0, 0, 0);
    peer_deaf = 1;
    una = conns[0].snd_una;
    call(NET_TCP_CLOSE, 3, 0, 0);
    for (int i = 0; i < 600 && conns[0].state != FREE; i++) {
        int was = sent;
        pass(1000);
        if (sent != was) in(peer_seq, una, F_ACK, 0, 0, 0);
    }
    check(conns[0].state == FREE, "closed, and they never read: not kept for ever");

    /* Keepalive: the number before the next, no data. */
    open_one();
    int was = sent;
    in(peer_seq - 1, peer_next, F_ACK, 1000, 0, 0);
    check(sent == was + 1 && (last.flags & F_ACK) && last.ack == peer_seq, "a keepalive is answered");
    was = sent;
    in(peer_seq, peer_next, F_ACK, 1000, 0, 0);
    check(sent == was, "... a plain acknowledgement is not");

    /* Sends cut short by signals: never more in the ring than it holds. */
    open_one();
    in(peer_seq, peer_next, F_ACK, 0, 0, 0);
    peer_deaf = 1;
    uint32_t taken = 0;
    for (int i = 0; i < 8; i++) {
        memset(rq.q.data, 'A' + i, NET_DATA_MAX);
        answered = 0;
        call(NET_TCP_SEND, 10 + i, NET_DATA_MAX, 0);
        if (!answered) tcp_cancel(10 + i);
        taken += ans.len;
    }
    check(conns[0].s_len <= SBUF && taken == conns[0].s_len, "sends cut short: what was taken is what is held");
    peer_deaf = 0;
    for (int i = 0; i < 200 && conns[0].s_len; i++)
        in(peer_seq, peer_next, F_ACK, 8000, 0, 0);
    right = ngot == taken;
    for (uint32_t i = 0; i < ngot && right; i++) right = got[i] == 'A' + i / NET_DATA_MAX;
    check(right, "... and arrives whole and in order");

    /* Our FIN's acknowledgement comes after a timeout took the FIN back. */
    open_one();
    memset(rq.q.data, 'c', 1500);
    call(NET_TCP_SEND, 2, 1500, 0);
    peer_next = conns[0].snd_una + 1500;
    in(peer_seq, conns[0].snd_una + 1000, F_ACK, 1000, 0, 0);
    call(NET_TCP_SHUTDOWN, 3, 0, 0);     /* 500 bytes and the FIN in flight */
    check(conns[0].state == FIN_WAIT_1 && conns[0].fin_sent, "shut down: the FIN is out");
    conns[0].snd_wnd = 400;              /* so the resend stops before the FIN */
    pass(1200);
    check(!conns[0].fin_sent, "a timeout: from the first byte again");
    in(peer_seq, peer_next + 1, F_ACK, 1000, 0, 0);
    check(conns[0].state == FIN_WAIT_2, "the late acknowledgement of the FIN counts");
    in(peer_seq, peer_next + 1, F_ACK | F_FIN, 1000, 0, 0);
    check(conns[0].state == TIME_WAIT, "... and the other side's FIN ends it");

    printf("tcp-check: %d checks, %d failed\n", n, failed);
    return failed != 0;
}
