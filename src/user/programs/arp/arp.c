/*
 * arp - show netd's ARP cache: which hardware (MAC) address belongs to
 * which IPv4 address on our own network.
 *
 *   arp
 *
 * Before netd can send to a machine on our cable -- usually only the
 * router -- it must know its MAC, and asks everyone ("who has 10.0.2.2?").
 * An entry still "asking" after its 3 tries means that machine does not
 * answer: it is off, or not on our network. Answers are kept 5 minutes.
 */

#include <rat/net.h>
#include "rat.h"
#include "cmdout.h"

int main(void)
{
    cmd_output(0);
    int64_t net = sys_lookup(NET_NAME);
    if (net < 0) {
        print("arp: the network is not running (no netd)\n");
        return 1;
    }
    static union {
        struct net_reply r;
        uint8_t bytes[sizeof(struct net_reply) + NET_ARP_MAX * sizeof(struct net_arp_entry)];
    } a;
    struct net_request q = { .op = NET_ARP };
    if (sys_call((uint64_t)net, &q, sizeof q, &a, sizeof a) < 0 || a.r.status) {
        print("arp: netd did not answer\n");
        return 1;
    }
    const struct net_arp_entry *e = (const struct net_arp_entry *)a.r.data;
    if (!a.r.len) {
        print("arp: the cache is empty\n");
        return 0;
    }
    print("Address          HW address         State    Age\n");
    for (uint32_t i = 0; i < a.r.len; i++) {
        char ip[20], line[100];
        rat_snprintf(ip, sizeof ip, "%u.%u.%u.%u", e[i].ip >> 24, e[i].ip >> 16 & 255,
                     e[i].ip >> 8 & 255, e[i].ip & 255);
        for (size_t k = strlen(ip); k < 17; k++) ip[k] = ' ';     /* pad to the column */
        ip[17] = 0;
        if (e[i].state == 2)
            rat_snprintf(line, sizeof line, "%s%02x:%02x:%02x:%02x:%02x:%02x  known    %u s\n", ip,
                         e[i].mac[0], e[i].mac[1], e[i].mac[2], e[i].mac[3], e[i].mac[4],
                         e[i].mac[5], e[i].age_ms / 1000);
        else
            rat_snprintf(line, sizeof line, "%s(incomplete)       asking   try %u%s\n", ip,
                         e[i].tries, e[i].queued ? ", a packet waits" : "");
        print(line);            /* one write per line */
    }
    return 0;
}
