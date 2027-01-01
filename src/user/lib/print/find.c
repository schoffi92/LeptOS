/*
 * find.c - see print_in.h: printers that tell of themselves (DNS-SD over
 * mDNS, RFC 6762 and 6763). A question goes to the group 224.0.0.251 from a
 * port of our own, so the answers come to that port (6762, 6.7): netd needs
 * to join no group. What comes is anyone's: every length is looked at.
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "print_in.h"

enum { T_A = 1, T_PTR = 12, T_TXT = 16, T_SRV = 33 };
static const char *const services[] = { "_ipps._tcp.local", "_ipp._tcp.local" };

static int put_name(uint8_t *out, size_t room, const char *name)
{
    size_t k = 0;
    while (*name) {
        size_t n = strcspn(name, ".");
        if (!n || n > 63 || k + n + 2 > room) return -1;
        out[k++] = (uint8_t)n;
        memcpy(out + k, name, n);
        k += n;
        name += n + (name[n] == '.');
    }
    out[k++] = 0;
    return (int)k;
}

int prt_find_question(uint8_t *out, size_t room)
{
    size_t k = 12;
    memset(out, 0, 12);
    out[5] = 2;                                 /* two questions */
    for (int i = 0; i < 2; i++) {
        int n = put_name(out + k, room - k - 4, services[i]);
        if (n < 0) return -1;
        k += (size_t)n;
        out[k++] = 0;
        out[k++] = T_PTR;
        out[k++] = 0x80;                        /* class IN; the answer to us alone */
        out[k++] = 1;
    }
    return (int)k;
}

/* A name at *at, its labels with dots (a dot in a label as "\."). *at goes
   after it. -1: none. */
static int get_name(const uint8_t *m, int n, int *at, char *out, size_t room)
{
    int p = *at, jumped = 0, hops = 0;
    size_t k = 0;
    while (p < n) {
        int c = m[p];
        if (c == 0) {
            if (!jumped) *at = p + 1;
            out[k] = 0;
            return 0;
        }
        if (c >= 0xC0) {
            if (p + 1 >= n || ++hops > 20) return -1;
            if (!jumped) *at = p + 2;
            jumped = 1;
            p = (c & 0x3F) << 8 | m[p + 1];
            continue;
        }
        if (c > 63 || p + 1 + c > n) return -1;
        if (k) {
            if (k + 1 >= room) return -1;
            out[k++] = '.';
        }
        for (int i = 0; i < c; i++) {
            uint8_t ch = m[p + 1 + i];
            if (k + 3 >= room) return -1;
            if (ch == '.' || ch == '\\') out[k++] = '\\';
            out[k++] = ch < 32 ? ' ' : (char)ch;
        }
        p += 1 + c;
    }
    return -1;
}

struct record { char name[300]; int type, at, n; };

static int records(const uint8_t *m, int n, struct record *r, int most)
{
    char skip[300];
    int k = 0, at = 12;
    if (n < 12 || !(m[2] & 0x80)) return 0;     /* no answer */
    int q = m[4] << 8 | m[5], all = (m[6] << 8 | m[7]) + (m[8] << 8 | m[9]) + (m[10] << 8 | m[11]);
    for (int i = 0; i < q; i++) {
        if (get_name(m, n, &at, skip, sizeof skip) != 0) return 0;
        at += 4;
    }
    for (int i = 0; i < all && k < most; i++) {
        if (get_name(m, n, &at, r[k].name, sizeof r[k].name) != 0 || at + 10 > n) break;
        r[k].type = m[at] << 8 | m[at + 1];
        r[k].n = m[at + 8] << 8 | m[at + 9];
        r[k].at = at + 10;
        at = r[k].at + r[k].n;
        if (at > n) break;
        k++;
    }
    return k;
}

static void txt(const uint8_t *m, const struct record *r, const char *key, char *out, size_t room)
{
    size_t k = strlen(key);
    *out = 0;
    for (int at = r->at; at < r->at + r->n; ) {
        int c = m[at++];
        if (at + c > r->at + r->n) return;
        if ((size_t)c > k && !strncasecmp((const char *)m + at, key, k) && m[at + (int)k] == '=') {
            size_t n = (size_t)c - k - 1, w = 0;
            for (size_t i = 0; i < n && w + 1 < room; i++) out[w++] = m[at + (int)(k + 1 + i)] < 32 ? ' ' : (char)m[at + (int)(k + 1 + i)];
            out[w] = 0;
            return;
        }
        at += c;
    }
}

