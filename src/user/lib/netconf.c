/*
 * netconf.c - /etc/network, read and written (see netconf.h).
 */
#include "netconf.h"

/* The C library's, declared here: netd's native library has no
   <string.h>, and these are the same in both. */
size_t strlen(const char *s);
int memcmp(const void *a, const void *b, size_t n);
void *memcpy(void *dst, const void *src, size_t n);
void *memset(void *dst, int c, size_t n);

#define N_(s) s                         /* marked for translation; shown with _() */

static int is_digit(char c) { return c >= '0' && c <= '9'; }

/* A decimal number of at most `max` from s[0..n) -> *v. 0, or -1. */
static int number(const char *s, size_t n, uint32_t max, uint32_t *v)
{
    if (n == 0 || n > 3)
        return -1;
    uint32_t x = 0;
    for (size_t i = 0; i < n; i++) {
        if (!is_digit(s[i]))
            return -1;
        x = x * 10 + (uint32_t)(s[i] - '0');
    }
    if (x > max)
        return -1;
    *v = x;
    return 0;
}

/* An address in s[0..n). */
static int ip_n(const char *s, size_t n, uint32_t *ip)
{
    uint32_t v = 0;
    size_t start = 0;
    int parts = 0;
    for (size_t i = 0; i <= n; i++) {
        if (i < n && s[i] != '.')
            continue;
        uint32_t b;
        if (parts == 4 || number(s + start, i - start, 255, &b) < 0)
            return -1;
        v = v << 8 | b;
        parts++;
        start = i + 1;
    }
    if (parts != 4)
        return -1;
    *ip = v;
    return 0;
}

int netconf_ip(const char *s, uint32_t *ip)
{
    return ip_n(s, strlen(s), ip);
}

int netconf_prefix(uint32_t mask)
{
    int n = 0;
    while (n < 32 && (mask & (0x80000000u >> n)))
        n++;
    uint32_t want = n ? 0xFFFFFFFFu << (32 - n) : 0;
    return mask == want ? n : -1;
}

int netconf_cidr(const char *s, uint32_t *ip, uint32_t *netmask)
{
    size_t n = strlen(s), slash = n;
    for (size_t i = 0; i < n; i++)
        if (s[i] == '/') { slash = i; break; }
    if (ip_n(s, slash, ip) < 0)
        return -1;
    if (slash == n) {                   /* no size given: the usual /24 */
        *netmask = 0xFFFFFF00u;
        return 0;
    }
    const char *m = s + slash + 1;
    size_t mn = n - slash - 1;
    uint32_t bits;
    if (number(m, mn, 32, &bits) == 0) {
        *netmask = bits ? 0xFFFFFFFFu << (32 - bits) : 0;
        return 0;
    }
    if (ip_n(m, mn, netmask) < 0 || netconf_prefix(*netmask) < 0)
        return -1;
    return 0;
}

void netconf_ip_text(uint32_t ip, char *out)
{
    int k = 0;
    for (int shift = 24; shift >= 0; shift -= 8) {
        uint32_t b = ip >> shift & 255;
        if (b >= 100) out[k++] = (char)('0' + b / 100);
        if (b >= 10) out[k++] = (char)('0' + b / 10 % 10);
        out[k++] = (char)('0' + b % 10);
        if (shift) out[k++] = '.';
    }
    out[k] = '\0';
}

int netconf_check(const struct netconf *c, const char **why)
{
    if (c->mode != NETCONF_STATIC)
        return 0;
    int bits = netconf_prefix(c->netmask);
    if (!c->ip) {
        *why = N_("A fixed address needs the address.");
        return -1;
    }
    if (bits < 8 || bits > 30) {
        *why = N_("The network's size must be between /8 and /30.");
        return -1;
    }
    uint32_t host = c->ip & ~c->netmask;
    if (host == 0 || host == ~c->netmask) {
        *why = N_("That address names the network itself (or all of it): choose another.");
        return -1;
    }
    if (c->router && (c->router & c->netmask) != (c->ip & c->netmask)) {
        *why = N_("The router must be on the same network as the address.");
        return -1;
    }
    if (c->router && c->router == c->ip) {
        *why = N_("The router cannot be this machine's own address.");
        return -1;
    }
    return 0;
}

/* Does line[0..n) start with key and '='? Then *value is what follows. */
static int key_is(const char *line, size_t n, const char *key, const char **value, size_t *vn)
{
    size_t k = strlen(key);
    if (n <= k || memcmp(line, key, k) || line[k] != '=')
        return 0;
    *value = line + k + 1;
    *vn = n - k - 1;
    return 1;
}

