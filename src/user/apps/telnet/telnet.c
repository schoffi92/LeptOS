/*
 * telnet - talk to a TCP server by hand.
 *
 *   telnet host [port]          (port 23, the telnet service, if not given)
 *
 * Mostly a diagnostic tool: "telnet example.com 80" shows whether a server
 * takes connections at all, and lets you type a request yourself:
 *
 *   GET / HTTP/1.0
 *   Host: example.com
 *   (an empty line)
 *
 * What you type is sent a line at a time, ending CR LF as the protocols
 * expect; what comes back is shown as it comes. Ctrl-] or Ctrl-C ends the
 * session; Ctrl-D on an empty line says "no more from me" and waits for
 * the server to finish.
 *
 * To port 23 it also speaks a little of the Telnet protocol (RFC 854):
 * the server's option requests (IAC DO/WILL ...) are all politely refused,
 * and kept off the screen.
 *
 * Exit code: 0 after a connection, 1 if none could be made, 2 usage.
 */

#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <sys/socket.h>

#include "termline.h"

#define IAC  255
#define DONT 254
#define DO   253
#define WONT 252
#define WILL 251
#define SB   250
#define SE   240

static int sock;
static int telnet_proto;                /* port 23: handle IAC sequences */

static void send_all(const void *p, size_t n)
{
    const char *c = p;
    while (n) {
        ssize_t w = send(sock, c, n, 0);
        if (w <= 0) return;
        c += w;
        n -= (size_t)w;
    }
}

/* Remove Telnet commands from what came in, answering option requests
   with "no". The state survives between calls: a command may be split. */
static size_t strip_iac(unsigned char *d, size_t n)
{
    static int state;                   /* 0 data, 1 after IAC, 2 option byte, 3 in SB, 4 IAC in SB */
    static unsigned char verb;
    size_t out = 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = d[i];
        switch (state) {
        case 0:
            if (c == IAC) state = 1;
            else d[out++] = c;
            break;
        case 1:
            if (c == IAC) { d[out++] = IAC; state = 0; }            /* an escaped 255 */
            else if (c >= WILL && c <= DONT) { verb = c; state = 2; }
            else if (c == SB) state = 3;
            else state = 0;                                         /* a two-byte command */
            break;
        case 2: {
            unsigned char no[3] = { IAC, (verb == DO || verb == DONT) ? WONT : DONT, c };
            if (verb == DO || verb == WILL)
                send_all(no, 3);        /* we do no options, and want none */
            state = 0;
            break;
        }
        case 3:
            if (c == IAC) state = 4;
            break;
        case 4:
            state = c == SE ? 0 : 3;
            break;
        }
    }
    return out;
}

int main(int argc, char **argv)
{
    setvbuf(stderr, NULL, _IOLBF, BUFSIZ);     /* a message in one write, not in pieces */
    if (argc < 2 || argc > 3 || argv[1][0] == '-') {
        fprintf(stderr, "usage: telnet host [port]\n");
        return 2;
    }
    const char *host = argv[1], *port = argc > 2 ? argv[2] : "23";
    telnet_proto = !strcmp(port, "23") || !strcmp(port, "telnet");
    struct addrinfo hints = { .ai_family = AF_INET, .ai_socktype = SOCK_STREAM }, *ai;
    int e = getaddrinfo(host, port, &hints, &ai);
    if (e) {
        fprintf(stderr, "telnet: %s: %s\n", host, gai_strerror(e));
        return 1;
    }
    char ip[INET_ADDRSTRLEN];
    inet_ntop(AF_INET, &((struct sockaddr_in *)ai->ai_addr)->sin_addr, ip, sizeof ip);
    printf("Trying %s...\n", ip);
    fflush(stdout);
    sock = socket(AF_INET, SOCK_STREAM, 0);
    if (sock < 0 || connect(sock, ai->ai_addr, ai->ai_addrlen) < 0) {
        fprintf(stderr, "telnet: Unable to connect to remote host: %s\n", strerror(errno));
        freeaddrinfo(ai);
        return 1;
    }
    freeaddrinfo(ai);
    printf("Connected to %s.\nEscape character is '^]'.\n", host);
    fflush(stdout);

    int tty = tl_start();
    int input_done = 0;
    unsigned char buf[4096];
    for (;;) {
        /* The server first, waiting a little (that is our pace for the
           keyboard too); without a terminal, as long as it takes. */
        struct pollfd p = { sock, POLLIN, 0 };
        int r = poll(&p, 1, tty || !input_done ? 30 : -1);
        if (r > 0) {
            ssize_t n = recv(sock, buf, sizeof buf, 0);
            if (n <= 0) {
                tl_stop();
                close(sock);
                printf("%sConnection closed by foreign host.\n", n < 0 ? "Connection lost. " : "");
                return 0;
            }
            size_t m = telnet_proto ? strip_iac(buf, (size_t)n) : (size_t)n;
            if (tl_output(buf, m) < 0) {
                tl_stop();
                fprintf(stderr, "telnet: write: %s\n", strerror(errno));
                return 1;
            }
        }
        if (input_done && !tty)
            continue;
        char line[1100];
        int got = tl_read(line, sizeof line - 1);
        if (got == TL_ESCAPE || got == TL_INTERRUPT) {
            tl_stop();
            printf("\ntelnet> quit\nConnection closed.\n");
            close(sock);
            return 0;
        }
        if (got == TL_EOF) {
            shutdown(sock, SHUT_WR);    /* no more from us; their answer still comes */
            input_done = 1;
            continue;
        }
        if (got > 0) {                  /* each '\n' goes out as CR LF */
            char out[2200];
            size_t o = 0;
            for (int i = 0; i < got; i++) {
                if (line[i] == '\n' && (i == 0 || line[i - 1] != '\r')) out[o++] = '\r';
                out[o++] = line[i];
            }
            send_all(out, o);
        }
    }
}
