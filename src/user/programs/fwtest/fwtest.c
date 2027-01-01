/*
 * fwtest - a boot self-test for the firewall in netd (docs/firewall.md).
 *
 * It saves /etc/firewall.conf, puts in rules of its own and asks netd to
 * reload them, and then asks NET_FW_CHECK what netd would do with packets
 * it makes up: TCP, UDP and ICMP from the router (as if from the cable),
 * the start of a conversation and the rest of one (tracked: a TCP
 * connection over loopback, a UDP flow to the router, an answer to a
 * broadcast, an ICMP error about a flow), and conversations a program
 * here would start. Then real calls meet the rules: a datagram and a
 * connection the rules refuse, and the log and the counters show them.
 * A broken file changes nothing. Then the fw command makes each kind of
 * change (add, insert, delete, defaults, logging, off and on, apply), and
 * refuses wrong ones. Rules for an app, a program and a user meet our own
 * connections and another program's; then the protection: forged
 * sources, the flood limit, a port scan, the ping setting. The saved file
 * comes back at the end.
 *
 * Needs root (init runs it so) and an address (it runs after DHCP).
 */

#include <rat/net.h>
#include "rat.h"
#include "fs.h"
#include "fwconf.h"

static int failures;
static int64_t net = -1;

static void check(int ok, const char *what)
{
    rat_printf("fwtest: %s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) failures++;
}

static union {
    struct net_request rq;
    uint8_t bytes[sizeof(struct net_request) + 1600];
} in;
static union {
    struct net_reply rp;
    uint8_t bytes[sizeof(struct net_reply) + sizeof(struct net_fw_status) +
                  NET_FW_RULES_MAX * sizeof(struct net_fw_rule)];
} out;

/* A call with `size` bytes of data in in.rq.data. -> status. */
static int64_t call(uint32_t op, uint32_t size)
{
    in.rq.op = op;
    in.rq.size = size;
    int64_t r = sys_call((uint64_t)net, &in, sizeof in.rq + size, &out, sizeof out);
    return r < 0 ? r : out.rp.status;
}

static void fresh(void) { memset(&in.rq, 0, sizeof in.rq); }

static void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void put32(uint8_t *p, uint32_t v) { put16(p, (uint16_t)(v >> 16)); put16(p + 2, (uint16_t)v); }

/* ---- made-up packets ---------------------------------------------------------- */
static uint32_t my_ip, router;

/* An IPv4 header from src to dst for proto, with n bytes after it. */
static uint8_t *ip_hdr(uint8_t *p, uint32_t src, uint32_t dst, uint8_t proto, uint32_t n)
{
    memset(p, 0, 20 + n);
    p[0] = 0x45;
    put16(p + 2, (uint16_t)(20 + n));
    p[8] = 64;
    p[9] = proto;
    put32(p + 12, src);
    put32(p + 16, dst);
    return p + 20;
}

static uint32_t tcp_pkt(uint8_t *p, uint32_t src, uint16_t sport, uint32_t dst, uint16_t dport, uint8_t flags)
{
    uint8_t *t = ip_hdr(p, src, dst, 6, 20);
    put16(t, sport);
    put16(t + 2, dport);
    t[12] = 5 << 4;
    t[13] = flags;
    return 40;
}

static uint32_t udp_pkt(uint8_t *p, uint32_t src, uint16_t sport, uint32_t dst, uint16_t dport)
{
    uint8_t *u = ip_hdr(p, src, dst, 17, 12);
    put16(u, sport);
    put16(u + 2, dport);
    put16(u + 4, 12);
    return 32;
}

static uint32_t icmp_pkt(uint8_t *p, uint32_t src, uint32_t dst, uint8_t type, uint8_t code)
{
    uint8_t *m = ip_hdr(p, src, dst, 1, 8);
    m[0] = type;
    m[1] = code;
    return 28;
}

struct v { int64_t action; uint32_t rule, why; };

static uint32_t in_flags;               /* NET_FW_CHECK_TRUST / _COUNT, when a test wants them */

static struct v check_in(uint32_t n)
{
    in.rq.flags = NET_FW_IN | in_flags;
    int64_t s = call(NET_FW_CHECK, n);
    return (struct v){ s, out.rp.handle, out.rp.len };
}

static struct v check_out_as(uint64_t pid, uint8_t proto, uint32_t ip, uint16_t port, uint16_t lport,
                             int16_t type)
{
    fresh();
    struct net_fw_probe pr = { .proto = proto, .icmp_type = type, .ip = ip, .port = port, .lport = lport,
                               .pid = pid };
    memcpy(in.rq.data, &pr, sizeof pr);
    in.rq.flags = NET_FW_OUT;
    int64_t s = call(NET_FW_CHECK, sizeof pr);
    return (struct v){ s, out.rp.handle, out.rp.len };
}

static struct v check_out(uint8_t proto, uint32_t ip, uint16_t port, uint16_t lport, int16_t type)
{
    return check_out_as(0, proto, ip, port, lport, type);
}

static int is(struct v got, int action, uint32_t rule, uint32_t why)
{
    if (got.action == action && got.rule == rule && got.why == why) return 1;
    rat_printf("fwtest:   (got action %d, rule %u, why %u)\n", (int)got.action, got.rule, got.why);
    return 0;
}

/* ---- the file --------------------------------------------------------------------- */
static char saved[8192];
static int64_t saved_len = -1;          /* -1: there was none */

static int64_t write_conf(const char *text)
{
    int64_t h = fs_open(FWCONF_PATH, FS_CREATE | FS_WRITE_ACCESS, 0644, 0);
    if (h < 0) return h;
    fs_truncate((uint32_t)h);
    int64_t r = fs_write((uint32_t)h, 0, text, strlen(text));
    fs_close((uint32_t)h);
    return r < 0 ? r : 0;
}

static void save_conf(void)
{
    struct fs_stat st;
    int64_t h = fs_open(FWCONF_PATH, FS_READ_ACCESS, 0, &st);
    if (h < 0) return;
    saved_len = fs_read((uint32_t)h, 0, saved, sizeof saved - 1);
    fs_close((uint32_t)h);
    if (saved_len >= 0) saved[saved_len] = '\0';
}

static void restore_conf(void)
{
    if (saved_len >= 0) write_conf(saved);
    else fs_delete(FWCONF_PATH);
    fresh();
    check(call(NET_FW_RELOAD, 0) == 0, "the saved /etc/firewall.conf back, reloaded");
}

static struct net_fw_status status(struct net_fw_rule *rules)
{
    struct net_fw_status st;
    memset(&st, 0, sizeof st);
    fresh();
    if (call(NET_FW_STATUS, 0) == 0) {
        memcpy(&st, out.rp.data, sizeof st);
        if (rules)
            memcpy(rules, out.rp.data + sizeof st, out.rp.len * sizeof *rules);
    }
    return st;
}

/* ---- the parser ------------------------------------------------------------------ */
static void test_parser(void)
{
    static struct fwconf c, d;
    static char text[4096];
    const char *why;
    int line;
    const char *good =
        "# a comment\n"
        "enabled yes\n"
        "in reject   # trailing comment\n"
        "out drop\n"
        "log no\n"
        "allow in tcp port 22\n"
        "drop in udp from 192.168.1.7 port 5000-5100\n"
        "reject out to 10.1.2.3/8\n"
        "allow out icmp type echo-request\n"
        "allow in icmp type 13\n"
        "ping no\n"
        "flood 0\n"
        "scans no\n"
        "allow out tcp port 443 app netsurf\n"
        "drop out program /bin/git\n"
        "allow in tcp port 8080 user jack\n"
        "reject out user 1001\n";
    int r = fwconf_parse(good, &c, &why, &line);
    check(r == 0 && c.enabled && c.in_policy == NET_FW_REJECT && c.out_policy == NET_FW_DROP && !c.log &&
          !c.ping && !c.flood && !c.scans && c.rules == 9, "parse: settings and 9 rules");
    check(c.rule[5].who == NET_FW_WHO_APP && !strcmp(c.rule[5].what, "netsurf") &&
          c.rule[6].who == NET_FW_WHO_PROGRAM && !strcmp(c.rule[6].what, "/bin/git") &&
          c.rule[7].who == NET_FW_WHO_USER && c.rule[7].uid == NET_FW_NO_UID &&
          c.rule[8].who == NET_FW_WHO_USER && c.rule[8].uid == 1001,
          "parse: an app, a program, a user by name and by number");
    check(c.rule[1].proto == 17 && c.rule[1].addr == NET_IP(192, 168, 1, 7) && c.rule[1].bits == 32 &&
          c.rule[1].port_lo == 5000 && c.rule[1].port_hi == 5100, "parse: udp, a bare address is /32, a port range");
    check(c.rule[2].addr == NET_IP(10, 0, 0, 0) && c.rule[2].bits == 8 && c.rule[2].dir == NET_FW_OUT &&
          c.rule[2].action == NET_FW_REJECT, "parse: 10.1.2.3/8 is cut to 10.0.0.0/8");
    check(c.rule[3].icmp_type == 8 && c.rule[4].icmp_type == 13 && c.rule[0].icmp_type == -1,
          "parse: ICMP types by name and number");
    int n = fwconf_format(&c, text, sizeof text);
    r = n > 0 ? fwconf_parse(text, &d, &why, &line) : -1;
    int same = r == 0 && d.rules == c.rules && d.in_policy == c.in_policy && d.out_policy == c.out_policy;
    for (int i = 0; same && i < c.rules; i++)
        same = !memcmp(&c.rule[i], &d.rule[i], sizeof c.rule[i]);
    check(same, "format, then parse: the same settings and rules");
    char one[FWCONF_RULE_TEXT];
    fwconf_rule_text(&c.rule[1], one, sizeof one);
    check(!strcmp(one, "drop in udp from 192.168.1.7 port 5000-5100"), "a rule's text");
    fwconf_rule_text(&c.rule[5], one, sizeof one);
    check(!strcmp(one, "allow out tcp port 443 app netsurf"), "a rule's text, with its app");

    static const struct { const char *text; int line; } bad[] = {
        { "allow in tcp port 22\nallow sideways\n", 2 },
        { "allow in udp to 1.2.3.4\n", 1 },             /* in names the other side with from */
        { "allow in icmp port 3\n", 1 },                /* a port needs tcp or udp */
        { "allow in tcp type 8\n", 1 },                 /* a type needs icmp */
        { "\n\nallow in tcp port 0\n", 3 },
        { "allow in tcp port 90-80\n", 1 },
        { "allow in tcp tcp\n", 1 },
        { "in maybe\n", 1 },
        { "enabled perhaps\n", 1 },
        { "allow in from 300.1.1.1\n", 1 },
        { "frobnicate\n", 1 },
        { "allow in tcp port\n", 1 },
        { "allow out program git\n", 1 },             /* a program is a whole path */
        { "allow out app a/b\n", 1 },
        { "allow out app x user y\n", 1 },            /* one of them */
        { "allow in icmp user jack\n", 1 },           /* pings in are netd's */
        { "flood lots\n", 1 },
        { "ping maybe\n", 1 },
    };
    int all = 1;
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
        line = -1;
        if (fwconf_parse(bad[i].text, &d, &why, &line) == 0 || line != bad[i].line) {
            rat_printf("fwtest:   (bad file %u: line %d)\n", (unsigned)i, line);
            all = 0;
        }
    }
    check(all, "parse: 18 broken files refused, each at the right line");
    fwconf_default(&d);
    check(d.enabled && d.in_policy == NET_FW_DROP && d.out_policy == NET_FW_ALLOW && d.rules == 0 &&
          d.ping && d.flood == 50 && d.scans,
          "the defaults: in drop, out allow, pings answered, flood 50, scans noticed, no rules");
}

