/*
 * fwset - the Firewall panel (Settings > Firewall; docs/firewall.md).
 *
 * The window works on a copy of /etc/firewall.conf (readable by anyone):
 * on or off, what happens to new connections no rule matches, logging,
 * pings, port scans, the flood limit, and the rules, which Add, Edit,
 * Remove and the arrows change. A rule may name whose connections it is
 * about: an app (chosen from those in /apps), a program file, a user. Nothing
 * reaches netd until Apply: the copy is written to a file in the user's
 * home and `fw apply FILE` installs it as root (lib/rootrun: sudo, one
 * password prompt), which ends with "fw: done" when it worked.
 *
 * What netd has in use comes from netd itself (NET_FW_STATUS, open to
 * anyone): each rule's count shows while the copy and netd's rules are
 * the same. Recent blocks: NET_FW_LOG.
 */

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <rat/net.h>
#include <rat/reg.h>

#include "fwconf.h"
#include "gfx.h"
#include "libintl.h"
#include "netconf.h"
#include "rat.h"
#include "rootrun.h"
#include "uiform.h"

#define _(s)  gettext(s)
#define N_(s) (s)

#include "fwset_ui.c"
#include "rule_ui.c"
#include "blocks_ui.c"

/* The combo boxes' items, in English (their values). */
static const char *const action_items[3] = { N_("Allow"), N_("Drop (silently)"), N_("Reject (refuse)") };
static const char *const dir_items[2] = { N_("Coming in, from outside"), N_("Going out, from this computer") };
static const char *const proto_items[4] = { N_("Any"), "TCP", "UDP", "ICMP" };
static const int proto_numbers[4] = { 0, 6, 17, 1 };
static const char *const icmp_items[5] = {
    N_("Any"), N_("Echo request (ping)"), N_("Echo reply"), N_("Unreachable"), N_("Time exceeded"),
};
static const int icmp_numbers[5] = { -1, 8, 0, 3, 11 };
static const char *const icmp_words[5] = { "", "echo-request", "echo-reply", "unreachable", "time-exceeded" };
static const char *const who_items[4] = { N_("Any program's"), N_("An app's"), N_("A program file's"), N_("A user's") };
static const char *const who_words[4] = { "", "app", "program", "user" };

static struct fwconf work;              /* what the window shows and changes */
static int dirty;                       /* work differs from what was applied */
static struct net_fw_status st;
static struct net_fw_rule live[NET_FW_RULES_MAX];
static int nlive, netd_up;

static char ui[64 * 1024];
static char out[16 * 1024];

static int pick(const char *v, const char *const *items, int n)
{
    for (int i = 0; i < n; i++)
        if (!strcmp(v, items[i])) return i;
    return 0;
}

/* netd's firewall now. */
static void read_live(void)
{
    static union {
        struct net_reply rp;
        uint8_t bytes[sizeof(struct net_reply) + sizeof(struct net_fw_status) +
                      NET_FW_RULES_MAX * sizeof(struct net_fw_rule)];
    } r;
    struct net_request q;
    memset(&q, 0, sizeof q);
    q.op = NET_FW_STATUS;
    int64_t net = sys_lookup(NET_NAME);
    netd_up = net >= 0 && sys_call((uint64_t)net, &q, sizeof q, &r, sizeof r) >= 0 && r.rp.status == 0;
    nlive = 0;
    if (!netd_up) return;
    memcpy(&st, r.rp.data, sizeof st);
    nlive = (int)r.rp.len;
    memcpy(live, r.rp.data + sizeof st, (size_t)nlive * sizeof *live);
}

static int same_rule(const struct net_fw_rule *a, const struct net_fw_rule *b)
{
    return a->action == b->action && a->dir == b->dir && a->proto == b->proto && a->bits == b->bits &&
           a->addr == b->addr && a->port_lo == b->port_lo && a->port_hi == b->port_hi &&
           a->icmp_type == b->icmp_type && a->who == b->who && (!a->who || !strcmp(a->what, b->what));
}

static int rules_in_use(void)
{
    if (!netd_up || nlive != work.rules) return 0;
    for (int i = 0; i < nlive; i++)
        if (!same_rule(&live[i], &work.rule[i])) return 0;
    return 1;
}

