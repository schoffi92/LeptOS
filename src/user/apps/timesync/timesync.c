/*
 * timesync - set the clock from a time server on the internet (SNTP,
 * RFC 4330: the simple form of NTP).
 *
 *   timesync              the service (launch.list, root): set the clock
 *                         once the network is up, then again every
 *                         interval, as long as /etc/timesync allows
 *   timesync -q [SERVER]  set it once now (root: sudo timesync -q) and say
 *                         by how much it was off
 *   timesync -n [SERVER]  only ask: the server's time and how far ours is
 *                         from it (anyone)
 *   timesync -s           the last result (/var/lib/timesync/status)
 *
 * /etc/timesync (Settings > Date and Time writes it):
 *
 *   enabled=yes           no: the service leaves the clock alone
 *   server=pool.ntp.org   servers, tried in order until one answers
 *   server=time.cloudflare.com
 *   interval=3600         seconds between settings (at least 60)
 *
 * The service reads the file again every minute, so turning it on takes
 * effect within a minute. Until a server answers (the network may not be
 * up yet) it tries again after 15 seconds, then 30, 60 and so on up to the
 * interval.
 *
 * One exchange: we send a 48-byte request whose transmit time is a random
 * number, which the server must echo (a forged answer cannot know it).
 * The answer carries the server's receive time T2 and transmit time T3;
 * with our send and receive times T1 and T4:
 *
 *   offset = ((T2 - T1) + (T3 - T4)) / 2     how far our clock is behind
 *   delay  = (T4 - T1) - (T3 - T2)           the round trip on the wire
 *
 * The clock is set to now + offset (clock_settime: the rtc driver, which
 * writes the chip too). An offset under 50 ms is left alone. Of three
 * exchanges with a server, the one with the least delay counts.
 *
 * Exit status: 0, 1 if no server answered or the clock could not be set,
 * 2 on wrong usage.
 */

#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define CONFIG_FILE "/etc/timesync"
#define STATUS_DIR  "/var/lib/timesync"
#define STATUS_FILE STATUS_DIR "/status"
#define MAX_SERVERS 8
#define NTP_UNIX_DIFF 2208988800LL      /* 1900-01-01 to 1970-01-01, seconds */
#define SMALL_NS    50000000LL          /* 50 ms: left alone */
#define NS          1000000000LL

struct config {
    int enabled;
    char servers[MAX_SERVERS][128];
    int nservers;
    int interval;
};

static void read_config(struct config *c)
{
    c->enabled = 1;
    c->nservers = 0;
    c->interval = 3600;
    FILE *f = fopen(CONFIG_FILE, "r");
    char line[256];
    while (f && fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n#")] = '\0';
        char *v = strchr(line, '=');
        if (!v)
            continue;
        *v++ = '\0';
        while (*v == ' ' || *v == '\t')
            v++;
        size_t n = strlen(v);
        while (n && (v[n - 1] == ' ' || v[n - 1] == '\t'))
            v[--n] = '\0';
        if (!strcmp(line, "enabled"))
            c->enabled = !strcmp(v, "yes") || !strcmp(v, "1") || !strcmp(v, "true");
        else if (!strcmp(line, "server") && n && n < sizeof c->servers[0] && c->nservers < MAX_SERVERS)
            strcpy(c->servers[c->nservers++], v);
        else if (!strcmp(line, "interval"))
            c->interval = atoi(v) < 60 ? 60 : atoi(v);
    }
    if (f)
        fclose(f);
    if (!c->nservers) {
        strcpy(c->servers[0], "pool.ntp.org");
        c->nservers = 1;
    }
}

static int64_t wall_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (int64_t)ts.tv_sec * NS + ts.tv_nsec;
}