/* ---- netd -------------------------------------------------------------------------- */
static const char *rules_text =
    "enabled yes\n"
    "in drop\n"
    "out allow\n"
    "log yes\n"
    "allow in icmp type echo-request\n"             /* 1 */
    "allow in tcp port 7001\n"                      /* 2 */
    "reject in tcp port 7002\n"                     /* 3 */
    "reject in udp port 7003\n"                     /* 4 */
    "drop out udp to %R port 9\n"                   /* 5 */
    "reject out tcp to %R port 9\n"                 /* 6 */
    "allow in udp from 10.9.0.0/16 port 7004\n";   /* 7 */

static void with_router(char *dst, const char *src)
{
    char r[16];
    uint32_t a = router;
    int k = 0;
    for (int s = 24; s >= 0; s -= 8) {
        uint32_t b = a >> s & 255;
        if (b >= 100) r[k++] = (char)('0' + b / 100);
        if (b >= 10) r[k++] = (char)('0' + b / 10 % 10);
        r[k++] = (char)('0' + b % 10);
        if (s) r[k++] = '.';
    }
    r[k] = '\0';
    while (*src) {
        if (src[0] == '%' && src[1] == 'R') {
            for (int i = 0; r[i]; i++) *dst++ = r[i];
            src += 2;
        } else {
            *dst++ = *src++;
        }
    }
    *dst = '\0';
}

