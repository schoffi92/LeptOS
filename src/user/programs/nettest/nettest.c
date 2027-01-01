/*
 * nettest - a boot self-test for the network card driver (<rat/nic.h>).
 *
 * It asks "who has 10.0.2.2?" -- an ARP request, broadcast to every machine
 * on the cable -- and waits for the answer. Under VirtualBox's NAT, 10.0.2.2
 * is the virtual router, and it answers with its MAC address. Getting that
 * answer means a frame went out through the transmit ring, and one came back
 * through the receive ring and its interrupt.
 *
 * ARP (RFC 826) is how a machine on Ethernet finds the hardware address that
 * belongs to an IP address: the request is broadcast, and only the owner of
 * the IP address replies, to the asker alone. Here we write the frame by
 * hand; later netd does it for every IP packet.
 *
 * `nettest ping` instead goes through netd (<rat/net.h>): it waits for DHCP
 * to give netd an address, pings the router it was told about (ARP, IPv4,
 * ICMP), and looks up a name (UDP, DNS). The lookup needs the internet;
 * without it the test says SKIP for that part.
 *
 * `nettest tcp` opens a TCP connection to example.com, port 80, sends an
 * HTTP request and reads the answer to its end (SKIP without internet).
 * `nettest get <ip> <port> <path>` downloads by HTTP and prints the size,
 * an FNV-1a hash and the speed: for checking against a known file.
 * `nettest put <ip> <port> <size>` sends "<size>\n" and then size bytes of
 * a fixed pattern, and prints the line the server answers (a test server
 * that hashes what it got): the sending side.
 *
 * Without a network card (the VM has none) it says SKIP and passes.
 * Run with `wait` from launch.list, so its PASS/FAIL lands in the kernel log.
 */

#include <rat/nic.h>
#include <rat/net.h>
#include "rat.h"

static const uint8_t my_ip[4]     = { 10, 0, 2, 15 };   /* VirtualBox NAT's usual guest address */
static const uint8_t router_ip[4] = { 10, 0, 2, 2 };

static struct nic_request rq;
static struct nic_reply rp;
static int64_t nic;

#define HDR(type) __builtin_offsetof(type, frame)

static int64_t call(uint32_t op, uint32_t len)
{
    rq.op = op;
    rq.len = len;
    int64_t r = sys_call((uint64_t)nic, &rq, HDR(struct nic_request) + len, &rp, sizeof rp);
    return r < 0 ? r : rp.status;
}

static void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }  /* big-endian */
static uint16_t get16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }

/* An ARP request for router_ip: 14 bytes of Ethernet header, 28 of ARP. */
static uint32_t build_arp(uint8_t *f, const uint8_t *mac)
{
    memset(f, 0, 42);
    memset(f, 0xFF, 6);                 /* to: everyone (broadcast) */
    memcpy(f + 6, mac, 6);              /* from: us */
    put16(f + 12, 0x0806);              /* EtherType: ARP */
    uint8_t *a = f + 14;
    put16(a + 0, 1);                    /* hardware: Ethernet */
    put16(a + 2, 0x0800);               /* protocol: IPv4 */
    a[4] = 6;                           /* hardware address length */
    a[5] = 4;                           /* protocol address length */
    put16(a + 6, 1);                    /* operation: request */
    memcpy(a + 8, mac, 6);              /* sender MAC, sender IP */
    memcpy(a + 14, my_ip, 4);
    memcpy(a + 24, router_ip, 4);       /* target MAC (unknown: 0), target IP */
    return 42;                          /* the card pads it to 60 */
}

/* Is this frame the router's ARP reply? */
static int is_reply(const uint8_t *f, uint32_t len)
{
    return len >= 42 && get16(f + 12) == 0x0806 && get16(f + 14 + 6) == 2 &&
           !memcmp(f + 14 + 14, router_ip, 4);
}

