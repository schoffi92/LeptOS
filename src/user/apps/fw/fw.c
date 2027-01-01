/*
 * fw - the firewall, from a terminal (docs/firewall.md).
 *
 *   fw [status]           on or off, the defaults, the counters, and the
 *                         rules in use with what each has decided
 *   fw log                what was blocked lately, the newest first
 *
 * As root, each change rewrites /etc/firewall.conf and has netd read it:
 *
 *   fw on | off
 *   fw default in|out allow|drop|reject
 *   fw logging yes|no     blocked connections in netd's log
 *   fw ping yes|no        answer pings no rule decides
 *   fw flood N            new TCP connections a second from one address (0: no limit)
 *   fw scans yes|no       notice port scans
 *   fw add RULE...        a rule at the end ("fw add allow in tcp port 22")
 *   fw insert N RULE...   a rule before rule N (1: the first)
 *   fw delete N
 *   fw apply FILE         a whole file, checked first (the Firewall panel's way)
 *   fw reload             read the file again, as it is
 *
 * A change ends with "fw: done". The file is written whole (its comments
 * become the standard ones), into a new file that then replaces it.
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <rat/net.h>

#include "fwconf.h"
#include "netconf.h"
#include "rat.h"

static int64_t net = -1;
static union {
    struct net_request rq;
    uint8_t bytes[sizeof(struct net_request) + 64];
} in;
static union {
    struct net_reply rp;
    uint8_t bytes[sizeof(struct net_reply) + sizeof(struct net_fw_status) +
                  NET_FW_RULES_MAX * sizeof(struct net_fw_rule)];
} out;

static int64_t call(uint32_t op)
{
    if (net < 0) net = sys_lookup(NET_NAME);
    if (net < 0) return RAT_ENOENT;
    memset(&in.rq, 0, sizeof in.rq);
    in.rq.op = op;
    int64_t r = sys_call((uint64_t)net, &in, sizeof in.rq, &out, sizeof out);
    return r < 0 ? r : out.rp.status;
}

static void usage(void)
{
    fputs("usage: fw [status] | log\n"
          "       fw on | off | reload\n"
          "       fw default in|out allow|drop|reject\n"
          "       fw logging yes|no | ping yes|no | flood N | scans yes|no\n"
          "       fw add RULE... | insert N RULE... | delete N\n"
          "       fw apply FILE\n"
          "RULE: allow|drop|reject in|out [tcp|udp|icmp] [from|to ADDR[/BITS]] [port N[-M]] [type T]\n"
          "      [app NAME | program PATH | user NAME]\n", stderr);
    exit(2);
}

static const char *why_name(int why)
{
    switch (why) {
    case NET_FW_WHY_RULE:   return "a rule";
    case NET_FW_WHY_POLICY: return "no rule allows it";
    case NET_FW_WHY_PING:   return "pings are not answered";
    default:                return "";
    }
}

static const char *proto_name(int p)
{
    return p == 6 ? "tcp" : p == 17 ? "udp" : p == 1 ? "icmp" : "ip";
}

static int status(void)
{
    if (call(NET_FW_STATUS) != 0) {
        fprintf(stderr, "fw: netd does not answer\n");
        return 1;
    }
    struct net_fw_status st;
    memcpy(&st, out.rp.data, sizeof st);
    struct net_fw_rule *r = (struct net_fw_rule *)(out.rp.data + sizeof st);
    printf("Firewall: %s\n", st.enabled ? "on" : "off");
    printf("New connections in: %s, out: %s; blocked ones in the log: %s\n",
           fwconf_action_name(st.in_policy), fwconf_action_name(st.out_policy), st.log ? "yes" : "no");
    printf("Decided by the defaults: in %llu, out %llu; let in as tracked: %llu; blocked: %llu; UDP flows: %u\n",
           (unsigned long long)st.in_policy_packets, (unsigned long long)st.out_policy_packets,
           (unsigned long long)st.tracked, (unsigned long long)st.blocked, st.flows);
    printf("Pings answered: %s; new connections a second from one address: ", st.ping ? "yes" : "no");
    if (st.flood) printf("%u", st.flood); else printf("no limit");
    printf("; port scans noticed: %s\n", st.scans ? "yes" : "no");
    printf("Dropped as forged: %llu; over the limit: %llu; port scans so far: %llu",
           (unsigned long long)st.forged, (unsigned long long)st.flooded, (unsigned long long)st.scans_seen);
    if (st.scans_seen) {
        char ip[16];
        netconf_ip_text(st.scan_ip, ip);
        printf(" (the last from %s, %u s ago)", ip, st.scan_age_s);
    }
    printf("\n");
    if (!out.rp.len) {
        printf("No rules.\n");
        return 0;
    }
    printf("\n  #  %-48s %10s %12s\n", "rule", "packets", "bytes");
    for (uint32_t i = 0; i < out.rp.len; i++) {
        char text[FWCONF_RULE_TEXT];
        fwconf_rule_text(&r[i], text, sizeof text);
        printf("%3u  %-48s %10llu %12llu\n", i + 1, text, (unsigned long long)r[i].packets,
               (unsigned long long)r[i].bytes);
    }
    return 0;
}

static int show_log(void)
{
    if (call(NET_FW_LOG) != 0) {
        fprintf(stderr, "fw: netd does not answer\n");
        return 1;
    }
    struct net_fw_event *e = (struct net_fw_event *)out.rp.data;
    if (!out.rp.len)
        printf("Nothing was blocked lately.\n");
    for (uint32_t i = 0; i < out.rp.len; i++) {
        char ip[16], why[24];
        netconf_ip_text(e[i].ip, ip);
        if (e[i].why == NET_FW_WHY_RULE) snprintf(why, sizeof why, "rule %d", e[i].rule);
        else snprintf(why, sizeof why, "%s", why_name(e[i].why));
        printf("%6u s ago  %-8s %-3s ", e[i].age_ms / 1000,
               e[i].action == NET_FW_REJECT ? "rejected" : "dropped", e[i].dir == NET_FW_IN ? "in" : "out");
        if (e[i].proto == 1)
            printf("icmp type %d %s %s", e[i].icmp_type, e[i].dir == NET_FW_IN ? "from" : "to", ip);
        else if (e[i].dir == NET_FW_IN)
            printf("%s from %s:%u to port %u", proto_name(e[i].proto), ip, e[i].rport, e[i].lport);
        else
            printf("%s to %s:%u", proto_name(e[i].proto), ip, e[i].rport);
        if (e[i].pid)
            printf(" by %s (pid %u)", e[i].program[0] ? e[i].program : "?", e[i].pid);
        printf("  (%s)\n", why);
    }
    return 0;
}

/* ---- changes -------------------------------------------------------------------- */
static struct fwconf conf;
static char text[16384];

