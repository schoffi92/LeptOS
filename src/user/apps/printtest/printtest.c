/*
 * printtest - checks of libprint (docs/printing.md): IPP's packing, what
 * printers tell of themselves, pixels, and whole jobs, sent to a small
 * printer that this program plays itself on 127.0.0.1.
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <unistd.h>

#include "print_in.h"

const size_t posix_stack_size = 2u << 20;

static int bad;
static void check(int ok, const char *what)
{
    printf("printtest: %s %s\n", ok ? "PASS" : "FAIL", what);
    fflush(stdout);
    bad += !ok;
}

/* ---- The printer -------------------------------------------------------------------- */

static struct {
    int s, port, udp, udpport;
    int formats, busy, hang, state, told, cancelled, jobs, asked;
    uint8_t *job;                       /* the last request with a document */
    size_t njob, doc;                   /* where the document begins in it */
} pr;

static int read_all(int c, uint8_t **out, size_t *head)
{
    size_t n = 0, cap = 0, want = 0;
    uint8_t *p = NULL;
    *head = 0;
    for (;;) {
        if (n + 1 >= cap) p = realloc(p, cap = cap ? cap * 2 : 65536);
        ssize_t k = !p ? -1 : read(c, p + n, cap - n - 1);
        if (k <= 0) break;
        n += (size_t)k;
        p[n] = 0;
        if (!*head) {
            char *e = memmem(p, n, "\r\n\r\n", 4), *l = e ? strcasestr((char *)p, "content-length:") : NULL;
            if (e) {
                *head = (size_t)(e + 4 - (char *)p);
                want = *head + (l ? (size_t)atol(l + 15) : 0);
            }
        }
        if (*head && n >= want) break;
    }
    *out = p;
    return (int)n;
}

static void answer(struct ippbuf *b, int status)
{
    static const uint8_t begin[8] = { 2, 0, 0, 0, 0, 0, 0, 1 };
    memset(b, 0, sizeof *b);
    b->p = malloc(b->cap = 4096);
    memcpy(b->p, begin, 8);
    b->p[2] = (uint8_t)(status >> 8);
    b->p[3] = (uint8_t)status;
    b->n = 8;
    prt_ipp_group(b, IPP_OPERATION);
    prt_ipp_str(b, IPP_CHARSET, "attributes-charset", "utf-8");
}

