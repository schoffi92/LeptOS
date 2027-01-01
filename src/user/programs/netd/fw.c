/*
 * fw.c - the firewall: which conversations may start (docs/firewall.md).
 *
 * Every packet from the cable passes fw_in before the protocols see it
 * (ip_input), and every conversation a program here starts passes fw_out
 * first (a TCP connect, a UDP datagram, a ping), so the program hears at
 * once that it was refused. What we send ourselves (127.x.x.x, our own
 * address) never meets the firewall.
 *
 * Only the start of a conversation meets the rules. The rest passes as
 * "tracked":
 *
 *   TCP   a segment of a connection tcp.c has (accepted or opened by us).
 *         A connection only exists because its first segment was allowed.
 *         One that has ended stays tracked for 2 minutes: what the other
 *         side still sends reaches tcp.c, which answers with a reset, so
 *         the other side (and any NAT between) lets go of it too.
 *   UDP   a datagram to or from a socket that has talked with that address
 *         and port lately: a "flow", noted when its first datagram was
 *         allowed, either way. 30 s until the other side answers, then
 *         3 minutes after the last datagram. A datagram we broadcast is
 *         answered from addresses we did not know: replies from anyone on
 *         our network to that port count (a game finding LAN servers); the
 *         same for one we send to a multicast group (finding printers).
 *   ICMP  an echo reply to a ping still waiting; "unreachable" and "time
 *         exceeded" about a packet of a tracked conversation (traceroute).
 *
 * netd's own DHCP and DNS answers always pass (the address and names must
 * work whatever the rules say). The rules and the defaults come from
 * /etc/firewall.conf (lib/fwconf.c); a missing or broken file at start
 * means the defaults: in drop, out allow, pings answered.
 *
 * A rule may name whose the connection is: an app, a program file, a
 * user (NET_FW_WHO_*). Out, that is the program asking netd; in, the one
 * listening on our port. Its file is what the kernel keeps for the
 * process (RAT_PROC_GETPATH), asked only when such a rule is reached.
 *
 * Protection, before anything else (the firewall on): a source address
 * no packet from the cable can honestly have (ours, a broadcast, a
 * multicast group, 127/8, 0/8) is dropped; so are an address's new TCP
 * connections over `flood` a second. Both are counted, not logged line by
 * line. An address that tries NET_FW_SCAN_PORTS ports it may not reach in
 * NET_FW_SCAN_SECONDS is a port scan: one line, and the counter the tray
 * watches to tell the user.
 *
 * Blocked attempts go to the log, at most 10 lines in 10 seconds (a port
 * scan does not flood it), and into a ring of the last 32 that fw log and
 * Settings show (NET_FW_LOG).
 */

#include "netd.h"
#include "rat.h"
#include "fs.h"
#include "fwconf.h"
#include "netconf.h"
#include "users.h"
#include <rat/net.h>

static struct fwconf cf;
static struct net_fw_status st;

/* What a packet is to the firewall. The port is the service's for rules:
   lport for in (ours), rport for out (theirs). */
struct pkt {
    uint8_t  dir, proto;
    int16_t  icmp_type;
    uint32_t rip;
    uint16_t rport, lport;
    uint32_t len;
    uint64_t pid;                       /* whose: out, the program; in, found when needed */
    uint32_t uid;
    int      owner;                     /* 0: not looked up yet; 1: known; -1: nobody */
    int      flooded;                   /* dropped by the flood limit (still a scan's try) */
    char     path[RAT_PROC_PATH_MAX];   /* its program file ("" if the kernel has none) */
};

/* Whose the packet is, looked up once: 1, or 0 if nobody's (in: nothing
   listens on that port). */
static int owner(struct pkt *k)
{
    if (k->owner) return k->owner > 0;
    if (!k->pid && k->dir == NET_FW_IN)
        k->pid = k->proto == IP_TCP ? tcp_listener(k->lport, &k->uid)
               : k->proto == IP_UDP ? udp_bound(k->lport, &k->uid) : 0;
    k->owner = k->pid ? 1 : -1;
    if (k->pid && sys_procctl(RAT_PROC_GETPATH, k->pid, (uint64_t)k->path) < 0)
        k->path[0] = '\0';
    return k->owner > 0;
}

struct verdict { int action, rule, why; };