/* Through netd: an echo request to the router, and its reply. */
static int ping_test(void)
{
    int64_t net = -1;
    if (sys_lookup(NIC_NAME) < 0) {     /* no card: no netd to wait for */
        print("nettest: SKIP ping: no network card\n");
        return 0;
    }
    for (int i = 0; i < 40 && net < 0; i++) {
        net = sys_lookup(NET_NAME);
        if (net < 0) sys_sleep(50);
    }
    if (net < 0) {
        print("nettest: SKIP ping: no netd (no network card)\n");
        return 0;
    }
    struct net_request q = { .op = NET_INFO };
    struct net_reply a;
    for (int i = 0; i < 100; i++) {                 /* DHCP: give it 10 seconds */
        if (sys_call((uint64_t)net, &q, sizeof q, &a, sizeof a) >= 0 && a.ip) break;
        sys_sleep(100);
    }
    if (!a.ip) {
        print("nettest: FAIL DHCP: netd got no address\n");
        return 1;
    }
    uint32_t router = a.router;
    rat_printf("nettest: PASS DHCP %u.%u.%u.%u, router %u.%u.%u.%u, DNS %u.%u.%u.%u\n",
               a.ip >> 24, a.ip >> 16 & 255, a.ip >> 8 & 255, a.ip & 255,
               router >> 24, router >> 16 & 255, router >> 8 & 255, router & 255,
               a.dns >> 24, a.dns >> 16 & 255, a.dns >> 8 & 255, a.dns & 255);

    q = (struct net_request){ .op = NET_RESOLVE, .name = "example.com" };
    int64_t r = sys_call((uint64_t)net, &q, sizeof q, &a, sizeof a);
    if (r >= 0 && a.status == 0)
        rat_printf("nettest: PASS DNS example.com is %u.%u.%u.%u\n",
                   a.ip >> 24, a.ip >> 16 & 255, a.ip >> 8 & 255, a.ip & 255);
    else if (r >= 0 && (a.status == RAT_ETIMEOUT || a.status == RAT_EIO))
        print("nettest: SKIP DNS: no answer (no internet?)\n");
    else {
        rat_printf("nettest: FAIL DNS example.com (%ld)\n", (long)(r < 0 ? r : a.status));
        return 1;
    }

    q = (struct net_request){ .op = NET_PING, .ip = router, .size = 56, .timeout_ms = 2000, .seq = 1 };
    for (int attempt = 1; attempt <= 3; attempt++) {
        int64_t r = sys_call((uint64_t)net, &q, sizeof q, &a, sizeof a);
        if (r >= 0 && a.status == 0) {
            rat_printf("nettest: PASS ping the router through netd: %lu us, ttl %u (try %d)\n",
                       (unsigned long)(a.rtt_ns / 1000), a.ttl, attempt);
            return 0;
        }
        q.seq++;
    }
    print("nettest: FAIL ping the router through netd: no answer\n");
    return 1;
}

/* ---- TCP through netd ---------------------------------------------------- */

static int64_t net_srv = -1;
static union {
    struct net_request q;
    uint8_t bytes[sizeof(struct net_request) + NET_DATA_MAX];
} tq;
static union {
    struct net_reply a;
    uint8_t bytes[sizeof(struct net_reply) + NET_DATA_MAX];
} ta;

static int64_t tcall(uint32_t extra)
{
    int64_t r = sys_call((uint64_t)net_srv, &tq, sizeof tq.q + extra, &ta, sizeof ta);
    return r < 0 ? r : ta.a.status;
}

static int64_t tcp_open(uint32_t ip, uint16_t port, uint32_t *h)
{
    memset(&tq.q, 0, sizeof tq.q);
    tq.q.op = NET_TCP_CONNECT;
    tq.q.ip = ip;
    tq.q.port = port;
    int64_t r = tcall(0);
    *h = ta.a.handle;
    return r;
}