static void one(int c)
{
    uint8_t *p;
    size_t head;
    int n = read_all(c, &p, &head);
    struct ippbuf b;
    if (n < (int)head + 8 || !head) {
        free(p);
        return;
    }
    int op = p[head + 2] << 8 | p[head + 3];
    if (op == IPP_PRINT_JOB && pr.hang) {       /* takes the document, and is not heard of again */
        pr.hang = 0;
        pr.jobs++;
        sleep(6);
        free(p);
        return;
    }
    if (op == IPP_GET_PRINTER) {
        answer(&b, 0);
        prt_ipp_group(&b, IPP_PRINTER);
        prt_ipp_str(&b, IPP_NAME, "printer-name", "test");
        prt_ipp_str(&b, IPP_TEXT, "printer-info", "Test Printer \303\211");
        prt_ipp_str(&b, IPP_TEXT, "printer-make-and-model", "LeptOS printtest");
        prt_ipp_int(&b, IPP_ENUM, "printer-state", 3);
        prt_ipp_str(&b, IPP_KEYWORD, "printer-state-reasons", pr.state == 6 ? "media-empty-error" : "none");
        pr.told = pr.state == 6;
        prt_ipp_str(&b, IPP_MIME, "document-format-supported", "application/octet-stream");
        if (pr.formats & PRINT_PDF) prt_ipp_str(&b, IPP_MIME, NULL, "application/pdf");
        if (pr.formats & PRINT_PWG) prt_ipp_str(&b, IPP_MIME, NULL, "image/pwg-raster");
        if (pr.formats & PRINT_URF) prt_ipp_str(&b, IPP_MIME, NULL, "image/urf");
        prt_ipp_str(&b, IPP_KEYWORD, "media-supported", "iso_a4_210x297mm");
        prt_ipp_str(&b, IPP_KEYWORD, NULL, "na_letter_8.5x11in");
        prt_ipp_str(&b, IPP_KEYWORD, NULL, "iso_a6_105x148mm");
        prt_ipp_str(&b, IPP_KEYWORD, NULL, "custom_min_76x127mm");
        prt_ipp_str(&b, IPP_KEYWORD, "media-ready", "na_letter_8.5x11in");
        prt_ipp_str(&b, IPP_KEYWORD, "media-default", "iso_a4_210x297mm");
        prt_ipp_str(&b, IPP_KEYWORD, "sides-supported", "one-sided");
        prt_ipp_str(&b, IPP_KEYWORD, NULL, "two-sided-long-edge");
        prt_ipp_int(&b, IPP_BOOLEAN, "color-supported", 1);
        prt_ipp_str(&b, IPP_KEYWORD, "pwg-raster-document-type-supported", "sgray_8");
        prt_ipp_str(&b, IPP_KEYWORD, NULL, "srgb_8");
        prt_ipp_str(&b, IPP_KEYWORD, "pwg-raster-document-sheet-back", "rotated");
        prt_ipp_str(&b, IPP_KEYWORD, "urf-supported", "V1.4");
        prt_ipp_str(&b, IPP_KEYWORD, NULL, "W8");
        prt_ipp_str(&b, IPP_KEYWORD, NULL, "RS150-300-600");
        prt_ipp_str(&b, IPP_KEYWORD, NULL, "DM1");
    } else if (op == IPP_PRINT_JOB) {
        if (pr.busy > 0) {
            pr.busy--;
            answer(&b, 0x0507);
        } else {
            free(pr.job);
            pr.job = p;
            pr.njob = (size_t)n;
            pr.doc = head;
            /* The document is after the attributes' end: walk over them. */
            size_t at = head + 8;
            while (at < (size_t)n && p[at] != IPP_END)
                if (p[at++] >= 0x10) {
                    at += 2 + (size_t)(p[at] << 8 | p[at + 1]);
                    at += 2 + (size_t)(p[at] << 8 | p[at + 1]);
                }
            pr.doc = at + 1;
            p = NULL;
            pr.jobs++;
            answer(&b, 0);
            prt_ipp_group(&b, IPP_JOB);
            prt_ipp_int(&b, IPP_INTEGER, "job-id", 40 + pr.jobs);
        }
    } else if (op == IPP_GET_JOB) {
        answer(&b, 0);
        prt_ipp_group(&b, IPP_JOB);
        pr.asked++;
        prt_ipp_int(&b, IPP_ENUM, "job-state", pr.cancelled ? 7 : pr.state);
        prt_ipp_str(&b, IPP_KEYWORD, "job-state-reasons", pr.state == 8 ? "document-format-error" : "none");
        if (pr.state == 6 && pr.told) pr.state = 9;     /* somebody put paper in */
    } else {
        if (op == IPP_CANCEL_JOB) pr.cancelled = 1;
        answer(&b, 0);
    }
    prt_ipp_group(&b, IPP_END);
    char h[200];
    int k = snprintf(h, sizeof h, "HTTP/1.1 200 OK\r\nContent-Type: application/ipp\r\nContent-Length: %d\r\nConnection: close\r\n\r\n", (int)b.n);
    if (write(c, h, (size_t)k) != k || write(c, b.p, b.n) != (ssize_t)b.n) printf("    the answer did not go out\n");
    free(b.p);
    free(p);
}

static void *printer(void *unused)
{
    (void)unused;
    for (int c; (c = accept(pr.s, NULL, NULL)) >= 0; close(c)) one(c);
    return NULL;
}