static uint32_t be32(const unsigned char *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

/* An NTP timestamp (seconds since 1900 and a 32-bit fraction) as
   nanoseconds since 1970. The seconds wrap in 2036: a small value is
   taken as after that (era 1). */
static int64_t ntp_to_ns(const unsigned char *p)
{
    int64_t sec = be32(p);
    if (sec < 0x80000000LL)
        sec += 0x100000000LL;
    return (sec - NTP_UNIX_DIFF) * NS + (int64_t)(((uint64_t)be32(p + 4) * NS) >> 32);
}

struct result {
    int64_t offset_ns, delay_ns;
    int stratum;
    char address[INET_ADDRSTRLEN];
    char error[160];
};

/* Three exchanges with `server`; the one with the least delay into r.
   0, or -1 with r->error saying why. */
static int ask(const char *server, struct result *r)
{
    memset(r, 0, sizeof *r);
    struct addrinfo hints = { .ai_family = AF_INET, .ai_socktype = SOCK_DGRAM }, *ai = NULL;
    if (getaddrinfo(server, "123", &hints, &ai) != 0 || !ai) {
        snprintf(r->error, sizeof r->error, "%s: name not found (is the network up?)", server);
        return -1;
    }
    struct sockaddr_in to = *(struct sockaddr_in *)ai->ai_addr;
    freeaddrinfo(ai);
    inet_ntop(AF_INET, &to.sin_addr, r->address, sizeof r->address);
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) {
        snprintf(r->error, sizeof r->error, "no socket: %s", strerror(errno));
        return -1;
    }
    struct timeval tv = { 2, 0 };
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    int got = 0;
    snprintf(r->error, sizeof r->error, "%s (%s): no answer", server, r->address);
    for (int attempt = 0; attempt < 3; attempt++) {
        unsigned char q[48] = { 0x23 }, a[68];     /* LI 0, version 4, mode 3 (client) */
        getentropy(q + 40, 8);                     /* the transmit time: a nonce */
        int64_t t1 = wall_ns();
        if (sendto(s, q, sizeof q, 0, (struct sockaddr *)&to, sizeof to) != (ssize_t)sizeof q) {
            snprintf(r->error, sizeof r->error, "%s: cannot send: %s", server, strerror(errno));
            break;
        }
        ssize_t n;
        for (;;) {      /* until ours comes, or the time is up */
            n = recv(s, a, sizeof a, 0);
            if (n < 0 || (n >= 48 && memcmp(a + 24, q + 40, 8) == 0))
                break;
        }
        int64_t t4 = wall_ns();
        if (n < 48)
            continue;
        int li = a[0] >> 6, mode = a[0] & 7, stratum = a[1];
        if (mode != 4) {
            snprintf(r->error, sizeof r->error, "%s: not a server's answer", server);
            continue;
        }
        if (stratum == 0) {             /* a "kiss of death": go away (RATE, DENY) */
            snprintf(r->error, sizeof r->error, "%s: refused (%.4s)", server, (const char *)a + 12);
            break;
        }
        if (li == 3 || stratum > 15) {
            snprintf(r->error, sizeof r->error, "%s: its own clock is not set", server);
            continue;
        }
        int64_t t2 = ntp_to_ns(a + 32), t3 = ntp_to_ns(a + 40);
        int64_t offset = ((t2 - t1) + (t3 - t4)) / 2, delay = (t4 - t1) - (t3 - t2);
        if (delay < 0)
            delay = 0;
        if (!got || delay < r->delay_ns) {
            r->offset_ns = offset;
            r->delay_ns = delay;
            r->stratum = stratum;
        }
        got = 1;
    }
    close(s);
    if (got)
        r->error[0] = '\0';
    return got ? 0 : -1;
}

/* Each server in turn until one answers. */
static int ask_any(const struct config *c, const char *only, struct result *r, const char **used)
{
    if (only) {
        *used = only;
        return ask(only, r);
    }
    for (int i = 0; i < c->nservers; i++) {
        *used = c->servers[i];
        if (ask(c->servers[i], r) == 0)
            return 0;
    }
    return -1;
}

static void write_status(const char *server, const struct result *r, int ok, int set)
{
    mkdir(STATUS_DIR, 0755);
    FILE *f = fopen(STATUS_FILE ".new", "w");
    if (!f)
        return;
    fprintf(f, "# timesync's last try (timesync -s)\n");
    fprintf(f, "time=%lld\n", (long long)time(NULL));
    fprintf(f, "result=%s\n", ok ? (set ? "set" : "close enough") : "failed");
    fprintf(f, "server=%s\n", server ? server : "");
    if (ok) {
        fprintf(f, "address=%s\nstratum=%d\n", r->address, r->stratum);
        fprintf(f, "offset_ms=%lld\ndelay_ms=%lld\n", (long long)(r->offset_ns / 1000000),
                (long long)(r->delay_ns / 1000000));
    } else {
        fprintf(f, "error=%s\n", r->error);
    }
    if (fclose(f) == 0)
        rename(STATUS_FILE ".new", STATUS_FILE);
}