int prt_find_answer(const uint8_t *m, int n, uint32_t from, PrintPrinter **list, int count)
{
    struct record *r = malloc(64 * sizeof *r);
    int k = r ? records(m, n, r, 64) : 0;
    for (int i = 0; i < k; i++) {
        char inst[300], host[300], path[200], pdl[300];
        int at = r[i].at, tls = !strcasecmp(r[i].name, services[0]), srv = -1, text = -1;
        if (r[i].type != T_PTR || (!tls && strcasecmp(r[i].name, services[1])) || get_name(m, n, &at, inst, sizeof inst) != 0) continue;
        for (int q = 0; q < k; q++) {
            if (r[q].type == T_SRV && r[q].n >= 7 && !strcasecmp(r[q].name, inst)) srv = q;
            if (r[q].type == T_TXT && !strcasecmp(r[q].name, inst)) text = q;
        }
        if (srv < 0) continue;                  /* (all printers send it along; one that does not is not found) */
        at = r[srv].at + 6;
        if (get_name(m, n, &at, host, sizeof host) != 0) continue;
        int port = m[r[srv].at + 4] << 8 | m[r[srv].at + 5];
        uint32_t ip = from;                     /* network order; its own word for it is better */
        for (int q = 0; q < k; q++)
            if (r[q].type == T_A && r[q].n == 4 && !strcasecmp(r[q].name, host)) memcpy(&ip, m + r[q].at, 4);
        PrintPrinter p = { .media_default = -1 };
        *path = *pdl = 0;
        if (text >= 0) {
            txt(m, &r[text], "rp", path, sizeof path);
            txt(m, &r[text], "ty", p.model, sizeof p.model);
            txt(m, &r[text], "note", p.place, sizeof p.place);
            txt(m, &r[text], "pdl", pdl, sizeof pdl);
        }
        if (*pdl && !strcasestr(pdl, "pdf") && !strcasestr(pdl, "pwg-raster") && !strcasestr(pdl, "urf")) continue;     /* one we have no language for */
        for (char *s = path; *s; s++)
            if (*s <= ' ' || strchr("\"<>\\^`{|}", *s)) *path = 0;
        const char *rp = *path == '/' ? path + 1 : *path ? path : "ipp/print";
        /* The instance: the name before "._ipp". */
        char *end = strcasestr(inst, "._ipp"), *w = p.name;
        if (end) *end = 0;
        for (const char *s = inst; *s && w < p.name + sizeof p.name - 1; s++) {
            if (*s == '\\' && s[1]) s++;
            *w++ = *s;
        }
        *w = 0;
        snprintf(p.service, sizeof p.service, "%s", p.name);
        char a[INET_ADDRSTRLEN];
        struct in_addr in = { .s_addr = ip };
        if (!inet_ntop(AF_INET, &in, a, sizeof a) || !port) continue;
        snprintf(p.uri, sizeof p.uri, "%s://%s:%d/%s", tls ? "ipps" : "ipp", a, port, rp);
        int have = -1;
        for (int q = 0; q < count; q++)
            if (!strcmp((*list)[q].service, p.service)) have = q;
        if (have >= 0) {                        /* both ways: the encrypted one */
            if (tls) (*list)[have] = p;
            continue;
        }
        if (count >= 100) break;
        PrintPrinter *q = realloc(*list, (size_t)(count + 1) * sizeof *q);
        if (!q) break;
        *list = q;
        q[count++] = p;
    }
    free(r);
    return count;
}

static int64_t now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static int by_name(const void *a, const void *b) { return strcasecmp(((const PrintPrinter *)a)->name, ((const PrintPrinter *)b)->name); }

int prt_find_at(const char *address, int port, PrintPrinter **out, int ms)
{
    uint8_t q[200], m[1600];
    int n = 0, len = prt_find_question(q, sizeof q), s = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in to = { .sin_family = AF_INET, .sin_port = htons((uint16_t)port) };
    *out = NULL;
    if (s < 0) return -1;
    inet_pton(AF_INET, address, &to.sin_addr);
    int64_t begin = now_ms(), asked = -1;
    int sent = 0;
    for (;;) {
        int64_t t = now_ms() - begin;
        if (t >= ms) break;
        if (asked < 0 || t - asked >= 700) {            /* again: a datagram may be lost */
            sent |= sendto(s, q, (size_t)len, 0, (struct sockaddr *)&to, sizeof to) == len;
            asked = t;
        }
        struct pollfd p = { .fd = s, .events = POLLIN };
        int64_t wait = asked + 700 - t < ms - t ? asked + 700 - t : ms - t;
        if (poll(&p, 1, wait > 0 ? (int)wait : 1) <= 0) continue;
        struct sockaddr_in from;
        socklen_t k = sizeof from;
        ssize_t got = recvfrom(s, m, sizeof m, 0, (struct sockaddr *)&from, &k);
        if (got > 0) n = prt_find_answer(m, (int)got, from.sin_addr.s_addr, out, n);
    }
    close(s);
    if (n) qsort(*out, (size_t)n, sizeof **out, by_name);
    return sent ? n : -1;
}

int print_find(PrintPrinter **out, int ms) { return prt_find_at("224.0.0.251", 5353, out, ms); }