/* ---- UDP flows ------------------------------------------------------------------ */
#define FLOWS        64
#define FLOW_NEW_MS  (30 * 1000)
#define FLOW_LIVE_MS (180 * 1000)

static struct flow {
    uint32_t rip;
    uint16_t rport, lport;
    uint64_t last;                      /* 0: free */
    int answered;
} flows[FLOWS];

static int is_broadcast(uint32_t a)
{
    return a == 0xFFFFFFFFu || (nif.ip && nif.netmask != 0xFFFFFFFFu && a == (nif.ip | ~nif.netmask));
}

static int flow_alive(const struct flow *f, uint64_t now)
{
    return f->last && now - f->last < (f->answered ? FLOW_LIVE_MS : FLOW_NEW_MS);
}

/* A datagram from rip:rport to our lport (or ours to them: the same
   flow). `answer`: it is the other side speaking: the flow is answered. */
static struct flow *flow_find(uint32_t rip, uint16_t rport, uint16_t lport, int answer)
{
    uint64_t now = now_ms();
    for (int i = 0; i < FLOWS; i++) {
        struct flow *f = &flows[i];
        if (!flow_alive(f, now) || f->lport != lport || f->rport != rport) continue;
        int same = f->rip == rip;
        int lan = answer && (is_broadcast(f->rip) || ip_is_group(f->rip)) && nif.netmask &&
                  (rip & nif.netmask) == (nif.ip & nif.netmask);
        if (same || lan) return f;
    }
    return 0;
}

static void flow_note(uint32_t rip, uint16_t rport, uint16_t lport, int answered)
{
    uint64_t now = now_ms();
    struct flow *f = 0, *oldest = &flows[0];
    for (int i = 0; i < FLOWS && !f; i++) {
        struct flow *g = &flows[i];
        if (g->last && g->rip == rip && g->rport == rport && g->lport == lport) f = g;
        else if (g->last < oldest->last) oldest = g;
    }
    if (!f) {
        f = oldest;                     /* a free one (last 0), or the stalest */
        f->rip = rip;
        f->rport = rport;
        f->lport = lport;
        f->answered = 0;
    }
    f->last = now;
    if (answered) f->answered = 1;
}

static uint32_t flows_alive(void)
{
    uint64_t now = now_ms();
    uint32_t n = 0;
    for (int i = 0; i < FLOWS; i++)
        if (flow_alive(&flows[i], now)) n++;
    return n;
}

/* ---- TCP connections that ended ----------------------------------------------- */
#define CLOSED      128                 /* a busy two minutes (HTTPS tests) closes many */
#define CLOSED_MS   (120 * 1000)
static struct { uint32_t rip; uint16_t rport, lport; uint64_t at; } closed[CLOSED];
static uint32_t closed_next;

void fw_tcp_closed(uint32_t rip, uint16_t rport, uint16_t lport)
{
    closed[closed_next].rip = rip;
    closed[closed_next].rport = rport;
    closed[closed_next].lport = lport;
    closed[closed_next].at = now_ms();
    closed_next = (closed_next + 1) % CLOSED;
}

static int tcp_was_closed(uint32_t rip, uint16_t rport, uint16_t lport)
{
    uint64_t now = now_ms();
    for (int i = 0; i < CLOSED; i++)
        if (closed[i].at && now - closed[i].at < CLOSED_MS && closed[i].rip == rip &&
            closed[i].rport == rport && closed[i].lport == lport)
            return 1;
    return 0;
}

/* TCP segments dropped without a line (no connection of theirs): kept so
   that a connection attempt that times out can say whether the firewall
   had a part in it (fw_dropped_from). */
#define QUIET 32
static struct { uint32_t ip; uint16_t rport, lport; uint8_t flags; uint64_t at; } quiet[QUIET];
static uint32_t quiet_next;

uint32_t fw_dropped_from(uint32_t ip, uint64_t since)
{
    uint32_t n = 0;
    for (int i = 0; i < QUIET; i++) {
        if (!quiet[i].at || quiet[i].at < since || quiet[i].ip != ip) continue;
        n++;
        rat_printf("netd:   dropped: from port %u to our %u, flags 0x%x, %u ms ago\n", quiet[i].rport,
                   quiet[i].lport, quiet[i].flags, (unsigned)(now_ms() - quiet[i].at));
    }
    return n;
}

