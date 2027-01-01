/*
 * nc - netcat: raw TCP and UDP, in either direction.
 *
 *   nc [-v] [-u] [-w s] host port        connect, then copy keyboard <-> network
 *   nc -l [-v] [-u] [-w s] [-p] port     wait for one connection (or datagrams)
 *   nc -z [-v] host port[-port]          is anything listening? (a port scan)
 *
 *   -u     UDP instead of TCP: each line typed is one datagram
 *   -v     say what happens (on stderr)
 *   -w s   after the input ends, wait at most s seconds for the other side
 *          (and with -z: give each port s seconds)
 *
 * Unlike telnet it sends exactly what is typed (lines end with '\n') and
 * shows exactly what comes. With input from a file instead of the
 * keyboard, the file is sent; at its end we say so (shutdown) and wait for
 * the other side to finish.
 *
 * Exit code: 0 ok (with -z: something is open), 1 failure, 2 usage.
 */

#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>

#include "termline.h"

static int verbose;

static long long now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void say(const char *fmt, const char *a, unsigned b)
{
    if (verbose) {
        fprintf(stderr, fmt, a, b);
        fflush(stderr);
    }
}

static int resolve(const char *host, uint32_t *ip)
{
    struct addrinfo hints = { .ai_family = AF_INET }, *ai;
    int e = getaddrinfo(host, NULL, &hints, &ai);
    if (e) {
        fprintf(stderr, "nc: %s: %s\n", host, gai_strerror(e));
        return -1;
    }
    *ip = ((struct sockaddr_in *)ai->ai_addr)->sin_addr.s_addr;
    freeaddrinfo(ai);
    return 0;
}

static int send_all(int s, const void *p, size_t n)
{
    const char *c = p;
    while (n) {
        ssize_t w = send(s, c, n, 0);
        if (w <= 0) return -1;
        c += w;
        n -= (size_t)w;
    }
    return 0;
}

/* Keyboard (or file) <-> socket, until the other side ends or we do.
   For UDP, `peer` is where lines go (it may be learnt from what arrives). */
static int relay(int s, int udp, struct sockaddr_in *peer, int have_peer, int wait_s)
{
    int tty = tl_start(), input_done = 0;
    long long done_at = 0;
    unsigned char buf[4096];
    for (;;) {
        struct pollfd p = { s, POLLIN, 0 };
        int timeout = tty || !input_done ? 30 : wait_s > 0 ? 100 : -1;
        if (poll(&p, 1, timeout) > 0) {
            struct sockaddr_in from;
            socklen_t fl = sizeof from;
            ssize_t n = udp ? recvfrom(s, buf, sizeof buf, 0, (struct sockaddr *)&from, &fl)
                            : recv(s, buf, sizeof buf, 0);
            if (n < 0 && errno != EAGAIN && errno != EINTR) {
                int err = errno;
                tl_stop();
                fprintf(stderr, "nc: receive: %s\n", strerror(err));
                return 1;
            }
            if (n == 0 && !udp) break;          /* they finished */
            if (n > 0) {
                if (udp && !have_peer) {        /* answer whoever spoke */
                    *peer = from;
                    have_peer = 1;
                    char ip[INET_ADDRSTRLEN];
                    inet_ntop(AF_INET, &from.sin_addr, ip, sizeof ip);
                    say("nc: datagrams from %s port %u\n", ip, ntohs(from.sin_port));
                }
                if (tl_output(buf, (size_t)n) < 0) {
                    int err = errno;
                    tl_stop();
                    fprintf(stderr, "nc: write: %s\n", strerror(err));
                    return 1;
                }
            }
        }
        if (input_done) {
            if (tty) {                          /* Ctrl-C still ends it */
                int key = tl_read((char *)buf, sizeof buf);
                if (key == TL_ESCAPE || key == TL_INTERRUPT) break;
            }
            if (wait_s > 0 && now_ms() - done_at > wait_s * 1000LL) break;
            continue;
        }
        char line[2048];
        int got = tl_read(line, sizeof line);
        if (got == TL_ESCAPE || got == TL_INTERRUPT) break;
        if (got == TL_EOF) {
            if (!udp) shutdown(s, SHUT_WR);     /* "that was all": they may still answer */
            input_done = 1;
            done_at = now_ms();
            continue;
        }
        if (got > 0) {
            int r = udp ? (have_peer ? (int)sendto(s, line, (size_t)got, 0,
                                                   (struct sockaddr *)peer, sizeof *peer) : 0)
                        : send_all(s, line, (size_t)got);
            if (r < 0) {
                tl_stop();
                fprintf(stderr, "nc: send: %s\n", strerror(errno));
                return 1;
            }
        }
    }
    tl_stop();
    return 0;
}

