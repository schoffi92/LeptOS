/*
 * socktest - a boot self-test of BSD sockets (the POSIX layer over netd).
 *
 * Everything an ordinary POSIX program would do, with nothing LeptOS-own:
 *
 *   1. addresses: inet_pton / inet_ntop, getaddrinfo with numbers
 *   2. TCP over loopback (127.0.0.1): a listener, a client, and the
 *      connection accepted -- all in this one process, so both ends run
 *      non-blocking, driven by poll(). 200 KB one way, a hash checked;
 *      then shutdown(SHUT_WR) is seen as the end by the other side.
 *   3. UDP over loopback: sendto / recvfrom, and the sender's port
 *   3b. the LAN, as games look for servers on it: getifaddrs (lo, and
 *      eth0 with its netmask and broadcast address), if_nametoindex; a
 *      datagram broadcast to 255.255.255.255 and to the subnet's
 *      broadcast address reaches a socket on this machine
 *   4. connect to a port nobody listens on: ECONNREFUSED
 *   5. select() on a socket with nothing to read: it times out
 *   6. with the internet: getaddrinfo("example.com", "http") and an HTTP
 *      request read through stdio (fdopen, fgets)
 *
 *   7. a signal whose handler wants to run ends accept, recv, poll, connect
 *      and a send that waits for room (EINTR), or not, with SA_RESTART
 *
 * Without a network card netd does not run: SKIP. Prints PASS/FAIL lines.
 */

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <ifaddrs.h>
#include <net/if.h>

#include "httpc.h"
#include "tls.h"

static int failures;