/* ---- the log ------------------------------------------------------------------- */
static struct { uint64_t at; struct net_fw_event e; } ring[NET_FW_LOG_MAX];
static uint32_t ring_head, ring_count;          /* head: the newest */
#define LOG_WINDOW_MS 10000
#define LOG_LINES     10
static uint64_t log_window;
static uint32_t log_lines, log_unsaid;

static const char *proto_name(uint8_t p)
{
    return p == IP_TCP ? "tcp" : p == IP_UDP ? "udp" : p == IP_ICMP ? "icmp" : "ip";
}

/* ---- port scans ---------------------------------------------------------------- */
#define SCANNERS 16
static struct {
    uint32_t ip;
    uint64_t first, said;               /* the window's start; the last line about it */
    uint16_t ports[NET_FW_SCAN_PORTS];
    uint32_t n;
} scan[SCANNERS];
static uint64_t scan_at;                /* the last scan noticed; 0 none */
#define SCAN_AGAIN_MS (10 * 60 * 1000)  /* one line per address in 10 minutes */

/* An attempt from outside to a port of ours it may not reach. */
static void scan_note(const struct pkt *k)
{
    uint64_t now = now_ms();
    int at = -1, oldest = 0;
    for (int i = 0; i < SCANNERS && at < 0; i++) {
        if (scan[i].first && scan[i].ip == k->rip) at = i;
        else if (scan[i].first < scan[oldest].first) oldest = i;
    }
    if (at < 0) {
        at = oldest;
        memset(&scan[at], 0, sizeof scan[at]);
        scan[at].ip = k->rip;
    }
    if (now - scan[at].first > NET_FW_SCAN_SECONDS * 1000ull) {
        scan[at].first = now;
        scan[at].n = 0;
    }
    for (uint32_t i = 0; i < scan[at].n; i++)
        if (scan[at].ports[i] == k->lport) return;
    if (scan[at].n < NET_FW_SCAN_PORTS) scan[at].ports[scan[at].n++] = k->lport;
    if (scan[at].n < NET_FW_SCAN_PORTS || (scan[at].said && now - scan[at].said < SCAN_AGAIN_MS))
        return;
    scan[at].said = now;
    st.scans_seen++;
    st.scan_ip = k->rip;
    scan_at = now;
    char ip[16];
    netconf_ip_text(k->rip, ip);
    rat_printf("netd: firewall: a port scan from %s (%d ports in %d s)\n", ip, NET_FW_SCAN_PORTS,
               NET_FW_SCAN_SECONDS);
}

/* ---- the log, continued ----------------------------------------------------------- */
static uint64_t block_at;               /* the last attempt blocked; 0 none */

static void note_block(struct pkt *k, struct verdict v)
{
    st.blocked++;
    block_at = now_ms();
    if (cf.scans && k->dir == NET_FW_IN && (k->proto == IP_TCP || k->proto == IP_UDP))
        scan_note(k);
    ring_head = (ring_head + NET_FW_LOG_MAX - 1) % NET_FW_LOG_MAX;
    if (ring_count < NET_FW_LOG_MAX) ring_count++;
    ring[ring_head].at = now_ms();
    struct net_fw_event *e = &ring[ring_head].e;
    memset(e, 0, sizeof *e);
    e->dir = k->dir;
    e->proto = k->proto;
    e->action = (uint8_t)v.action;
    e->why = (uint8_t)v.why;
    e->rule = (int16_t)v.rule;
    e->icmp_type = k->icmp_type;
    e->ip = k->rip;
    e->rport = k->rport;
    e->lport = k->lport;
    if (k->dir == NET_FW_OUT && k->pid) {
        e->pid = (uint32_t)k->pid;
        owner(k);
        const char *base = k->path;
        for (const char *q = k->path; *q; q++)
            if (*q == '/') base = q + 1;
        size_t n = strlen(base);
        if (n >= sizeof e->program) n = sizeof e->program - 1;
        memcpy(e->program, base, n);
        e->program[n] = '\0';
    }

    if (!cf.log) return;
    uint64_t now = now_ms();
    if (now - log_window >= LOG_WINDOW_MS) {
        if (log_unsaid)
            rat_printf("netd: firewall: %u more blocked, not logged\n", log_unsaid);
        log_window = now;
        log_lines = log_unsaid = 0;
    }
    if (log_lines >= LOG_LINES) { log_unsaid++; return; }
    log_lines++;
    char ip[16], why[24];
    netconf_ip_text(k->rip, ip);
    if (v.why == NET_FW_WHY_RULE) {
        memcpy(why, "rule ", 6);
        char *p = why + 5;
        if (v.rule >= 10) *p++ = (char)('0' + v.rule / 10);
        *p++ = (char)('0' + v.rule % 10);
        *p = '\0';
    } else {
        memcpy(why, "no rule allows it", 18);
    }
    const char *done = v.action == NET_FW_REJECT ? "rejected" : "dropped";
    if (k->proto == IP_ICMP)
        rat_printf("netd: firewall %s icmp type %d %s %s (%s)\n", done, k->icmp_type,
                   k->dir == NET_FW_IN ? "from" : "to", ip, why);
    else if (k->dir == NET_FW_IN)
        rat_printf("netd: firewall %s %s from %s:%u to port %u (%s)\n", done,
                   proto_name(k->proto), ip, k->rport, k->lport, why);
    else
        rat_printf("netd: firewall %s %s to %s:%u (%s)\n", done, proto_name(k->proto), ip, k->rport, why);
}