/* A rule in words, numbered (the numbers keep the rows apart). */
static void describe(int i, const struct net_fw_rule *r, int counts, char *buf, size_t cap)
{
    static const char *const actions[3] = { N_("Allow"), N_("Drop"), N_("Reject") };
    char what[64] = "", who[64], port[32] = "", ip[16], count[48] = "", whose[200] = "";
    if (r->proto == 1) {
        const char *t = NULL;
        for (int k = 1; k < 5; k++)
            if (icmp_numbers[k] == r->icmp_type) t = icmp_items[k];
        if (r->icmp_type < 0) snprintf(what, sizeof what, "ICMP");
        else if (t) snprintf(what, sizeof what, "ICMP %s", _(t));
        else snprintf(what, sizeof what, _("ICMP type %d"), r->icmp_type);
    } else {
        snprintf(what, sizeof what, "%s", r->proto == 6 ? "TCP" : r->proto == 17 ? "UDP" : _("any protocol"));
    }
    if (r->port_lo == r->port_hi && r->port_lo)
        snprintf(port, sizeof port, ", %s %u", _("port"), r->port_lo);
    else if (r->port_lo)
        snprintf(port, sizeof port, ", %s %u-%u", _("ports"), r->port_lo, r->port_hi);
    if (r->bits) {
        netconf_ip_text(r->addr, ip);
        char a[24];
        if (r->bits == 32) snprintf(a, sizeof a, "%s", ip);
        else snprintf(a, sizeof a, "%s/%u", ip, r->bits);
        snprintf(who, sizeof who, r->dir == NET_FW_IN ? _("from %s") : _("to %s"), a);
    } else {
        snprintf(who, sizeof who, "%s", r->dir == NET_FW_IN ? _("from anyone") : _("to anywhere"));
    }
    if (r->who == NET_FW_WHO_APP) snprintf(whose, sizeof whose, ", %s", _("app"));
    else if (r->who == NET_FW_WHO_PROGRAM) snprintf(whose, sizeof whose, ", %s", _("program"));
    else if (r->who == NET_FW_WHO_USER) snprintf(whose, sizeof whose, ", %s", _("user"));
    if (r->who) snprintf(whose + strlen(whose), sizeof whose - strlen(whose), " %s", r->what);
    if (counts) {
        char n[40];
        snprintf(n, sizeof n, ngettext("decided %llu time", "decided %llu times", (unsigned long)live[i].packets),
                 (unsigned long long)live[i].packets);
        snprintf(count, sizeof count, "  -  %s", n);
    } else if (netd_up)
        snprintf(count, sizeof count, "  -  %s", _("not applied yet"));
    snprintf(buf, cap, "%d.  %s  %s:  %s%s, %s%s%s", i + 1, _(actions[r->action % 3]),
             r->dir == NET_FW_IN ? _("in") : _("out"), what, port, who, whose, count);
}

/* s, XML-escaped, appended at o; the new end. */
static size_t add(char *buf, size_t o, size_t cap, const char *s, int escape)
{
    for (; *s; s++) {
        const char *e = !escape ? 0 : *s == '&' ? "&amp;" : *s == '<' ? "&lt;" : *s == '>' ? "&gt;"
                      : *s == '"' ? "&quot;" : 0;
        char one[2] = { *s, 0 };
        for (const char *t = e ? e : one; *t; t++)
            if (o + 1 < cap)
                buf[o++] = *t;
    }
    buf[o < cap ? o : cap - 1] = '\0';
    return o;
}

/* Is the user in the group wheel (an administrator)? */
static int administrator(void)
{
    const char *me = getenv("USER");
    char line[512];
    FILE *f = fopen("/etc/group", "r");
    int yes = 0;
    if (!f || !me)
        return f ? (fclose(f), 0) : 0;
    while (!yes && fgets(line, sizeof line, f)) {
        if (strncmp(line, "wheel:", 6))
            continue;
        char *members = strrchr(line, ':');
        for (char *m = strtok(members ? members + 1 : line, ",\r\n"); m; m = strtok(NULL, ",\r\n"))
            yes |= !strcmp(m, me);
    }
    fclose(f);
    return yes;
}

/* Show a form (filled from kv) with values; 0 OK or a button, 1 closed. */
static int show(const char *tmpl, const char *const *kv, const char *values, char *res, size_t cap)
{
    if (uf_fill(ui, sizeof ui, tmpl, kv) < 0)
        return 1;
    char path[48];
    snprintf(path, sizeof path, "/tmp/.fwset-%d", (int)getpid());
    FILE *f = fopen(path, "w");
    if (f) {
        fputs(values ? values : "", f);
        fclose(f);
    }
    int r = gfx_form(ui, path, res, cap);
    unlink(path);
    return r;
}

