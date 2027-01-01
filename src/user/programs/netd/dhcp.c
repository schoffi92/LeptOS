/*
 * dhcp.c - asking the network for our address (DHCP, RFC 2131 and 2132).
 *
 * A machine that has just been plugged in knows only its MAC. It asks, in
 * four messages over UDP (client port 68, server port 67):
 *
 *   DISCOVER  we, to everyone: "I need an address"        (from 0.0.0.0)
 *   OFFER     a server, to us: "you may have 10.0.2.15"
 *   REQUEST   we, to everyone: "I take 10.0.2.15 from that server"
 *             (to everyone, so other servers that offered know they lost)
 *   ACK       the server: "it is yours for this long" -- with the netmask,
 *             the router and the DNS server as options
 *
 * The address is lent, not given: after half the lease (T1) we ask the same
 * server to renew it, and if the lease runs out we start over. A NAK ("no,
 * not that one") also starts over.
 *
 * We set the "broadcast" flag, asking the server to send its answers to
 * everyone: until we have an address we cannot be sure an answer sent to
 * the offered address reaches us. Lost messages are simply sent again, a
 * little later each time (2, 4, 8, 16 s).
 *
 * We say our name too (/etc/hostname): a router lists its clients by it, and
 * often serves it as a DNS name on the local network.
 *
 * The message is BOOTP's old fixed layout (236 bytes) followed by the
 * "magic cookie" 99.130.83.99 and the options: type, length, value.
 */

#include "netd.h"
#include "rat.h"

enum { IDLE, SELECTING, REQUESTING, BOUND, RENEWING };

#define DHCPDISCOVER 1
#define DHCPOFFER    2
#define DHCPREQUEST  3
#define DHCPACK      5
#define DHCPNAK      6
#define DHCPRELEASE  7

#define OPT_NETMASK   1
#define OPT_ROUTER    3
#define OPT_DNS       6
#define OPT_HOST_NAME 12
#define OPT_REQ_IP    50
#define OPT_LEASE     51
#define OPT_MSG_TYPE  53
#define OPT_SERVER_ID 54
#define OPT_PARAMS    55
#define OPT_END       255

static int state = IDLE;
static uint32_t xid;                    /* ties answers to our questions */
static uint32_t offered, server;        /* from the OFFER */
static uint64_t deadline;               /* resend, or renew, or the lease ends */
static uint64_t lease_end;
static uint32_t backoff;                /* seconds until the next resend */

static uint32_t build(uint8_t *m, uint8_t type, uint32_t ciaddr, uint32_t req_ip, uint32_t server_id)
{
    memset(m, 0, 300);
    m[0] = 1;                           /* op: a request (BOOTREQUEST) */
    m[1] = 1;                           /* hardware: Ethernet */
    m[2] = 6;                           /* its address length */
    put32(m + 4, xid);
    put16(m + 10, ciaddr ? 0 : 0x8000); /* broadcast flag, until we have an address */
    put32(m + 12, ciaddr);              /* our address, when renewing */
    memcpy(m + 28, nif.mac, 6);         /* chaddr: who we are */
    m[236] = 99; m[237] = 130; m[238] = 83; m[239] = 99;   /* magic cookie */
    uint8_t *o = m + 240;
    *o++ = OPT_MSG_TYPE; *o++ = 1; *o++ = type;
    if (req_ip) { *o++ = OPT_REQ_IP; *o++ = 4; put32(o, req_ip); o += 4; }
    if (server_id) { *o++ = OPT_SERVER_ID; *o++ = 4; put32(o, server_id); o += 4; }
    uint8_t name = type == DHCPRELEASE ? 0 : (uint8_t)strlen(host_name);
    if (name) { *o++ = OPT_HOST_NAME; *o++ = name; memcpy(o, host_name, name); o += name; }
    *o++ = OPT_PARAMS; *o++ = 3; *o++ = OPT_NETMASK; *o++ = OPT_ROUTER; *o++ = OPT_DNS;
    *o++ = OPT_END;
    uint32_t len = (uint32_t)(o - m);
    return len < 300 ? 300 : len;       /* old BOOTP servers want at least 300 bytes */
}

static void send_msg(uint8_t type, uint32_t to, uint32_t ciaddr, uint32_t req_ip, uint32_t server_id)
{
    static uint8_t m[300 + 64];
    uint32_t n = build(m, type, ciaddr, req_ip, server_id);
    udp_send(to, DHCP_CLIENT_PORT, DHCP_SERVER_PORT, m, n);
}

static void retry_later(void)
{
    deadline = now_ms() + backoff * 1000;
    if (backoff < 16) backoff *= 2;
    want_timer(deadline);
}

static void discover(void)
{
    state = SELECTING;
    xid = random32();
    send_msg(DHCPDISCOVER, 0xFFFFFFFF, 0, 0, 0);
    retry_later();
}

void dhcp_start(void)
{
    backoff = 2;
    discover();
}

/* Our name has changed: renew the lease now, which tells it. Without one yet
   (or with a fixed address) there is nothing to do: the next message has it. */
void dhcp_renew(void)
{
    if ((state != BOUND && state != RENEWING) || !nif.ip || !server) return;
    state = RENEWING;
    deadline = now_ms();                /* dhcp_tick sends it */
    want_timer(deadline);
}