int netconf_parse(const char *text, struct netconf *c, const char **why, int *line)
{
    memset(c, 0, sizeof *c);
    c->netmask = 0xFFFFFF00u;
    *line = 0;
    int ln = 0;
    const char *p = text;
    while (*p) {
        const char *s = p;
        while (*p && *p != '\n')
            p++;
        size_t n = (size_t)(p - s);
        if (*p) p++;
        ln++;
        while (n && (s[n - 1] == '\r' || s[n - 1] == ' ' || s[n - 1] == '\t'))
            n--;
        while (n && (*s == ' ' || *s == '\t')) { s++; n--; }
        if (n == 0 || *s == '#')
            continue;
        const char *v;
        size_t vn;
        char buf[40];
        if (key_is(s, n, "mode", &v, &vn)) {
            if (vn == 4 && !memcmp(v, "dhcp", 4)) c->mode = NETCONF_DHCP;
            else if (vn == 6 && !memcmp(v, "static", 6)) c->mode = NETCONF_STATIC;
            else { *why = N_("mode must be dhcp or static."); *line = ln; return -1; }
            continue;
        }
        int which = key_is(s, n, "address", &v, &vn) ? 1 : key_is(s, n, "router", &v, &vn) ? 2
                  : key_is(s, n, "dns", &v, &vn) ? 3 : key_is(s, n, "netmask", &v, &vn) ? 4 : 0;
        if (!which) {
            *why = N_("Not a setting of this file.");
            *line = ln;
            return -1;
        }
        if (vn == 0)
            continue;                   /* given empty: not set */
        if (vn >= sizeof buf) {
            *why = N_("Not an address.");
            *line = ln;
            return -1;
        }
        memcpy(buf, v, vn);
        buf[vn] = '\0';
        int bad = which == 1 ? netconf_cidr(buf, &c->ip, &c->netmask)
                : which == 2 ? netconf_ip(buf, &c->router)
                : which == 3 ? netconf_ip(buf, &c->dns)
                : netconf_ip(buf, &c->netmask) < 0 || netconf_prefix(c->netmask) < 0 ? -1 : 0;
        if (bad) {
            *why = which == 4 ? N_("Not a netmask (like 255.255.255.0).") : N_("Not an address.");
            *line = ln;
            return -1;
        }
    }
    return netconf_check(c, why);
}

/* Append s to out at *len, if it fits. */
static void put(char *out, size_t cap, size_t *len, const char *s)
{
    size_t n = strlen(s);
    if (*len + n < cap)
        memcpy(out + *len, s, n + 1);
    *len += n;
}

int netconf_format(const struct netconf *c, char *out, size_t cap)
{
    size_t len = 0;
    char a[16], pfx[4];
    if (cap) out[0] = '\0';
    put(out, cap, &len,
        "# The network: how eth0 gets its address. Change it with netcfg\n"
        "# (or the Network window in Settings); netd reads it at start.\n"
        "#   mode=dhcp    from the network's DHCP server (the usual)\n"
        "#   mode=static  the address below, set by hand\n"
        "#   address=     static: the address and the network's size (10.0.2.15/24)\n"
        "#   router=      static: where everything off our network goes\n"
        "#   dns=         the DNS server (DHCP: optional, used instead of the server's)\n");
    put(out, cap, &len, c->mode == NETCONF_STATIC ? "mode=static\n" : "mode=dhcp\n");
    put(out, cap, &len, "address=");
    if (c->ip) {
        netconf_ip_text(c->ip, a);
        put(out, cap, &len, a);
        int b = netconf_prefix(c->netmask);
        b = b < 0 ? 24 : b;
        pfx[0] = '/';
        pfx[1] = (char)('0' + b / 10);
        pfx[2] = (char)('0' + b % 10);
        pfx[3] = '\0';
        put(out, cap, &len, b < 10 ? (pfx[1] = pfx[2], pfx[2] = '\0', pfx) : pfx);
    }
    put(out, cap, &len, "\nrouter=");
    if (c->router) { netconf_ip_text(c->router, a); put(out, cap, &len, a); }
    put(out, cap, &len, "\ndns=");
    if (c->dns) { netconf_ip_text(c->dns, a); put(out, cap, &len, a); }
    put(out, cap, &len, "\n");
    return len < cap ? (int)len : -1;
}