static int64_t tcp_write(uint32_t h, const char *text)
{
    size_t n = strlen(text);
    memset(&tq.q, 0, sizeof tq.q);
    tq.q.op = NET_TCP_SEND;
    tq.q.handle = h;
    tq.q.size = (uint32_t)n;
    memcpy(tq.q.data, text, n);
    return tcall((uint32_t)n);
}

/* Up to NET_DATA_MAX bytes into ta.a.data; returns the count, 0 at the end. */
static int64_t tcp_read(uint32_t h, uint32_t timeout_ms)
{
    memset(&tq.q, 0, sizeof tq.q);
    tq.q.op = NET_TCP_RECV;
    tq.q.handle = h;
    tq.q.size = NET_DATA_MAX;
    tq.q.timeout_ms = timeout_ms;
    int64_t r = tcall(0);
    return r < 0 ? r : (int64_t)ta.a.len;
}

static void tcp_close(uint32_t h)
{
    memset(&tq.q, 0, sizeof tq.q);
    tq.q.op = NET_TCP_CLOSE;
    tq.q.handle = h;
    tcall(0);
}

static int find_net(void)
{
    if (sys_lookup(NIC_NAME) < 0) return 0;
    for (int i = 0; i < 40 && net_srv < 0; i++) {
        net_srv = sys_lookup(NET_NAME);
        if (net_srv < 0) sys_sleep(50);
    }
    if (net_srv < 0) return 0;
    for (int i = 0; i < 100; i++) {             /* wait for DHCP */
        memset(&tq.q, 0, sizeof tq.q);
        tq.q.op = NET_INFO;
        if (tcall(0) == 0 && ta.a.ip) return 1;
        sys_sleep(100);
    }
    return 0;
}

/* GET `path` from ip:port. *bytes counts the whole answer; the body (after
   the blank line that ends the headers) is hashed and counted in *body. */
static int64_t http_get(uint32_t ip, uint16_t port, const char *host, const char *path,
                        uint64_t *bytes, uint64_t *body, uint32_t *hash, char *first,
                        size_t first_cap)
{
    uint32_t last4 = 0;
    int in_body = 0;
    *body = 0;
    uint32_t h;
    int64_t r = tcp_open(ip, port, &h);
    if (r < 0) return r;
    char req[300];
    rat_snprintf(req, sizeof req, "GET %s HTTP/1.0\r\nHost: %s\r\nUser-Agent: nettest\r\n"
                 "Connection: close\r\n\r\n", path, host);
    r = tcp_write(h, req);
    if (r < 0) { tcp_close(h); return r; }
    *bytes = 0;
    *hash = 2166136261u;                        /* FNV-1a */
    first[0] = 0;
    for (;;) {
        r = tcp_read(h, 15000);
        if (r <= 0) break;
        if (!*bytes) {                          /* the status line */
            size_t i = 0;
            while (i + 1 < first_cap && i < (size_t)r && ta.a.data[i] != '\r' && ta.a.data[i] != '\n') {
                first[i] = (char)ta.a.data[i];
                i++;
            }
            first[i] = 0;
        }
        for (int64_t i = 0; i < r; i++) {
            if (!in_body) {
                last4 = last4 << 8 | ta.a.data[i];
                in_body = last4 == 0x0D0A0D0A;  /* the blank line: CR LF CR LF */
                continue;
            }
            *hash ^= ta.a.data[i];
            *hash *= 16777619u;
            (*body)++;
        }
        *bytes += (uint64_t)r;
    }
    tcp_close(h);
    return r;
}

