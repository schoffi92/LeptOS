/*
 * netd - the network server: our own TCP/IP stack, in one process.
 *
 * It is eth0's one client (see <rat/nic.h>): every frame from the card comes
 * here, and every frame to the card goes from here. Programs talk to it by
 * calls (<rat/net.h>), as "net". Without a card it still runs, for programs
 * on this computer that talk to each other (127.x.x.x).
 *
 * One loop does everything, one thing at a time, so no locks are needed:
 *
 *   a NIC_MSG_RX notice  -> fetch the frames, pass each up: ARP or IPv4
 *   a call from a program -> answer it, now or later (a ping is answered
 *                            when its echo reply comes, a name when the DNS
 *                            server answers, or either when time runs out)
 *   a timer               -> ARP, DHCP, DNS and TCP resends, ping and
 *                            receive timeouts, renewing the DHCP lease
 *   a process ended       -> close the TCP connections it left open
 *
 * The loop waits in accept with a timeout: as long as the nearest timer
 * allows, or forever when nothing is pending.
 *
 * The address, netmask, router and DNS server come from DHCP: we have no
 * address until a DHCP server has lent us one (dhcp.c).
 *
 * Needs root: raw frames are root-only.
 */

#include <rat/nic.h>
#include <rat/net.h>
#include "netd.h"
#include "fs.h"
#include "netconf.h"
#include "rat.h"

