/*
 * fwconf.h - /etc/firewall.conf: the firewall's settings and rules.
 *
 *   enabled yes             the firewall on (no: everything passes)
 *   in drop                 a new connection from outside that no rule
 *                           allows: allow, drop or reject
 *   out allow               ... one a program here starts
 *   log yes                 blocked packets in netd's log (a few a second)
 *
 *   allow in tcp port 22                    rules, one a line: the first
 *   allow in icmp type echo-request         that matches decides
 *   reject out to 10.0.0.0/8
 *   drop in udp from 192.168.1.7 port 5000-5100
 *
 * A rule is an action (allow, drop, reject), a direction (in, out), and
 * then, in any order, each at most once:
 *
 *   tcp | udp | icmp | any  the protocol (any: the default)
 *   from ADDR[/BITS]        in: who it comes from (a bare address is /32)
 *   to ADDR[/BITS]          out: where it goes
 *   port N[-M]              tcp, udp: the service's port, ours for in and
 *                           theirs for out
 *   type NAME|N             icmp: echo-request, echo-reply, unreachable,
 *                           time-exceeded, or a number
 *
 * Only what starts a conversation meets the rules: answers to it, and the
 * rest of a connection, pass (netd follows them). # starts a comment.
 *
 * Text in, text out: netd (native), fw and the Settings panel (POSIX)
 * share it.
 */
#ifndef FWCONF_H
#define FWCONF_H

#include <stddef.h>
#include <stdint.h>
#include <rat/net.h>

#define FWCONF_PATH "/etc/firewall.conf"

struct fwconf {
    int enabled, log;
    int in_policy, out_policy;          /* NET_FW_ALLOW, DROP, REJECT */
    int ping;                           /* echo requests no rule decides: answered */
    int flood;                          /* new TCP connections a second per address; 0 none */
    int scans;                          /* notice port scans */
    int rules;
    struct net_fw_rule rule[NET_FW_RULES_MAX];
};

/* What a missing file means: on, in drop, out allow, log, pings
   answered, 50 new connections a second from one address, scans noticed;
   no rules. */
void fwconf_default(struct fwconf *c);

/* The file's text -> *c. 0, or -1 with *why (English, N_()-marked) and
   *line (1-based; 0 when not one line's). */
int fwconf_parse(const char *text, struct fwconf *c, const char **why, int *line);

/* One rule's line, as the file has it ("allow in tcp port 22"). The
   length, or -1 if cap is too small (FWCONF_RULE_TEXT always does). */
#define FWCONF_RULE_TEXT 256
int fwconf_rule_text(const struct net_fw_rule *r, char *out, size_t cap);

/* *c -> the whole file, with a comment that explains it. The length, or
   -1 if cap is too small. */
int fwconf_format(const struct fwconf *c, char *out, size_t cap);

/* "allow" -> NET_FW_ALLOW ...; -1 if none. And back. */
int fwconf_action(const char *word);
const char *fwconf_action_name(int action);

#endif