/* A fixed address from now on (or DHCP asked anew): tell the server it may
   lend our address to someone else, and ask nothing more. */
void dhcp_stop(void)
{
    if ((state == BOUND || state == RENEWING) && nif.ip && server) {
        xid = random32();
        send_msg(DHCPRELEASE, server, nif.ip, 0, server);
        rat_printf("netd: DHCP: gave back %u.%u.%u.%u\n", nif.ip >> 24, nif.ip >> 16 & 255,
                   nif.ip >> 8 & 255, nif.ip & 255);
    }
    state = IDLE;
}

/* Find option `code` in the options area: its value and length, or NULL. */
static const uint8_t *option(const uint8_t *o, const uint8_t *end, uint8_t code, uint8_t *len)
{
    while (o < end && *o != OPT_END) {
        if (*o == 0) { o++; continue; }         /* padding */
        if (o + 2 > end || o + 2 + o[1] > end) return NULL;
        if (*o == code) { *len = o[1]; return o + 2; }
        o += 2 + o[1];
    }
    return NULL;
}

static uint32_t opt32(const uint8_t *o, const uint8_t *end, uint8_t code, uint32_t dflt)
{
    uint8_t len;
    const uint8_t *v = option(o, end, code, &len);
    return v && len >= 4 ? get32(v) : dflt;
}

void dhcp_input(uint32_t src, const uint8_t *m, uint32_t len)
{
    (void)src;
    if (len < 241 || m[0] != 2 || get32(m + 4) != xid || memcmp(m + 28, nif.mac, 6) ||
        m[236] != 99 || m[237] != 130 || m[238] != 83 || m[239] != 99)
        return;                         /* not an answer to our question */
    const uint8_t *o = m + 240, *end = m + len;
    uint8_t tl;
    const uint8_t *t = option(o, end, OPT_MSG_TYPE, &tl);
    if (!t || tl != 1) return;
    uint32_t yiaddr = get32(m + 16);

    if (*t == DHCPOFFER && state == SELECTING) {
        offered = yiaddr;
        server = opt32(o, end, OPT_SERVER_ID, src);
        state = REQUESTING;
        backoff = 2;
        send_msg(DHCPREQUEST, 0xFFFFFFFF, 0, offered, server);
        retry_later();
    } else if (*t == DHCPACK && (state == REQUESTING || state == RENEWING)) {
        int fresh = state == REQUESTING;
        nif.ip = yiaddr;
        nif.netmask = opt32(o, end, OPT_NETMASK, 0xFFFFFF00);
        nif.router = opt32(o, end, OPT_ROUTER, 0);
        nif.dns = dns_override ? dns_override : opt32(o, end, OPT_DNS, 0);
        nif.lease_s = opt32(o, end, OPT_LEASE, 3600);
        uint64_t now = now_ms();
        lease_end = now + (uint64_t)nif.lease_s * 1000;
        deadline = now + (uint64_t)nif.lease_s * 500;   /* T1: half the lease */
        want_timer(deadline);
        state = BOUND;
        if (fresh)
            rat_printf("netd: DHCP: %u.%u.%u.%u/%u.%u.%u.%u, router %u.%u.%u.%u, "
                       "DNS %u.%u.%u.%u, lease %u s\n",
                       nif.ip >> 24, nif.ip >> 16 & 255, nif.ip >> 8 & 255, nif.ip & 255,
                       nif.netmask >> 24, nif.netmask >> 16 & 255, nif.netmask >> 8 & 255,
                       nif.netmask & 255, nif.router >> 24, nif.router >> 16 & 255,
                       nif.router >> 8 & 255, nif.router & 255, nif.dns >> 24,
                       nif.dns >> 16 & 255, nif.dns >> 8 & 255, nif.dns & 255, nif.lease_s);
    } else if (*t == DHCPNAK && state != BOUND) {
        nif.ip = 0;                     /* refused: start again */
        backoff = 2;
        discover();
    }
}

void dhcp_tick(void)
{
    uint64_t now = now_ms();
    if (state == IDLE) return;
    if (state == BOUND || state == RENEWING) {
        if (now >= lease_end) {         /* nobody renewed it: it is not ours any more */
            rat_printf("netd: DHCP lease ran out, asking again\n");
            nif.ip = 0;
            backoff = 2;
            discover();
            return;
        }
        if (now >= deadline) {          /* T1 (or a renewal resend): ask our server */
            state = RENEWING;
            send_msg(DHCPREQUEST, server, nif.ip, 0, 0);
            deadline = now + 60 * 1000;
            if (deadline > lease_end) deadline = lease_end;
        }
        want_timer(deadline);
        return;
    }
    if (now < deadline) {
        want_timer(deadline);
        return;
    }
    if (state == SELECTING) {           /* no offer came: ask again */
        send_msg(DHCPDISCOVER, 0xFFFFFFFF, 0, 0, 0);
        retry_later();
    } else if (state == REQUESTING) {   /* no ACK: request again, or begin anew */
        if (backoff >= 16) {
            backoff = 2;
            discover();
        } else {
            send_msg(DHCPREQUEST, 0xFFFFFFFF, 0, offered, server);
            retry_later();
        }
    }
}