struct netif nif;
uint64_t caller_pid;
uint32_t caller_uid;
uint32_t dns_override;
char host_name[HOSTNAME_LEN + 1] = HOSTNAME_DEFAULT;
static int net_mode = NET_MODE_DHCP;
struct net_counters stats;
const uint8_t mac_broadcast[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
static int64_t eth = -1;                /* the card's driver; -1: no card, only 127.x.x.x */

/* What a program hears that wants out while we have no address: "later", as
   DHCP may bring one; without a card there is no later ("network down"). */
int64_t no_address(void) { return eth < 0 ? RAT_ENOENT : RAT_EAGAIN; }

static struct nic_request nrq;
static struct nic_reply nrp;
#define NIC_HDR(type) __builtin_offsetof(type, frame)

uint64_t now_ms(void) { return (uint64_t)sys_clock() / 1000000; }

/* Numbers nobody should guess: DHCP transaction and DNS query ids. Not
   cryptographic -- the clock stirred with xorshift. */
/* TCP initial sequence numbers, DNS query ids, DHCP transaction ids: if an
   attacker could guess them, they could forge answers ("DNS spoofing") or
   slip segments into a connection. So they come from the kernel's
   cryptographic generator, not from the clock. */
uint32_t random32(void)
{
    static uint32_t buf[64];            /* one system call per 64 numbers */
    static int left;
    if (!left) {
        sys_getrandom(buf, sizeof buf);
        left = 64;
    }
    return buf[--left];
}

static int64_t nic_call(uint32_t op, uint32_t len)
{
    if (eth < 0)
        return RAT_ENOENT;
    nrq.op = op;
    nrq.len = len;
    int64_t r = sys_call((uint64_t)eth, &nrq, NIC_HDR(struct nic_request) + len, &nrp, sizeof nrp);
    return r < 0 ? r : nrp.status;
}

void eth_send(const uint8_t dst[6], uint16_t type, const uint8_t *payload, uint32_t len)
{
    if (len > NIC_FRAME_MAX - ETH_HDR)
        return;
    memcpy(nrq.frame, dst, 6);
    memcpy(nrq.frame + 6, nif.mac, 6);
    put16(nrq.frame + 12, type);
    memcpy(nrq.frame + ETH_HDR, payload, len);
    stats.frames_out++;
    nic_call(NIC_SEND, ETH_HDR + len);
}

/* The frames that came in: by EtherType to ARP or IPv4. Each is copied out
   first: answering it (an ARP reply, an echo reply) calls eth0 again, and
   that reuses nrp. */
static void drain(void)
{
    static uint8_t in[NIC_FRAME_MAX];
    while (nic_call(NIC_RECV, 0) == 0 && nrp.len) {
        uint32_t n = nrp.len;
        if (n < ETH_HDR) continue;
        stats.frames_in++;
        memcpy(in, nrp.frame, n);
        uint16_t type = get16(in + 12);
        if (type == ETH_ARP)
            arp_input(in + ETH_HDR, n - ETH_HDR);
        else if (type == ETH_IPV4)
            ip_input(in + ETH_HDR, n - ETH_HDR);
    }
}

/* ---- timers ---------------------------------------------------------------- */
static uint64_t next_timer;             /* 0: none */

void want_timer(uint64_t at)
{
    if (!next_timer || at < next_timer)
        next_timer = at;
}

/* ---- pings: calls answered later --------------------------------------------- */
#define PINGS 8
static struct ping {
    int64_t client;                     /* waiting for the answer; -1 = free slot */
    uint32_t ip;
    uint16_t id, seq;
    uint64_t sent_ns, deadline_ms;
} pings[PINGS];
static uint16_t next_ping_id = 1;

static struct net_reply rp;

void reply_resolved(int64_t client, int64_t status, uint32_t ip)
{
    memset(&rp, 0, sizeof rp);
    rp.status = status;
    rp.ip = ip;
    sys_reply((uint64_t)client, &rp, sizeof rp);
}

void ping_answered(uint32_t from, uint16_t id, uint16_t seq, uint8_t ttl)
{
    for (int i = 0; i < PINGS; i++) {
        struct ping *p = &pings[i];
        if (p->client >= 0 && p->id == id && p->seq == seq && p->ip == from) {
            memset(&rp, 0, sizeof rp);
            rp.rtt_ns = (uint64_t)sys_clock() - p->sent_ns;
            rp.from = from;
            rp.ttl = ttl;
            sys_reply((uint64_t)p->client, &rp, sizeof rp);
            p->client = -1;
        }
    }
}

/* A router on the way says our echo request died there ("time exceeded"),
   or could not be delivered ("unreachable"): that is the answer too. */
void ping_error(uint32_t from, uint32_t target, uint16_t id, uint16_t seq, uint8_t type,
                uint8_t code, uint8_t ttl)
{
    for (int i = 0; i < PINGS; i++) {
        struct ping *p = &pings[i];
        if (p->client >= 0 && p->id == id && p->seq == seq && p->ip == target) {
            memset(&rp, 0, sizeof rp);
            rp.rtt_ns = (uint64_t)sys_clock() - p->sent_ns;
            rp.from = from;
            rp.ttl = ttl;
            rp.icmp_type = type;
            rp.icmp_code = code;
            sys_reply((uint64_t)p->client, &rp, sizeof rp);
            p->client = -1;
        }
    }
}

static void ping_start(int64_t client, const struct net_request *rq)
{
    int slot = -1;
    for (int i = 0; i < PINGS && slot < 0; i++)
        if (pings[i].client < 0) slot = i;
    memset(&rp, 0, sizeof rp);
    int no_addr = !nif.ip && !ip_is_local(rq->ip);
    if (slot < 0 || rq->size > NET_PING_MAX || !rq->ip || no_addr) {
        rp.status = no_addr ? no_address() : slot < 0 ? RAT_EAGAIN : RAT_EINVAL;
        sys_reply((uint64_t)client, &rp, sizeof rp);
        return;
    }
    int fw = fw_out(IP_ICMP, rq->ip, 0, 0, 8, rq->size, caller_pid, caller_uid);
    if (fw != NET_FW_ALLOW) {
        rp.status = fw_status_error(fw);
        sys_reply((uint64_t)client, &rp, sizeof rp);
        return;
    }
    struct ping *p = &pings[slot];
    p->client = client;
    p->ip = rq->ip;
    p->id = next_ping_id++;
    p->seq = rq->seq;
    p->sent_ns = (uint64_t)sys_clock();
    p->deadline_ms = now_ms() + (rq->timeout_ms ? rq->timeout_ms : 1000);
    want_timer(p->deadline_ms);
    if (icmp_echo(p->ip, p->id, p->seq, rq->size, rq->ttl) < 0) {
        rp.status = RAT_EINVAL;
        sys_reply((uint64_t)client, &rp, sizeof rp);
        p->client = -1;
    }
}

int ping_waiting(uint32_t ip, uint16_t id)
{
    for (int i = 0; i < PINGS; i++)
        if (pings[i].client >= 0 && pings[i].ip == ip && pings[i].id == id) return 1;
    return 0;
}

static void tick(void)
{
    next_timer = 0;
    arp_tick();
    dhcp_tick();
    dns_tick();
    tcp_tick();
    udp_tick();
    uint64_t now = now_ms();
    for (int i = 0; i < PINGS; i++) {
        struct ping *p = &pings[i];
        if (p->client < 0) continue;
        if (now >= p->deadline_ms) {
            memset(&rp, 0, sizeof rp);
            rp.status = RAT_ETIMEOUT;
            sys_reply((uint64_t)p->client, &rp, sizeof rp);
            p->client = -1;
        } else {
            want_timer(p->deadline_ms);
        }
    }
}

/* ---- poll: calls answered when a socket is ready ----------------------------- */
#define POLLERS 64
static struct poller {
    int64_t client;                     /* -1: free */
    uint64_t pid;
    uint32_t count;
    uint64_t deadline;                  /* 0: none */
    struct net_poll e[NET_POLL_MAX];
} pollers[POLLERS];

static union {
    struct net_reply r;
    uint8_t bytes[sizeof(struct net_reply) + NET_POLL_MAX * sizeof(struct net_poll)];
} pout;

/* Fill in revents; how many are ready. */
static int poll_eval(uint64_t pid, struct net_poll *e, uint32_t n)
{
    int ready = 0;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t kind = e[i].handle >> 24;
        int r = kind == HANDLE_TCP ? tcp_poll(pid, e[i].handle, e[i].events)
              : kind == HANDLE_UDP ? udp_poll(pid, e[i].handle, e[i].events)
              : NET_POLLNVAL;
        e[i].revents = (uint16_t)r;
        if (r) ready++;
    }
    return ready;
}