/* /etc/firewall.conf -> work. */
static void load_file(void)
{
    static char text[16384];
    FILE *f = fopen(FWCONF_PATH, "r");
    if (!f) {
        fwconf_default(&work);
        return;
    }
    size_t n = fread(text, 1, sizeof text - 1, f);
    fclose(f);
    text[n] = '\0';
    const char *why;
    int line;
    if (fwconf_parse(text, &work, &why, &line) < 0) {
        char msg[600];
        snprintf(msg, sizeof msg, _("%s is not right (line %d: %s). The window starts from the defaults; "
                                    "Apply writes them."), FWCONF_PATH, line, _(why));
        gfx_error(msg);
        fwconf_default(&work);
        dirty = 1;
    }
}

/* ---- a rule ------------------------------------------------------------------------ */

/* The installed packs that run programs (regd's list: apps and daemons,
   not libraries or themes) as combo items; their names are the values.
   first: the first one's name ("" none). */
static void app_items(char *buf, size_t cap, char *first, size_t first_cap)
{
    first[0] = '\0';
    size_t o = 0;
    int n = 0;
    buf[0] = '\0';
    int64_t regd = sys_lookup("regd");
    for (uint32_t i = 0; regd >= 0 && i < REG_MAX; i++) {
        struct reg_request rq;
        struct reg_reply rp;
        memset(&rq, 0, sizeof rq);
        rq.op = REG_LIST;
        rq.index = i;
        if (sys_call((uint64_t)regd, &rq, sizeof rq, &rp, sizeof rp) < 0 || rp.status < 0)
            break;
        if (!strstr(rp.entry.type, "-app") && !strstr(rp.entry.type, "-daemon")) continue;
        if (n++)
            o = add(buf, o, cap, "</string></property></item><item><property name=\"text\"><string notr=\"true\">", 0);
        else
            snprintf(first, first_cap, "%s", rp.entry.name);
        o = add(buf, o, cap, rp.entry.name, 1);
    }
}