/* prog with these words (split at spaces), its file named to the kernel
   (RAT_PROC_GETPATH). wait: -> its exit code; else -> its pid. */
static int64_t run(const char *prog, const char *words, int wait)
{
    static char args[512];
    uint64_t n = 0, argc = 1;
    memcpy(args, prog, strlen(prog) + 1);
    n = strlen(prog) + 1;
    for (const char *p = words; *p; p++) {
        if (*p == ' ') {
            args[n++] = '\0';
            argc++;
            continue;
        }
        if (p == words) argc++;
        args[n++] = *p;
    }
    args[n++] = '\0';
    if (!*words) argc = 1, n = strlen(prog) + 1;
    struct fs_stat st;
    int64_t h = fs_open(prog, FS_READ_ACCESS, 0, &st);
    if (h < 0) return h;
    uint64_t len = (st.size + 4095) & ~4095ull;
    int64_t mem = sys_mmap(0, len);
    uint64_t got = 0;
    while (mem > 0 && got < st.size) {
        int64_t k = fs_read((uint32_t)h, got, (uint8_t *)mem + got, st.size - got);
        if (k <= 0) break;
        got += (uint64_t)k;
    }
    fs_close((uint32_t)h);
    if (mem < 0) return mem;
    const char *base = prog;
    for (const char *p = prog; *p; p++)
        if (*p == '/') base = p + 1;
    struct rat_spawn sp = { .image = (uint64_t)mem, .image_size = st.size, .name = (uint64_t)base,
                            .args = (uint64_t)args, .args_size = n, .argc = argc, .path = (uint64_t)prog };
    int64_t pid = got == st.size ? sys_spawn_full(&sp) : RAT_EIO;
    sys_munmap((uint64_t)mem, len);
    return pid < 0 || !wait ? pid : sys_wait((uint64_t)pid);
}