static void poll_reply(int64_t client, int ready, const struct net_poll *e, uint32_t n)
{
    memset(&pout.r, 0, sizeof pout.r);
    pout.r.status = ready;
    pout.r.len = n;
    memcpy(pout.r.data, e, n * sizeof *e);
    sys_reply((uint64_t)client, &pout, sizeof pout.r + n * sizeof *e);
}

static void poll_start(int64_t client, struct net_request *rq, uint64_t len)
{
    uint32_t n = rq->size;
    struct net_poll *e = (struct net_poll *)rq->data;
    if (n > NET_POLL_MAX || len < sizeof *rq + n * sizeof *e) {
        poll_reply(client, RAT_EINVAL, e, 0);
        return;
    }
    int ready = poll_eval(caller_pid, e, n);
    if (ready || (rq->flags & NET_NOWAIT)) {
        poll_reply(client, ready, e, n);
        return;
    }
    struct poller *p = 0;
    for (int i = 0; i < POLLERS && !p; i++)
        if (pollers[i].client < 0) p = &pollers[i];
    if (!p) {                           /* the C library asks again a little later */
        poll_reply(client, RAT_EFULL, e, 0);
        return;
    }
    p->client = client;
    p->pid = caller_pid;
    p->count = n;
    memcpy(p->e, e, n * sizeof *e);
    p->deadline = rq->timeout_ms ? now_ms() + rq->timeout_ms : 0;
    if (p->deadline) want_timer(p->deadline);
    sys_watch(caller_pid);
}

/* After anything happened: answer the polls that have become ready or
   timed out. (Simpler than each socket telling its pollers.) */
static void poll_check(void)
{
    uint64_t now = now_ms();
    for (int i = 0; i < POLLERS; i++) {
        struct poller *p = &pollers[i];
        if (p->client < 0) continue;
        int ready = poll_eval(p->pid, p->e, p->count);
        if (ready || (p->deadline && now >= p->deadline)) {
            poll_reply(p->client, ready, p->e, p->count);
            p->client = -1;
        } else if (p->deadline) {
            want_timer(p->deadline);
        }
    }
}