/* The rule dialog: r in, r out. 0 if OK'd with a good rule. */
static int edit_rule(struct net_fw_rule *r)
{
    static char res[2048], values[1024], apps[8192];
    char address[64] = "", port[64] = "", app[NET_FW_WHAT_MAX] = "", name[NET_FW_WHAT_MAX] = "";
    int who = r->who < 4 ? r->who : 0;
    if (who == NET_FW_WHO_APP) snprintf(app, sizeof app, "%s", r->what);
    else if (who) snprintf(name, sizeof name, "%s", r->what);
    char first[REG_NAME_MAX];
    app_items(apps, sizeof apps, first, sizeof first);
    if (!app[0]) snprintf(app, sizeof app, "%s", first);
    int icmp = 0;
    if (r->bits) {
        char ip[16];
        netconf_ip_text(r->addr, ip);
        if (r->bits == 32) snprintf(address, sizeof address, "%s", ip);
        else snprintf(address, sizeof address, "%s/%u", ip, r->bits);
    }
    if (r->port_lo == r->port_hi && r->port_lo) snprintf(port, sizeof port, "%u", r->port_lo);
    else if (r->port_lo) snprintf(port, sizeof port, "%u-%u", r->port_lo, r->port_hi);
    for (int k = 1; k < 5; k++)
        if (icmp_numbers[k] == r->icmp_type) icmp = k;
    int proto = 0;
    for (int k = 0; k < 4; k++)
        if (proto_numbers[k] == r->proto) proto = k;
    int action = r->action % 3, dir = r->dir == NET_FW_OUT;
    for (;;) {
        snprintf(values, sizeof values,
                 "action=%s\ndirection=%s\nproto=%s\naddress=%s\nport=%s\nicmpType=%s\nwho=%s\napp=%s\nwhoName=%s\n",
                 action_items[action], dir_items[dir], proto_items[proto], address, port, icmp_items[icmp],
                 who_items[who], app, name);
        const char *kv[] = { "apps", apps, 0 };
        if (show(rule_ui, kv, values, res, sizeof res) != 0)
            return -1;
        char v[64];
        if (gfx_form_get(res, "action", v, sizeof v)) action = pick(v, action_items, 3);
        if (gfx_form_get(res, "direction", v, sizeof v)) dir = pick(v, dir_items, 2);
        if (gfx_form_get(res, "proto", v, sizeof v)) proto = pick(v, proto_items, 4);
        if (gfx_form_get(res, "icmpType", v, sizeof v)) icmp = pick(v, icmp_items, 5);
        if (gfx_form_get(res, "address", v, sizeof v)) snprintf(address, sizeof address, "%s", v);
        if (gfx_form_get(res, "port", v, sizeof v)) snprintf(port, sizeof port, "%s", v);
        char w[NET_FW_WHAT_MAX];
        if (gfx_form_get(res, "who", w, sizeof w)) who = pick(w, who_items, 4);
        if (gfx_form_get(res, "app", w, sizeof w)) snprintf(app, sizeof app, "%s", w);
        if (gfx_form_get(res, "whoName", w, sizeof w)) snprintf(name, sizeof name, "%s", w);
        /* The rule as the file has it, through the parser, which says
           what is wrong. */
        char line[400];
        static const char *const pwords[4] = { "", " tcp", " udp", " icmp" };
        snprintf(line, sizeof line, "%s %s%s", fwconf_action_name(action), dir ? "out" : "in", pwords[proto]);
        if (address[0])
            snprintf(line + strlen(line), sizeof line - strlen(line), " %s %s", dir ? "to" : "from", address);
        if (port[0])
            snprintf(line + strlen(line), sizeof line - strlen(line), " port %s", port);
        if (icmp && proto == 3)
            snprintf(line + strlen(line), sizeof line - strlen(line), " type %s", icmp_words[icmp]);
        const char *whom = who == NET_FW_WHO_APP ? app : name;
        if (who && !whom[0]) {
            gfx_error(who == NET_FW_WHO_APP ? _("Choose the app.")
                      : who == NET_FW_WHO_PROGRAM ? _("Type the program's file, its whole path (/bin/git).")
                      : _("Type the user's name."));
            continue;
        }
        if (who)
            snprintf(line + strlen(line), sizeof line - strlen(line), " %s %s", who_words[who], whom);
        static struct fwconf one;
        const char *why = "";
        int ln;
        if (fwconf_parse(line, &one, &why, &ln) == 0 && one.rules == 1) {
            *r = one.rule[0];
            return 0;
        }
        gfx_error(_(why));
    }
}

/* ---- applying ------------------------------------------------------------------------ */

static int apply(void)
{
    static char text[16384];
    if (fwconf_format(&work, text, sizeof text) < 0)
        return -1;
    const char *home = getenv("HOME");
    char path[300];
    snprintf(path, sizeof path, "%s/.fwset-pending.conf", home ? home : "/tmp");
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0 || write(fd, text, strlen(text)) != (ssize_t)strlen(text) || close(fd) != 0) {
        char msg[400];
        snprintf(msg, sizeof msg, _("Could not write %s: %s."), path, strerror(errno));
        gfx_error(msg);
        return -1;
    }
    char *argv[] = { "/bin/fw", "apply", path, NULL };
    int r = root_run(argv, out, sizeof out);
    unlink(path);
    if (r == 0 && strstr(out, "fw: done")) {
        dirty = 0;
        return 0;
    }
    if (r == 1 && strstr(out, "cancelled"))
        return -1;
    char msg[1200];
    if (r < 0)
        snprintf(msg, sizeof msg, _("Could not run sudo: %s."), strerror(errno));
    else if (r == 1)
        snprintf(msg, sizeof msg, "%s\n\n%.900s", _("sudo refused."), out);
    else
        snprintf(msg, sizeof msg, "%s\n\n%.900s", _("The change was not made."), out);
    gfx_error(msg);
    return -1;
}

/* ---- recent blocks -------------------------------------------------------------------- */

