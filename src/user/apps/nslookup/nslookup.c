/*
 * nslookup - ask a DNS server about a name, and show its whole answer.
 *
 *   nslookup [-type=T] name [server]
 *
 *   T: A (the default), AAAA, CNAME, MX, NS, TXT, SOA, PTR, ANY
 *   name: a host name; or an IPv4 address, which is looked up backwards
 *         (PTR: 15.2.0.10.in-addr.arpa -> its name)
 *   server: the DNS server to ask (default: the one DHCP gave netd)
 *
 * Unlike getaddrinfo (netd's resolver, which only wants one address),
 * this sends its own question over UDP and prints every record of the
 * answer: aliases (CNAME) on the way, several addresses, mail servers...
 * "Non-authoritative" means the answer came from the server's cache, not
 * from a server responsible for the name.
 *
 * The message format is RFC 1035's; netd/dns.c explains it. Names in an
 * answer may point back to earlier ones ("compression"): read_name
 * follows those pointers.
 *
 * Exit code: 0 answered, 1 no such name / no answer / error, 2 usage.
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <sys/time.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>

#include <rat/net.h>
#include "rat.h"

static const struct { const char *name; int type; } types[] = {
    { "A", 1 }, { "NS", 2 }, { "CNAME", 5 }, { "SOA", 6 }, { "PTR", 12 }, { "MX", 15 },
    { "TXT", 16 }, { "AAAA", 28 }, { "ANY", 255 },
};

static const char *type_name(int t)
{
    for (size_t i = 0; i < sizeof types / sizeof *types; i++)
        if (types[i].type == t) return types[i].name;
    return "?";
}

/* A name at offset o of the message, following compression pointers, as
   "www.example.com". Returns the offset after the name where it started
   (not after a pointer's target), or 0 if the name is broken. */
static size_t read_name(const unsigned char *m, size_t len, size_t o, char *out, size_t cap)
{
    size_t n = 0, after = 0;
    int jumps = 0;
    out[0] = 0;
    while (o < len) {
        unsigned c = m[o];
        if ((c & 0xC0) == 0xC0) {                   /* a pointer to an earlier name */
            if (o + 1 >= len || ++jumps > 20) return 0;
            if (!after) after = o + 2;
            o = (c & 0x3F) << 8 | m[o + 1];
            continue;
        }
        if (c == 0) {
            if (!n && cap > 1) { out[0] = '.'; out[1] = 0; }    /* the root */
            return after ? after : o + 1;
        }
        if (c > 63 || o + 1 + c > len) return 0;
        if (n && n + 1 < cap) out[n++] = '.';
        for (unsigned i = 0; i < c && n + 1 < cap; i++) out[n++] = (char)m[o + 1 + i];
        out[n] = 0;
        o += 1 + c;
    }
    return 0;
}

static int build_query(unsigned char *q, size_t cap, uint16_t id, const char *name, int type)
{
    if (strlen(name) + 18 > cap) return -1;
    memset(q, 0, 12);
    q[0] = (unsigned char)(id >> 8);
    q[1] = (unsigned char)id;
    q[2] = 0x01;                        /* recursion desired: the server does the searching */
    q[5] = 1;                           /* one question */
    size_t o = 12;
    for (const char *s = name; *s; ) {
        const char *dot = strchr(s, '.');
        size_t l = dot ? (size_t)(dot - s) : strlen(s);
        if (l == 0 || l > 63) return -1;
        q[o++] = (unsigned char)l;
        memcpy(q + o, s, l);
        o += l;
        s += l + (dot ? 1 : 0);
        if (dot && !*s) break;          /* "example.com." */
    }
    q[o++] = 0;
    q[o++] = (unsigned char)(type >> 8);
    q[o++] = (unsigned char)type;
    q[o++] = 0;
    q[o++] = 1;                         /* class IN */
    return (int)o;
}

