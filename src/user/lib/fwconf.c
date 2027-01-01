/*
 * fwconf.c - /etc/firewall.conf, read and written (see fwconf.h).
 */
#include "fwconf.h"
#include "netconf.h"

/* The C library's, declared here: netd's native library has no
   <string.h>, and these are the same in both. */
size_t strlen(const char *s);
int strcmp(const char *a, const char *b);
void *memcpy(void *dst, const void *src, size_t n);
void *memset(void *dst, int c, size_t n);

#define N_(s) s                         /* marked for translation; shown with _() */

static const char *const actions[] = { "allow", "drop", "reject" };

int fwconf_action(const char *w)
{
    for (int i = 0; i < 3; i++)
        if (!strcmp(w, actions[i])) return i;
    return -1;
}

const char *fwconf_action_name(int a) { return a >= 0 && a < 3 ? actions[a] : "?"; }

static const struct { const char *name; int type; } icmp_types[] = {
    { "echo-reply", 0 }, { "unreachable", 3 }, { "echo-request", 8 }, { "time-exceeded", 11 },
};

void fwconf_default(struct fwconf *c)
{
    memset(c, 0, sizeof *c);
    c->enabled = 1;
    c->log = 1;
    c->in_policy = NET_FW_DROP;
    c->out_policy = NET_FW_ALLOW;
    c->ping = 1;
    c->flood = 50;
    c->scans = 1;
}