/* ---- deciding ------------------------------------------------------------------ */
static int whose(const struct net_fw_rule *r, struct pkt *k)
{
    if (!owner(k)) return 0;
    if (r->who == NET_FW_WHO_USER) return r->uid != NET_FW_NO_UID && k->uid == r->uid;
    if (r->who == NET_FW_WHO_PROGRAM) return strcmp(k->path, r->what) == 0;
    size_t n = strlen(r->what);         /* an app: a program under /apps/NAME/ */
    if (6 + n + 1 >= RAT_PROC_PATH_MAX) return 0;
    return !memcmp(k->path, "/apps/", 6) && !memcmp(k->path + 6, r->what, n) && k->path[6 + n] == '/';
}

static int match(const struct net_fw_rule *r, struct pkt *k)
{
    if (r->dir != k->dir) return 0;
    if (r->proto && r->proto != k->proto) return 0;
    if (r->bits) {
        uint32_t m = 0xFFFFFFFFu << (32 - r->bits);
        if ((k->rip & m) != r->addr) return 0;
    }
    if (r->port_lo) {
        uint16_t port = k->dir == NET_FW_IN ? k->lport : k->rport;
        if (port < r->port_lo || port > r->port_hi) return 0;
    }
    if (r->proto == IP_ICMP && r->icmp_type >= 0 && r->icmp_type != k->icmp_type) return 0;
    if (r->who && !whose(r, k)) return 0;
    return 1;
}

/* The rules, then the default. `count`: add it to the counters. */
static struct verdict by_rules(struct pkt *k, int count)
{
    for (int i = 0; i < cf.rules; i++) {
        if (!match(&cf.rule[i], k)) continue;
        if (count) {
            cf.rule[i].packets++;
            cf.rule[i].bytes += k->len;
        }
        return (struct verdict){ cf.rule[i].action, i + 1, NET_FW_WHY_RULE };
    }
    if (k->dir == NET_FW_IN && k->proto == IP_ICMP && k->icmp_type == 8)
        return (struct verdict){ cf.ping ? NET_FW_ALLOW : NET_FW_DROP, 0, NET_FW_WHY_PING };
    if (count) {
        if (k->dir == NET_FW_IN) st.in_policy_packets++;
        else st.out_policy_packets++;
    }
    return (struct verdict){ k->dir == NET_FW_IN ? cf.in_policy : cf.out_policy, 0, NET_FW_WHY_POLICY };
}

/* An ICMP error about a packet of ours (its header and first 8 bytes
   follow the 8 of the message) that belongs to a tracked conversation. */