/* ---- diagnosis: netstat, arp -------------------------------------------------- */
static union {
    struct net_reply r;
    uint8_t bytes[sizeof(struct net_reply) + sizeof(struct net_counters) +
                  NET_STAT_SOCKS_MAX * sizeof(struct net_sock_info)];
} sout;

static void stat_reply(int64_t client, uint32_t op)
{
    memset(&sout.r, 0, sizeof sout.r);
    uint32_t bytes;
    if (op == NET_STAT) {
        memcpy(sout.r.data, &stats, sizeof stats);
        struct net_sock_info *s = (struct net_sock_info *)(sout.r.data + sizeof stats);
        uint32_t n = tcp_list(s, NET_STAT_SOCKS_MAX);
        n += udp_list(s + n, NET_STAT_SOCKS_MAX - n);
        sout.r.len = n;
        bytes = sizeof stats + n * sizeof *s;
    } else {
        struct net_arp_entry *a = (struct net_arp_entry *)sout.r.data;
        sout.r.len = arp_list(a, NET_ARP_MAX);
        bytes = sout.r.len * sizeof *a;
    }
    sys_reply((uint64_t)client, &sout, sizeof sout.r + bytes);
}

/* ---- /etc/network ---------------------------------------------------------- */

/* NET_HOSTNAME: the name again; the DHCP server hears it. */
static int64_t rename_host(void)
{
    hostname_read(host_name);
    dhcp_renew();
    return 0;
}

/* Read and check the settings. 0 (no file: DHCP), or RAT_EINVAL, said in
   the log. */
static int64_t read_config(struct netconf *c)
{
    static char text[2048];
    struct fs_stat st;
    hostname_read(host_name);
    memset(c, 0, sizeof *c);
    int64_t h = fs_open(NETCONF_PATH, FS_READ_ACCESS, 0, &st);
    if (h < 0)
        return 0;                       /* none: DHCP, as always */
    int64_t n = fs_read((uint32_t)h, 0, text, sizeof text - 1);
    fs_close((uint32_t)h);
    text[n > 0 ? n : 0] = '\0';
    const char *why = "";
    int line;
    if (n < 0 || netconf_parse(text, c, &why, &line) < 0) {
        if (line)
            rat_printf("netd: " NETCONF_PATH ", line %d: %s\n", line, why);
        else
            rat_printf("netd: " NETCONF_PATH ": %s\n", n < 0 ? "cannot read it" : why);
        return RAT_EINVAL;
    }
    return 0;
}

static void use_config(const struct netconf *c)
{
    dhcp_stop();
    net_mode = c->mode == NETCONF_STATIC ? NET_MODE_STATIC : NET_MODE_DHCP;
    dns_override = c->dns;
    nif.lease_s = 0;
    if (eth < 0)
        return;                         /* no card to give an address to */
    if (net_mode == NET_MODE_STATIC) {
        nif.ip = c->ip;
        nif.netmask = c->netmask;
        nif.router = c->router;
        nif.dns = c->dns;
        char a[16], r[16], d[16];
        netconf_ip_text(c->ip, a);
        netconf_ip_text(c->router, r);
        netconf_ip_text(c->dns, d);
        rat_printf("netd: fixed address %s/%d, router %s, DNS %s\n", a,
                   netconf_prefix(c->netmask), c->router ? r : "none", c->dns ? d : "none");
    } else {
        nif.ip = nif.netmask = nif.router = nif.dns = 0;
        rat_printf("netd: asking DHCP for an address\n");
        dhcp_start();
    }
}

/* NET_RELOAD: the settings again, used now. A bad file changes nothing. */
static int64_t reload(void)
{
    struct netconf c;
    int64_t r = read_config(&c);
    if (r == 0)
        use_config(&c);
    return r;
}