static int64_t fw(const char *words) { return run("/bin/fw", words, 1); }

static void test_fw_command(void)
{
    static struct net_fw_rule r[NET_FW_RULES_MAX];
    write_conf("enabled yes\nin drop\nout allow\nlog yes\nallow in icmp type echo-request\n");
    fresh();
    call(NET_FW_RELOAD, 0);
    check(fw("") == 0 && fw("status") == 0 && fw("log") == 0, "fw, fw status, fw log");
    struct net_fw_status s;
    int ok;
    ok = fw("add allow in tcp port 7010") == 0;
    s = status(r);
    check(ok && s.rules == 2 && r[1].proto == 6 && r[1].port_lo == 7010, "fw add: a rule at the end");
    ok = fw("insert 1 drop in udp from 10.1.0.0/16 port 7011") == 0;
    s = status(r);
    check(ok && s.rules == 3 && r[0].proto == 17 && r[0].bits == 16 && r[0].action == NET_FW_DROP,
          "fw insert 1: a rule before the first");
    ok = fw("delete 2") == 0;
    s = status(r);
    check(ok && s.rules == 2 && r[0].proto == 17 && r[1].port_lo == 7010, "fw delete 2");
    ok = fw("default in reject") == 0 && fw("default out drop") == 0;
    s = status(r);
    check(ok && s.in_policy == NET_FW_REJECT && s.out_policy == NET_FW_DROP, "fw default in reject, out drop");
    ok = fw("logging no") == 0;
    s = status(r);
    check(ok && !s.log, "fw logging no");
    ok = fw("off") == 0;
    s = status(r);
    int off = ok && !s.enabled;
    ok = fw("on") == 0;
    s = status(r);
    check(ok && off && s.enabled, "fw off, fw on");
    check(fw("add allow sideways") != 0 && fw("delete 9") != 0 && fw("default in maybe") != 0 &&
          status(0).rules == 2, "fw refuses a wrong rule, a missing number, a wrong default");
    static const char *path = "/tmp/fwtest.conf";
    int64_t h = fs_open(path, FS_CREATE | FS_WRITE_ACCESS, 0644, 0);
    if (h >= 0) {
        const char *t = "in drop\nallow in tcp port 1\nallow in tcp port 2\nallow in tcp port 3\n";
        fs_truncate((uint32_t)h);
        fs_write((uint32_t)h, 0, t, strlen(t));
        fs_close((uint32_t)h);
    }
    ok = fw("apply /tmp/fwtest.conf") == 0;
    s = status(r);
    check(ok && s.rules == 3 && r[2].port_lo == 3 && s.out_policy == NET_FW_ALLOW, "fw apply FILE: a whole file");
    h = fs_open(path, FS_CREATE | FS_WRITE_ACCESS, 0644, 0);
    if (h >= 0) {
        const char *t = "allow in tcp port 1\nallow nowhere\n";
        fs_truncate((uint32_t)h);
        fs_write((uint32_t)h, 0, t, strlen(t));
        fs_close((uint32_t)h);
    }
    check(fw("apply /tmp/fwtest.conf") != 0 && status(0).rules == 3, "fw apply: a broken file changes nothing");
    fs_delete(path);
}

/* Rules for an app, a program, a user; the protection. */
static const char *owner_text =
    "in drop\n"
    "out allow\n"
    "ping no\n"
    "flood 3\n"
    "allow in tcp port 7101 app no-such-app\n"                     /* 1 */
    "allow in tcp port 7102 program /apps/tests/sbin/fwtest\n"     /* 2 */
    "reject out tcp to %R port 7103 program /apps/tests/sbin/fwtest\n" /* 3 */
    "reject out tcp to %R port 7104 user root\n"                   /* 4 */
    "reject out tcp to %R port 7105 app tests\n"                   /* 5 */
    "reject out tcp to %R port 7106 user no-such-user\n"           /* 6 */
    "allow in tcp port 7107 program /apps/tests/sbin/fwtest\n";    /* 7 */

static uint32_t tcp_listen(uint16_t port)
{
    fresh();
    in.rq.port = port;
    in.rq.size = 4;
    return call(NET_TCP_LISTEN, 0) == 0 ? out.rp.handle : 0;
}

static void tcp_close(uint32_t h)
{
    fresh();
    in.rq.handle = h;
    call(NET_TCP_CLOSE, 0);
}