static int related(const uint8_t *m, uint32_t len)
{
    if (len < 8 + 20 + 8) return 0;
    const uint8_t *o = m + 8;
    uint32_t ohl = (uint32_t)(o[0] & 0x0F) * 4;
    if (ohl < 20 || 8 + ohl + 8 > len || !ip_is_local(get32(o + 12))) return 0;
    uint32_t to = get32(o + 16);
    const uint8_t *t = o + ohl;
    switch (o[9]) {
    case IP_ICMP: return t[0] == 8 && ping_waiting(to, get16(t + 4));
    case IP_UDP:  return flow_find(to, get16(t + 2), get16(t), 0) != 0;
    case IP_TCP:  return tcp_known(to, get16(t + 2), get16(t));
    }
    return 0;
}

/* ---- protection ------------------------------------------------------------------ */

/* A source no packet from the cable can honestly have. */
static int forged(uint32_t a)
{
    uint32_t top = a >> 24;
    return top == 0 || top == 127 || ip_is_group(a) || is_broadcast(a) || (nif.ip && a == nif.ip);
}

/* New TCP connections a second, per address: a table of the last 32
   addresses that started any. 1: over the limit. */
#define FLOODERS 32
static struct { uint32_t ip; uint64_t second; uint32_t n; int said; } flood[FLOODERS];

static int flooding(uint32_t ip, int dry)
{
    if (!cf.flood) return 0;
    uint64_t second = now_ms() / 1000;
    int at = -1, oldest = 0;
    for (int i = 0; i < FLOODERS && at < 0; i++) {
        if (flood[i].second && flood[i].ip == ip) at = i;
        else if (flood[i].second < flood[oldest].second) oldest = i;
    }
    if (at < 0) {
        if (dry) return 0;
        at = oldest;
        flood[at].ip = ip;
        flood[at].second = 0;
    }
    if (flood[at].second != second) {
        if (dry) return 0;
        flood[at].second = second;
        flood[at].n = 0;
        flood[at].said = 0;
    }
    if (flood[at].n < (uint32_t)cf.flood) {
        if (!dry) flood[at].n++;
        return 0;
    }
    if (!dry && !flood[at].said) {      /* one line a second at most, per address */
        flood[at].said = 1;
        char t[16];
        netconf_ip_text(ip, t);
        rat_printf("netd: firewall: over %d new connections a second from %s: dropped\n", cf.flood, t);
    }
    return 1;
}

static struct verdict decide_in(const uint8_t *h, uint32_t hlen, uint32_t total, struct pkt *k, int dry,
                                int trust)
{
    const uint8_t *p = h + hlen;
    uint32_t len = total - hlen;
    memset(k, 0, sizeof *k);
    k->dir = NET_FW_IN;
    k->proto = h[9];
    k->icmp_type = -1;
    k->rip = get32(h + 12);
    k->len = total;
    if ((k->proto == IP_TCP || k->proto == IP_UDP) && len >= 4) {
        k->rport = get16(p);
        k->lport = get16(p + 2);
    }
    if (k->proto == IP_ICMP && len >= 1)
        k->icmp_type = p[0];
    if (!cf.enabled)
        return (struct verdict){ NET_FW_ALLOW, 0, NET_FW_WHY_OFF };
    struct verdict tracked = { NET_FW_ALLOW, 0, NET_FW_WHY_TRACKED };
    struct verdict system = { NET_FW_ALLOW, 0, NET_FW_WHY_SYSTEM };
    struct verdict protect = { NET_FW_DROP, 0, NET_FW_WHY_PROTECT };
    if (!trust && forged(k->rip)) {
        if (!dry) st.forged++;
        return protect;
    }
    if (k->proto == IP_TCP && len >= 20) {
        if (tcp_known(k->rip, k->rport, k->lport)) return tracked;
        if ((p[13] & 0x02) == 0 && tcp_was_closed(k->rip, k->rport, k->lport)) return tracked;
        if ((p[13] & 0x12) == 0x02 && flooding(k->rip, dry)) {   /* a SYN, not a SYN-ACK */
            if (!dry) st.flooded++;
            k->flooded = 1;
            return protect;
        }
    } else if (k->proto == IP_UDP && len >= 8) {
        if (k->rport == DHCP_SERVER_PORT && k->lport == DHCP_CLIENT_PORT) return system;
        if (k->rport == DNS_PORT && k->lport == DNS_LOCAL_PORT) return system;
        struct flow *f = flow_find(k->rip, k->rport, k->lport, 1);
        if (f) {
            if (!dry) {
                if (f->rip != k->rip)   /* an answer to a broadcast: its own flow from now on */
                    flow_note(k->rip, k->rport, k->lport, 1);
                else
                    f->last = now_ms(), f->answered = 1;
            }
            return tracked;
        }
    } else if (k->proto == IP_ICMP && len >= 8) {
        if (p[0] == 0 && ping_waiting(k->rip, get16(p + 4))) return tracked;
        if ((p[0] == 3 || p[0] == 11) && related(p, len)) return tracked;
    }
    struct verdict v = by_rules(k, !dry);
    if (v.action == NET_FW_ALLOW && k->proto == IP_UDP && !dry)
        flow_note(k->rip, k->rport, k->lport, 1);   /* our answers may go back */
    return v;
}