/* A name: labels with dots, "\3www" and so on. */
static int name_of(uint8_t *o, const char *s)
{
    int k = 0;
    while (*s) {
        int n = (int)strcspn(s, ".");
        o[k++] = (uint8_t)n;
        for (int i = 0; i < n; i++) o[k++] = s[i] == '~' ? '.' : (uint8_t)s[i];
        s += n + (s[n] == '.');
    }
    o[k++] = 0;
    return k;
}

static int put_record(uint8_t *o, const char *name, int type, const uint8_t *data, int n)
{
    int k = name_of(o, name);
    const uint8_t h[10] = { 0, (uint8_t)type, 0x80, 1, 0, 0, 0, 120, (uint8_t)(n >> 8), (uint8_t)n };
    memcpy(o + k, h, 10);
    memcpy(o + k + 10, data, (size_t)n);
    return k + 10 + n;
}

static int mdns_answer(uint8_t *m, int port, int tls)
{
    uint8_t d[300];
    int k = 12, n;
    memset(m, 0, 12);
    m[2] = 0x84;
    m[7] = 1;
    m[11] = 3;
    const char *type = tls ? "_ipps._tcp.local" : "_ipp._tcp.local";
    char inst[100];
    snprintf(inst, sizeof inst, "Dr~ Lept's Printer.%s", type);         /* with a dot in it */
    k += put_record(m + k, type, 12, d, name_of(d, inst));
    d[0] = d[1] = d[2] = d[3] = 0;
    d[4] = (uint8_t)(port >> 8);
    d[5] = (uint8_t)port;
    n = 6 + name_of(d + 6, "prn.local");
    k += put_record(m + k, inst, 33, d, n);
    static const char *const t[] = { "txtvers=1", "rp=ipp/print", "ty=Hare Jet 9", "note=2nd floor", "pdl=application/pdf,image/urf" };
    n = 0;
    for (int i = 0; i < 5; i++) {
        d[n] = (uint8_t)strlen(t[i]);
        memcpy(d + n + 1, t[i], d[n]);
        n += d[n] + 1;
    }
    k += put_record(m + k, inst, 16, d, n);
    static const uint8_t ip[4] = { 127, 0, 0, 1 };
    k += put_record(m + k, "PRN.local", 1, ip, 4);
    return k;
}

static void *tells(void *unused)
{
    uint8_t q[600], m[1500];
    struct sockaddr_in from;
    (void)unused;
    for (;;) {
        socklen_t k = sizeof from;
        ssize_t n = recvfrom(pr.udp, q, sizeof q, 0, (struct sockaddr *)&from, &k);
        if (n < 0) return NULL;
        if (n < 12 || q[2] || q[5] != 2 || !memmem(q, (size_t)n, "\5_ipps\4_tcp\5local", 17)) continue;
        for (int tls = 0; tls < 2; tls++) {
            int a = mdns_answer(m, pr.port, tls);
            sendto(pr.udp, m, (size_t)a, 0, (struct sockaddr *)&from, k);
        }
    }
}

static int listens(int type, int *port)
{
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    socklen_t k = sizeof a;
    int s = socket(AF_INET, type, 0);
    if (s < 0 || bind(s, (struct sockaddr *)&a, sizeof a) != 0 || (type == SOCK_STREAM && listen(s, 5) != 0) || getsockname(s, (struct sockaddr *)&a, &k) != 0) return -1;
    *port = ntohs(a.sin_port);
    return s;
}

/* ---- Pixels read back ----------------------------------------------------------------- */

