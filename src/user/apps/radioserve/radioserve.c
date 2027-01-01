/*
 * radioserve - a pretend internet radio station on 127.0.0.1, for the
 * boot's radio test:
 *
 *   radioserve /bin/lua /apps/tests/share/lua/radiotest.lua
 *
 * serves in a thread, runs the command with the port added as its last
 * argument, waits for it and exits with its code. (So the server is not
 * one more program init keeps running: init has room for 16 children.)
 * The port is whatever bind gives. Without a network (netd found no card)
 * there is no loopback either: it says SKIP and runs nothing. One client
 * at a time:
 *
 *   /stream.mp3  audio/mpeg, icy-name "LeptOS Test FM", icy-genre "Test",
 *                icy-br 128; test-523hz.mp3 three times over, sent in
 *                1000-byte pieces 20 ms apart (a slow network). Asked
 *                with "Icy-MetaData: 1": a metadata block every 8000 bytes,
 *                StreamTitle 'Song A', then 'Song B', ...
 *   /stream.ogg  application/ogg: /tmp/tone.ogg, no metadata
 *   /list.m3u    an M3U naming /stream.mp3
 *   /list.pls    a PLS naming /stream.ogg
 *   /icy         the same as /stream.mp3, the answer beginning "ICY 200 OK", as
 *                old SHOUTcast servers say it
 *   /drop        a station whose connection breaks after 70 KB of sound, five
 *                times; then 404
 *   /aac         audio/aacp: a format the radio refuses
 *   anything else: 404
 */
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <spawn.h>
#include <sys/wait.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define METAINT 8000

static int port;
static size_t mp3_len, ogg_len;
static unsigned char *mp3, *ogg;

static unsigned char *load(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    *len = (size_t)ftell(f);
    fseek(f, 0, SEEK_SET);
    unsigned char *b = malloc(*len ? *len : 1);
    if (b && fread(b, 1, *len, f) != *len) { free(b); b = NULL; }
    fclose(f);
    return b;
}

static int send_all(int fd, const void *p, size_t n)
{
    const char *c = p;
    while (n > 0) {
        ssize_t k = send(fd, c, n, 0);
        if (k <= 0) return -1;
        c += k;
        n -= (size_t)k;
    }
    return 0;
}

static int send_str(int fd, const char *s) { return send_all(fd, s, strlen(s)); }

/* The body, `times` times over, slowly; with metadata if asked. */
static void stream(int fd, const unsigned char *data, size_t len, int times, int meta)
{
    size_t until = METAINT;
    int song = 0;
    for (int t = 0; t < times; t++) {
        size_t pos = 0;
        while (pos < len) {
            size_t n = len - pos < 1000 ? len - pos : 1000;
            if (meta && n > until) n = until;
            if (send_all(fd, data + pos, n) < 0) return;
            pos += n;
            if (meta && (until -= n) == 0) {
                char block[1 + 64];
                memset(block, 0, sizeof block);
                snprintf(block + 1, 64, "StreamTitle='Song %c';", 'A' + song++ % 26);
                block[0] = 4;                       /* 4 * 16 = 64 bytes */
                if (send_all(fd, block, sizeof block) < 0) return;
                until = METAINT;
            }
            usleep(20000);
        }
    }
}