static void test_owners(void)
{
    char path[RAT_PROC_PATH_MAX];
    int64_t n = sys_procctl(RAT_PROC_GETPATH, 0, (uint64_t)path);
    check(n > 0 && !strcmp(path, "/apps/tests/sbin/fwtest"),
          "RAT_PROC_GETPATH: our program file, as init named it");
    if (n <= 0 || strcmp(path, "/apps/tests/sbin/fwtest")) return;     /* the rules below need it */

    static char text[2048];
    with_router(text, owner_text);
    write_conf(text);
    fresh();
    check(call(NET_FW_RELOAD, 0) == 0 && status(0).rules == 7, "rules for an app, a program, a user: loaded");

    /* In: whose is the listener on our port. */
    uint32_t l1 = tcp_listen(7101), l2 = tcp_listen(7102);
    fresh(); struct v v = check_in(tcp_pkt(in.rq.data, router, 40000, my_ip, 7101, 0x02));
    check(l1 && is(v, NET_FW_DROP, 0, NET_FW_WHY_POLICY), "in: port 7101 is ours, not no-such-app's: dropped");
    fresh(); v = check_in(tcp_pkt(in.rq.data, router, 40000, my_ip, 7102, 0x02));
    check(l2 && is(v, NET_FW_ALLOW, 2, NET_FW_WHY_RULE), "in: port 7102 is our program's: allowed by rule 2");
    fresh(); v = check_in(tcp_pkt(in.rq.data, router, 40000, my_ip, 7107, 0x02));
    check(is(v, NET_FW_DROP, 0, NET_FW_WHY_POLICY), "in: nothing listens on 7107: its rule matches nobody");

    /* Out: ours, and another program's. */
    v = check_out(6, router, 7103, 0, -1);
    check(is(v, NET_FW_REJECT, 3, NET_FW_WHY_RULE), "out: our program to 7103: rule 3");
    v = check_out(6, router, 7104, 0, -1);
    check(is(v, NET_FW_REJECT, 4, NET_FW_WHY_RULE), "out: root to 7104: rule 4 (user root)");
    v = check_out(6, router, 7105, 0, -1);
    check(is(v, NET_FW_REJECT, 5, NET_FW_WHY_RULE), "out: the tests app to 7105: rule 5");
    v = check_out(6, router, 7106, 0, -1);
    check(is(v, NET_FW_ALLOW, 0, NET_FW_WHY_POLICY), "out: a user nobody has matches nobody");
    int64_t other = run("/bin/sleep", "5", 0);
    if (other > 0) {
        v = check_out_as((uint64_t)other, 6, router, 7103, 0, -1);
        int ok = is(v, NET_FW_ALLOW, 0, NET_FW_WHY_POLICY);
        v = check_out_as((uint64_t)other, 6, router, 7104, 0, -1);
        ok = ok && is(v, NET_FW_REJECT, 4, NET_FW_WHY_RULE);
        check(ok, "out: /bin/sleep (also root) to 7103 is not our program; to 7104 it is root");
        sys_kill((uint64_t)other);
        sys_wait((uint64_t)other);
    } else {
        check(0, "/bin/sleep started");
    }
    fresh();
    in.rq.ip = router;
    in.rq.port = 7103;
    in.rq.timeout_ms = 3000;
    int64_t c = call(NET_TCP_CONNECT, 0);
    fresh();
    call(NET_FW_LOG, 0);
    struct net_fw_event e;
    memcpy(&e, out.rp.data, sizeof e);
    check(c == RAT_ECONNREFUSED && e.pid == (uint32_t)sys_getpid() && !strcmp(e.program, "fwtest") &&
          e.rport == 7103, "a real connection to 7103 refused; the log names our program");

    /* Protection. */
    fresh(); v = check_in(tcp_pkt(in.rq.data, NET_IP(127, 0, 0, 1), 40000, my_ip, 7102, 0x02));
    int ok = is(v, NET_FW_DROP, 0, NET_FW_WHY_PROTECT);
    fresh(); v = check_in(udp_pkt(in.rq.data, my_ip, 40000, my_ip, 7003));
    ok = ok && is(v, NET_FW_DROP, 0, NET_FW_WHY_PROTECT);
    fresh(); v = check_in(udp_pkt(in.rq.data, NET_IP(224, 0, 0, 5), 40000, my_ip, 7003));
    ok = ok && is(v, NET_FW_DROP, 0, NET_FW_WHY_PROTECT);
    fresh(); v = check_in(udp_pkt(in.rq.data, 0, 68, my_ip, 67));
    ok = ok && is(v, NET_FW_DROP, 0, NET_FW_WHY_PROTECT);
    check(ok, "forged sources from the cable: 127.0.0.1, our own, a multicast group, 0.0.0.0");
    fresh(); v = check_in(icmp_pkt(in.rq.data, router, my_ip, 8, 0));
    check(is(v, NET_FW_DROP, 0, NET_FW_WHY_PING), "ping no: a ping no rule allows is dropped");

    struct net_fw_status s0 = status(0);
    in_flags = NET_FW_CHECK_COUNT;
    int allowed = 0, flooded = 0;
    for (int i = 0; i < 8; i++) {       /* flood 3: some of 8 at once must be dropped */
        fresh(); v = check_in(tcp_pkt(in.rq.data, NET_IP(10, 77, 0, 1), (uint16_t)(41000 + i), my_ip, 7102, 0x02));
        if (v.action == NET_FW_ALLOW && v.rule == 2) allowed++;
        else if (v.action == NET_FW_DROP && v.why == NET_FW_WHY_PROTECT) flooded++;
    }
    struct net_fw_status s1 = status(0);
    check(allowed >= 3 && flooded >= 1 && allowed + flooded == 8 && s1.flooded >= s0.flooded + (uint64_t)flooded,
          "flood 3: the first 3 new connections a second pass, the rest are dropped and counted");
    tcp_close(l1);
    tcp_close(l2);
    for (int i = 0; i < NET_FW_SCAN_PORTS; i++) {
        fresh(); check_in(tcp_pkt(in.rq.data, NET_IP(10, 66, 0, 1), 42000, my_ip, (uint16_t)(7200 + i), 0x02));
    }
    in_flags = 0;
    struct net_fw_status s2 = status(0);
    check(s2.scans_seen == s1.scans_seen + 1 && s2.scan_ip == NET_IP(10, 66, 0, 1) && s2.scan_age_s <= 2 &&
          s2.block_age_s <= 2, "10 ports tried from one address: a port scan, noticed once");
}