static uint32_t be(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

/* A page's pixels from its packed lines; how many bytes they took, 0. */
static size_t unpack(const uint8_t *p, size_t n, int w, int h, int b, uint8_t *out)
{
    size_t at = 0, line = (size_t)(w * b);
    for (int y = 0; y < h; ) {
        if (at >= n) return 0;
        int again = p[at++] + 1, x = 0;
        while (x < w) {
            if (at >= n) return 0;
            int c = p[at++], k = c < 128 ? c + 1 : 257 - c;
            if (x + k > w || at + (size_t)(c < 128 ? b : k * b) > n || c == 128) return 0;
            for (int i = 0; i < k; i++) memcpy(out + (size_t)y * line + (size_t)((x + i) * b), p + at + (size_t)(c < 128 ? 0 : i * b), (size_t)b);
            at += (size_t)(c < 128 ? b : k * b);
            x += k;
        }
        if (y + again > h) return 0;
        for (int i = 1; i < again; i++) memcpy(out + (size_t)(y + i) * line, out + (size_t)y * line, line);
        y += again;
    }
    return at;
}

/* ---- Jobs --------------------------------------------------------------------------------- */

static int states[20], nstates;
static char last[200];
static void told(void *data, int state, const char *what)
{
    (void)data;
    if (nstates < 20) states[nstates++] = state;
    if (*what) snprintf(last, sizeof last, "%s", what);
}

static int two_pages(void *data, PrintJob *j)
{
    (void)data;
    for (int i = 0; i < 2; i++) {
        L2dCanvas *c = print_page(j, 298, 420);         /* A6 */
        if (!c) return -1;
        l2d_fill_rect(c, 0, 0, 100, 60, i ? 0xFF0000FF : 0xFFFF0000);
    }
    return 0;
}

struct where { char dir[300]; };
static int newest(struct where *d, struct jobfile *f)
{
    PrintStatus *q;
    int n = print_queue(&q);
    char p[420];
    if (n < 1 || prt_spool_dir(d->dir, sizeof d->dir) != 0) return -1;
    snprintf(p, sizeof p, "%s/%s.job", d->dir, q[0].id);
    free(q);
    return prt_job_read(p, f);
}

static int has(const char *text) { return memmem(pr.job, pr.doc, text, strlen(text)) != NULL; }

static void jobs(PrintPrinter *p)
{
    struct where d;
    struct jobfile f;
    char why[300];
    PrintOptions o = { .copies = 1, .sides = PRINT_LONG_EDGE };

    pr.formats = PRINT_PDF | PRINT_PWG;
    pr.state = 9;
    check(print_ask(p, why, sizeof why) == 0 && p->formats == (PRINT_PDF | PRINT_PWG) && p->duplex && p->color && p->copies == 1, "a printer is asked");
    if (bad) printf("    %s (%s)\n", why, p->uri);
    check(p->nmedia == 3 && !strcmp(p->media[0], "na_letter_8.5x11in") && p->media_default >= 0 && !strcmp(p->media[p->media_default], "iso_a4_210x297mm"), "its papers, those in it first");
    check(!strcmp(p->name, "Test Printer \303\211") && !strcmp(p->model, "LeptOS printtest") && !*p->trouble, "its name");

    PrintJob *j = print_begin(p, &o, "PDF & \n more", NULL);
    check(j && two_pages(NULL, j) == 0 && print_end(j) == 0 && newest(&d, &f) == 0, "a job as PDF");
    nstates = 0;
    check(prt_job_send(d.dir, &f, told, NULL) == 0 && pr.jobs == 1, "is sent");
    check(pr.job && !memcmp(pr.job + pr.doc, "%PDF-", 5) && memmem(pr.job + pr.doc, pr.njob - pr.doc, "%%EOF", 5), "and arrives whole");
    check(has("application/pdf") && has("two-sided-long-edge") && has("iso_a6_105x148mm") && has("PDF &   more"), "with what was wanted: sides, the page's paper, its title");
    check(nstates >= 2 && states[0] == PRINT_SENDING && states[nstates - 1] == PRINT_PRINTING, "and is followed");
    print_queue_cancel(f.id);

    /* As pixels: two sides, the back turned round. */
    pr.formats = PRINT_PWG;
    print_ask(p, why, sizeof why);
    p->dpi = 72;
    j = print_begin(p, &o, "Pixels", NULL);
    check(j && two_pages(NULL, j) == 0 && print_end(j) == 0 && newest(&d, &f) == 0 && prt_job_send(d.dir, &f, told, NULL) == 0, "a job as PWG raster");
    const uint8_t *r = pr.job + pr.doc;
    size_t n = pr.njob - pr.doc, at = 4;
    int w = 0, h = 0, good = n > 1800 && !memcmp(r, "RaS2PwgRaster", 14);
    if (good) w = (int)be(r + 4 + 372), h = (int)be(r + 4 + 376);
    check(good && w == 297 && h == 419 && be(r + 4 + 276) == 72 && be(r + 4 + 388) == 24 && be(r + 4 + 272) == 1 && !strcmp((const char *)r + 4 + 1732, "iso_a6_105x148mm"), "its first page's head");
    uint8_t *px = good && w > 0 && w < 1000 && h > 0 && h < 1000 ? calloc((size_t)(w * h), 3) : NULL;
    size_t k = px ? unpack(r + 4 + 1796, n - 4 - 1796, w, h, 3, px) : 0;
#define PIXEL(x, y) (px[((y) * w + (x)) * 3] << 16 | px[((y) * w + (x)) * 3 + 1] << 8 | px[((y) * w + (x)) * 3 + 2])
    check(k && PIXEL(20, 20) == 0xFF0000 && PIXEL(200, 200) == 0xFFFFFF && PIXEL(w - 20, h - 20) == 0xFFFFFF, "its pixels");
    at += 1796 + k;
    k = k && at + 1796 < n ? unpack(r + at + 1796, n - at - 1796, w, h, 3, px) : 0;
    check(k && at + 1796 + k == n && be(r + at + 456) == 0xFFFFFFFF && be(r + at + 460) == 0xFFFFFFFF && PIXEL(w - 20, h - 20) == 0x0000FF && PIXEL(20, 20) == 0xFFFFFF, "the back is turned round");
    free(px);
    print_queue_cancel(f.id);

    /* URF, gray, only the second page, three copies one by one. */
    pr.formats = PRINT_URF;
    print_ask(p, why, sizeof why);
    check(p->formats == PRINT_URF && p->dpi == 300 && p->gray && !p->rgb, "an AirPrint printer is asked");
    p->dpi = 75;
    PrintOptions o2 = { .copies = 3, .from = 2, .to = 2 };
    int before = pr.jobs;
    j = print_begin(p, &o2, "URF", NULL);
    check(j && two_pages(NULL, j) == 0 && print_pages(j) == 1 && print_end(j) == 0 && newest(&d, &f) == 0 && prt_job_send(d.dir, &f, told, NULL) == 0 && pr.jobs == before + 3, "three copies of a page, for one that makes no copies");
    if (pr.jobs != before + 3) printf("    %d jobs, %d of %d copies, %d pages\n", pr.jobs - before, f.copies, f.can_copies, f.pages);
    r = pr.job + pr.doc;
    n = pr.njob - pr.doc;
    good = n > 50 && !memcmp(r, "UNIRAST", 8) && be(r + 8) == 1 && r[12] == 8;
    w = good ? (int)be(r + 24) : 0;
    h = good ? (int)be(r + 28) : 0;
    px = w > 0 && w < 1000 && h > 0 && h < 1000 ? calloc((size_t)(w * h), 1) : NULL;
    k = px ? unpack(r + 44, n - 44, w, h, 1, px) : 0;
    check(k && k + 44 == n && px[20 * w + 20] < 40 && px[200 * w + 200] == 255, "as URF");
    free(px);
    print_queue_cancel(f.id);

    /* What goes wrong. */
    pr.formats = PRINT_PDF;
    print_ask(p, why, sizeof why);
    j = print_begin(p, NULL, "Trouble", NULL);
    two_pages(NULL, j);
    print_end(j);
    newest(&d, &f);
    pr.busy = 1;
    nstates = 0;
    check(prt_job_send(d.dir, &f, told, NULL) == -2 && states[nstates - 1] == PRINT_WAITING, "a busy printer: later again");
    pr.state = 6;
    *last = 0;
    check(prt_job_send(d.dir, &f, told, NULL) == 0 && *last, "out of paper: it says so, and goes on");
    before = pr.jobs;
    pr.state = 8;
    check(prt_job_send(d.dir, &f, told, NULL) == -1 && states[nstates > 0 ? nstates - 1 : 0] == PRINT_FAILED, "a job given up is a failure");
    check(pr.jobs == before, "one the printer has already is not sent twice");
    char t[420];
    snprintf(t, sizeof t, "%s/%s.sent", d.dir, f.id);
    unlink(t);
    pr.state = 5;
    print_queue_cancel(f.id);
    check(prt_job_send(d.dir, &f, told, NULL) == -3, "a cancelled one is not sent");
    struct jobfile away = f;
    snprintf(t, sizeof t, "%s/%s.cancel", d.dir, f.id);
    unlink(t);
    snprintf(away.uri, sizeof away.uri, "ipp://127.0.0.1:1/ipp/print");
    *away.service = 0;
    check(prt_job_send(d.dir, &away, told, NULL) == -2, "one that is off: later again");
    pr.hang = 1;
    prt_patience = 2;
    nstates = 0;
    check(prt_job_send(d.dir, &f, told, NULL) == -1 && nstates > 0 && states[nstates - 1] == PRINT_FAILED, "one that falls silent with the document: a failure, not sent again");
    prt_patience = 900;
    check(print_begin(&(PrintPrinter){ .uri = "ipp://x/" }, NULL, "x", NULL) == NULL && errno == EINVAL, "one not asked yet is refused");
}

int main(void)
{
    char home[60], t[500], u[400];
    signal(SIGPIPE, SIG_IGN);
    snprintf(home, sizeof home, "/tmp/printtest-%d", (int)getpid());
    snprintf(t, sizeof t, "mkdir -p %s", home);
    if (system(t) != 0) return 1;
    setenv("HOME", home, 1);
    setenv("LANGUAGE", "en", 1);

    /* Addresses and papers */
    check(print_address("192.168.1.20", u) == 0 && !strcmp(u, "ipp://192.168.1.20/ipp/print"), "an address without anything");
    check(print_address(" https://prn.example.org:443/x/y ", u) == 0 && !strcmp(u, "ipps://prn.example.org:443/x/y"), "a web address");
    check(print_address("ipp://h/", u) == 0 && !strcmp(u, "ipp://h/ipp/print") && print_address("ftp://h/", u) != 0 && print_address("a b", u) != 0 && print_address("h ", u) == 0 && !strcmp(u, "ipp://h/ipp/print") && print_address("", u) != 0 && print_address("ipp://a\nb", u) != 0, "others");
    double w, h;
    check(print_media_size("iso_a4_210x297mm", &w, &h) == 0 && w > 595 && w < 596 && print_media_size("na_letter_8.5x11in", &w, &h) == 0 && w == 612 && h == 792 && print_media_size("a4", &w, &h) != 0 && print_media_size("x_0x5mm", &w, &h) != 0, "papers");

    /* IPP, whole and cut off at every place */
    struct ippbuf b;
    struct ippans a;
    prt_ipp_begin(&b, 0, "ipp://h/p");
    prt_ipp_group(&b, IPP_PRINTER);
    prt_ipp_str(&b, IPP_KEYWORD, "k", "one");
    prt_ipp_str(&b, IPP_KEYWORD, NULL, "two");
    prt_ipp_int(&b, IPP_INTEGER, "i", -5);
    prt_ipp_str(&b, 0x34, "col", "");           /* a collection with a member */
    prt_ipp_str(&b, 0x4A, NULL, "k");
    prt_ipp_int(&b, IPP_INTEGER, NULL, 7);
    prt_ipp_str(&b, 0x37, NULL, "");
    prt_ipp_int(&b, IPP_INTEGER, "after", 9);
    prt_ipp_group(&b, IPP_END);
    uint8_t *copy = malloc(b.n);
    memcpy(copy, b.p, b.n);
    int ok = prt_ipp_parse(copy, b.n, &a) == 0;
    check(ok && prt_ipp_has(&a, "k", "TWO") && !prt_ipp_find(&a, "k", 2) && prt_ipp_number(prt_ipp_find(&a, "i", 0), 0) == -5 && prt_ipp_number(prt_ipp_find(&a, "after", 0), 0) == 9, "an answer is read");
    prt_ipp_free(&a);
    for (size_t i = 0; i < b.n; i++) {
        copy = malloc(i + 1);
        memcpy(copy, b.p, i);
        prt_ipp_parse(copy, i, &a);
        prt_ipp_free(&a);
    }
    check(1, "and half ones do no harm");
    free(b.p);

    /* What a printer tells */
    uint8_t m[1500];
    PrintPrinter *p = NULL;
    int k = mdns_answer(m, 631, 0), n = 0;
    for (int i = 0; i < k; i++) {
        uint8_t *part = malloc((size_t)i + 1);
        memcpy(part, m, (size_t)i);
        n = prt_find_answer(part, i, htonl(0x0A000009), &p, n);
        free(part);
    }
    n = 0;
    free(p);
    p = NULL;
    uint32_t seed = 1;
    for (int i = 0; i < 20000; i++) {
        uint8_t z[1500];
        memcpy(z, m, (size_t)k);
        for (int q = 0; q < 3; q++) {
            seed = seed * 1103515245 + 12345;
            z[(seed >> 8) % (uint32_t)k] = (uint8_t)(seed >> 24);
        }
        n = prt_find_answer(z, k, htonl(0x0A000009), &p, 0);
        free(p);
        p = NULL;
    }
    check(1, "damaged answers do no harm");
    if ((pr.s = listens(SOCK_STREAM, &pr.port)) < 0 || (pr.udp = listens(SOCK_DGRAM, &pr.udpport)) < 0) {
        printf("printtest: no sockets: %s\n", strerror(errno));
        return 1;
    }
    pthread_t id;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 256 << 10);
    pthread_create(&id, &attr, printer, NULL);
    pthread_create(&id, &attr, tells, NULL);
    n = prt_find_at("127.0.0.1", pr.udpport, &p, 1500);
    snprintf(u, sizeof u, "ipps://127.0.0.1:%d/ipp/print", pr.port);
    check(n == 1 && !strcmp(p->name, "Dr. Lept's Printer") && !strcmp(p->model, "Hare Jet 9") && !strcmp(p->place, "2nd floor") && !strcmp(p->uri, u), "a printer is found, once, by its safer way");
    free(p);

    PrintPrinter x = { .media_default = -1 };
    snprintf(x.uri, sizeof x.uri, "ipp://127.0.0.1:%d/ipp/print", pr.port);
    jobs(&x);

    PrintPrinter two[2] = { x, x };
    strcpy(two[0].name, "a\tb\nc");
    n = print_printers_save(two, 2) == 0 ? print_printers(&p) : -1;
    check(n == 2 && !strcmp(p[0].uri, x.uri) && !strcmp(p[0].name, "a b c") && !strcmp(p[1].name, x.name), "the user's printers are kept");
    free(p);
    PrintJob *j = print_begin(NULL, NULL, "A file", "/tmp/printtest.pdf");
    check(j && print_pdf(j) && two_pages(NULL, j) == 0 && print_end(j) == 0 && access("/tmp/printtest.pdf", F_OK) == 0, "into a PDF file");
    unlink("/tmp/printtest.pdf");

    snprintf(t, sizeof t, "rm -r %s", home);
    if (system(t) != 0) bad++;
    if (bad) printf("printtest: %d FAILED\n", bad);
    else printf("printtest: all passed\n");
    return bad != 0;
}