/* ---- calls ----------------------------------------------------------------- */
static void serve(int64_t client, struct net_request *rq, uint64_t len)
{
    memset(&rp, 0, sizeof rp);
    if (len < sizeof(uint32_t)) {
        rp.status = RAT_EINVAL;
    } else if (rq->op == NET_INFO) {
        if (nic_call(NIC_INFO, 0) == 0)
            nif.link_up = nrp.link_up;
        memcpy(rp.mac, nif.mac, 6);
        rp.link_up = (uint8_t)nif.link_up;
        rp.ip = nif.ip;
        rp.netmask = nif.netmask;
        rp.router = nif.router;
        rp.dns = nif.dns;
        rp.lease_s = nif.lease_s;
        rp.mode = (uint8_t)net_mode;
    } else if (rq->op == NET_RELOAD) {
        rp.status = caller_uid ? RAT_EPERM : reload();
    } else if (rq->op == NET_HOSTNAME) {
        rp.status = caller_uid ? RAT_EPERM : rename_host();
    } else if (rq->op == NET_PING && len >= sizeof *rq) {
        ping_start(client, rq);
        return;                         /* answered when the echo reply comes */
    } else if (rq->op == NET_RESOLVE && len >= sizeof *rq) {
        rq->name[NET_HOST_MAX - 1] = '\0';
        dns_resolve(client, rq->name);
        return;                         /* answered when the DNS server does */
    } else if (((rq->op >= NET_TCP_CONNECT && rq->op <= NET_TCP_CLOSE) ||
                (rq->op >= NET_TCP_SHUTDOWN && rq->op <= NET_TCP_ACCEPT) ||
                rq->op == NET_TCP_BIND) && len >= sizeof *rq) {
        tcp_call(client, rq, len);      /* answered now or later, by tcp.c */
        return;
    } else if (rq->op >= NET_UDP_OPEN && rq->op <= NET_UDP_CLOSE && len >= sizeof *rq) {
        udp_call(client, rq, len);
        return;
    } else if (rq->op == NET_POLL && len >= sizeof *rq) {
        poll_start(client, rq, len);
        return;
    } else if (rq->op >= NET_FW_RELOAD && rq->op <= NET_FW_CHECK) {
        fw_call(client, rq, len);
        return;
    } else if (rq->op == NET_STAT || rq->op == NET_ARP) {
        stat_reply(client, rq->op);
        return;
    } else {
        rp.status = RAT_EINVAL;
    }
    sys_reply((uint64_t)client, &rp, sizeof rp);
}

/* The kernel: a signal's handler wants to run in thread `tid`, whose call
   may wait here. Answer it (RAT_EINTR), so it can. Not a DNS question: it
   is over in seconds, and few programs ask a second time. */
static void cancel(uint64_t tid)
{
    int64_t client = (int64_t)(RAT_REPLY_TO_THREAD | tid);
    tcp_cancel(client);
    udp_cancel(client);
    for (int i = 0; i < POLLERS; i++)
        if (pollers[i].client == client) {
            pollers[i].client = -1;
            poll_reply(client, RAT_EINTR, pollers[i].e, 0);
        }
    for (int i = 0; i < PINGS; i++)
        if (pings[i].client == client) {
            pings[i].client = -1;
            memset(&rp, 0, sizeof rp);
            rp.status = RAT_EINTR;
            sys_reply((uint64_t)client, &rp, sizeof rp);
        }
}

/* The next call: its process, thread and user. RAT_EMSG: a message instead.
   timeout_ms 0: wait for ever. */
static int64_t accept_call(void *buffer, size_t size, uint64_t *len, uint64_t *tid, uint32_t *uid,
                           uint64_t timeout_ms)
{
    struct rat_accept a = { .buffer = (uint64_t)buffer, .buffer_len = size,
                            .flags = RAT_ACCEPT_MESSAGES | RAT_ACCEPT_TID, .timeout_ms = timeout_ms };
    int64_t pid = syscall2(SYS_ACCEPT, (uint64_t)&a, 0);
    *len = a.request_len;
    *tid = a.client_tid;
    *uid = a.client_uid;
    return pid;
}

