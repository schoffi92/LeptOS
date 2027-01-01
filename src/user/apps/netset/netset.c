/*
 * netset - the Network panel (Settings > Network).
 *
 * The window shows the connection now (netd's NET_INFO: the link, the
 * address and where it came from, the router, the DNS server) and the
 * settings of /etc/network (lib/netconf.h): the address from the network
 * (DHCP) or fixed, and a DNS server of our own; and the computer's name
 * (/etc/hostname, lib/hostname.h), by which the network knows it. Changes
 * need root: OK runs `netcfg dhcp ...` or `netcfg static ...`, `hostname
 * NAME`, or both in one sh -c, through sudo (lib/rootrun, one password
 * prompt); they write the files and have netd use them at once.
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <rat/net.h>

#include "gfx.h"
#include "hostname.h"
#include "libintl.h"
#include "netconf.h"
#include "rat.h"
#include "rootrun.h"
#include "uiform.h"

#define _(s)  gettext(s)
#define N_(s) (s)

/* The mode choices: the combo box's items, in English (its values). */
static const char *const mode_items[2] = {
    N_("From the network (DHCP)"), N_("Fixed, set by hand"),
};

/* netd's view of eth0; -1 if it does not answer, or there is no card. */
static int net_info(struct net_reply *a)
{
    int64_t net = sys_lookup(NET_NAME);
    struct net_request q = { .op = NET_INFO };
    memset(a, 0, sizeof *a);
    return net >= 0 && sys_lookup("eth0") >= 0 && sys_call((uint64_t)net, &q, sizeof q, a, sizeof *a) >= 0 && !a->status ? 0 : -1;
}

/* /etc/network, or DHCP when it is missing or wrong. */
static void read_config(struct netconf *c)
{
    static char text[2048];
    FILE *f = fopen(NETCONF_PATH, "r");
    size_t n = f ? fread(text, 1, sizeof text - 1, f) : 0;
    if (f)
        fclose(f);
    text[n] = '\0';
    const char *why;
    int line;
    if (netconf_parse(text, c, &why, &line) < 0) {
        memset(c, 0, sizeof *c);
        c->netmask = 0xFFFFFF00u;
    }
}

/* The connection now, a line for each thing. */
static void state_text(char *out, size_t cap)
{
    struct net_reply a;
    if (net_info(&a) < 0) {
        snprintf(out, cap, "%s", _("The network is not running (no network card, or no netd)."));
        return;
    }
    char ip[16], router[16], dns[16], line[3][200];
    netconf_ip_text(a.ip, ip);
    netconf_ip_text(a.router, router);
    netconf_ip_text(a.dns, dns);
    if (!a.ip) {
        snprintf(line[0], sizeof line[0], "%s", _("No address yet: DHCP is still asking."));
    } else if (a.mode == NET_MODE_STATIC) {
        snprintf(line[0], sizeof line[0], _("Address %s/%d, fixed."), ip, netconf_prefix(a.netmask));
    } else {
        char lease[64];
        unsigned h = a.lease_s / 3600, m = a.lease_s / 60 % 60;
        if (!m)
            snprintf(lease, sizeof lease, _("%u h"), h);
        else if (!h)
            snprintf(lease, sizeof lease, _("%u min"), m);
        else
            snprintf(lease, sizeof lease, _("%u h %u min"), h, m);
        /* TRANSLATORS: the address, its prefix, and how long it is lent:
           "Address 10.0.2.15/24, lent by DHCP for 24 h." */
        snprintf(line[0], sizeof line[0], _("Address %s/%d, lent by DHCP for %s."), ip,
                 netconf_prefix(a.netmask), lease);
    }
    snprintf(line[1], sizeof line[1], _("Router %s, DNS server %s."), a.router ? router : _("none"),
             a.dns ? dns : _("none"));
    snprintf(line[2], sizeof line[2], _("Hardware address %02x:%02x:%02x:%02x:%02x:%02x."),
             a.mac[0], a.mac[1], a.mac[2], a.mac[3], a.mac[4], a.mac[5]);
    snprintf(out, cap, "%s\n%s\n%s\n%s", a.link_up ? _("The cable is in.") : _("No cable: the link is down."),
             line[0], line[1], line[2]);
}

struct choice {
    int mode;
    char host[256], address[256], router[256], dns[256];
};

static void write_values(const char *path, const struct choice *c)
{
    FILE *f = fopen(path, "w");
    if (!f)
        return;
    fprintf(f, "host=%s\nmode=%s\naddress=%s\nrouter=%s\ndns=%s\n", c->host, mode_items[c->mode],
            c->address, c->router, c->dns);
    fclose(f);
}

static void read_result(const char *res, struct choice *c)
{
    char v[256];
    if (gfx_form_get(res, "mode", v, sizeof v))
        c->mode = !strcmp(v, mode_items[1]);
    if (gfx_form_get(res, "host", v, sizeof v))
        snprintf(c->host, sizeof c->host, "%s", v);
    if (gfx_form_get(res, "address", v, sizeof v))
        snprintf(c->address, sizeof c->address, "%s", v);
    if (gfx_form_get(res, "router", v, sizeof v))
        snprintf(c->router, sizeof c->router, "%s", v);
    if (gfx_form_get(res, "dns", v, sizeof v))
        snprintf(c->dns, sizeof c->dns, "%s", v);
}

/* What the form starts with: the file's settings; with DHCP, the address
   and router it lent now, ready to be kept as fixed ones. */