static void show_blocks(void)
{
    static union {
        struct net_reply rp;
        uint8_t bytes[sizeof(struct net_reply) + NET_FW_LOG_MAX * sizeof(struct net_fw_event)];
    } r;
    struct net_request q;
    memset(&q, 0, sizeof q);
    q.op = NET_FW_LOG;
    int64_t net = sys_lookup(NET_NAME);
    if (net < 0 || sys_call((uint64_t)net, &q, sizeof q, &r, sizeof r) < 0 || r.rp.status != 0) {
        gfx_error(_("The network service (netd) does not answer."));
        return;
    }
    static char log[NET_FW_LOG_MAX * 200 + 64], line[256];
    size_t o = 0;
    log[0] = '\0';
    struct net_fw_event *e = (struct net_fw_event *)r.rp.data;
    for (uint32_t i = 0; i < r.rp.len; i++) {
        char ip[16], what[120], why[48];
        netconf_ip_text(e[i].ip, ip);
        const char *proto = e[i].proto == 6 ? "TCP" : e[i].proto == 17 ? "UDP" : "ICMP";
        if (e[i].proto == 1)
            snprintf(what, sizeof what, e[i].dir == NET_FW_IN ? _("ICMP type %d from %s") : _("ICMP type %d to %s"),
                     e[i].icmp_type, ip);
        else if (e[i].dir == NET_FW_IN)
            snprintf(what, sizeof what, _("%s from %s:%u to port %u"), proto, ip, e[i].rport, e[i].lport);
        else
            snprintf(what, sizeof what, _("%s to %s:%u"), proto, ip, e[i].rport);
        if (e[i].why == NET_FW_WHY_RULE) snprintf(why, sizeof why, _("rule %d"), e[i].rule);
        else if (e[i].why == NET_FW_WHY_PING) snprintf(why, sizeof why, "%s", _("pings are not answered"));
        else snprintf(why, sizeof why, "%s", _("no rule allows it"));
        if (e[i].pid) {
            char by[80];
            snprintf(by, sizeof by, _(" by %s"), e[i].program[0] ? e[i].program : "?");
            snprintf(what + strlen(what), sizeof what - strlen(what), "%s", by);
        }
        snprintf(line, sizeof line, _("%u s ago: %s, %s (%s)\n"), e[i].age_ms / 1000,
                 e[i].action == NET_FW_REJECT ? _("rejected") : _("dropped"), what, why);
        o = add(log, o, sizeof log, line, 1);
    }
    if (!r.rp.len)
        add(log, 0, sizeof log, _("Nothing was blocked lately."), 1);
    static char res[512];
    const char *kv[] = { "title", _("The last connections the firewall blocked, the newest first:"), "log", log, 0 };
    show(blocks_ui, kv, "", res, sizeof res);
}

/* ---- the window -------------------------------------------------------------------------- */