/* A pack or user name: letters, digits, - _ . (no slash, no space). */
static int plain_name(const char *s)
{
    if (!*s || strlen(s) >= NET_FW_WHAT_MAX) return 0;
    for (; *s; s++)
        if (!((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') || (*s >= '0' && *s <= '9') ||
              *s == '-' || *s == '_' || *s == '.'))
            return 0;
    return 1;
}

/* A decimal number up to max -> *v. 0, or -1. */
static int number(const char *s, uint32_t max, uint32_t *v)
{
    uint32_t x = 0;
    if (!*s) return -1;
    for (; *s; s++) {
        if (*s < '0' || *s > '9') return -1;
        x = x * 10 + (uint32_t)(*s - '0');
        if (x > max) return -1;
    }
    *v = x;
    return 0;
}

/* "10.0.0.0/8", or a bare address (/32). The address is cut to its
   network: 10.1.2.3/8 is 10.0.0.0/8. */
static int address(const char *s, uint32_t *addr, uint8_t *bits)
{
    char a[40];
    size_t n = strlen(s), slash = n;
    if (n >= sizeof a) return -1;
    for (size_t i = 0; i < n; i++)
        if (s[i] == '/') { slash = i; break; }
    memcpy(a, s, slash);
    a[slash] = '\0';
    if (netconf_ip(a, addr) < 0) return -1;
    uint32_t b = 32;
    if (slash < n && number(s + slash + 1, 32, &b) < 0) return -1;
    *bits = (uint8_t)b;
    *addr &= b ? 0xFFFFFFFFu << (32 - b) : 0;
    return 0;
}

/* "22" or "5000-5100" (1..65535). */
static int ports(const char *s, uint16_t *lo, uint16_t *hi)
{
    char a[16];
    size_t n = strlen(s), dash = n;
    if (n >= sizeof a) return -1;
    for (size_t i = 0; i < n; i++)
        if (s[i] == '-') { dash = i; break; }
    memcpy(a, s, n + 1);
    a[dash] = '\0';
    uint32_t x, y;
    if (number(a, 65535, &x) < 0 || !x) return -1;
    y = x;
    if (dash < n && (number(a + dash + 1, 65535, &y) < 0 || y < x)) return -1;
    *lo = (uint16_t)x;
    *hi = (uint16_t)y;
    return 0;
}

#define WORDS 16

/* A rule's words (after the action and direction). 0, or -1 with *why. */
static int rule_words(struct net_fw_rule *r, char **w, int n, const char **why)
{
    int seen_proto = 0, seen_addr = 0, seen_port = 0, seen_type = 0, seen_who = 0;
    r->icmp_type = -1;
    for (int i = 0; i < n; i++) {
        const char *k = w[i];
        if (!strcmp(k, "tcp") || !strcmp(k, "udp") || !strcmp(k, "icmp") || !strcmp(k, "any")) {
            if (seen_proto++) { *why = N_("The protocol is given twice."); return -1; }
            r->proto = k[0] == 't' ? 6 : k[0] == 'u' ? 17 : k[0] == 'i' ? 1 : 0;
            continue;
        }
        if (i + 1 >= n) { *why = N_("A word is missing at the end of the rule."); return -1; }
        const char *v = w[++i];
        if (!strcmp(k, "from") || !strcmp(k, "to")) {
            if (seen_addr++) { *why = N_("The address is given twice."); return -1; }
            if ((k[0] == 'f') != (r->dir == NET_FW_IN)) {
                *why = r->dir == NET_FW_IN ? N_("A rule for in names the other side with from.")
                                           : N_("A rule for out names the other side with to.");
                return -1;
            }
            if (address(v, &r->addr, &r->bits) < 0) { *why = N_("That is not an address (10.0.0.0/8)."); return -1; }
        } else if (!strcmp(k, "port")) {
            if (seen_port++) { *why = N_("The port is given twice."); return -1; }
            if (ports(v, &r->port_lo, &r->port_hi) < 0) {
                *why = N_("A port is a number from 1 to 65535, or a range (5000-5100).");
                return -1;
            }
        } else if (!strcmp(k, "type")) {
            if (seen_type++) { *why = N_("The ICMP type is given twice."); return -1; }
            uint32_t t;
            r->icmp_type = -1;
            for (size_t j = 0; j < sizeof icmp_types / sizeof *icmp_types; j++)
                if (!strcmp(v, icmp_types[j].name)) r->icmp_type = (int16_t)icmp_types[j].type;
            if (r->icmp_type < 0) {
                if (number(v, 255, &t) < 0) { *why = N_("That is not an ICMP type."); return -1; }
                r->icmp_type = (int16_t)t;
            }
        } else if (!strcmp(k, "app") || !strcmp(k, "program") || !strcmp(k, "user")) {
            if (seen_who++) { *why = N_("A rule names one app, program or user."); return -1; }
            if (k[0] == 'p') {
                if (v[0] != '/' || strlen(v) >= NET_FW_WHAT_MAX) {
                    *why = N_("A program is its file's whole path (/bin/git).");
                    return -1;
                }
                r->who = NET_FW_WHO_PROGRAM;
            } else {
                if (!plain_name(v)) {
                    *why = k[0] == 'a' ? N_("That is not an app's name.") : N_("That is not a user's name.");
                    return -1;
                }
                r->who = k[0] == 'a' ? NET_FW_WHO_APP : NET_FW_WHO_USER;
            }
            memcpy(r->what, v, strlen(v) + 1);
            uint32_t uid;
            r->uid = r->who == NET_FW_WHO_USER && number(v, 0xFFFFFFFEu, &uid) == 0 ? uid : NET_FW_NO_UID;
        } else {
            *why = N_("A rule has a word it does not know.");
            return -1;
        }
    }
    if (seen_who && r->proto == 1 && r->dir == NET_FW_IN) {
        *why = N_("Pings from outside are netd's to answer, no program's.");
        return -1;
    }
    if (seen_port && r->proto != 6 && r->proto != 17) {
        *why = N_("A port needs tcp or udp.");
        return -1;
    }
    if (seen_type && r->proto != 1) {
        *why = N_("A type needs icmp.");
        return -1;
    }
    return 0;
}

static int yes_no(const char *v, int *out)
{
    if (!strcmp(v, "yes") || !strcmp(v, "on")) { *out = 1; return 0; }
    if (!strcmp(v, "no") || !strcmp(v, "off")) { *out = 0; return 0; }
    return -1;
}

int fwconf_parse(const char *text, struct fwconf *c, const char **why, int *line)
{
    fwconf_default(c);
    c->rules = 0;                       /* a file says which rules it wants */
    *line = 0;
    int ln = 0;
    const char *p = text;
    while (*p) {
        char buf[256], *w[WORDS];
        int n = 0;
        size_t len = 0;
        ln++;
        while (*p && *p != '\n') {
            if (len < sizeof buf - 1) buf[len++] = *p == '\t' || *p == '\r' ? ' ' : *p;
            p++;
        }
        if (*p) p++;
        buf[len] = '\0';
        for (size_t i = 0; i < len; i++)
            if (buf[i] == '#') { buf[i] = '\0'; len = i; break; }
        for (char *q = buf; *q;) {      /* split at spaces */
            while (*q == ' ') *q++ = '\0';
            if (!*q) break;
            if (n == WORDS) { *why = N_("The line is too long."); *line = ln; return -1; }
            w[n++] = q;
            while (*q && *q != ' ') q++;
        }
        if (!n) continue;
        *line = ln;
        int a = fwconf_action(w[0]);
        if (a >= 0) {
            if (c->rules == NET_FW_RULES_MAX) { *why = N_("There are too many rules (64 at most)."); return -1; }
            if (n < 2 || (strcmp(w[1], "in") && strcmp(w[1], "out"))) {
                *why = N_("After the action comes in or out.");
                return -1;
            }
            struct net_fw_rule *r = &c->rule[c->rules];
            memset(r, 0, sizeof *r);
            r->action = (uint8_t)a;
            r->dir = w[1][0] == 'i' ? NET_FW_IN : NET_FW_OUT;
            if (rule_words(r, w + 2, n - 2, why) < 0) return -1;
            c->rules++;
            continue;
        }
        if (n != 2) { *why = N_("A setting is a name and a value."); return -1; }
        if (!strcmp(w[0], "enabled")) {
            if (yes_no(w[1], &c->enabled) < 0) { *why = N_("enabled is yes or no."); return -1; }
        } else if (!strcmp(w[0], "log")) {
            if (yes_no(w[1], &c->log) < 0) { *why = N_("log is yes or no."); return -1; }
        } else if (!strcmp(w[0], "ping")) {
            if (yes_no(w[1], &c->ping) < 0) { *why = N_("ping is yes or no."); return -1; }
        } else if (!strcmp(w[0], "scans")) {
            if (yes_no(w[1], &c->scans) < 0) { *why = N_("scans is yes or no."); return -1; }
        } else if (!strcmp(w[0], "flood")) {
            uint32_t v;
            if (number(w[1], 10000, &v) < 0) { *why = N_("flood is a number from 0 (no limit) to 10000."); return -1; }
            c->flood = (int)v;
        } else if (!strcmp(w[0], "in") || !strcmp(w[0], "out")) {
            int v = fwconf_action(w[1]);
            if (v < 0) { *why = N_("A default is allow, drop or reject."); return -1; }
            if (w[0][0] == 'i') c->in_policy = v; else c->out_policy = v;
        } else {
            *why = N_("The line is neither a setting nor a rule.");
            return -1;
        }
    }
    *line = 0;
    return 0;
}

/* ---- writing ------------------------------------------------------------------ */

struct out { char *p; size_t cap, len; int full; };

static void put(struct out *o, const char *s)
{
    size_t n = strlen(s);
    if (o->len + n + 1 > o->cap) { o->full = 1; return; }
    memcpy(o->p + o->len, s, n + 1);
    o->len += n;
}

static void put_num(struct out *o, uint32_t v)
{
    char b[12];
    int k = 11;
    b[k] = '\0';
    do { b[--k] = (char)('0' + v % 10); v /= 10; } while (v);
    put(o, b + k);
}

static void rule_line(struct out *o, const struct net_fw_rule *r)
{
    put(o, fwconf_action_name(r->action));
    put(o, r->dir == NET_FW_IN ? " in" : " out");
    if (r->proto)
        put(o, r->proto == 6 ? " tcp" : r->proto == 17 ? " udp" : " icmp");
    if (r->bits) {
        char ip[16];
        netconf_ip_text(r->addr, ip);
        put(o, r->dir == NET_FW_IN ? " from " : " to ");
        put(o, ip);
        if (r->bits != 32) { put(o, "/"); put_num(o, r->bits); }
    }
    if (r->port_lo) {
        put(o, " port ");
        put_num(o, r->port_lo);
        if (r->port_hi != r->port_lo) { put(o, "-"); put_num(o, r->port_hi); }
    }
    if (r->proto == 1 && r->icmp_type >= 0) {
        const char *name = 0;
        for (size_t j = 0; j < sizeof icmp_types / sizeof *icmp_types; j++)
            if (icmp_types[j].type == r->icmp_type) name = icmp_types[j].name;
        put(o, " type ");
        if (name) put(o, name); else put_num(o, (uint32_t)r->icmp_type);
    }
    if (r->who) {
        put(o, r->who == NET_FW_WHO_APP ? " app " : r->who == NET_FW_WHO_PROGRAM ? " program " : " user ");
        put(o, r->what);
    }
}

int fwconf_rule_text(const struct net_fw_rule *r, char *out, size_t cap)
{
    struct out o = { out, cap, 0, 0 };
    if (cap) out[0] = '\0';
    rule_line(&o, r);
    return o.full ? -1 : (int)o.len;
}

int fwconf_format(const struct fwconf *c, char *out, size_t cap)
{
    struct out o = { out, cap, 0, 0 };
    if (cap) out[0] = '\0';
    put(&o, "# The firewall (docs/firewall.md). Change it with fw, or in Settings >\n"
            "# Firewall; netd reads it at start and when fw reload asks.\n"
            "#   enabled yes|no   in/out allow|drop|reject: what happens to a new\n"
            "#   connection no rule matches   log yes|no: blocked packets in the log\n"
            "#   ping yes|no: echo requests no rule decides   flood N: new TCP\n"
            "#   connections a second from one address (0: no limit)   scans yes|no\n"
            "# Rules, the first that matches wins:\n"
            "#   allow|drop|reject in|out [tcp|udp|icmp] [from|to ADDR[/BITS]]\n"
            "#     [port N[-M]] [type NAME|N] [app NAME | program PATH | user NAME]\n");
    put(&o, "enabled ");
    put(&o, c->enabled ? "yes\n" : "no\n");
    put(&o, "in ");
    put(&o, fwconf_action_name(c->in_policy));
    put(&o, "\nout ");
    put(&o, fwconf_action_name(c->out_policy));
    put(&o, "\nlog ");
    put(&o, c->log ? "yes\n" : "no\n");
    put(&o, "ping ");
    put(&o, c->ping ? "yes\n" : "no\n");
    put(&o, "flood ");
    put_num(&o, (uint32_t)c->flood);
    put(&o, "\nscans ");
    put(&o, c->scans ? "yes\n" : "no\n");
    for (int i = 0; i < c->rules; i++) {
        rule_line(&o, &c->rule[i]);
        put(&o, "\n");
    }
    return o.full ? -1 : (int)o.len;
}