/* A file's text -> conf. 0, or -1 said. */
static int parse(const char *t, const char *name)
{
    const char *why;
    int line;
    if (fwconf_parse(t, &conf, &why, &line) == 0) return 0;
    if (line) fprintf(stderr, "fw: %s, line %d: %s\n", name, line, why);
    else fprintf(stderr, "fw: %s: %s\n", name, why);
    return -1;
}

static int read_file(const char *path, int missing_ok)
{
    FILE *f = fopen(path, "r");
    if (!f) {
        if (missing_ok && errno == ENOENT) {
            fwconf_default(&conf);
            return 0;
        }
        fprintf(stderr, "fw: %s: %s\n", path, strerror(errno));
        return -1;
    }
    size_t n = fread(text, 1, sizeof text - 1, f);
    int full = n == sizeof text - 1;
    fclose(f);
    if (full) {
        fprintf(stderr, "fw: %s: too long\n", path);
        return -1;
    }
    text[n] = '\0';
    return parse(text, path);
}

/* conf -> /etc/firewall.conf (a new file, renamed over it), then netd. */
static int save(void)
{
    if (fwconf_format(&conf, text, sizeof text) < 0) {
        fprintf(stderr, "fw: too many rules\n");
        return 1;
    }
    const char *tmp = FWCONF_PATH ".new";
    FILE *f = fopen(tmp, "w");
    if (!f || fputs(text, f) < 0 || fclose(f) != 0) {
        fprintf(stderr, "fw: %s: %s\n", tmp, strerror(errno));
        return 1;
    }
    chmod(tmp, 0644);
    if (rename(tmp, FWCONF_PATH) != 0) {
        fprintf(stderr, "fw: %s: %s\n", FWCONF_PATH, strerror(errno));
        unlink(tmp);
        return 1;
    }
    int64_t r = call(NET_FW_RELOAD);
    if (r != 0) {
        fprintf(stderr, "fw: netd did not take the new rules (%lld): see its log\n", (long long)r);
        return 1;
    }
    printf("fw: done\n");
    return 0;
}

/* Words -> one rule (through the parser, which says what is wrong). */
static int rule_of(int argc, char **argv, struct net_fw_rule *r)
{
    char line[512] = "";
    size_t o = 0;
    for (int i = 0; i < argc; i++)
        o += (size_t)snprintf(line + o, o < sizeof line ? sizeof line - o : 0, "%s%s", i ? " " : "", argv[i]);
    if (o >= sizeof line) {
        fprintf(stderr, "fw: the rule is too long\n");
        return -1;
    }
    static struct fwconf one;
    const char *why = "not one rule";
    int ln;
    if (fwconf_parse(line, &one, &why, &ln) < 0 || one.rules != 1) {
        fprintf(stderr, "fw: %s: %s\n", line, why);
        return -1;
    }
    *r = one.rule[0];
    return 0;
}

