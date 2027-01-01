/*
 * ping - ask a machine whether it is there, and how far away it is.
 *
 *   ping [-c count] [-s size] <host name or address>
 *
 * Each second it has netd (<rat/net.h>) send an ICMP echo request; the
 * machine answers with an echo reply carrying the same data, and the time
 * in between is the round trip. At the end it prints how many answers came
 * back. A name (example.com) is first turned into an address by netd's DNS.
 *
 * Exit code: 0 if any answer came back, 1 if none, 2 on a usage error.
 */

#include <rat/net.h>
#include "rat.h"
#include "cmdout.h"

static int parse_ip(const char *s, uint32_t *out)
{
    uint32_t ip = 0;
    for (int part = 0; part < 4; part++) {
        if (*s < '0' || *s > '9') return 0;
        uint32_t v = 0;
        while (*s >= '0' && *s <= '9') {
            v = v * 10 + (uint32_t)(*s++ - '0');
            if (v > 255) return 0;
        }
        ip = ip << 8 | v;
        if (part < 3 && *s++ != '.') return 0;
    }
    if (*s) return 0;
    *out = ip;
    return 1;
}

static int parse_num(const char *s, int *out)
{
    int v = 0;
    if (!*s) return 0;
    for (; *s; s++) {
        if (*s < '0' || *s > '9' || v > 100000) return 0;
        v = v * 10 + (*s - '0');
    }
    *out = v;
    return 1;
}

static void usage(void)
{
    print("usage: ping [-c count] [-s size] <host, e.g. example.com or 10.0.2.2>\n");
}

int main(int argc, char **argv)
{
    cmd_output(0);
    int count = 4, size = 56;
    const char *host = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-c") && i + 1 < argc) {
            if (!parse_num(argv[++i], &count) || count < 1) { usage(); return 2; }
        } else if (!strcmp(argv[i], "-s") && i + 1 < argc) {
            if (!parse_num(argv[++i], &size) || size > NET_PING_MAX) { usage(); return 2; }
        } else if (!host && argv[i][0] != '-') {
            host = argv[i];
        } else {
            usage();
            return 2;
        }
    }
    if (!host) {
        usage();
        return 2;
    }
    int64_t net = sys_lookup(NET_NAME);
    if (net < 0) {
        print("ping: the network is not running (no netd)\n");
        return 1;
    }
    uint32_t ip;
    char shown[40];
    if (parse_ip(host, &ip)) {
        rat_snprintf(shown, sizeof shown, "%s", host);
    } else {
        struct net_request q = { .op = NET_RESOLVE };
        struct net_reply a;
        size_t n = strlen(host);
        if (n >= sizeof q.name) {
            print("ping: that name is too long\n");
            return 2;
        }
        memcpy(q.name, host, n + 1);
        if (sys_call((uint64_t)net, &q, sizeof q, &a, sizeof a) < 0) {
            print("ping: netd went away\n");
            return 1;
        }
        if (a.status) {
            rat_printf("ping: %s: %s\n", host,
                       a.status == RAT_ENOENT ? "no such host"
                       : a.status == RAT_ETIMEOUT ? "the DNS server did not answer"
                       : a.status == RAT_EAGAIN ? "the network has no address yet"
                       : "cannot look it up");
            return 1;
        }
        ip = a.ip;
        rat_snprintf(shown, sizeof shown, "%u.%u.%u.%u", ip >> 24, ip >> 16 & 255,
                     ip >> 8 & 255, ip & 255);
        rat_printf("PING %s (%s): %d data bytes\n", host, shown, size);
    }
    if (!strcmp(shown, host))
        rat_printf("PING %s: %d data bytes\n", host, size);
    int got = 0;
    uint64_t min = ~0ull, max = 0, sum = 0;
    for (int seq = 1; seq <= count; seq++) {
        uint64_t started = (uint64_t)sys_clock();
        struct net_request rq = { .op = NET_PING, .ip = ip, .size = (uint32_t)size,
                                  .timeout_ms = 1000, .seq = (uint16_t)seq };
        struct net_reply rp;
        int64_t r = sys_call((uint64_t)net, &rq, sizeof rq, &rp, sizeof rp);
        if (r < 0) {
            print("ping: netd went away\n");
            return 1;
        }
        if (rp.status == 0 && rp.icmp_type != NET_ICMP_ECHO_REPLY) {
            char from[16];
            rat_snprintf(from, sizeof from, "%u.%u.%u.%u", rp.from >> 24, rp.from >> 16 & 255,
                         rp.from >> 8 & 255, rp.from & 255);
            rat_printf("From %s icmp_seq=%d %s\n", from, seq,
                       rp.icmp_type == NET_ICMP_TIME_EXCEEDED ? "Time to live exceeded"
                       : rp.icmp_code == 0 ? "Destination net unreachable"
                       : rp.icmp_code == 1 ? "Destination host unreachable"
                       : rp.icmp_code == 3 ? "Destination port unreachable"
                       : "Destination unreachable");
        } else if (rp.status == 0) {
            uint64_t us = rp.rtt_ns / 1000;
            rat_printf("%d bytes from %s: icmp_seq=%d ttl=%u time=%lu.%03lu ms\n",
                       size + 8, shown, seq, rp.ttl, us / 1000, us % 1000);
            got++;
            sum += us;
            if (us < min) min = us;
            if (us > max) max = us;
        } else if (rp.status == RAT_EAGAIN) {
            print("ping: the network has no address yet\n");
        } else if (rp.status == RAT_ENOENT) {
            print("ping: no network card\n");
        } else if (rp.status == RAT_ETIMEOUT) {
            rat_printf("no answer for icmp_seq=%d\n", seq);
        } else {
            rat_printf("ping: cannot send (%ld)\n", (long)rp.status);
        }
        if (seq < count) {                      /* one request a second */
            uint64_t spent_ms = ((uint64_t)sys_clock() - started) / 1000000;
            if (spent_ms < 1000)
                sys_sleep(1000 - spent_ms);
        }
    }
    rat_printf("--- %s ping statistics ---\n", host);
    rat_printf("%d packets transmitted, %d received, %d%% packet loss\n",
               count, got, (count - got) * 100 / count);
    if (got) {
        uint64_t avg = sum / (uint64_t)got;
        rat_printf("round-trip min/avg/max = %lu.%03lu/%lu.%03lu/%lu.%03lu ms\n",
                   min / 1000, min % 1000, avg / 1000, avg % 1000, max / 1000, max % 1000);
    }
    return got ? 0 : 1;
}
