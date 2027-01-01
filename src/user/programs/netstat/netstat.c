/*
 * netstat - the open connections and sockets, and netd's counters.
 *
 *   netstat        every TCP connection and listener, every UDP socket
 *   netstat -s     the counters: packets in and out, drops, resends ...
 *   netstat -n     (accepted; addresses are always shown as numbers)
 *
 * A connection's state says where it is in TCP's life (see netd/tcp.c):
 * ESTABLISHED is talking; SYN_SENT is still waiting for the other side to
 * answer (if it stays there, something drops our packets); CLOSE_WAIT means
 * the other side has finished and the program has not closed yet;
 * TIME_WAIT is a closed connection kept a while so late packets of it do
 * not confuse a new one. Send-Q is data not yet acknowledged, Recv-Q data
 * the program has not read yet.
 */

#include <rat/net.h>
#include "rat.h"
#include "cmdout.h"

static void addr(char *out, size_t cap, uint32_t ip, uint16_t port, int any_port)
{
    if (!ip)
        rat_snprintf(out, cap, any_port && !port ? "*:*" : "*:%u", port);
    else if (any_port && !port)
        rat_snprintf(out, cap, "%u.%u.%u.%u:*", ip >> 24, ip >> 16 & 255, ip >> 8 & 255, ip & 255);
    else
        rat_snprintf(out, cap, "%u.%u.%u.%u:%u", ip >> 24, ip >> 16 & 255, ip >> 8 & 255,
                     ip & 255, port);
}

/* Append s to the row, padded to a width (rat_printf has no %-20s). The
   row is printed whole at the end: one write, so a line arrives as one. */
static char row[160];
static size_t row_len;

static void column(const char *s, int width)
{
    int n = 0;
    for (; *s && row_len < sizeof row - 1; s++, n++) row[row_len++] = *s;
    for (; n < width && row_len < sizeof row - 1; n++) row[row_len++] = ' ';
    row[row_len] = 0;
}

int main(int argc, char **argv)
{
    cmd_output(0);
    int counters = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-s")) counters = 1;
        else if (!strcmp(argv[i], "-n") || !strcmp(argv[i], "-a")) {}
        else {
            print("usage: netstat [-s] [-n]\n");
            return 2;
        }
    }
    int64_t net = sys_lookup(NET_NAME);
    if (net < 0) {
        print("netstat: the network is not running (no netd)\n");
        return 1;
    }
    static union {
        struct net_reply r;
        uint8_t bytes[sizeof(struct net_reply) + sizeof(struct net_counters) +
                      NET_STAT_SOCKS_MAX * sizeof(struct net_sock_info)];
    } a;
    struct net_request q = { .op = NET_STAT };
    if (sys_call((uint64_t)net, &q, sizeof q, &a, sizeof a) < 0 || a.r.status) {
        print("netstat: netd did not answer\n");
        return 1;
    }
    struct net_counters c;
    memcpy(&c, a.r.data, sizeof c);

    if (counters) {
        /* The same list that made the struct: each field with its text. */
#define SHOW(name, text) rat_printf("%12lu  %s\n", (unsigned long)c.name, text);
        NET_COUNTERS(SHOW)
#undef SHOW
        return 0;
    }

    static const char *const states[] = NET_TCP_STATE_NAMES;
    const struct net_sock_info *s = (const struct net_sock_info *)(a.r.data + sizeof c);
    print("Proto Local address          Remote address         State         Send-Q Recv-Q  Owner\n");
    for (uint32_t i = 0; i < a.r.len; i++) {
        char l[24], r[24], num[40];
        row_len = 0;
        addr(l, sizeof l, s[i].lip, s[i].lport, 0);
        addr(r, sizeof r, s[i].rip, s[i].rport, 1);
        column(s[i].proto == 6 ? "tcp" : "udp", 6);
        column(l, 23);
        column(r, 23);
        column(s[i].proto == 6 && s[i].state < sizeof states / sizeof *states ? states[s[i].state]
                                                                                : "", 12);
        rat_snprintf(num, sizeof num, "%7u%7u  ", s[i].sendq, s[i].recvq);
        column(num, 0);
        if (s[i].owner) rat_snprintf(num, sizeof num, "pid %u", s[i].owner);
        else rat_snprintf(num, sizeof num, "%s", s[i].proto == 17 ? (s[i].lport == 68 ? "netd (DHCP)"
                                                                     : "netd (DNS)") : "(closed)");
        column(num, 0);
        column("\n", 0);
        print(row);
    }
    return 0;
}