int main(void)
{
    textdomain("fwset");
    int admin = administrator();
    load_file();
    static char items[NET_FW_RULES_MAX * 480], res[8192], info[600], values[800];
    static char rows[NET_FW_RULES_MAX][420];
    int keep = -1;                      /* the row to select again */
    for (;;) {
        read_live();
        int counts = rules_in_use();
        size_t o = 0;
        items[0] = '\0';
        for (int i = 0; i < work.rules; i++) {
            describe(i, &work.rule[i], counts, rows[i], sizeof rows[i]);
            if (i)
                o = add(items, o, sizeof items, "</string></property></item><item><property name=\"text\"><string>", 0);
            o = add(items, o, sizeof items, rows[i], 1);
        }
        if (!work.rules)
            add(items, 0, sizeof items, _("(no rules)"), 1);
        char state[300];
        if (!netd_up)
            snprintf(state, sizeof state, "%s", _("The network service (netd) is not running."));
        else if (!st.enabled)
            snprintf(state, sizeof state, "%s", _("The firewall is off: every connection is allowed."));
        else
            snprintf(state, sizeof state, _("The firewall is on. Blocked since it started: %llu."),
                     (unsigned long long)st.blocked);
        snprintf(info, sizeof info, "%s %s", state,
                 dirty ? _("There are changes that are not applied yet: press Apply.")
                 : !admin ? _("Only an administrator may change it.")
                 : _("Changes take effect when you press Apply, which asks for your password."));
        const char *kv[] = { "info", info, "items", items, 0 };
        snprintf(values, sizeof values,
                 "enabled=%d\ninPolicy=%s\noutPolicy=%s\nlogBlocked=%d\nping=%d\nscans=%d\nflood=%d\nrules=%s\n",
                 work.enabled, action_items[work.in_policy % 3], action_items[work.out_policy % 3], work.log,
                 work.ping, work.scans, work.flood, keep >= 0 && keep < work.rules ? rows[keep] : "");
        if (show(fwset_ui, kv, values, res, sizeof res) != 0) {
            if (dirty && admin && gfx_confirm(_("Apply the changes before closing?")))
                apply();
            return 0;
        }

        char v[256];
        struct fwconf before = work;
        if (gfx_form_get(res, "enabled", v, sizeof v)) work.enabled = v[0] == '1';
        if (gfx_form_get(res, "logBlocked", v, sizeof v)) work.log = v[0] == '1';
        if (gfx_form_get(res, "inPolicy", v, sizeof v)) work.in_policy = pick(v, action_items, 3);
        if (gfx_form_get(res, "outPolicy", v, sizeof v)) work.out_policy = pick(v, action_items, 3);
        if (gfx_form_get(res, "ping", v, sizeof v)) work.ping = v[0] == '1';
        if (gfx_form_get(res, "scans", v, sizeof v)) work.scans = v[0] == '1';
        int bad_flood = 0;
        if (gfx_form_get(res, "flood", v, sizeof v)) {
            char *end;
            long f = strtol(v, &end, 10);
            if (!v[0]) f = 0, end = v;
            if (*end || f < 0 || f > 10000) bad_flood = 1;
            else work.flood = (int)f;
        }
        int sel = -1;
        if (gfx_form_get(res, "rules", v, sizeof v))
            for (int i = 0; i < work.rules; i++)
                if (!strcmp(rows[i], v)) sel = i;
        keep = sel;
        int changed = work.enabled != before.enabled || work.log != before.log ||
                      work.in_policy != before.in_policy || work.out_policy != before.out_policy ||
                      work.ping != before.ping || work.scans != before.scans || work.flood != before.flood;
        if (bad_flood) {
            work = before;
            gfx_error(_("New connections a second is a number from 0 (no limit) to 10000."));
            continue;
        }
        if (changed && !admin) {
            work = before;
            gfx_error(_("Only an administrator may change the firewall."));
            continue;
        }
        dirty |= changed;
#define PRESSED(name) (gfx_form_get(res, name, v, sizeof v) && v[0] == '1')
        if (PRESSED("refresh"))
            continue;
        if (PRESSED("blocks")) {
            show_blocks();
            continue;
        }
        int add_r = PRESSED("addRule"), edit_r = PRESSED("editRule"), remove_r = PRESSED("removeRule");
        int up_r = PRESSED("upRule"), down_r = PRESSED("downRule"), apply_r = PRESSED("apply");
        if (!(add_r || edit_r || remove_r || up_r || down_r || apply_r))
            continue;
        if (!admin) {
            gfx_error(_("Only an administrator may change the firewall."));
            continue;
        }
        if (apply_r) {
            if (!dirty)
                gfx_info(_("Nothing has changed."));
            else if (apply() == 0)
                gfx_info(_("The firewall uses the new settings."));
            continue;
        }
        if (add_r) {
            if (work.rules == NET_FW_RULES_MAX) {
                gfx_error(_("There are 64 rules already, the most there may be."));
                continue;
            }
            struct net_fw_rule r;
            memset(&r, 0, sizeof r);
            r.proto = 6;
            r.icmp_type = -1;
            if (edit_rule(&r) == 0) {
                int at = sel >= 0 ? sel + 1 : work.rules;   /* after the chosen one */
                memmove(&work.rule[at + 1], &work.rule[at], (size_t)(work.rules - at) * sizeof r);
                work.rule[at] = r;
                work.rules++;
                keep = at;
                dirty = 1;
            }
            continue;
        }
        if (sel < 0) {
            gfx_info(_("Choose a rule in the list first."));
            continue;
        }
        if (edit_r) {
            struct net_fw_rule r = work.rule[sel];
            if (edit_rule(&r) == 0 && !same_rule(&r, &work.rule[sel])) {
                work.rule[sel] = r;
                dirty = 1;
            }
        } else if (remove_r) {
            memmove(&work.rule[sel], &work.rule[sel + 1], (size_t)(work.rules - sel - 1) * sizeof work.rule[0]);
            work.rules--;
            keep = sel < work.rules ? sel : work.rules - 1;
            dirty = 1;
        } else if ((up_r && sel > 0) || (down_r && sel + 1 < work.rules)) {
            int other = up_r ? sel - 1 : sel + 1;
            struct net_fw_rule t = work.rule[sel];
            work.rule[sel] = work.rule[other];
            work.rule[other] = t;
            keep = other;
            dirty = 1;
        }
    }
}
