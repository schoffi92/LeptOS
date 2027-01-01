/*
 * netcfg - show or change how the network gets its address.
 *
 *   netcfg                       eth0 now: link, DHCP or fixed, address,
 *                                router, DNS server, lease
 *   netcfg dhcp [dns ADDR]       the address from the network's DHCP server
 *                                (the usual); with dns, our own DNS server
 *                                instead of the one DHCP names
 *   netcfg static ADDR[/SIZE] ROUTER [dns ADDR]
 *                                a fixed address: netcfg static
 *                                10.0.2.15/24 10.0.2.2 dns 10.0.2.3 (SIZE
 *                                is a prefix, 24, or a netmask,
 *                                255.255.255.0; without it, /24)
 *   netcfg reload                read /etc/network again (after editing it)
 *
 * Changes are root's (sudo netcfg dhcp): netcfg writes /etc/network
 * (lib/netconf.h) and asks netd to use it now (NET_RELOAD). With DHCP it
 * waits, at most 15 s, for the new address. A change ends with the line
 * "netcfg: done" (the Network window looks for it: sudo cannot pass the
 * exit status back).
 *
 * Exit status: 0, 1 on an error, 2 on wrong usage.
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <rat/net.h>
#include "netconf.h"
#include "rat.h"

static void usage(void)
{
    fprintf(stderr, "usage: netcfg [dhcp [dns ADDR] | static ADDR[/SIZE] ROUTER [dns ADDR] | reload]\n");
    exit(2);
}

static int64_t net = -1;

static int info(struct net_reply *a)
{
    struct net_request q = { .op = NET_INFO };
    return net >= 0 && sys_call((uint64_t)net, &q, sizeof q, a, sizeof *a) >= 0 && !a->status ? 0 : -1;
}

static void show(void)
{
    struct net_reply a;
    if (sys_lookup("eth0") < 0) {
        printf("netcfg: no network card\n");
        return;
    }
    if (info(&a) < 0) {
        printf("netcfg: the network is not running (no netd)\n");
        return;
    }
    char ip[16], router[16], dns[16];
    netconf_ip_text(a.ip, ip);
    netconf_ip_text(a.router, router);
    netconf_ip_text(a.dns, dns);
    printf("eth0     link %s, %02x:%02x:%02x:%02x:%02x:%02x\n", a.link_up ? "up" : "DOWN (no cable?)",
           a.mac[0], a.mac[1], a.mac[2], a.mac[3], a.mac[4], a.mac[5]);
    printf("mode     %s\n", a.mode == NET_MODE_STATIC ? "static (a fixed address, set by hand)"
                                                      : "dhcp (the address lent by the network)");
    if (!a.ip) {
        printf("address  none yet (DHCP is still asking)\n");
        return;
    }
    printf("address  %s/%d\n", ip, netconf_prefix(a.netmask));
    printf("router   %s\n", a.router ? router : "none");
    printf("dns      %s\n", a.dns ? dns : "none");
    if (a.lease_s)
        printf("lease    %u s (%uh %02um)\n", a.lease_s, a.lease_s / 3600, a.lease_s / 60 % 60);
}

/* Write /etc/network: a new file, then renamed over the old one, so a
   reader never sees half of it. */
static int save(const struct netconf *c)
{
    char text[1024];
    if (netconf_format(c, text, sizeof text) < 0)
        return -1;
    const char *tmp = NETCONF_PATH ".new";
    FILE *f = fopen(tmp, "w");
    if (!f) {
        fprintf(stderr, "netcfg: %s: %s\n", tmp, strerror(errno));
        return -1;
    }
    int bad = fputs(text, f) < 0;
    bad |= fclose(f) != 0;
    if (bad || rename(tmp, NETCONF_PATH) < 0) {
        fprintf(stderr, "netcfg: %s: %s\n", NETCONF_PATH, strerror(errno));
        unlink(tmp);
        return -1;
    }
    return 0;
}

/* Ask netd to use the file now; with DHCP, wait for the address. */
static int reload(void)
{
    if (net < 0) {
        printf("netcfg: netd is not running: the settings are used when it starts\n");
        return 0;
    }
    struct net_request q = { .op = NET_RELOAD };
    struct net_reply a;
    memset(&a, 0, sizeof a);
    if (sys_call((uint64_t)net, &q, sizeof q, &a, sizeof a) < 0 || a.status) {
        fprintf(stderr, "netcfg: netd refused %s (%s)\n", NETCONF_PATH,
                a.status == RAT_EPERM ? "not root" : "see its log: logcat netd");
        return -1;
    }
    if (sys_lookup("eth0") < 0) {
        printf("netcfg: no network card: the settings are used when there is one\n");
        return 0;
    }
    if (info(&a) == 0 && a.mode == NET_MODE_DHCP) {
        printf("netcfg: asking DHCP for an address...\n");
        fflush(stdout);
        for (int i = 0; i < 60 && info(&a) == 0 && !a.ip; i++)
            usleep(250000);
        if (!a.ip)
            printf("netcfg: no address from DHCP yet: netd keeps asking\n");
    }
    return 0;
}

/* "dns ADDR" at argv[i], if there. */
static int dns_arg(int argc, char **argv, int i, uint32_t *dns)
{
    if (i == argc)
        return 0;
    if (i + 2 != argc || strcmp(argv[i], "dns") || netconf_ip(argv[i + 1], dns) < 0)
        usage();
    return 0;
}

int main(int argc, char **argv)
{
    net = sys_lookup(NET_NAME);
    if (argc == 1) {
        show();
        return 0;
    }
    struct netconf c;
    memset(&c, 0, sizeof c);
    c.netmask = 0xFFFFFF00u;
    int write_file = 1;
    if (!strcmp(argv[1], "dhcp")) {
        c.mode = NETCONF_DHCP;
        dns_arg(argc, argv, 2, &c.dns);
    } else if (!strcmp(argv[1], "static")) {
        if (argc < 4)
            usage();
        c.mode = NETCONF_STATIC;
        if (netconf_cidr(argv[2], &c.ip, &c.netmask) < 0) {
            fprintf(stderr, "netcfg: %s: not an address (10.0.2.15/24)\n", argv[2]);
            return 2;
        }
        if (netconf_ip(argv[3], &c.router) < 0) {
            fprintf(stderr, "netcfg: %s: not an address\n", argv[3]);
            return 2;
        }
        dns_arg(argc, argv, 4, &c.dns);
        const char *why;
        if (netconf_check(&c, &why) < 0) {
            fprintf(stderr, "netcfg: %s\n", why);
            return 1;
        }
    } else if (!strcmp(argv[1], "reload") && argc == 2) {
        write_file = 0;
    } else {
        usage();
    }
    if (geteuid() != 0) {
        fprintf(stderr, "netcfg: only root may change the network (sudo netcfg ...)\n");
        return 1;
    }
    if ((write_file && save(&c) < 0) || reload() < 0)
        return 1;
    show();
    if (c.mode == NETCONF_STATIC && !c.dns && write_file)
        printf("netcfg: no DNS server: names (example.com) will not be found\n");
    printf("netcfg: done\n");
    return 0;
}
