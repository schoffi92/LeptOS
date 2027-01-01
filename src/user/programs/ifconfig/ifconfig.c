/*
 * ifconfig - show the network interfaces and what netd knows about them.
 *
 *   ifconfig
 *
 * eth0 is the network card: its hardware (MAC) address, whether the cable
 * is in (link), and what DHCP lent us -- the address, the netmask (which
 * addresses are on our own network), the router (where everything else
 * goes) and the DNS server (who turns names into addresses). lo is the
 * loopback: 127.0.0.1, this machine talking to itself.
 *
 * Only shows; there is nothing to set (DHCP sets it all).
 */

#include <rat/net.h>
#include "rat.h"
#include "cmdout.h"

static void ip_text(char *out, size_t cap, uint32_t ip)
{
    rat_snprintf(out, cap, "%u.%u.%u.%u", ip >> 24, ip >> 16 & 255, ip >> 8 & 255, ip & 255);
}

/* The netmask as a prefix length: 255.255.255.0 is /24. */
static int prefix(uint32_t mask)
{
    int n = 0;
    while (mask & 0x80000000u) {
        n++;
        mask <<= 1;
    }
    return n;
}

int main(void)
{
    cmd_output(0);
    int64_t net = sys_lookup(NET_NAME);
    if (net < 0) {
        print(sys_lookup("eth0") < 0 ? "ifconfig: no network card\n"
                                     : "ifconfig: the network is not running (no netd)\n");
        return 1;
    }
    struct net_request q = { .op = NET_INFO };
    struct net_reply a;
    if (sys_call((uint64_t)net, &q, sizeof q, &a, sizeof a) < 0 || a.status) {
        print("ifconfig: netd did not answer\n");
        return 1;
    }
    char ip[16], mask[16], router[16], dns[16];
    ip_text(ip, sizeof ip, a.ip);
    ip_text(mask, sizeof mask, a.netmask);
    ip_text(router, sizeof router, a.router);
    ip_text(dns, sizeof dns, a.dns);
    if (sys_lookup("eth0") < 0) {
        print("no network card\nlo:     inet 127.0.0.1/8  netmask 255.0.0.0\n");
        return 0;
    }
    rat_printf("eth0: link %s\n", a.link_up ? "up" : "DOWN (no cable?)");
    rat_printf("        ether %02x:%02x:%02x:%02x:%02x:%02x\n", a.mac[0], a.mac[1], a.mac[2],
               a.mac[3], a.mac[4], a.mac[5]);
    if (a.ip) {
        rat_printf("        inet %s/%d  netmask %s\n", ip, prefix(a.netmask), mask);
        rat_printf("        router %s  dns %s\n", router, dns);
        if (a.lease_s)
            rat_printf("        lease %u s (%uh %02um), from DHCP\n", a.lease_s, a.lease_s / 3600,
                       a.lease_s / 60 % 60);
    } else {
        print("        no address yet (DHCP is still asking)\n");
    }
    print("lo:     inet 127.0.0.1/8  netmask 255.0.0.0\n");
    return 0;
}