/* One record's data, as text. */
static void show_record(const unsigned char *m, size_t len, size_t o, int type, unsigned rdlen,
                        const char *owner)
{
    char a[256], b[256];
    switch (type) {
    case 1:
        if (rdlen == 4) printf("Name:\t%s\nAddress: %u.%u.%u.%u\n", owner, m[o], m[o + 1], m[o + 2], m[o + 3]);
        break;
    case 28:
        if (rdlen == 16) {
            printf("Name:\t%s\nAddress: ", owner);
            for (int i = 0; i < 16; i += 2)
                printf("%x%s", m[o + i] << 8 | m[o + i + 1], i < 14 ? ":" : "\n");
        }
        break;
    case 5:
        if (read_name(m, len, o, a, sizeof a)) printf("%s\tcanonical name = %s.\n", owner, a);
        break;
    case 2:
        if (read_name(m, len, o, a, sizeof a)) printf("%s\tnameserver = %s.\n", owner, a);
        break;
    case 12:
        if (read_name(m, len, o, a, sizeof a)) printf("%s\tname = %s.\n", owner, a);
        break;
    case 15:
        if (rdlen > 2 && read_name(m, len, o + 2, a, sizeof a))
            printf("%s\tmail exchanger = %u %s.\n", owner, m[o] << 8 | m[o + 1], a);
        break;
    case 16: {
        printf("%s\ttext =", owner);
        size_t p = o;
        while (p < o + rdlen) {             /* one or more <length><text> strings */
            unsigned l = m[p++];
            printf(" \"%.*s\"", (int)(l <= o + rdlen - p ? l : o + rdlen - p), (const char *)m + p);
            p += l;
        }
        printf("\n");
        break;
    }
    case 6: {
        size_t p = read_name(m, len, o, a, sizeof a);
        size_t q2 = p ? read_name(m, len, p, b, sizeof b) : 0;
        if (q2 && q2 + 20 <= len) {
            const unsigned char *v = m + q2;
#define U32(x) ((unsigned long)v[x] << 24 | (unsigned long)v[x + 1] << 16 | v[x + 2] << 8 | v[x + 3])
            printf("%s\n\torigin = %s\n\tmail addr = %s\n\tserial = %lu\n\trefresh = %lu\n"
                   "\tretry = %lu\n\texpire = %lu\n\tminimum = %lu\n", owner, a, b, U32(0), U32(4),
                   U32(8), U32(12), U32(16));
#undef U32
        }
        break;
    }
    default:
        printf("%s\ttype %d, %u bytes of data\n", owner, type, rdlen);
    }
}