/* REJECT in: tell them. TCP: a reset; UDP: "port unreachable" (never to
   a broadcast, RFC 1122); anything else is only dropped. */
static void refuse(const uint8_t *h, uint32_t hlen, uint32_t total)
{
    uint32_t src = get32(h + 12), dst = get32(h + 16);
    if (h[9] == IP_TCP) {
        tcp_refuse(src, dst, h + hlen, total - hlen);
    } else if (h[9] == IP_UDP && !is_broadcast(dst) && !ip_is_group(dst) && !is_broadcast(src)) {
        static uint8_t m[8 + 60 + 8];
        uint32_t n = hlen + 8 <= total ? hlen + 8 : total;
        memset(m, 0, 8);
        m[0] = 3;                       /* destination unreachable */
        m[1] = 3;                       /* port */
        memcpy(m + 8, h, n);
        put16(m + 2, inet_checksum(m, 8 + n));
        stats.icmp_out++;
        ip_send(src, IP_ICMP, m, 8 + n);
    }
}

int fw_in(const uint8_t *h, uint32_t hlen, uint32_t total)
{
    static struct pkt k;                /* (its path is 128 bytes) */
    struct verdict v = decide_in(h, hlen, total, &k, 0, 0);
    if (v.why == NET_FW_WHY_TRACKED) st.tracked++;
    if (v.action == NET_FW_ALLOW) return 1;
    if (v.why == NET_FW_WHY_PROTECT) {  /* counted in decide_in; never answered */
        st.blocked++;
        if (k.flooded && cf.scans) scan_note(&k);
        return 0;
    }
    /* A TCP segment that does not start a connection is a straggler of
       one that has ended (a server's last data after we closed): dropped
       and counted, but not worth a line. */
    const uint8_t *t = h + hlen;
    if (h[9] == IP_TCP && (total - hlen < 14 || (t[13] & 0x16) != 0x02)) {
        st.blocked++;
        quiet[quiet_next].ip = k.rip;
        quiet[quiet_next].rport = k.rport;
        quiet[quiet_next].lport = k.lport;
        quiet[quiet_next].flags = total - hlen >= 14 ? t[13] : 0;
        quiet[quiet_next].at = now_ms();
        quiet_next = (quiet_next + 1) % QUIET;
    } else
        note_block(&k, v);
    if (v.action == NET_FW_REJECT) refuse(h, hlen, total);
    return 0;
}

static struct verdict decide_out(struct pkt *k, int dry)
{
    if (ip_is_local(k->rip))
        return (struct verdict){ NET_FW_ALLOW, 0, NET_FW_WHY_LOCAL };
    if (!cf.enabled) {
        if (k->proto == IP_UDP && !dry) flow_note(k->rip, k->rport, k->lport, 0);
        return (struct verdict){ NET_FW_ALLOW, 0, NET_FW_WHY_OFF };
    }
    if (k->proto == IP_UDP && flow_find(k->rip, k->rport, k->lport, 0)) {
        if (!dry) flow_note(k->rip, k->rport, k->lport, 0);
        return (struct verdict){ NET_FW_ALLOW, 0, NET_FW_WHY_TRACKED };
    }
    struct verdict v = by_rules(k, !dry);
    if (v.action == NET_FW_ALLOW && k->proto == IP_UDP && !dry)
        flow_note(k->rip, k->rport, k->lport, 0);
    return v;
}