static void check(int ok, const char *what)
{
    printf("socktest: %s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) failures++;
}

static void test_addresses(void)
{
    struct in_addr a;
    char buf[INET_ADDRSTRLEN];
    int ok = inet_pton(AF_INET, "10.0.2.15", &a) == 1 && ntohl(a.s_addr) == 0x0A00020F &&
             inet_ntop(AF_INET, &a, buf, sizeof buf) && !strcmp(buf, "10.0.2.15") &&
             inet_pton(AF_INET, "10.0.2.256", &a) == 0;
    struct addrinfo hints = { .ai_family = AF_INET, .ai_socktype = SOCK_STREAM }, *res;
    ok = ok && getaddrinfo("127.0.0.1", "http", &hints, &res) == 0;
    if (ok) {
        const struct sockaddr_in *in = (const struct sockaddr_in *)res->ai_addr;
        ok = ntohs(in->sin_port) == 80 && ntohl(in->sin_addr.s_addr) == INADDR_LOOPBACK &&
             !res->ai_next;
        freeaddrinfo(res);
    }
    check(ok, "addresses: inet_pton, inet_ntop, getaddrinfo(127.0.0.1, http)");
}

static uint32_t fnv(uint32_t h, const unsigned char *p, size_t n)
{
    while (n--) { h ^= *p++; h *= 16777619u; }
    return h;
}

static void test_tcp_loopback(void)
{
    int l = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in sa = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    socklen_t sl = sizeof sa;
    if (l < 0 || bind(l, (struct sockaddr *)&sa, sizeof sa) < 0 || listen(l, 4) < 0 ||
        getsockname(l, (struct sockaddr *)&sa, &sl) < 0) {
        printf("socktest: FAIL tcp: listen (errno %d)\n", errno);
        failures++;
        return;
    }
    int c = socket(AF_INET, SOCK_STREAM, 0);
    if (c < 0 || connect(c, (struct sockaddr *)&sa, sizeof sa) < 0) {
        printf("socktest: FAIL tcp: connect to 127.0.0.1:%u (errno %d)\n", ntohs(sa.sin_port), errno);
        failures++;
        return;
    }
    struct sockaddr_in peer;
    socklen_t pl = sizeof peer;
    int s = accept(l, (struct sockaddr *)&peer, &pl);
    struct sockaddr_in mine;
    socklen_t ml = sizeof mine;
    getsockname(c, (struct sockaddr *)&mine, &ml);
    check(s >= 0 && peer.sin_port == mine.sin_port, "tcp: accept() sees the client's port");
    if (s < 0) return;

    /* 200 KB from c to s, both non-blocking, poll() saying when. */
    fcntl(c, F_SETFL, fcntl(c, F_GETFL) | O_NONBLOCK);
    fcntl(s, F_SETFL, fcntl(s, F_GETFL) | O_NONBLOCK);
    enum { TOTAL = 200 * 1024 };
    static unsigned char out[TOTAL], in[16384];
    for (int i = 0; i < TOTAL; i++) out[i] = (unsigned char)(i * 13 + (i >> 9));
    size_t sent = 0, got = 0;
    uint32_t want = fnv(2166136261u, out, TOTAL), have = 2166136261u;
    int eof = 0, rounds = 0, stuck = 0;
    while (!eof && rounds < 10000 && !stuck) {
        rounds++;
        struct pollfd p[2] = { { c, sent < TOTAL ? POLLOUT : 0, 0 }, { s, POLLIN, 0 } };
        int r = poll(p, 2, 3000);
        if (r <= 0) { stuck = 1; break; }
        if (p[0].revents & POLLOUT) {
            ssize_t n = send(c, out + sent, TOTAL - sent, 0);
            if (n > 0) sent += (size_t)n;
            else if (errno != EAGAIN) stuck = 2;
            if (sent == TOTAL) shutdown(c, SHUT_WR);   /* "that was all" */
        }
        if (p[1].revents & (POLLIN | POLLHUP)) {
            ssize_t n = recv(s, in, sizeof in, 0);
            if (n > 0) { have = fnv(have, in, (size_t)n); got += (size_t)n; }
            else if (n == 0) eof = 1;                   /* the shutdown arrived */
            else if (errno != EAGAIN) stuck = 3;
        }
    }
    char what[400];
    snprintf(what, sizeof what, "tcp: 127.0.0.1 %zu of %d bytes through poll(), hash %s, "
             "end seen (%d rounds%s)", got, TOTAL, have == want ? "ok" : "WRONG", rounds,
             stuck ? ", STUCK" : "");
    check(got == TOTAL && have == want && eof && !stuck, what);

    /* The other way, after the client's shutdown: still open for reading. */
    const char *bye = "bye";
    int fl = fcntl(s, F_GETFL);
    fcntl(s, F_SETFL, fl & ~O_NONBLOCK);
    ssize_t w = write(s, bye, 3);
    close(s);
    fl = fcntl(c, F_GETFL);
    fcntl(c, F_SETFL, fl & ~O_NONBLOCK);
    char back[8] = "";
    ssize_t n1 = read(c, back, sizeof back - 1), n2 = read(c, back + 3, 4);
    check(w == 3 && n1 == 3 && !memcmp(back, "bye", 3) && n2 == 0,
          "tcp: a half-closed connection still carries the answer, then the end");
    close(c);

    /* A long answer, all of it sent and the other side closed before we
       read: reading it opens our window, and nobody is there to be told. */
    c = socket(AF_INET, SOCK_STREAM, 0);
    s = connect(c, (struct sockaddr *)&sa, sizeof sa) < 0 ? -1 : accept(l, NULL, NULL);
    shutdown(c, SHUT_WR);
    enum { ANSWER = 30000 };
    w = write(s, out, ANSWER);
    n1 = read(s, back, 1);              /* our end: 0 */
    close(s);
    usleep(50000);
    size_t all = 0;
    ssize_t n;
    while ((n = read(c, in, 1000)) > 0 && !memcmp(in, out + all, (size_t)n))
        all += (size_t)n;
    snprintf(what, sizeof what, "tcp: %zu of %d bytes read after the other side closed, then %d (errno %d)",
             all, ANSWER, (int)n, n < 0 ? errno : 0);
    check(w == ANSWER && n1 == 0 && all == ANSWER && n == 0, what);
    struct pollfd pe = { c, POLLIN | POLLOUT, 0 };
    check(poll(&pe, 1, 0) == 1 && (pe.revents & POLLIN) && !(pe.revents & (POLLERR | POLLNVAL)),
          "tcp: poll() at the end of a finished connection: no error");
    close(c);
    close(l);
}

/* Nobody reads: once everything is full, sending ends after its time. */
static void test_send_timeout(void)
{
    int l = socket(AF_INET, SOCK_STREAM, 0), c = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    socklen_t al = sizeof a;
    struct timeval tv = { 0, 400000 }, got = { 0 };
    socklen_t gl = sizeof got;
    static char block[65536];
    bind(l, (struct sockaddr *)&a, sizeof a);
    listen(l, 1);
    getsockname(l, (struct sockaddr *)&a, &al);
    int s = connect(c, (struct sockaddr *)&a, sizeof a) == 0 ? accept(l, NULL, NULL) : -1;
    setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    getsockopt(c, SOL_SOCKET, SO_SNDTIMEO, &got, &gl);
    ssize_t n = 0;
    time_t from = time(NULL);
    for (int i = 0; s >= 0 && i < 100 && n >= 0; i++) n = send(c, block, sizeof block, 0);
    check(s >= 0 && n == -1 && errno == EAGAIN && time(NULL) - from < 10 && got.tv_usec == 400000, "SO_SNDTIMEO: sending to one that does not read ends");
    close(s);
    close(c);
    close(l);
}

static void test_udp(void)
{
    int a = socket(AF_INET, SOCK_DGRAM, 0), b = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in sa = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    socklen_t sl = sizeof sa;
    bind(a, (struct sockaddr *)&sa, sizeof sa);
    getsockname(a, (struct sockaddr *)&sa, &sl);
    struct timeval tv = { 2, 0 };
    setsockopt(a, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    ssize_t n = sendto(b, "datagram", 8, 0, (struct sockaddr *)&sa, sizeof sa);
    char buf[32] = "";
    struct sockaddr_in from;
    socklen_t fl = sizeof from;
    ssize_t r = recvfrom(a, buf, sizeof buf, 0, (struct sockaddr *)&from, &fl);
    struct sockaddr_in bsa;
    socklen_t bl = sizeof bsa;
    getsockname(b, (struct sockaddr *)&bsa, &bl);
    check(n == 8 && r == 8 && !memcmp(buf, "datagram", 8) && from.sin_port == bsa.sin_port,
          "udp: sendto / recvfrom over 127.0.0.1, with the sender's port");
    close(a);
    close(b);
}

/* A datagram from b to `to`:port arrives at a? */
static int broadcast_reaches(int a, int b, uint32_t to, uint16_t port)
{
    struct sockaddr_in dst = { .sin_family = AF_INET, .sin_port = port, .sin_addr.s_addr = to };
    if (sendto(b, "anyone?", 7, 0, (struct sockaddr *)&dst, sizeof dst) != 7)
        return 0;
    char buf[16] = "";
    return recv(a, buf, sizeof buf, 0) == 7 && !memcmp(buf, "anyone?", 7);
}

static void test_lan(void)
{
    struct ifaddrs *list = NULL, *lo = NULL, *eth = NULL;
    check(getifaddrs(&list) == 0 && list, "getifaddrs");
    for (struct ifaddrs *i = list; i; i = i->ifa_next) {
        if (!strcmp(i->ifa_name, "lo")) lo = i;
        if (!strcmp(i->ifa_name, "eth0")) eth = i;
    }
    check(lo && lo->ifa_addr && lo->ifa_addr->sa_family == AF_INET &&
          ((struct sockaddr_in *)lo->ifa_addr)->sin_addr.s_addr == htonl(INADDR_LOOPBACK) &&
          (lo->ifa_flags & (IFF_UP | IFF_LOOPBACK)) == (IFF_UP | IFF_LOOPBACK),
          "getifaddrs: lo is 127.0.0.1, up, loopback");
    uint32_t subnet_bcast = 0;
    if (eth) {
        uint32_t ip = ((struct sockaddr_in *)eth->ifa_addr)->sin_addr.s_addr;
        uint32_t mask = ((struct sockaddr_in *)eth->ifa_netmask)->sin_addr.s_addr;
        subnet_bcast = eth->ifa_broadaddr ? ((struct sockaddr_in *)eth->ifa_broadaddr)->sin_addr.s_addr : 0;
        check(ip && mask && (eth->ifa_flags & IFF_BROADCAST) && subnet_bcast == (ip | ~mask),
              "getifaddrs: eth0 has an address, a netmask and its broadcast address");
        char a[16], m[16], bc[16];
        inet_ntop(AF_INET, &ip, a, sizeof a);
        inet_ntop(AF_INET, &mask, m, sizeof m);
        inet_ntop(AF_INET, &subnet_bcast, bc, sizeof bc);
        printf("socktest:   (eth0 %s netmask %s broadcast %s)\n", a, m, bc);
    } else {
        printf("socktest: SKIP getifaddrs: eth0 has no address yet\n");
    }
    freeifaddrs(list);
    char name[IF_NAMESIZE];
    check(if_nametoindex("eth0") == 2 && if_nametoindex("lo") == 1 && if_nametoindex("wlan9") == 0 &&
          if_indextoname(2, name) && !strcmp(name, "eth0"), "if_nametoindex, if_indextoname");

    int a = socket(AF_INET, SOCK_DGRAM, 0), b = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in sa = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_ANY) };
    socklen_t sl = sizeof sa;
    bind(a, (struct sockaddr *)&sa, sizeof sa);
    getsockname(a, (struct sockaddr *)&sa, &sl);
    struct timeval tv = { 2, 0 };
    setsockopt(a, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    int on = 1;
    check(setsockopt(b, SOL_SOCKET, SO_BROADCAST, &on, sizeof on) == 0, "SO_BROADCAST");
    if (eth) {
        check(broadcast_reaches(a, b, htonl(INADDR_BROADCAST), sa.sin_port),
              "udp: a broadcast to 255.255.255.255 reaches a socket here");
        check(broadcast_reaches(a, b, subnet_bcast, sa.sin_port),
              "udp: a broadcast to the subnet's address reaches a socket here");
    }
    close(a);
    close(b);
}

static void test_refused(void)
{
    int c = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in sa = { .sin_family = AF_INET, .sin_port = htons(1),
                              .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    int r = connect(c, (struct sockaddr *)&sa, sizeof sa);
    check(r < 0 && errno == ECONNREFUSED, "tcp: connect to a closed port: ECONNREFUSED");
    close(c);
}

static void test_select_timeout(void)
{
    int u = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in sa = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    bind(u, (struct sockaddr *)&sa, sizeof sa);
    fd_set rd;
    FD_ZERO(&rd);
    FD_SET(u, &rd);
    struct timeval tv = { 0, 300000 };
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    int r = select(u + 1, &rd, NULL, NULL, &tv);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    long ms = (t1.tv_sec - t0.tv_sec) * 1000 + (t1.tv_nsec - t0.tv_nsec) / 1000000;
    char what[96];
    snprintf(what, sizeof what, "select: nothing to read, timed out after %ld ms (300 asked)", ms);
    check(r == 0 && !FD_ISSET(u, &rd) && ms >= 250 && ms < 1000, what);
    close(u);
}

static void test_http(void)
{
    struct addrinfo hints = { .ai_family = AF_UNSPEC, .ai_socktype = SOCK_STREAM }, *res = NULL;
    int e = EAI_AGAIN;
    for (int i = 0; i < 20 && e == EAI_AGAIN; i++) {    /* DHCP may still be busy */
        e = getaddrinfo("example.com", "http", &hints, &res);
        if (e == EAI_AGAIN) usleep(250000);
    }
    if (e) {
        printf("socktest: SKIP http: getaddrinfo: %s (no internet?)\n", gai_strerror(e));
        return;
    }
    int s = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    int ok = s >= 0 && connect(s, res->ai_addr, res->ai_addrlen) == 0;
    freeaddrinfo(res);
    if (!ok) {
        printf("socktest: SKIP http: connect: %s\n", strerror(errno));
        if (s >= 0) close(s);
        return;
    }
    FILE *f = fdopen(s, "r+");
    fprintf(f, "GET / HTTP/1.0\r\nHost: example.com\r\nConnection: close\r\n\r\n");
    fflush(f);
    char line[256] = "";
    fgets(line, sizeof line, f);
    line[strcspn(line, "\r\n")] = 0;
    long body = 0;
    int in_body = 0;
    char l2[512];
    while (fgets(l2, sizeof l2, f)) {
        if (in_body) body += (long)strlen(l2);
        else if (!strcmp(l2, "\r\n")) in_body = 1;
    }
    fclose(f);
    char what[400];
    snprintf(what, sizeof what, "http: example.com through stdio: \"%s\", %ld bytes of body", line, body);
    check(!strncmp(line, "HTTP/1.", 7) && body > 0, what);
}

/* body callback: count the bytes, look for the page's title. */
struct https_seen { long bytes; int found; char tail[32]; };

static int https_body(void *ctx, const void *data, size_t len)
{
    struct https_seen *s = ctx;
    char buf[64 + 4096];
    size_t keep = strlen(s->tail), n = len < 4096 ? len : 4096;
    memcpy(buf, s->tail, keep);         /* the title may straddle two pieces */
    memcpy(buf + keep, data, n);
    buf[keep + n] = 0;
    if (strstr(buf, "Example Domain")) s->found = 1;
    size_t t = keep + n < sizeof s->tail - 1 ? keep + n : sizeof s->tail - 1;
    memcpy(s->tail, buf + keep + n - t, t);
    s->tail[t] = 0;
    s->bytes += (long)len;
    return 0;
}

/* HTTPS: the page through TLS (lib/tls.c over Mbed TLS), with the
   certificate checked against Mozilla's list; and a server that shows an
   expired certificate (badssl.com keeps one for this) must be refused --
   by our check, not by the server. */
static void test_https(void)
{
    struct https_seen seen = { 0 };
    struct http_request rq = { .url = "https://example.com/", .timeout_s = 20 };
    struct http_response rs;
    struct http_callbacks cb = { .ctx = &seen, .body = https_body };
    char err[256];
    int e = http_fetch(&rq, &rs, &cb, err, sizeof err);
    if (e == HTTP_E_RESOLVE || e == HTTP_E_CONNECT || e == HTTP_E_TIMEOUT) {
        printf("socktest: SKIP https: %s (no internet?)\n", err);
        return;
    }
    char what[400];
    snprintf(what, sizeof what, "https: example.com, certificate checked: %d, %ld bytes, %s",
             rs.status, seen.bytes, e ? err : seen.found ? "\"Example Domain\" in it" : "no title?");
    check(e == HTTP_OK && rs.status == 200 && seen.found, what);

    struct addrinfo hints = { .ai_family = AF_INET, .ai_socktype = SOCK_STREAM }, *res;
    if (getaddrinfo("expired.badssl.com", "443", &hints, &res)) {
        printf("socktest: SKIP https: expired.badssl.com not found\n");
        return;
    }
    int s = socket(AF_INET, SOCK_STREAM, 0);
    int ok = s >= 0 && connect(s, res->ai_addr, res->ai_addrlen) == 0;
    freeaddrinfo(res);
    if (!ok) {
        printf("socktest: SKIP https: expired.badssl.com: %s\n", strerror(errno));
        if (s >= 0) close(s);
        return;
    }
    struct timeval tv = { 20, 0 };
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    struct tls *t = tls_connect(s, "expired.badssl.com", err, sizeof err);
    snprintf(what, sizeof what, "https: an expired certificate is refused (%s)",
             t ? "it was accepted!" : err);
    check(!t && strstr(err, "expired"), what);
    tls_close(t);
    close(s);
}

/* A thread that waits in accept(), then in recv(), while this one makes calls
   of its own: each thread gets its own answers. */
static void *echo_once(void *listener)
{
    char b[16];
    int s = accept(*(int *)listener, NULL, NULL);
    ssize_t n = s < 0 ? -1 : recv(s, b, sizeof b, 0);
    if (n > 0) send(s, b, (size_t)n, 0);
    if (s >= 0) close(s);
    return NULL;
}

static void test_two_threads(void)
{
    int l = socket(AF_INET, SOCK_STREAM, 0), c = socket(AF_INET, SOCK_STREAM, 0);
    int u = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in sa = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    struct sockaddr_in ua = sa;
    socklen_t sl = sizeof sa;
    struct timeval limit = { .tv_sec = 5 };
    pthread_t t;
    char b[16] = "";
    int ok = l >= 0 && c >= 0 && u >= 0 && bind(l, (struct sockaddr *)&sa, sizeof sa) == 0 &&
             listen(l, 2) == 0 && getsockname(l, (struct sockaddr *)&sa, &sl) == 0 &&
             pthread_create(&t, NULL, echo_once, &l) == 0;
    if (ok) {
        usleep(100000);                         /* it waits in accept() now */
        ok = bind(u, (struct sockaddr *)&ua, sizeof ua) == 0 &&
             connect(c, (struct sockaddr *)&sa, sizeof sa) == 0;
        usleep(100000);                         /* and now in recv() */
        struct pollfd p = { u, POLLIN, 0 };
        ok = ok && poll(&p, 1, 50) == 0 && send(c, "hare", 4, 0) == 4 &&
             setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof limit) == 0 &&
             recv(c, b, sizeof b, 0) == 4 && !memcmp(b, "hare", 4);
        if (ok) pthread_join(t, NULL);          /* (else it may wait for ever) */
        else pthread_detach(t);
    }
    check(ok, "two threads: one waits in accept() and recv(), the other calls meanwhile");
    if (c >= 0) close(c);
    if (u >= 0) close(u);
    if (l >= 0) close(l);
}

/* More short connections than netd has places: the finished ones make room. */
static void test_many(void)
{
    int l = socket(AF_INET, SOCK_STREAM, 0), n = 0;
    struct sockaddr_in sa = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    socklen_t sl = sizeof sa;
    if (l >= 0 && bind(l, (struct sockaddr *)&sa, sizeof sa) == 0 && listen(l, 2) == 0 &&
        getsockname(l, (struct sockaddr *)&sa, &sl) == 0)
        for (; n < 40; n++) {
            char b;
            int c = socket(AF_INET, SOCK_STREAM, 0);
            int ok = connect(c, (struct sockaddr *)&sa, sizeof sa) == 0;
            int s = ok ? accept(l, NULL, NULL) : -1;
            if (s >= 0) close(s);               /* the listener's side ends first */
            ok = s >= 0 && recv(c, &b, 1, 0) == 0;
            close(c);
            if (!ok) break;
        }
    char what[80];
    snprintf(what, sizeof what, "%d of 40 short connections in a row", n);
    check(n == 40, what);
    if (l >= 0) close(l);
}

/* ---- signals while netd holds the call ---- */
static volatile sig_atomic_t rang;
static void on_alarm(int sig) { (void)sig; rang++; }

/* SIGALRM in 200 ms, once; its handler with these flags. */
static void ring(int flags)
{
    struct sigaction a = { .sa_handler = on_alarm, .sa_flags = flags };
    struct itimerval t = { .it_value.tv_usec = 200000 };
    sigaction(SIGALRM, &a, NULL);
    rang = 0;
    setitimer(ITIMER_REAL, &t, NULL);
}

static int cut(long r)                          /* that call ended by the signal, in time? */
{
    return r == -1 && errno == EINTR && rang == 1;
}

static void *send_late(void *fd)
{
    sigset_t all;
    sigfillset(&all);
    pthread_sigmask(SIG_BLOCK, &all, NULL);     /* the signal is the main thread's */
    usleep(500000);
    send(*(int *)fd, "late", 4, 0);
    return NULL;
}

static void test_signals(void)
{
    int l = socket(AF_INET, SOCK_STREAM, 0), c = socket(AF_INET, SOCK_STREAM, 0), s = -1;
    struct sockaddr_in sa = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    socklen_t sl = sizeof sa;
    static char big[65536];
    char b[16];
    if (l < 0 || c < 0 || bind(l, (struct sockaddr *)&sa, sizeof sa) != 0 || listen(l, 2) != 0 ||
        getsockname(l, (struct sockaddr *)&sa, &sl) != 0) {
        check(0, "signals: a listener");
        return;
    }
    ring(0);
    check(cut(accept(l, NULL, NULL)), "a signal ends a waiting accept: EINTR");

    if (connect(c, (struct sockaddr *)&sa, sizeof sa) == 0)
        s = accept(l, NULL, NULL);
    ring(0);
    check(s >= 0 && cut(recv(s, b, sizeof b, 0)), "a signal ends a waiting recv: EINTR");
    struct pollfd p = { s, POLLIN, 0 };
    ring(0);
    check(cut(poll(&p, 1, 5000)), "a signal ends a waiting poll: EINTR");

    pthread_t t;
    if (s >= 0 && pthread_create(&t, NULL, send_late, &c) == 0) {
        ring(SA_RESTART);
        ssize_t n = recv(s, b, sizeof b, 0);
        check(n == 4 && !memcmp(b, "late", 4) && rang == 1, "with SA_RESTART recv goes on waiting");
        pthread_join(t, NULL);
    }

    /* Nobody reads: send waits for room until the signal, and then says how
       much it has sent. Exactly that must arrive. */
    size_t sent = 0, got = 0;
    int ok = s >= 0, stopped = 0;
    for (size_t i = 0; i < sizeof big; i++)
        big[i] = (char)(i * 7 + i / 251);
    for (int i = 0; ok && !stopped && i < 64; i++) {
        ring(0);
        ssize_t n = send(c, big, sizeof big, 0);
        if (n > 0) sent += (size_t)n;
        stopped = n != (ssize_t)sizeof big;
        ok = n > 0 || cut(n);
        ok = ok && (!stopped || rang == 1);
    }
    struct itimerval off = { 0 };
    setitimer(ITIMER_REAL, &off, NULL);
    shutdown(c, SHUT_WR);
    int same = 1;
    static char in[4096];
    for (ssize_t n; ok && (n = recv(s, in, sizeof in, 0)) > 0; got += (size_t)n)
        for (ssize_t i = 0; i < n; i++)
            if (in[i] != big[(got + (size_t)i) % sizeof big]) same = 0;
    char what[96];
    snprintf(what, sizeof what, "a signal ends a waiting send: %zu bytes sent, %zu arrived", sent, got);
    check(ok && stopped && same && sent == got, what);
    if (s >= 0) close(s);
    close(c);

    /* 192.0.2.1 is nobody's (RFC 5737). Some networks refuse it at once. */
    struct sockaddr_in no = { .sin_family = AF_INET, .sin_port = htons(9) };
    inet_pton(AF_INET, "192.0.2.1", &no.sin_addr);
    c = socket(AF_INET, SOCK_STREAM, 0);
    ring(0);
    int r = connect(c, (struct sockaddr *)&no, sizeof no);
    if (r < 0 && errno != EINTR)
        printf("socktest: SKIP a signal ends connect (%s at once)\n", strerror(errno));
    else
        check(cut(r) && connect(c, (struct sockaddr *)&sa, sizeof sa) == 0,
              "a signal ends a waiting connect, and the socket can connect again");
    setitimer(ITIMER_REAL, &off, NULL);
    signal(SIGALRM, SIG_DFL);
    close(c);
    close(l);
}

/* What the review of 2026-12-31 found: several threads on one socket or in
   poll(), and bind() that meant neither its port nor its address. */
static int early;
static int bound(int type, uint32_t ip, struct sockaddr_in *a)
{
    int s = socket(AF_INET, type, 0);
    socklen_t n = sizeof *a;
    *a = (struct sockaddr_in){ .sin_family = AF_INET, .sin_addr.s_addr = htonl(ip) };
    if (s < 0 || bind(s, (struct sockaddr *)a, sizeof *a) || getsockname(s, (struct sockaddr *)a, &n))
        return -1;
    return s;
}

static void *poll_one(void *arg)
{
    struct pollfd p = { *(int *)arg, POLLIN, 0 };
    if (poll(&p, 1, 700) != 0) __atomic_add_fetch(&early, 1, __ATOMIC_SEQ_CST);
    return NULL;
}

static void *accept_one(void *arg)
{
    int c = accept(*(int *)arg, NULL, NULL);
    if (c < 0 || write(c, "k", 1) != 1) __atomic_add_fetch(&early, 1, __ATOMIC_SEQ_CST);
    close(c);
    return NULL;
}

static void *recv_one(void *arg)
{
    char b[8];
    if (recv(*(int *)arg, b, sizeof b, 0) != 2) __atomic_add_fetch(&early, 1, __ATOMIC_SEQ_CST);
    return NULL;
}

static void test_threads_and_bind(void)
{
    struct sockaddr_in a, b;
    pthread_t t[12];
    int s[12];

    for (int i = 0; i < 12; i++) {
        s[i] = bound(SOCK_DGRAM, INADDR_LOOPBACK, &a);
        pthread_create(&t[i], NULL, poll_one, &s[i]);
    }
    for (int i = 0; i < 12; i++) pthread_join(t[i], NULL);
    for (int i = 0; i < 12; i++) close(s[i]);
    check(!early, "poll in 12 threads at once: none fails");

    int l = bound(SOCK_STREAM, INADDR_LOOPBACK, &a);
    check(l >= 0 && a.sin_port != 0, "bind to port 0: getsockname knows the port before listen");
    check(bound(SOCK_STREAM, INADDR_LOOPBACK, &b) >= 0 && b.sin_port != a.sin_port, "the next one has another");
    int again = socket(AF_INET, SOCK_STREAM, 0);
    check(bind(again, (struct sockaddr *)&a, sizeof a) == -1 && errno == EADDRINUSE,
          "bind to a port that is only bound: EADDRINUSE");
    close(again);
    early = 0;
    listen(l, 4);
    for (int i = 0; i < 3; i++) pthread_create(&t[i], NULL, accept_one, &l);
    usleep(100000);
    int got = 0;
    for (int i = 0; i < 3; i++) {
        char k = 0;
        int c = socket(AF_INET, SOCK_STREAM, 0);
        if (connect(c, (struct sockaddr *)&a, sizeof a) == 0 && read(c, &k, 1) == 1) got++;
        close(c);
    }
    if (got == 3)
        for (int i = 0; i < 3; i++) pthread_join(t[i], NULL);
    check(got == 3 && !early, "accept in 3 threads on one listener: one connection each");

    int u = bound(SOCK_DGRAM, INADDR_LOOPBACK, &b), w = socket(AF_INET, SOCK_DGRAM, 0);
    early = 0;
    for (int i = 0; i < 3; i++) pthread_create(&t[i], NULL, recv_one, &u);
    usleep(100000);
    for (int i = 0; i < 3; i++) sendto(w, "dg", 2, 0, (struct sockaddr *)&b, sizeof b);
    for (int i = 0; i < 3; i++) pthread_join(t[i], NULL);
    check(!early, "recv in 3 threads on one socket: one datagram each");

    /* From a bound port; and what is bound to one address answers there only. */
    int c = bound(SOCK_STREAM, INADDR_ANY, &b);
    struct sockaddr_in me;
    socklen_t n = sizeof me;
    check(c >= 0 && connect(c, (struct sockaddr *)&a, sizeof a) == 0 &&
          getsockname(c, (struct sockaddr *)&me, &n) == 0 && me.sin_port == b.sin_port,
          "bind, then connect: from that port");
    close(c);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK + 1);     /* 127.0.0.2 is us, too */
    c = socket(AF_INET, SOCK_STREAM, 0);
    check(connect(c, (struct sockaddr *)&a, sizeof a) == -1 && errno == ECONNREFUSED,
          "a listener on 127.0.0.1 is not reached at another address");
    close(c);
    a.sin_addr.s_addr = htonl(0xC6336401);              /* 198.51.100.1: nobody's */
    a.sin_port = 0;
    c = socket(AF_INET, SOCK_STREAM, 0);
    check(bind(c, (struct sockaddr *)&a, sizeof a) == -1 && errno == EADDRNOTAVAIL,
          "bind to an address that is not ours: EADDRNOTAVAIL");
    close(c);
    close(u);
    close(w);
    close(l);
}

int main(void)
{
    /* netd may still be starting; without a card it never does. */
    int s = -1;
    for (int i = 0; i < 40; i++) {
        s = socket(AF_INET, SOCK_DGRAM, 0);
        struct sockaddr_in sa = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
        if (s >= 0 && bind(s, (struct sockaddr *)&sa, sizeof sa) == 0) break;
        if (s >= 0) close(s);
        s = -1;
        if (errno != ENETDOWN) break;
        usleep(50000);
    }
    if (s < 0) {
        printf("socktest: SKIP no network (%s)\n", strerror(errno));
        return 0;
    }
    close(s);
    test_addresses();
    test_tcp_loopback();
    test_two_threads();
    test_many();
    test_signals();
    test_send_timeout();
    test_threads_and_bind();
    test_udp();
    test_lan();
    test_refused();
    test_select_timeout();
    test_http();
    test_https();
    return failures ? 1 : 0;
}