static void *serve(void *arg)
{
    int s = (int)(long)arg;
    for (;;) {
        int c = accept(s, NULL, NULL);
        if (c < 0) continue;
        char req[2048];
        size_t got = 0;
        while (got < sizeof req - 1) {               /* up to the blank line */
            ssize_t k = recv(c, req + got, sizeof req - 1 - got, 0);
            if (k <= 0) break;
            got += (size_t)k;
            req[got] = '\0';
            if (strstr(req, "\r\n\r\n")) break;
        }
        req[got] = '\0';
        char path[256] = "";
        sscanf(req, "GET %255s", path);
        int meta = strstr(req, "Icy-MetaData: 1") != NULL || strstr(req, "icy-metadata: 1") != NULL;
        printf("radioserve: GET %s%s\n", path, meta ? " (metadata)" : "");
        static int drops;
        if (!strcmp(path, "/drop") && mp3 && drops++ < 5) {
            /* (a length it does not keep to: a break, not an end) */
            if (send_str(c, "HTTP/1.0 200 OK\r\nContent-Type: audio/mpeg\r\nContent-Length: 9000000\r\n\r\n") == 0)
                for (size_t sent = 0; sent < 70 * 1024; sent += mp3_len)
                    if (send_all(c, mp3, mp3_len) < 0) break;
        } else if ((!strcmp(path, "/stream.mp3") || !strcmp(path, "/icy")) && mp3) {
            char h[256];
            snprintf(h, sizeof h, "%s 200 OK\r\nContent-Type: audio/mpeg\r\nicy-name: LeptOS Test FM\r\n"
                     "icy-genre: Test\r\nicy-br: 128\r\n%s\r\n", path[1] == 'i' ? "ICY" : "HTTP/1.0", meta ? "icy-metaint: 8000\r\n" : "");
            if (send_str(c, h) == 0) stream(c, mp3, mp3_len, 3, meta);
        } else if (!strcmp(path, "/stream.ogg") && ogg) {
            if (send_str(c, "HTTP/1.0 200 OK\r\nContent-Type: application/ogg\r\n\r\n") == 0)
                stream(c, ogg, ogg_len, 1, 0);
        } else if (!strcmp(path, "/list.m3u")) {
            char b[256];
            snprintf(b, sizeof b, "HTTP/1.0 200 OK\r\nContent-Type: audio/x-mpegurl\r\n\r\n"
                     "#EXTM3U\r\n#EXTINF:-1,LeptOS Test FM\r\nhttp://127.0.0.1:%d/stream.mp3\r\n", port);
            send_str(c, b);
        } else if (!strcmp(path, "/list.pls")) {
            char b[256];
            snprintf(b, sizeof b, "HTTP/1.0 200 OK\r\nContent-Type: audio/x-scpls\r\n\r\n"
                     "[playlist]\nFile1=http://127.0.0.1:%d/stream.ogg\nTitle1=Tone\nNumberOfEntries=1\n", port);
            send_str(c, b);
        } else if (!strcmp(path, "/aac")) {
            if (send_str(c, "HTTP/1.0 200 OK\r\nContent-Type: audio/aacp\r\n\r\n") == 0) {
                static const unsigned char junk[4096];
                send_all(c, junk, sizeof junk);
            }
        } else {
            send_str(c, "HTTP/1.0 404 Not Found\r\nContent-Type: text/plain\r\n\r\nno such thing\n");
        }
        close(c);
    }
    return NULL;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        printf("usage: radioserve command [args]   (the port is added at the end)\n");
        return 2;
    }
    mp3 = load("/usr/share/sounds/test-523hz.mp3", &mp3_len);
    ogg = load("/tmp/tone.ogg", &ogg_len);
    /* netd may still be starting (as socktest finds). */
    int s = -1;
    struct sockaddr_in a;
    for (int i = 0; i < 40 && s < 0; i++) {
        s = socket(AF_INET, SOCK_STREAM, 0);
        memset(&a, 0, sizeof a);
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        socklen_t al = sizeof a;
        if (s >= 0 && bind(s, (struct sockaddr *)&a, sizeof a) == 0 && listen(s, 4) == 0 &&
            getsockname(s, (struct sockaddr *)&a, &al) == 0)
            break;
        if (s >= 0) close(s);
        s = -1;
        usleep(50000);
    }
    if (s < 0 && errno == ENETDOWN) {
        /* No card: netd does nothing, so there is no loopback either. */
        printf("radioserve: SKIP no network (netd has no card, so no loopback)\n");
        return 0;
    }
    if (s < 0) {
        printf("radioserve: FAIL cannot listen on 127.0.0.1 (errno %d)\n", errno);
        return 1;
    }
    port = ntohs(a.sin_port);
    printf("radioserve: listening on 127.0.0.1:%d\n", port);
    pthread_t t;
    if (pthread_create(&t, NULL, serve, (void *)(long)s) != 0) {
        printf("radioserve: FAIL no thread\n");
        return 1;
    }
    /* The command, with the port as its last argument. */
    char portarg[16];
    snprintf(portarg, sizeof portarg, "%d", port);
    char *args[32];
    int n = 0;
    for (int i = 1; i < argc && n < 30; i++) args[n++] = argv[i];
    args[n++] = portarg;
    args[n] = NULL;
    pid_t pid;
    int err = posix_spawn(&pid, args[0], NULL, NULL, args, NULL);
    if (err != 0) {
        printf("radioserve: FAIL cannot start %s (%d)\n", args[0], err);
        return 1;
    }
    int status = 0;
    waitpid(pid, &status, 0);
    /* The server thread is left in accept: the process ends with it. */
    return WIFEXITED(status) ? WEXITSTATUS(status) : 1;
}