int fw_out(uint8_t proto, uint32_t rip, uint16_t rport, uint16_t lport, int icmp_type, uint32_t len,
           uint64_t pid, uint32_t uid)
{
    static struct pkt k;
    k = (struct pkt){ .dir = NET_FW_OUT, .proto = proto, .icmp_type = (int16_t)icmp_type, .rip = rip,
                      .rport = rport, .lport = lport, .len = len, .pid = pid, .uid = uid };
    struct verdict v = decide_out(&k, 0);
    if (v.action != NET_FW_ALLOW) note_block(&k, v);
    return v.action;
}

int64_t fw_status_error(int action)
{
    return action == NET_FW_REJECT ? RAT_ECONNREFUSED : RAT_EPERM;
}

/* ---- the settings ------------------------------------------------------------- */

/* /etc/firewall.conf -> *c. 0; 1: there is none; RAT_EINVAL (said in the log). */
static int64_t read_conf(struct fwconf *c)
{
    static char text[8192];
    struct fs_stat fst;
    int64_t h = fs_open(FWCONF_PATH, FS_READ_ACCESS, 0, &fst);
    if (h < 0) {
        fwconf_default(c);
        return 1;
    }
    int64_t n = fs_read((uint32_t)h, 0, text, sizeof text - 1);
    fs_close((uint32_t)h);
    if (n < 0 || n == (int64_t)sizeof text - 1) {
        rat_printf("netd: " FWCONF_PATH ": %s\n", n < 0 ? "cannot read it" : "too long");
        return RAT_EINVAL;
    }
    text[n] = '\0';
    const char *why = "";
    int line;
    if (fwconf_parse(text, c, &why, &line) < 0) {
        if (line) rat_printf("netd: " FWCONF_PATH ", line %d: %s\n", line, why);
        else rat_printf("netd: " FWCONF_PATH ": %s\n", why);
        return RAT_EINVAL;
    }
    return 0;
}

/* User rules by name: their numbers, from /etc/passwd. A name it does
   not know matches nobody (said once here). */
static void find_users(struct fwconf *c)
{
    for (int i = 0; i < c->rules; i++) {
        struct net_fw_rule *r = &c->rule[i];
        if (r->who != NET_FW_WHO_USER || r->uid != NET_FW_NO_UID) continue;
        struct users_entry u;
        if (users_get(r->what, &u) == 0)
            r->uid = u.uid;
        else
            rat_printf("netd: firewall rule %d: there is no user %s: it matches nobody\n", i + 1, r->what);
    }
}

static void say_state(void)
{
    if (!cf.enabled) {
        rat_printf("netd: firewall off\n");
        return;
    }
    rat_printf("netd: firewall on: in %s, out %s, %d rule%s\n", fwconf_action_name(cf.in_policy),
               fwconf_action_name(cf.out_policy), cf.rules, cf.rules == 1 ? "" : "s");
}

void fw_load(void)
{
    static struct fwconf c;
    int64_t r = read_conf(&c);
    if (r < 0) {
        rat_printf("netd: the firewall's defaults instead\n");
        fwconf_default(&c);
    } else if (r == 1) {
        rat_printf("netd: no " FWCONF_PATH ": the firewall's defaults\n");
    }
    find_users(&c);
    cf = c;
    say_state();
}

static int64_t fw_reload(void)
{
    static struct fwconf c;
    int64_t r = read_conf(&c);
    if (r < 0) return r;
    find_users(&c);
    cf = c;                             /* the counters start again */
    st.in_policy_packets = st.out_policy_packets = 0;
    say_state();
    return 0;
}

/* ---- calls ---------------------------------------------------------------------- */

/* A process's user (NET_FW_CHECK about another program): from the
   kernel's process list; NET_FW_NO_UID if it has gone. */
static uint32_t pid_uid(uint64_t pid)
{
    static struct rat_procinfo list[256];
    struct rat_procstat ps = { .buffer = (uint64_t)list, .max = 256 };
    if (sys_procstat(&ps) < 0) return NET_FW_NO_UID;
    for (uint64_t i = 0; i < ps.count; i++)
        if (list[i].pid == pid) return list[i].uid;
    return NET_FW_NO_UID;
}
static union {
    struct net_reply r;
    uint8_t bytes[sizeof(struct net_reply) + sizeof(struct net_fw_status) +
                  NET_FW_RULES_MAX * sizeof(struct net_fw_rule)];
} fout;

