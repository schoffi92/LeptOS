/*
 * dns.c - host names to addresses (DNS, RFC 1035): a "stub resolver".
 *
 * We do not search the DNS tree ourselves: we ask the DNS server DHCP told
 * us about ("recursion desired"), and it does the work and answers. Over
 * UDP, port 53, one datagram each way:
 *
 *   header    id (ties the answer to the question), flags, and how many
 *             questions, answers, ... follow (12 bytes)
 *   question  the name as labels -- "example.com" is 7 "example" 3 "com" 0 --
 *             then the type (1 = A: an IPv4 address) and class (1 = IN)
 *   answers   name, type, class, time to live, length, data; for type A
 *             the data is the 4-byte address
 *
 * In answers, a name may be a pointer back to a name earlier in the
 * message (two bytes, top bits 11) instead of labels: compression. We
 * never need the names in answers, only to step over them.
 *
 * An answer may first say the name is an alias (CNAME) and then give the
 * alias's address: we take the first type-A answer, whatever its name.
 *
 * Answers are kept for their time to live (at most an hour) in a small
 * cache. A question with no answer is asked again twice, 2 s apart.
 */

#include "netd.h"
#include "rat.h"
#include <rat/net.h>

#define QUERIES     4
#define CACHED      16
#define TRIES       3
#define RETRY_MS    2000

static struct query {
    int64_t client;                     /* -1: free */
    char name[NET_HOST_MAX];
    uint16_t id;
    int tries;
    uint64_t deadline;
} queries[QUERIES] = { { .client = -1 }, { .client = -1 }, { .client = -1 }, { .client = -1 } };

static struct cached {
    char name[NET_HOST_MAX];
    uint32_t ip;
    uint64_t expires;                   /* 0: free */
} cache[CACHED];

/* "1.2.3.4" needs no question. */
static int parse_ip(const char *s, uint32_t *out)
{
    uint32_t ip = 0;
    for (int part = 0; part < 4; part++) {
        if (*s < '0' || *s > '9') return 0;
        uint32_t v = 0;
        while (*s >= '0' && *s <= '9') {
            v = v * 10 + (uint32_t)(*s++ - '0');
            if (v > 255) return 0;
        }
        ip = ip << 8 | v;
        if (part < 3 && *s++ != '.') return 0;
    }
    if (*s) return 0;
    *out = ip;
    return 1;
}

/* Names compare without regard to case: Example.COM is example.com. */
static int same_name(const char *a, const char *b)
{
    for (;; a++, b++) {
        char x = *a >= 'A' && *a <= 'Z' ? (char)(*a + 32) : *a;
        char y = *b >= 'A' && *b <= 'Z' ? (char)(*b + 32) : *b;
        if (x != y) return 0;
        if (!x) return 1;
    }
}

static void send_query(struct query *q)
{
    uint8_t m[12 + NET_HOST_MAX + 2 + 4];
    memset(m, 0, 12);
    put16(m, q->id);
    put16(m + 2, 0x0100);               /* a standard query, recursion desired */
    put16(m + 4, 1);                    /* one question */
    uint32_t o = 12;
    for (const char *s = q->name; *s; ) {   /* "example.com" -> 7example3com0 */
        const char *dot = s;
        while (*dot && *dot != '.') dot++;
        uint32_t n = (uint32_t)(dot - s);
        m[o++] = (uint8_t)n;
        memcpy(m + o, s, n);
        o += n;
        s = *dot ? dot + 1 : dot;
    }
    m[o++] = 0;
    put16(m + o, 1);                    /* type A */
    put16(m + o + 2, 1);                /* class IN */
    o += 4;
    stats.dns_queries++;
    udp_send(nif.dns, DNS_LOCAL_PORT, DNS_PORT, m, o);
    q->tries++;
    q->deadline = now_ms() + RETRY_MS;
    want_timer(q->deadline);
}

/* A name in a message is only checked for being well formed: labels up to
   a 0, or a 2-byte pointer. Returns the offset after it, or 0 if broken. */
static uint32_t skip_name(const uint8_t *m, uint32_t len, uint32_t o)
{
    for (int labels = 0; o < len && labels < 128; labels++) {
        uint8_t b = m[o];
        if ((b & 0xC0) == 0xC0) return o + 2 <= len ? o + 2 : 0;
        if (b == 0) return o + 1;
        if (b & 0xC0) return 0;         /* the other two codes are not used */
        o += 1u + b;
    }
    return 0;
}