static int scan(const char *host, const char *ports)
{
    uint32_t ip;
    if (resolve(host, &ip) < 0) return 1;
    char *end;
    long lo = strtol(ports, &end, 10), hi = lo;
    if (*end == '-') hi = strtol(end + 1, &end, 10);
    if (*end || lo < 1 || hi > 65535 || lo > hi) {
        fprintf(stderr, "nc: bad port range '%s'\n", ports);
        return 2;
    }
    int open_count = 0;
    for (long port = lo; port <= hi; port++) {
        int s = socket(AF_INET, SOCK_STREAM, 0);
        struct sockaddr_in sa = { .sin_family = AF_INET, .sin_port = htons((uint16_t)port),
                                  .sin_addr.s_addr = ip };
        int ok = connect(s, (struct sockaddr *)&sa, sizeof sa) == 0;
        int err = errno;
        close(s);
        if (ok) {
            open_count++;
            printf("%s port %ld (tcp) open\n", host, port);
        } else if (verbose) {
            printf("%s port %ld (tcp) %s\n", host, port,
                   err == ECONNREFUSED ? "closed (refused)" : err == ETIMEDOUT ? "no answer (filtered?)"
                                                            : strerror(err));
        }
        fflush(stdout);
    }
    return open_count ? 0 : 1;
}

static void usage(void)
{
    fprintf(stderr, "usage: nc [-v] [-u] [-w s] host port\n"
                    "       nc -l [-v] [-u] [-w s] [-p] port\n"
                    "       nc -z [-v] host port[-port]\n");
}

int main(int argc, char **argv)
{
    setvbuf(stderr, NULL, _IOLBF, BUFSIZ);     /* a message in one write, not in pieces */
    int listen_mode = 0, udp = 0, zero = 0, wait_s = 0;
    const char *args[2];
    int nargs = 0;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (a[0] == '-' && a[1]) {
            for (const char *f = a + 1; *f; f++) {
                if (*f == 'l') listen_mode = 1;
                else if (*f == 'u') udp = 1;
                else if (*f == 'v') verbose = 1;
                else if (*f == 'z') zero = 1;
                else if (*f == 'p') {}              /* "-l -p port": the port follows anyway */
                else if (*f == 'w' && !f[1] && i + 1 < argc) wait_s = atoi(argv[++i]);
                else { usage(); return 2; }
            }
        } else if (nargs < 2) {
            args[nargs++] = a;
        } else {
            usage();
            return 2;
        }
    }
    if (zero) {
        if (nargs != 2) { usage(); return 2; }
        return scan(args[0], args[1]);
    }

    struct sockaddr_in sa = { .sin_family = AF_INET };
    if (listen_mode) {
        if (nargs != 1) { usage(); return 2; }
        sa.sin_port = htons((uint16_t)atoi(args[0]));
        sa.sin_addr.s_addr = htonl(INADDR_ANY);
    } else {
        if (nargs != 2) { usage(); return 2; }
        if (resolve(args[0], &sa.sin_addr.s_addr) < 0) return 1;
        sa.sin_port = htons((uint16_t)atoi(args[1]));
    }
    if (!sa.sin_port) {
        fprintf(stderr, "nc: bad port\n");
        return 2;
    }
    int s = socket(AF_INET, udp ? SOCK_DGRAM : SOCK_STREAM, 0);
    if (s < 0) {
        fprintf(stderr, "nc: socket: %s\n", strerror(errno));
        return 1;
    }

    if (listen_mode) {
        if (bind(s, (struct sockaddr *)&sa, sizeof sa) < 0 || (!udp && listen(s, 1) < 0)) {
            fprintf(stderr, "nc: port %u: %s\n", ntohs(sa.sin_port), strerror(errno));
            return 1;
        }
        say("nc: listening on %s port %u\n", udp ? "udp" : "tcp", ntohs(sa.sin_port));
        if (udp)
            return relay(s, 1, &sa, 0, wait_s);
        struct sockaddr_in from;
        socklen_t fl = sizeof from;
        int c = accept(s, (struct sockaddr *)&from, &fl);
        if (c < 0) {
            fprintf(stderr, "nc: accept: %s\n", strerror(errno));
            return 1;
        }
        close(s);
        char ip[INET_ADDRSTRLEN];
        inet_ntop(AF_INET, &from.sin_addr, ip, sizeof ip);
        say("nc: connection from %s port %u\n", ip, ntohs(from.sin_port));
        int r = relay(c, 0, NULL, 0, wait_s);
        close(c);
        return r;
    }

    if (connect(s, (struct sockaddr *)&sa, sizeof sa) < 0) {
        fprintf(stderr, "nc: %s port %s: %s\n", args[0], args[1], strerror(errno));
        return 1;
    }
    say("nc: connected to %s port %u\n", args[0], ntohs(sa.sin_port));
    int r = relay(s, udp, &sa, 1, wait_s);
    close(s);
    return r;
}