void fw_call(int64_t client, struct net_request *rq, uint64_t len)
{
    memset(&fout.r, 0, sizeof fout.r);
    uint32_t bytes = 0;
    if (rq->op == NET_FW_RELOAD) {
        fout.r.status = caller_uid ? RAT_EPERM : fw_reload();
    } else if (rq->op == NET_FW_STATUS) {
        st.enabled = (uint8_t)cf.enabled;
        st.in_policy = (uint8_t)cf.in_policy;
        st.out_policy = (uint8_t)cf.out_policy;
        st.log = (uint8_t)cf.log;
        st.rules = (uint32_t)cf.rules;
        st.flows = flows_alive();
        st.ping = (uint8_t)cf.ping;
        st.scans = (uint8_t)cf.scans;
        st.flood = (uint16_t)cf.flood;
        uint64_t now = now_ms();
        st.scan_age_s = scan_at ? (uint32_t)((now - scan_at) / 1000) : 0xFFFFFFFFu;
        st.block_age_s = block_at ? (uint32_t)((now - block_at) / 1000) : 0xFFFFFFFFu;
        memcpy(fout.r.data, &st, sizeof st);
        memcpy(fout.r.data + sizeof st, cf.rule, (size_t)cf.rules * sizeof *cf.rule);
        fout.r.len = (uint32_t)cf.rules;
        bytes = sizeof st + (uint32_t)cf.rules * sizeof *cf.rule;
    } else if (rq->op == NET_FW_LOG) {
        struct net_fw_event *e = (struct net_fw_event *)fout.r.data;
        uint64_t now = now_ms();
        for (uint32_t i = 0; i < ring_count; i++) {
            uint32_t j = (ring_head + i) % NET_FW_LOG_MAX;
            e[i] = ring[j].e;
            e[i].age_ms = (uint32_t)(now - ring[j].at);
        }
        fout.r.len = ring_count;
        bytes = ring_count * sizeof *e;
    } else if (rq->op == NET_FW_CHECK) {
        static struct pkt k;
        struct verdict v;
        if (caller_uid) {
            fout.r.status = RAT_EPERM;
            goto done;
        }
        if (len < sizeof *rq + rq->size) {
            fout.r.status = RAT_EINVAL;
            goto done;
        }
        if ((rq->flags & 1) == NET_FW_IN && !(rq->flags & ~(uint32_t)(NET_FW_CHECK_TRUST | NET_FW_CHECK_COUNT))) {
            const uint8_t *h = rq->data;
            uint32_t hlen = rq->size >= 20 ? (uint32_t)(h[0] & 0x0F) * 4 : 0;
            uint32_t total = rq->size >= 20 ? get16(h + 2) : 0;
            if (hlen < 20 || total < hlen || total > rq->size) {
                fout.r.status = RAT_EINVAL;
                goto done;
            }
            int count = (rq->flags & NET_FW_CHECK_COUNT) != 0;
            v = decide_in(h, hlen, total, &k, !count, (rq->flags & NET_FW_CHECK_TRUST) != 0);
            if (count && v.action != NET_FW_ALLOW) {
                if (v.why != NET_FW_WHY_PROTECT) {
                    note_block(&k, v);
                } else {
                    st.blocked++;
                    if (k.flooded && cf.scans) scan_note(&k);
                }
            }
        } else if (rq->flags == NET_FW_OUT && rq->size >= sizeof(struct net_fw_probe)) {
            struct net_fw_probe pr;
            memcpy(&pr, rq->data, sizeof pr);
            k = (struct pkt){ .dir = NET_FW_OUT, .proto = pr.proto, .icmp_type = pr.icmp_type, .rip = pr.ip,
                              .rport = pr.port, .lport = pr.lport, .pid = pr.pid ? pr.pid : caller_pid,
                              .uid = pr.pid ? pid_uid(pr.pid) : caller_uid };
            v = decide_out(&k, 1);
        } else {
            fout.r.status = RAT_EINVAL;
            goto done;
        }
        fout.r.status = v.action;
        fout.r.handle = (uint32_t)v.rule;
        fout.r.len = (uint32_t)v.why;
    } else {
        fout.r.status = RAT_EINVAL;
    }
done:
    sys_reply((uint64_t)client, &fout, sizeof fout.r + bytes);
}