int main(int argc, char **argv)
{
    if (argc >= 3 && !strcmp(argv[1], "--drop")) {      /* testing: a lossy line */
        for (const char *p = argv[2]; *p >= '0' && *p <= '9'; p++)
            tcp_drop_every = tcp_drop_every * 10 + (uint32_t)(*p - '0');
        rat_printf("netd: losing every %u. TCP segment (--drop)\n", tcp_drop_every);
    }
    for (int i = 0; i < 40 && eth < 0; i++) {   /* the driver starts before us */
        eth = sys_lookup(NIC_NAME);
        if (eth < 0) sys_sleep(50);
    }
    if (eth < 0) {                      /* programs still talk to each other by 127.0.0.1 */
        print("netd: no network card (" NIC_NAME "): only this computer itself, 127.0.0.1\n");
    } else {
        if (nic_call(NIC_INFO, 0) < 0 || nic_call(NIC_SUBSCRIBE, 0) < 0) {
            print("netd: eth0 refused us (netd must run as root)\n");
            return 1;
        }
        memcpy(nif.mac, nrp.mac, 6);
        nif.link_up = nrp.link_up;
    }
    for (int i = 0; i < PINGS; i++)
        pings[i].client = -1;
    for (int i = 0; i < POLLERS; i++)
        pollers[i].client = -1;
    if (sys_register(NET_NAME) < 0) {
        print("netd: cannot register as " NET_NAME "\n");
        return 1;
    }
    if (eth >= 0)
        rat_printf("netd: eth0 %02x:%02x:%02x:%02x:%02x:%02x\n",
                   nif.mac[0], nif.mac[1], nif.mac[2], nif.mac[3], nif.mac[4], nif.mac[5]);
    fw_load();                          /* before the first packet is let in */
    drain();                            /* frames that came before we subscribed */
    struct netconf c;
    if (read_config(&c) < 0)
        memset(&c, 0, sizeof c);        /* a bad file: DHCP, as if there were none */
    use_config(&c);

    static union {                      /* a request, with room for its data */
        struct net_request rq;
        uint8_t bytes[sizeof(struct net_request) + NET_DATA_MAX];
    } in;
    struct net_request *rq = &in.rq;
    for (;;) {
        ip_loopback_drain();            /* what we sent ourselves */
        poll_check();
        uint64_t wait = 0;              /* forever, unless a timer is due */
        if (next_timer) {
            uint64_t now = now_ms();
            wait = next_timer > now ? next_timer - now : 1;
        }
        uint64_t len;
        uint32_t uid;
        uint64_t tid;
        memset(rq, 0, sizeof *rq);
        int64_t from = accept_call(&in, sizeof in, &len, &tid, &uid, wait);
        if (from == RAT_EMSG) {
            struct rat_message m;
            int64_t sender = sys_receive(&m);
            if (eth >= 0 && sender == eth && m.type == NIC_MSG_RX) {
                drain();
            } else if (sender == RAT_KERNEL_PID && m.type == RAT_MSG_EXITED) {
                uint64_t pid;
                memcpy(&pid, m.data, sizeof pid);
                tcp_owner_gone(pid);
                udp_owner_gone(pid);
                for (int i = 0; i < POLLERS; i++)
                    if (pollers[i].client >= 0 && pollers[i].pid == pid) pollers[i].client = -1;
            } else if (sender == RAT_KERNEL_PID && m.type == RAT_MSG_CANCEL) {
                uint64_t tid;
                memcpy(&tid, m.data, sizeof tid);
                cancel(tid);
            }
        } else if (from >= 0) {
            if (len > sizeof in) {      /* cut short: more than NET_DATA_MAX */
                memset(&rp, 0, sizeof rp);
                rp.status = RAT_EINVAL;
                sys_reply(RAT_REPLY_TO_THREAD | tid, &rp, sizeof rp);
            } else {
                caller_pid = (uint64_t)from;
                caller_uid = uid;
                serve((int64_t)(RAT_REPLY_TO_THREAD | tid), rq, len);
            }
        }
        if (next_timer && now_ms() >= next_timer)
            tick();
    }
}