static void start_choice(struct choice *c, const struct netconf *conf)
{
    struct net_reply a;
    uint32_t ip = conf->ip, mask = conf->netmask, router = conf->router;
    if (conf->mode == NETCONF_DHCP && net_info(&a) == 0 && a.ip) {
        ip = a.ip;
        mask = a.netmask;
        router = a.router;
    }
    memset(c, 0, sizeof *c);
    c->mode = conf->mode == NETCONF_STATIC;
    gethostname(c->host, sizeof c->host);
    char t[16];
    if (ip) {
        netconf_ip_text(ip, t);
        snprintf(c->address, sizeof c->address, "%s/%d", t, netconf_prefix(mask));
    }
    if (router)
        netconf_ip_text(router, c->router);
    if (conf->dns)
        netconf_ip_text(conf->dns, c->dns);
}

/* Trim spaces at both ends, in place. */
static char *trim(char *s)
{
    while (*s == ' ')
        s++;
    size_t n = strlen(s);
    while (n && s[n - 1] == ' ')
        s[--n] = '\0';
    return s;
}

/* The choice as settings; 0, or -1 after telling the user what is wrong. */
static int to_config(struct choice *c, struct netconf *conf)
{
    memset(conf, 0, sizeof *conf);
    conf->netmask = 0xFFFFFF00u;
    conf->mode = c->mode ? NETCONF_STATIC : NETCONF_DHCP;
    if (!hostname_ok(trim(c->host))) {
        gfx_error(_("The computer's name can have letters, digits and hyphens, at most 63, "
                    "and no hyphen at either end."));
        return -1;
    }
    char *dns = trim(c->dns);
    if (*dns && netconf_ip(dns, &conf->dns) < 0) {
        gfx_error(_("The DNS server is not an address (like 192.168.1.1)."));
        return -1;
    }
    if (conf->mode == NETCONF_DHCP)
        return 0;
    if (netconf_cidr(trim(c->address), &conf->ip, &conf->netmask) < 0) {
        gfx_error(_("The address is not right: an address and its size, like 192.168.1.20/24."));
        return -1;
    }
    if (netconf_ip(trim(c->router), &conf->router) < 0) {
        gfx_error(_("The router is not an address (like 192.168.1.1)."));
        return -1;
    }
    const char *why;
    if (netconf_check(conf, &why) < 0) {
        gfx_error(_(why));
        return -1;
    }
    return 0;
}

static int same(const struct netconf *a, const struct netconf *b)
{
    if (a->mode != b->mode || a->dns != b->dns)
        return 0;
    return a->mode == NETCONF_DHCP ||
           (a->ip == b->ip && a->netmask == b->netmask && a->router == b->router);
}

#include "netset_ui.c"
static char ui[16 * 1024];

static int run_window(void)
{
    char values[48];
    snprintf(values, sizeof values, "/tmp/.netset-%d", (int)getpid());
    struct netconf now;
    read_config(&now);
    struct choice c;
    start_choice(&c, &now);
    for (;;) {
        char state[900];
        state_text(state, sizeof state);
        const char *kv[] = { "state", state, 0 };
        if (uf_fill(ui, sizeof ui, netset_ui, kv) < 0)
            return 1;
        write_values(values, &c);
        static char res[4096];
        int fr = gfx_form(ui, values, res, sizeof res);
        unlink(values);
        if (fr != 0)
            return fr == 1 ? 0 : 1;
        read_result(res, &c);

        struct netconf want;
        if (to_config(&c, &want) < 0)
            continue;
        const char *host = trim(c.host);
        char old_host[256] = "";
        gethostname(old_host, sizeof old_host);
        int rename = strcmp(host, old_host) != 0, change = !same(&want, &now);
        if (!rename && !change)
            return 0;                   /* nothing changed */
        char addr[40], router[16], dns[16], *argv[10];
        int a = 0;
        argv[a++] = "/bin/netcfg";
        if (want.mode == NETCONF_STATIC) {
            char ip[16];
            netconf_ip_text(want.ip, ip);
            snprintf(addr, sizeof addr, "%s/%d", ip, netconf_prefix(want.netmask));
            netconf_ip_text(want.router, router);
            argv[a++] = "static";
            argv[a++] = addr;
            argv[a++] = router;
        } else {
            argv[a++] = "dhcp";
        }
        if (want.dns) {
            netconf_ip_text(want.dns, dns);
            argv[a++] = "dns";
            argv[a++] = dns;
        }
        argv[a] = NULL;
        /* The name: alone, or before netcfg in one command, so there is one
           password prompt. Its words are letters, digits, '-', '.' and '/'
           (checked above): nothing the shell would read otherwise. */
        char both[256];
        char *name_argv[] = { "/bin/hostname", (char *)host, NULL };
        char *both_argv[] = { "/bin/sh", "-c", both, NULL };
        if (rename && change) {
            int n = snprintf(both, sizeof both, "hostname %s && netcfg", host);
            for (int i = 1; i < a; i++)
                n += snprintf(both + n, sizeof both - (size_t)n, " %s", argv[i]);
        }
        static char out[4096];
        int r = root_run(!rename ? argv : change ? both_argv : name_argv, out, sizeof out);
        char is[256] = "";
        gethostname(is, sizeof is);
        if (r == 0 && (!change || strstr(out, "netcfg: done")) && !strcmp(is, host)) {
            if (strstr(out, "no address from DHCP yet"))
                gfx_info(_("The network has not lent an address yet; LeptOS keeps asking."));
            return 0;
        }
        char msg[4400];
        if (r < 0)
            snprintf(msg, sizeof msg, _("Could not run sudo: %s."), strerror(errno));
        else
            snprintf(msg, sizeof msg, "%s\n\n%s", _("The change was not made."), out);
        gfx_error(msg);
        /* Not made: the form again, as the user left it. */
    }
}

int main(void)
{
    textdomain("netset");
    return run_window();
}