int main(int argc, char **argv)
{
    int type = 1;
    const char *name = NULL, *server_arg = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strncasecmp(argv[i], "-type=", 6) || !strncasecmp(argv[i], "-query=", 7)) {
            const char *t = strchr(argv[i], '=') + 1;
            type = 0;
            for (size_t k = 0; k < sizeof types / sizeof *types; k++)
                if (!strcasecmp(types[k].name, t)) type = types[k].type;
            if (!type) {
                fprintf(stderr, "nslookup: unknown type '%s'\n", t);
                return 2;
            }
        } else if (argv[i][0] == '-') {
            fprintf(stderr, "usage: nslookup [-type=A|AAAA|CNAME|MX|NS|TXT|SOA|PTR|ANY] name [server]\n");
            return 2;
        } else if (!name) {
            name = argv[i];
        } else if (!server_arg) {
            server_arg = argv[i];
        }
    }
    if (!name) {
        fprintf(stderr, "usage: nslookup [-type=T] name [server]\n");
        return 2;
    }

    /* The server: given, or netd's (from DHCP). */
    struct in_addr server;
    if (server_arg) {
        if (!inet_aton(server_arg, &server)) {
            fprintf(stderr, "nslookup: the server must be an address, like 8.8.8.8\n");
            return 2;
        }
    } else {
        int64_t net = sys_lookup(NET_NAME);
        struct net_request q = { .op = NET_INFO };
        struct net_reply a;
        if (net < 0 || sys_call((uint64_t)net, &q, sizeof q, &a, sizeof a) < 0 || !a.dns) {
            fprintf(stderr, "nslookup: no DNS server known (is the network up? see ifconfig)\n");
            return 1;
        }
        server.s_addr = htonl(a.dns);
    }

    /* An address is looked up backwards: 10.0.2.15 -> 15.2.0.10.in-addr.arpa, PTR. */
    char qname[300];
    struct in_addr asked;
    if (inet_aton(name, &asked)) {
        uint32_t ip = ntohl(asked.s_addr);
        snprintf(qname, sizeof qname, "%u.%u.%u.%u.in-addr.arpa", ip & 255, ip >> 8 & 255,
                 ip >> 16 & 255, ip >> 24);
        type = 12;
    } else {
        snprintf(qname, sizeof qname, "%s", name);
    }

    char sip[INET_ADDRSTRLEN];
    inet_ntop(AF_INET, &server, sip, sizeof sip);
    printf("Server:\t\t%s\nAddress:\t%s#53\n\n", sip, sip);

    unsigned char q[512], m[1500];
    uint16_t id;
    getentropy(&id, sizeof id);         /* unguessable: a forged answer must match it */
    int qlen = build_query(q, sizeof q, id, qname, type);
    if (qlen < 0) {
        fprintf(stderr, "nslookup: '%s' is not a valid name\n", name);
        return 2;
    }
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    struct timeval tv = { 2, 0 };
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    struct sockaddr_in to = { .sin_family = AF_INET, .sin_port = htons(53), .sin_addr = server };
    ssize_t n = -1;
    for (int attempt = 0; attempt < 3 && n < 0; attempt++) {    /* UDP may lose it: ask again */
        if (sendto(s, q, (size_t)qlen, 0, (struct sockaddr *)&to, sizeof to) < 0) {
            fprintf(stderr, "nslookup: cannot send: %s\n", strerror(errno));
            return 1;
        }
        for (;;) {
            n = recv(s, m, sizeof m, 0);
            if (n < 0 || (n >= 12 && (m[0] << 8 | m[1]) == id)) break;  /* ours, or time is up */
        }
    }
    close(s);
    if (n < 12) {
        printf(";; connection timed out; no servers could be reached\n");
        return 1;
    }
    int rcode = m[3] & 0x0F, aa = m[2] & 0x04, tc = m[2] & 0x02;
    unsigned qd = (unsigned)(m[4] << 8 | m[5]), an = (unsigned)(m[6] << 8 | m[7]);
    if (rcode) {
        static const char *const rc[] = { "NOERROR", "FORMERR", "SERVFAIL", "NXDOMAIN", "NOTIMP", "REFUSED" };
        printf("** server can't find %s: %s\n", name, rcode < 6 ? rc[rcode] : "error");
        return 1;
    }
    size_t o = 12;
    char owner[256];
    for (unsigned i = 0; i < qd && o; i++) {
        o = read_name(m, (size_t)n, o, owner, sizeof owner);
        if (o) o += 4;
    }
    if (!an) {
        printf("*** No %s records for %s\n", type_name(type), name);
        return 1;
    }
    if (!aa) printf("Non-authoritative answer:\n");
    for (unsigned i = 0; i < an && o; i++) {
        o = read_name(m, (size_t)n, o, owner, sizeof owner);
        if (!o || o + 10 > (size_t)n) break;
        int rtype = m[o] << 8 | m[o + 1];
        unsigned rdlen = (unsigned)(m[o + 8] << 8 | m[o + 9]);
        o += 10;
        if (o + rdlen > (size_t)n) break;
        show_record(m, (size_t)n, o, rtype, rdlen, owner);
        o += rdlen;
    }
    if (tc) printf(";; the answer was cut short (too big for UDP)\n");
    return 0;
}