static int number(const char *s, int max)
{
    char *end;
    long v = strtol(s, &end, 10);
    if (*end || v < 1 || v > max) {
        fprintf(stderr, "fw: %s: no such rule (1..%d)\n", s, max);
        exit(1);
    }
    return (int)v;
}

int main(int argc, char **argv)
{
    const char *cmd = argc > 1 ? argv[1] : "status";
    if (!strcmp(cmd, "status") && argc <= 2) return status();
    if (!strcmp(cmd, "log") && argc == 2) return show_log();
    if (!strcmp(cmd, "-h") || !strcmp(cmd, "--help")) usage();

    static const char *const changes[] = { "on", "off", "default", "logging", "ping", "flood", "scans",
                                           "add", "insert", "delete", "apply", "reload", 0 };
    int known = 0;
    for (int i = 0; changes[i]; i++) known |= !strcmp(cmd, changes[i]);
    if (!known) usage();
    if (getuid() != 0) {
        fprintf(stderr, "fw: changing the firewall takes root (sudo fw %s ...)\n", cmd);
        return 1;
    }
    if (!strcmp(cmd, "reload")) {
        if (argc != 2) usage();
        int64_t r = call(NET_FW_RELOAD);
        if (r != 0) {
            fprintf(stderr, "fw: " FWCONF_PATH " is not right; nothing changed (netd's log says why)\n");
            return 1;
        }
        printf("fw: done\n");
        return 0;
    }
    if (!strcmp(cmd, "apply")) {
        if (argc != 3) usage();
        return read_file(argv[2], 0) < 0 ? 1 : save();
    }
    if (read_file(FWCONF_PATH, 1) < 0) {
        fprintf(stderr, "fw: mend " FWCONF_PATH " first (or fw apply a good one)\n");
        return 1;
    }
    if (!strcmp(cmd, "on") || !strcmp(cmd, "off")) {
        if (argc != 2) usage();
        conf.enabled = cmd[1] == 'n';
    } else if (!strcmp(cmd, "default")) {
        int a = argc == 4 ? fwconf_action(argv[3]) : -1;
        if (a < 0 || (strcmp(argv[2], "in") && strcmp(argv[2], "out"))) usage();
        if (argv[2][0] == 'i') conf.in_policy = a; else conf.out_policy = a;
    } else if (!strcmp(cmd, "logging")) {
        if (argc != 3 || (strcmp(argv[2], "yes") && strcmp(argv[2], "no"))) usage();
        conf.log = argv[2][0] == 'y';
    } else if (!strcmp(cmd, "ping") || !strcmp(cmd, "scans")) {
        if (argc != 3 || (strcmp(argv[2], "yes") && strcmp(argv[2], "no"))) usage();
        if (cmd[0] == 'p') conf.ping = argv[2][0] == 'y'; else conf.scans = argv[2][0] == 'y';
    } else if (!strcmp(cmd, "flood")) {
        char *end;
        long v = argc == 3 ? strtol(argv[2], &end, 10) : -1;
        if (argc != 3 || *end || !argv[2][0] || v < 0 || v > 10000) {
            fprintf(stderr, "fw: flood is a number from 0 (no limit) to 10000\n");
            return 1;
        }
        conf.flood = (int)v;
    } else if (!strcmp(cmd, "add") || !strcmp(cmd, "insert")) {
        int at = conf.rules, first = 2;
        if (cmd[0] == 'i') {
            if (argc < 4) usage();
            at = number(argv[2], conf.rules + 1) - 1;
            first = 3;
        }
        if (argc <= first) usage();
        if (conf.rules == NET_FW_RULES_MAX) {
            fprintf(stderr, "fw: there are %d rules already, the most there may be\n", NET_FW_RULES_MAX);
            return 1;
        }
        struct net_fw_rule r;
        if (rule_of(argc - first, argv + first, &r) < 0) return 1;
        memmove(&conf.rule[at + 1], &conf.rule[at], (size_t)(conf.rules - at) * sizeof r);
        conf.rule[at] = r;
        conf.rules++;
    } else if (!strcmp(cmd, "delete")) {
        if (argc != 3) usage();
        if (!conf.rules) {
            fprintf(stderr, "fw: there are no rules\n");
            return 1;
        }
        int at = number(argv[2], conf.rules) - 1;
        memmove(&conf.rule[at], &conf.rule[at + 1], (size_t)(conf.rules - at - 1) * sizeof conf.rule[0]);
        conf.rules--;
    }
    return save();
}