static void test_netd(void)
{
    struct net_fw_status st0 = status(0);
    check(st0.enabled == 1 && st0.in_policy == NET_FW_DROP && st0.out_policy == NET_FW_ALLOW && st0.ping,
          "netd's firewall is on: in drop, out allow, pings answered");

    static char text[2048];
    with_router(text, rules_text);
    save_conf();
    check(write_conf(text) == 0, "our rules written to /etc/firewall.conf");
    fresh();
    check(call(NET_FW_RELOAD, 0) == 0, "NET_FW_RELOAD");
    struct net_fw_status st = status(0);
    check(st.rules == 7, "netd uses the 7 rules");

    /* Starts of conversations, from the router. */
    fresh(); struct v v = check_in(tcp_pkt(in.rq.data, router, 40000, my_ip, 7001, 0x02));
    check(is(v, NET_FW_ALLOW, 2, NET_FW_WHY_RULE), "in: a SYN to port 7001 is allowed by rule 2");
    fresh(); v = check_in(tcp_pkt(in.rq.data, router, 40000, my_ip, 7002, 0x02));
    check(is(v, NET_FW_REJECT, 3, NET_FW_WHY_RULE), "in: a SYN to port 7002 is rejected by rule 3");
    fresh(); v = check_in(tcp_pkt(in.rq.data, router, 40000, my_ip, 7999, 0x02));
    check(is(v, NET_FW_DROP, 0, NET_FW_WHY_POLICY), "in: a SYN to port 7999: no rule, dropped");
    fresh(); v = check_in(udp_pkt(in.rq.data, router, 40000, my_ip, 7003));
    check(is(v, NET_FW_REJECT, 4, NET_FW_WHY_RULE), "in: UDP to port 7003 is rejected by rule 4");
    fresh(); v = check_in(udp_pkt(in.rq.data, NET_IP(10, 9, 1, 1), 40000, my_ip, 7004));
    check(is(v, NET_FW_ALLOW, 7, NET_FW_WHY_RULE), "in: UDP from 10.9.1.1 to 7004 is allowed by rule 7");
    fresh(); v = check_in(udp_pkt(in.rq.data, NET_IP(10, 8, 1, 1), 40000, my_ip, 7004));
    check(is(v, NET_FW_DROP, 0, NET_FW_WHY_POLICY), "in: ... from 10.8.1.1, outside 10.9.0.0/16: dropped");
    fresh(); v = check_in(icmp_pkt(in.rq.data, router, my_ip, 8, 0));
    check(is(v, NET_FW_ALLOW, 1, NET_FW_WHY_RULE), "in: a ping is allowed by rule 1");
    fresh(); v = check_in(icmp_pkt(in.rq.data, router, my_ip, 13, 0));
    check(is(v, NET_FW_DROP, 0, NET_FW_WHY_POLICY), "in: an ICMP timestamp request: dropped");
    fresh(); v = check_in(udp_pkt(in.rq.data, router, 67, 0xFFFFFFFFu, 68));
    check(is(v, NET_FW_ALLOW, 0, NET_FW_WHY_SYSTEM), "in: a DHCP answer always passes");
    fresh(); v = check_in(udp_pkt(in.rq.data, router, 53, my_ip, 49153));
    check(is(v, NET_FW_ALLOW, 0, NET_FW_WHY_SYSTEM), "in: netd's DNS answers always pass");

    /* The rest of a TCP connection: one over loopback, as if from outside
       (trusted: a source of 127.0.0.1 from the cable would be forged). */
    in_flags = NET_FW_CHECK_TRUST;
    fresh();
    in.rq.port = 7005;
    in.rq.size = 4;
    int64_t r = call(NET_TCP_LISTEN, 0);
    uint32_t listener = out.rp.handle;
    fresh();
    in.rq.ip = NET_IP(127, 0, 0, 1);
    in.rq.port = 7005;
    in.rq.timeout_ms = 3000;
    int64_t c = r == 0 ? call(NET_TCP_CONNECT, 0) : r;
    uint32_t conn = out.rp.handle;
    uint16_t lport = out.rp.local_port;
    check(r == 0 && c == 0, "a TCP connection over loopback to port 7005");
    fresh(); v = check_in(tcp_pkt(in.rq.data, NET_IP(127, 0, 0, 1), lport, NET_IP(127, 0, 0, 1), 7005, 0x10));
    check(is(v, NET_FW_ALLOW, 0, NET_FW_WHY_TRACKED), "in: a segment of that connection is tracked");
    fresh(); v = check_in(tcp_pkt(in.rq.data, NET_IP(127, 0, 0, 1), 7005, NET_IP(127, 0, 0, 1), lport, 0x10));
    check(is(v, NET_FW_ALLOW, 0, NET_FW_WHY_TRACKED), "in: ... and of its other end (accepted, not yet taken)");
    fresh(); v = check_in(tcp_pkt(in.rq.data, NET_IP(127, 0, 0, 1), lport + 1, NET_IP(127, 0, 0, 1), 7005, 0x10));
    check(is(v, NET_FW_DROP, 0, NET_FW_WHY_POLICY), "in: another port's segment to 7005 is not");
    fresh(); in.rq.handle = conn; call(NET_TCP_CLOSE, 0);
    fresh(); in.rq.handle = listener; call(NET_TCP_CLOSE, 0);
    sys_sleep(200);
    fresh(); v = check_in(tcp_pkt(in.rq.data, NET_IP(127, 0, 0, 1), lport, NET_IP(127, 0, 0, 1), 7005, 0x18));
    check(is(v, NET_FW_ALLOW, 0, NET_FW_WHY_TRACKED), "in: closed, its stragglers are still tracked (they get a reset)");
    fresh(); v = check_in(tcp_pkt(in.rq.data, NET_IP(127, 0, 0, 1), lport, NET_IP(127, 0, 0, 1), 7005, 0x02));
    check(is(v, NET_FW_DROP, 0, NET_FW_WHY_POLICY), "in: ... but a new SYN on those ports meets the rules");
    in_flags = 0;

    /* UDP flows. */
    fresh();
    r = call(NET_UDP_OPEN, 0);
    uint32_t us = out.rp.handle;
    uint16_t uport = out.rp.local_port;
    fresh();
    in.rq.handle = us;
    in.rq.ip = router;
    in.rq.port = 7777;
    in.rq.data[0] = 'x';
    int64_t s = r == 0 ? call(NET_UDP_SEND, 1) : r;
    check(s == 0, "a datagram to the router's port 7777 (allowed out)");
    fresh(); v = check_in(udp_pkt(in.rq.data, router, 7777, my_ip, uport));
    check(is(v, NET_FW_ALLOW, 0, NET_FW_WHY_TRACKED), "in: the router's answer from 7777 is tracked");
    fresh(); v = check_in(udp_pkt(in.rq.data, router, 7778, my_ip, uport));
    check(is(v, NET_FW_DROP, 0, NET_FW_WHY_POLICY), "in: one from its port 7778 is not");
    /* An error about our datagram: its header and first 8 bytes inside. */
    fresh();
    uint8_t *m = ip_hdr(in.rq.data, router, my_ip, 1, 8 + 28);
    m[0] = 3;
    m[1] = 3;
    udp_pkt(m + 8, my_ip, uport, router, 7777);
    v = check_in(20 + 8 + 28);
    check(is(v, NET_FW_ALLOW, 0, NET_FW_WHY_TRACKED), "in: \"port unreachable\" about that datagram is tracked");
    fresh();
    m = ip_hdr(in.rq.data, router, my_ip, 1, 8 + 28);
    m[0] = 3;
    m[1] = 3;
    udp_pkt(m + 8, my_ip, uport, router, 7779);
    v = check_in(20 + 8 + 28);
    check(is(v, NET_FW_DROP, 0, NET_FW_WHY_POLICY), "in: ... about one never sent is not");
    /* A broadcast: answers come from addresses we never wrote to. */
    fresh();
    in.rq.handle = us;
    in.rq.ip = 0xFFFFFFFFu;
    in.rq.port = 7780;
    in.rq.data[0] = '?';
    s = call(NET_UDP_SEND, 1);
    uint32_t other = (my_ip & 0xFFFFFF00u) | ((my_ip & 0xFF) == 99 ? 98 : 99);
    fresh(); v = check_in(udp_pkt(in.rq.data, other, 7780, my_ip, uport));
    check(s == 0 && is(v, NET_FW_ALLOW, 0, NET_FW_WHY_TRACKED),
          "in: after a broadcast to port 7780, a LAN machine's answer from 7780 is tracked");
    fresh(); v = check_in(udp_pkt(in.rq.data, NET_IP(8, 8, 8, 8), 7780, my_ip, uport));
    check(is(v, NET_FW_DROP, 0, NET_FW_WHY_POLICY), "in: ... one from off the LAN is not");

    /* Out: what programs here start. */
    v = check_out(17, router, 9, uport, -1);
    check(is(v, NET_FW_DROP, 5, NET_FW_WHY_RULE), "out: UDP to the router's port 9 is dropped by rule 5");
    v = check_out(6, router, 9, 0, -1);
    check(is(v, NET_FW_REJECT, 6, NET_FW_WHY_RULE), "out: TCP to the router's port 9 is rejected by rule 6");
    v = check_out(6, router, 80, 0, -1);
    check(is(v, NET_FW_ALLOW, 0, NET_FW_WHY_POLICY), "out: TCP to its port 80: no rule, allowed");
    v = check_out(17, NET_IP(127, 0, 0, 1), 9, uport, -1);
    check(is(v, NET_FW_ALLOW, 0, NET_FW_WHY_LOCAL), "out: to 127.0.0.1 never meets the rules");
    v = check_out(17, router, 7777, uport, -1);
    check(is(v, NET_FW_ALLOW, 0, NET_FW_WHY_TRACKED), "out: more to the router's 7777 is tracked");

    /* Real calls. */
    fresh();
    in.rq.handle = us;
    in.rq.ip = router;
    in.rq.port = 9;
    in.rq.data[0] = 'x';
    s = call(NET_UDP_SEND, 1);
    check(s == RAT_EPERM, "a datagram to the router's port 9 is refused: RAT_EPERM");
    fresh();
    in.rq.ip = router;
    in.rq.port = 9;
    in.rq.timeout_ms = 3000;
    uint64_t t0 = (uint64_t)sys_clock();
    c = call(NET_TCP_CONNECT, 0);
    uint64_t ms = ((uint64_t)sys_clock() - t0) / 1000000;
    check(c == RAT_ECONNREFUSED && ms < 500, "a connection to its port 9 is refused at once: RAT_ECONNREFUSED");
    fresh(); in.rq.handle = us; call(NET_UDP_CLOSE, 0);

    fresh();
    int64_t l = call(NET_FW_LOG, 0);
    struct net_fw_event e[2];
    memcpy(e, out.rp.data, sizeof e);
    check(l == 0 && out.rp.len >= 2 && e[0].dir == NET_FW_OUT && e[0].proto == 6 && e[0].rule == 6 &&
          e[0].action == NET_FW_REJECT && e[1].proto == 17 && e[1].rule == 5 && e[1].rport == 9 &&
          e[1].ip == router, "NET_FW_LOG: the two, the newest first");
    static struct net_fw_rule rules[NET_FW_RULES_MAX];
    st = status(rules);
    check(st.rules == 7 && rules[4].packets == 1 && rules[4].bytes == 1 && rules[5].packets == 1 &&
          rules[0].packets == 0 && st.flows >= 1 && st.blocked >= 2, "NET_FW_STATUS: the rules' counters");

    /* A broken file changes nothing. */
    write_conf("enabled yes\nallow in tcp port 99999\n");
    fresh();
    check(call(NET_FW_RELOAD, 0) == RAT_EINVAL && status(0).rules == 7,
          "a broken file: RAT_EINVAL, the rules in use stay");
    write_conf("enabled no\n");
    fresh();
    call(NET_FW_RELOAD, 0);
    fresh(); v = check_in(tcp_pkt(in.rq.data, router, 40000, my_ip, 7999, 0x02));
    check(is(v, NET_FW_ALLOW, 0, NET_FW_WHY_OFF) && status(0).enabled == 0, "enabled no: everything passes");

    test_owners();
    test_fw_command();
    restore_conf();
    check(status(0).rules == st0.rules, "the firewall as it was");
}

int main(void)
{
    test_parser();
    for (int i = 0; i < 40 && net < 0; i++) {
        net = sys_lookup(NET_NAME);
        if (net < 0) sys_sleep(50);
    }
    if (net < 0) {
        rat_printf("fwtest: SKIP netd (no network card)\n");
    } else {
        fresh();
        int64_t r = call(NET_INFO, 0);
        my_ip = out.rp.ip;
        router = out.rp.router;
        if (r != 0 || !my_ip || !router)
            rat_printf("fwtest: SKIP netd (no address)\n");
        else
            test_netd();
    }
    if (failures) rat_printf("fwtest: FAIL (%d failures)\n", failures);
    else rat_printf("fwtest: all passed\n");
    return failures ? 1 : 0;
}