/* "3595.053 s ahead", "0.017 s behind": our clock against the server's. */
static const char *off_text(int64_t offset_ns, char *buf, size_t cap)
{
    int64_t a = offset_ns < 0 ? -offset_ns : offset_ns;
    snprintf(buf, cap, "%lld.%03lld s %s", (long long)(a / NS), (long long)(a % NS / 1000000),
             offset_ns < 0 ? "ahead" : "behind");
    return buf;
}

static void print_offset(const char *server, const struct result *r)
{
    char when[64];
    time_t t = (time_t)((wall_ns() + r->offset_ns) / NS);
    strftime(when, sizeof when, "%Y-%m-%d %H:%M:%S %Z", localtime(&t));
    char off[48];
    printf("%s (%s, stratum %d): %s; our clock is %s (round trip %lld ms)\n", server,
           r->address, r->stratum, when, off_text(r->offset_ns, off, sizeof off),
           (long long)(r->delay_ns / 1000000));
}

/* Ask, and set the clock if it is off by 50 ms or more. 0, or -1. */
static int sync_once(const struct config *c, const char *only, int verbose)
{
    struct result r;
    const char *server = NULL;
    if (ask_any(c, only, &r, &server) < 0) {
        if (verbose)
            fprintf(stderr, "timesync: %s\n", r.error);
        write_status(server, &r, 0, 0);
        return -1;
    }
    int set = r.offset_ns >= SMALL_NS || r.offset_ns <= -SMALL_NS;
    if (set) {
        int64_t now = wall_ns() + r.offset_ns;
        struct timespec ts = { .tv_sec = (time_t)(now / NS), .tv_nsec = (long)(now % NS) };
        if (clock_settime(CLOCK_REALTIME, &ts) != 0) {
            snprintf(r.error, sizeof r.error, "cannot set the clock: %s%s", strerror(errno),
                     errno == EPERM ? " (only root can: sudo timesync -q)" : "");
            if (verbose)
                fprintf(stderr, "timesync: %s\n", r.error);
            write_status(server, &r, 0, 0);
            return -1;
        }
    }
    write_status(server, &r, 1, set);
    char off[48];
    off_text(r.offset_ns, off, sizeof off);
    if (set)
        printf("timesync: the clock was %s; set from %s (%s)\n", off, server, r.address);
    else
        printf("timesync: the clock is right (%s) by %s (%s)\n", off, server, r.address);
    fflush(stdout);
    return 0;
}

static int status(void)
{
    FILE *f = fopen(STATUS_FILE, "r");
    if (!f) {
        printf("timesync has not run yet\n");
        return 1;
    }
    char line[256];
    while (fgets(line, sizeof line, f))
        if (line[0] != '#')
            fputs(line, stdout);
    fclose(f);
    return 0;
}

/* The service: forever. */
__attribute__((noreturn)) static void service(void)
{
    int wait_s = 0, backoff = 15;
    for (;;) {
        struct config c;
        read_config(&c);
        if (c.enabled && wait_s <= 0) {
            if (sync_once(&c, NULL, 0) == 0) {
                wait_s = c.interval;
                backoff = 15;
            } else {
                wait_s = backoff;
                backoff = backoff * 2 > c.interval ? c.interval : backoff * 2;
            }
        }
        /* Sleep a minute at most, then read the file again: a change
           (turned on, a shorter interval) counts within a minute. */
        int step = c.enabled && wait_s > 0 && wait_s < 60 ? wait_s : 60;
        sleep((unsigned)step);
        wait_s -= step;
        if (!c.enabled)
            wait_s = 0;         /* turned on again: at once */
    }
}

static void usage(void)
{
    fprintf(stderr, "usage: timesync [-q [SERVER] | -n [SERVER] | -s]\n");
    exit(2);
}

int main(int argc, char **argv)
{
    struct config c;
    read_config(&c);
    if (argc == 1)
        service();
    if (argc > 3 || argv[1][0] != '-' || argv[1][2])
        usage();
    const char *only = argc == 3 ? argv[2] : NULL;
    switch (argv[1][1]) {
    case 'q':
        return sync_once(&c, only, 1) < 0;
    case 'n': {
        struct result r;
        const char *server = NULL;
        if (ask_any(&c, only, &r, &server) < 0) {
            fprintf(stderr, "timesync: %s\n", r.error);
            return 1;
        }
        print_offset(server, &r);
        return 0;
    }
    case 's':
        if (argc != 2)
            usage();
        return status();
    default:
        usage();
    }
    return 2;
}
