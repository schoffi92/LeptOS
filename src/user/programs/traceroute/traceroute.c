/*
 * traceroute - the routers between us and a host.
 *
 *   traceroute [-m max_hops] [-q probes] [-w seconds] host
 *
 * Every IP packet carries a "time to live": each router on the way takes
 * one off, and the one that takes it to 0 drops the packet and answers
 * with an ICMP "time exceeded" -- from its own address. So an echo
 * request sent with TTL 1 is answered by the first router, with TTL 2 by
 * the second, and so on, until the host itself answers with an echo reply.
 * Each hop is tried `probes` times (3), each try waits up to `-w` seconds;
 * '*' means no answer (some routers never answer).
 *
 * This is the ICMP kind of traceroute (as Windows' tracert, or
 * traceroute -I); classic Unix traceroute sends UDP to unlikely ports.
 *
 * Under VirtualBox's NAT the guest's packets do not travel themselves:
 * VirtualBox's own stack makes new ones on the host. The routers past the
 * NAT may then not show up.
 */

#include <stdarg.h>
#include <rat/net.h>
#include "rat.h"
#include "cmdout.h"

static int parse_num(const char *s, int *out)
{
    int v = 0;
    if (!*s) return 0;
    for (; *s; s++) {
        if (*s < '0' || *s > '9' || v > 1000) return 0;
        v = v * 10 + (*s - '0');
    }
    *out = v;
    return 1;
}

static void ip_text(char *out, size_t cap, uint32_t ip)
{
    rat_snprintf(out, cap, "%u.%u.%u.%u", ip >> 24, ip >> 16 & 255, ip >> 8 & 255, ip & 255);
}

/* A hop's line is gathered here and printed at once: one write, so it
   arrives whole (and the times appear together). */
static char line[256];
static size_t line_len;

static void add(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = rat_vsnprintf(line + line_len, sizeof line - line_len, fmt, ap);
    va_end(ap);
    if (n > 0) line_len += (size_t)n;
    if (line_len > sizeof line - 1) line_len = sizeof line - 1;
}

static void usage(void)
{
    print("usage: traceroute [-m max_hops] [-q probes] [-w seconds] host\n");
}

int main(int argc, char **argv)
{
    cmd_output(0);
    int max_hops = 30, probes = 3, wait_s = 2;
    const char *host = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-m") && i + 1 < argc) {
            if (!parse_num(argv[++i], &max_hops) || max_hops < 1 || max_hops > 255) { usage(); return 2; }
        } else if (!strcmp(argv[i], "-q") && i + 1 < argc) {
            if (!parse_num(argv[++i], &probes) || probes < 1 || probes > 10) { usage(); return 2; }
        } else if (!strcmp(argv[i], "-w") && i + 1 < argc) {
            if (!parse_num(argv[++i], &wait_s) || wait_s < 1 || wait_s > 30) { usage(); return 2; }
        } else if (!host && argv[i][0] != '-') {
            host = argv[i];
        } else {
            usage();
            return 2;
        }
    }
    if (!host) { usage(); return 2; }
    int64_t net = sys_lookup(NET_NAME);
    if (net < 0) {
        print("traceroute: the network is not running (no netd)\n");
        return 1;
    }
    struct net_request q;
    struct net_reply a;
    memset(&q, 0, sizeof q);
    q.op = NET_RESOLVE;
    size_t n = strlen(host);
    if (n >= sizeof q.name) { print("traceroute: that name is too long\n"); return 2; }
    memcpy(q.name, host, n + 1);
    if (sys_call((uint64_t)net, &q, sizeof q, &a, sizeof a) < 0 || a.status) {
        rat_printf("traceroute: %s: %s\n", host,
                   a.status == RAT_ENOENT ? "no such host" : "cannot look it up");
        return 1;
    }
    uint32_t target = a.ip;
    char tt[16];
    ip_text(tt, sizeof tt, target);
    rat_printf("traceroute to %s (%s), %d hops max, ICMP echo\n", host, tt, max_hops);

    uint16_t seq = 1;
    for (int ttl = 1; ttl <= max_hops; ttl++) {
        line_len = 0;
        add("%2d ", ttl);
        uint32_t shown = 0;
        int arrived = 0, unreachable = 0;
        for (int p = 0; p < probes; p++) {
            memset(&q, 0, sizeof q);
            q.op = NET_PING;
            q.ip = target;
            q.size = 32;
            q.timeout_ms = (uint32_t)wait_s * 1000;
            q.seq = seq++;
            q.ttl = (uint8_t)ttl;
            if (sys_call((uint64_t)net, &q, sizeof q, &a, sizeof a) < 0) {
                print("\ntraceroute: netd went away\n");
                return 1;
            }
            if (a.status) {
                add(" *");
                continue;
            }
            if (a.from != shown) {      /* a new address on this hop: show it */
                char f[16];
                ip_text(f, sizeof f, a.from);
                add(" %s", f);
                shown = a.from;
            }
            uint64_t us = a.rtt_ns / 1000;
            add("  %lu.%03lu ms", (unsigned long)(us / 1000), (unsigned long)(us % 1000));
            if (a.icmp_type == NET_ICMP_ECHO_REPLY && a.from == target) arrived = 1;
            if (a.icmp_type == NET_ICMP_UNREACHABLE) {
                unreachable = 1;
                add(a.icmp_code == 1 ? " !H" : a.icmp_code == 0 ? " !N" : " !");
            }
        }
        add("\n");
        print(line);            /* the hop's line in one write */
        if (arrived || unreachable)
            return arrived ? 0 : 1;
    }
    return 1;
}