static int tcp_test(void)
{
    if (!find_net()) {
        print("nettest: SKIP tcp: no network\n");
        return 0;
    }
    memset(&tq.q, 0, sizeof tq.q);
    tq.q.op = NET_RESOLVE;
    memcpy(tq.q.name, "example.com", 12);
    if (tcall(0) < 0) {
        print("nettest: SKIP tcp: example.com not found (no internet?)\n");
        return 0;
    }
    uint32_t ip = ta.a.ip;
    uint64_t bytes, body;
    uint32_t hash;
    char first[64];
    uint64_t t0 = (uint64_t)sys_clock();
    int64_t r = http_get(ip, 80, "example.com", "/", &bytes, &body, &hash, first, sizeof first);
    uint64_t ms = ((uint64_t)sys_clock() - t0) / 1000000;
    if (r == 0 && bytes && !memcmp(first, "HTTP/1.", 7)) {
        rat_printf("nettest: PASS tcp example.com:80: \"%s\", %lu bytes in %lu ms\n",
                   first, (unsigned long)bytes, (unsigned long)ms);
        return 0;
    }
    if (r == RAT_ETIMEOUT && !bytes) {
        print("nettest: SKIP tcp: example.com did not answer\n");
        return 0;
    }
    rat_printf("nettest: FAIL tcp example.com:80 (%ld, %lu bytes, \"%s\")\n",
               (long)r, (unsigned long)bytes, first);
    return 1;
}

static int parse_ip4(const char *s, uint32_t *out)
{
    uint32_t ip = 0;
    for (int part = 0; part < 4; part++) {
        uint32_t v = 0;
        if (*s < '0' || *s > '9') return 0;
        while (*s >= '0' && *s <= '9') v = v * 10 + (uint32_t)(*s++ - '0');
        if (v > 255) return 0;
        ip = ip << 8 | v;
        if (part < 3 && *s++ != '.') return 0;
    }
    *out = ip;
    return !*s;
}

static int get_test(const char *ips, const char *ports, const char *path)
{
    uint32_t ip;
    uint16_t port = 0;
    for (const char *p = ports; *p >= '0' && *p <= '9'; p++) port = (uint16_t)(port * 10 + (*p - '0'));
    if (!parse_ip4(ips, &ip) || !port || !find_net()) {
        print("nettest: get: bad address, or no network\n");
        return 1;
    }
    uint64_t bytes, body;
    uint32_t hash;
    char first[64];
    uint64_t t0 = (uint64_t)sys_clock();
    int64_t r = http_get(ip, port, ips, path, &bytes, &body, &hash, first, sizeof first);
    uint64_t ms = ((uint64_t)sys_clock() - t0) / 1000000;
    rat_printf("nettest: get %s:%s%s -> %ld, \"%s\", body %lu bytes, fnv %08x, %lu ms, %lu KiB/s\n",
               ips, ports, path, (long)r, first, (unsigned long)body, hash, (unsigned long)ms,
               (unsigned long)(ms ? body * 1000 / 1024 / ms : 0));
    return r == 0 ? 0 : 1;
}

static int put_test(const char *ips, const char *ports, const char *sizes)
{
    uint32_t ip;
    uint16_t port = 0;
    uint64_t size = 0;
    for (const char *p = ports; *p >= '0' && *p <= '9'; p++) port = (uint16_t)(port * 10 + (*p - '0'));
    for (const char *p = sizes; *p >= '0' && *p <= '9'; p++) size = size * 10 + (uint64_t)(*p - '0');
    if (!parse_ip4(ips, &ip) || !port || !find_net()) {
        print("nettest: put: bad address, or no network\n");
        return 1;
    }
    uint32_t h;
    uint64_t t0 = (uint64_t)sys_clock();
    int64_t r = tcp_open(ip, port, &h);
    if (r < 0) {
        rat_printf("nettest: put: connect %ld\n", (long)r);
        return 1;
    }
    char head[32];
    rat_snprintf(head, sizeof head, "%lu\n", (unsigned long)size);
    r = tcp_write(h, head);
    uint32_t hash = 2166136261u;
    for (uint64_t i = 0; i < size && r >= 0; ) {
        uint32_t n = size - i < NET_DATA_MAX ? (uint32_t)(size - i) : NET_DATA_MAX;
        memset(&tq.q, 0, sizeof tq.q);
        tq.q.op = NET_TCP_SEND;
        tq.q.handle = h;
        tq.q.size = n;
        for (uint32_t k = 0; k < n; k++, i++) {
            uint8_t b = (uint8_t)(i * 7 + (i >> 8));
            tq.q.data[k] = b;
            hash ^= b;
            hash *= 16777619u;
        }
        r = tcall(n);
    }
    char answer[64] = "";
    if (r >= 0) {
        r = tcp_read(h, 30000);
        if (r > 0) {
            uint32_t n = (uint32_t)r < sizeof answer - 1 ? (uint32_t)r : sizeof answer - 1;
            memcpy(answer, ta.a.data, n);
            answer[n] = 0;
            if (n && answer[n - 1] == '\n') answer[n - 1] = 0;
        }
    }
    tcp_close(h);
    uint64_t ms = ((uint64_t)sys_clock() - t0) / 1000000;
    rat_printf("nettest: put %s:%s %lu bytes, fnv %08x -> %ld, server says \"%s\", %lu ms, %lu KiB/s\n",
               ips, ports, (unsigned long)size, hash, (long)r, answer, (unsigned long)ms,
               (unsigned long)(ms ? size * 1000 / 1024 / ms : 0));
    return r > 0 ? 0 : 1;
}