void dns_resolve(int64_t client, const char *name)
{
    uint32_t ip;
    size_t n = strlen(name);
    if (parse_ip(name, &ip)) {
        reply_resolved(client, 0, ip);
        return;
    }
    int bad = !n || n >= NET_HOST_MAX - 1;
    for (size_t i = 0, label = 0; i < n && !bad; i++) {     /* labels of 1..63 characters */
        if (name[i] == '.') { bad = label == 0; label = 0; }
        else if (++label > 63) bad = 1;
    }
    if (bad) {
        reply_resolved(client, RAT_EINVAL, 0);
        return;
    }
    uint64_t now = now_ms();
    for (int i = 0; i < CACHED; i++)
        if (cache[i].expires > now && same_name(cache[i].name, name)) {
            reply_resolved(client, 0, cache[i].ip);
            return;
        }
    if (!nif.ip || !nif.dns) {
        reply_resolved(client, no_address(), 0);    /* no address or DNS server yet */
        return;
    }
    struct query *q = 0;
    for (int i = 0; i < QUERIES && !q; i++)
        if (queries[i].client < 0) q = &queries[i];
    if (!q) {
        reply_resolved(client, RAT_EAGAIN, 0);
        return;
    }
    q->client = client;
    memcpy(q->name, name, n + 1);
    if (n && q->name[n - 1] == '.') q->name[n - 1] = 0;    /* "example.com." is absolute */
    q->id = (uint16_t)random32();
    q->tries = 0;
    send_query(q);
}

static void remember(const char *name, uint32_t ip, uint32_t ttl)
{
    if (ttl > 3600) ttl = 3600;
    int k = 0;
    for (int i = 0; i < CACHED; i++)
        if (cache[i].expires < cache[k].expires) k = i;     /* a free or the oldest */
    memcpy(cache[k].name, name, strlen(name) + 1);
    cache[k].ip = ip;
    cache[k].expires = now_ms() + (uint64_t)(ttl ? ttl : 1) * 1000;
}

void dns_input(uint32_t src, uint16_t sport, const uint8_t *m, uint32_t len)
{
    (void)sport;
    if (len < 12 || src != nif.dns) return;
    uint16_t id = get16(m), flags = get16(m + 2);
    struct query *q = 0;
    for (int i = 0; i < QUERIES && !q; i++)
        if (queries[i].client >= 0 && queries[i].id == id) q = &queries[i];
    if (!q || !(flags & 0x8000)) return;        /* not an answer to a question of ours */

    int rcode = flags & 0x0F;
    int64_t status = RAT_ENOENT;                /* 3 = no such name; or no A record */
    uint32_t ip = 0;
    if (rcode == 0) {
        uint32_t o = 12, qd = get16(m + 4), an = get16(m + 6);
        for (uint32_t i = 0; i < qd && o; i++) {
            o = skip_name(m, len, o);
            if (o) o = o + 4 <= len ? o + 4 : 0;    /* type, class */
        }
        for (uint32_t i = 0; i < an && o; i++) {
            o = skip_name(m, len, o);
            if (!o || o + 10 > len) break;
            uint16_t type = get16(m + o), class = get16(m + o + 2), rdlen = get16(m + o + 8);
            uint32_t ttl = get32(m + o + 4);
            o += 10;
            if (o + rdlen > len) break;
            if (type == 1 && class == 1 && rdlen == 4) {
                ip = get32(m + o);
                status = 0;
                remember(q->name, ip, ttl);
                break;
            }
            o += rdlen;                         /* a CNAME or other: the next one */
        }
    } else if (rcode != 3) {
        status = RAT_EIO;                       /* the server failed (2) or refused (5) */
    }
    reply_resolved(q->client, status, ip);
    q->client = -1;
}

void dns_tick(void)
{
    uint64_t now = now_ms();
    for (int i = 0; i < QUERIES; i++) {
        struct query *q = &queries[i];
        if (q->client < 0) continue;
        if (now < q->deadline) {
            want_timer(q->deadline);
        } else if (q->tries >= TRIES) {
            reply_resolved(q->client, RAT_ETIMEOUT, 0);
            q->client = -1;
        } else {
            send_query(q);
        }
    }
}