int main(int argc, char **argv)
{
    if (argc >= 2 && !strcmp(argv[1], "ping"))
        return ping_test();
    if (argc >= 2 && !strcmp(argv[1], "tcp"))
        return tcp_test();
    if (argc >= 5 && !strcmp(argv[1], "get"))
        return get_test(argv[2], argv[3], argv[4]);
    if (argc >= 5 && !strcmp(argv[1], "put"))
        return put_test(argv[2], argv[3], argv[4]);
    nic = -1;
    for (int i = 0; i < 20 && nic < 0; i++) {
        nic = sys_lookup(NIC_NAME);
        if (nic < 0) sys_sleep(50);
    }
    if (nic < 0) {
        print("nettest: SKIP no network card\n");
        return 0;
    }
    if (call(NIC_INFO, 0) < 0) {
        print("nettest: FAIL info\n");
        return 1;
    }
    uint8_t mac[6];
    memcpy(mac, rp.mac, 6);
    rat_printf("nettest: MAC %02x:%02x:%02x:%02x:%02x:%02x, link %s %u Mbit/s\n",
               mac[0], mac[1], mac[2], mac[3], mac[4], mac[5],
               rp.link_up ? "up" : "down", rp.speed);
    if (call(NIC_SUBSCRIBE, 0) < 0) {
        print("nettest: FAIL subscribe\n");
        return 1;
    }

    int seen = 0;                       /* frames that were not the answer */
    for (int attempt = 1; attempt <= 3; attempt++) {
        uint32_t n = build_arp(rq.frame, mac);
        int64_t r = call(NIC_SEND, n);
        if (r < 0) {
            rat_printf("nettest: FAIL send (%ld)\n", (long)r);
            return 1;
        }
        uint64_t until = sys_clock() + 1000000000ull;      /* a second per try */
        while ((uint64_t)sys_clock() < until) {
            struct rat_message m;
            int64_t from = sys_receive_timeout(&m, 100);
            if (from != nic || m.type != NIC_MSG_RX)
                continue;
            while (call(NIC_RECV, 0) == 0 && rp.len) {     /* fetch all that came */
                if (is_reply(rp.frame, rp.len)) {
                    const uint8_t *rm = rp.frame + 14 + 8;
                    rat_printf("nettest: PASS 10.0.2.2 is at %02x:%02x:%02x:%02x:%02x:%02x "
                               "(try %d, %d other frames)\n",
                               rm[0], rm[1], rm[2], rm[3], rm[4], rm[5], attempt, seen);
                    return 0;
                }
                seen++;
            }
        }
    }
    rat_printf("nettest: FAIL no ARP reply from 10.0.2.2 (%d other frames)\n", seen);
    return 1;
}
