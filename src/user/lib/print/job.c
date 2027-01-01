/* job.c - see print.h: a job's pages, its files, and sending it. */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <math.h>
#include <pwd.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "print_in.h"

struct PrintJob {
    char base[400];                     /* the spool's file without its ending; "": a PDF for the user */
    struct jobfile f;
    PrintOptions o;
    int fixed;                          /* every page on f.media */
    double pw, ph;                      /* it */
    PdfOut *pdf;
    FILE *file;
    struct raster r;
    L2dSurface *s;
    L2dCanvas *c, *none;                /* the page's; for pages nobody wants */
    PrintPrinter p;
    int started, open, seen, bad;
};

int prt_spool_dir(char *out, size_t n)
{
    const char *h = getenv("HOME");
    if (!h || !*h || snprintf(out, n, "%s/.local/share/print", h) >= (int)n) return -1;
    char *base = out + strlen(h);
    for (char *p = base + 1; ; p++)
        if (*p == '/' || !*p) {
            char was = *p;
            *p = 0;
            if (mkdir(out, was ? 0755 : 0700) != 0 && errno != EEXIST) return -1;
            *p = was;
            if (!was) return 0;
        }
}

/* One line of a job's file: no line ends in it. */
static void plain(char *out, size_t n, const char *s)
{
    size_t k = 0;
    for (; *s && k + 1 < n; s++) out[k++] = (uint8_t)*s < 32 ? ' ' : *s;
    while (*s && k && ((uint8_t)*s & 0xC0) == 0x80 && ((uint8_t)out[k - 1] & 0x80)) {   /* no half letter */
        s--;
        k--;
    }
    out[k] = 0;
}

static void new_id(char id[32])
{
    static unsigned count;
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    snprintf(id, 32, "%010lld-%03d-%d-%u", (long long)t.tv_sec, (int)(t.tv_nsec / 1000000), (int)getpid() % 100000, count++ % 1000);
}

static int job_file(struct PrintJob *j, const PrintPrinter *p, const PrintOptions *o, const char *title)
{
    char dir[300];
    if (prt_spool_dir(dir, sizeof dir) != 0) return -1;
    new_id(j->f.id);
    snprintf(j->base, sizeof j->base, "%s/%s", dir, j->f.id);
    plain(j->f.title, sizeof j->f.title, title);
    plain(j->f.printer, sizeof j->f.printer, p->name);
    plain(j->f.uri, sizeof j->f.uri, p->uri);
    plain(j->f.service, sizeof j->f.service, p->service);
    j->f.time = time(NULL);
    j->f.copies = o->copies > 0 ? o->copies : 1;
    j->f.can_copies = p->copies;
    j->f.gray = o->gray;
    snprintf(j->f.sides, sizeof j->f.sides, "%s", !p->duplex ? "" : o->sides == PRINT_LONG_EDGE ? "two-sided-long-edge" : o->sides == PRINT_SHORT_EDGE ? "two-sided-short-edge" : "one-sided");
    return 0;
}

static int job_write(const struct PrintJob *j)
{
    char t[1900], path[420];
    const struct jobfile *f = &j->f;
    snprintf(t, sizeof t, "title=%s\nprinter=%s\nuri=%s\nservice=%s\nformat=%s\nsides=%s\nmedia=%s\ncopies=%d\ncan_copies=%d\ngray=%d\npages=%d\ntime=%lld\n",
             f->title, f->printer, f->uri, f->service, f->format, f->sides, f->media, f->copies, f->can_copies, f->gray, f->pages, (long long)f->time);
    snprintf(path, sizeof path, "%s.job", j->base);
    return prt_write_text(path, t);
}

int prt_job_read(const char *path, struct jobfile *f)
{
    char *s = prt_read_text(path), t[40];
    const char *b = strrchr(path, '/');
    memset(f, 0, sizeof *f);
    if (!s) return -1;
    b = b ? b + 1 : path;
    snprintf(f->id, sizeof f->id, "%.*s", (int)strcspn(b, "."), b);
    prt_read_line(s, "title", f->title, sizeof f->title);
    prt_read_line(s, "printer", f->printer, sizeof f->printer);
    prt_read_line(s, "service", f->service, sizeof f->service);
    prt_read_line(s, "format", f->format, sizeof f->format);
    prt_read_line(s, "sides", f->sides, sizeof f->sides);
    prt_read_line(s, "media", f->media, sizeof f->media);
    int ok = prt_read_line(s, "uri", f->uri, sizeof f->uri);
    prt_read_line(s, "copies", t, sizeof t), f->copies = atoi(t);
    prt_read_line(s, "can_copies", t, sizeof t), f->can_copies = atoi(t);
    prt_read_line(s, "gray", t, sizeof t), f->gray = atoi(t);
    prt_read_line(s, "pages", t, sizeof t), f->pages = atoi(t);
    prt_read_line(s, "time", t, sizeof t), f->time = atoll(t);
    if (f->copies < 1) f->copies = 1;
    if (f->copies > 999) f->copies = 999;
    free(s);
    return ok ? 0 : -1;
}

/* ---- Pages ------------------------------------------------------------------------- */

/* The paper for pages of this size: the printer's own of that size, else its
   usual one. */
static void choose_media(PrintJob *j, const PrintPrinter *p, double w, double h)
{
    double a, b;
    if (*j->o.media) snprintf(j->f.media, sizeof j->f.media, "%.63s", j->o.media);
    else {
        int at = -1;
        for (int i = 0; i < p->nmedia && at < 0; i++)
            if (print_media_size(p->media[i], &a, &b) == 0 &&
                ((fabs(a - w) < 4 && fabs(b - h) < 4) || (fabs(a - h) < 4 && fabs(b - w) < 4))) at = i;
        if (at < 0) at = p->media_default >= 0 ? p->media_default : p->nmedia ? 0 : -1;
        snprintf(j->f.media, sizeof j->f.media, "%s", at >= 0 ? p->media[at] : "iso_a4_210x297mm");
    }
    if (print_media_size(j->f.media, &j->pw, &j->ph) != 0) {
        snprintf(j->f.media, sizeof j->f.media, "iso_a4_210x297mm");
        print_media_size(j->f.media, &j->pw, &j->ph);
    }
}

PrintJob *print_begin(const PrintPrinter *p, const PrintOptions *o, const char *title, const char *path)
{
    return prt_begin(p, o, title, NULL, path);
}

PrintJob *prt_begin(const PrintPrinter *p, const PrintOptions *o, const char *title, const char *program, const char *path)
{
    static const L2dDevice nothing;
    PrintOptions usual = { 0 };
    PrintJob *j = calloc(1, sizeof *j);
    if (!j) return NULL;
    j->o = o ? *o : usual;
    j->none = l2d_canvas_device(&nothing, NULL);
    if (!title || !*title) title = _("Document");
    if (path) j->pdf = pdf_create(path);
    else {
        if (!p || !(p->formats & (PRINT_PDF | PRINT_PWG | PRINT_URF))) {
            errno = EINVAL;
            goto bad;
        }
        if (job_file(j, p, &j->o, title) != 0) goto bad;
        j->fixed = 1;
        j->p = *p;
        char t[420];
        snprintf(t, sizeof t, "%s.dat", j->base);
        const char *format = p->formats & PRINT_PDF ? "application/pdf" : p->formats & PRINT_PWG ? "image/pwg-raster" : "image/urf";
        snprintf(j->f.format, sizeof j->f.format, "%s", format);
        if (p->formats & PRINT_PDF) j->pdf = pdf_create(t);
        else j->file = fopen(t, "wb+");
    }
    if (!j->none || (!j->pdf && !j->file)) goto bad;
    if (j->pdf) {
        PdfInfo info = { .title = title, .creator = program ? program : "LeptOS", .created = time(NULL) };
        pdf_info(j->pdf, &info);
    }
    return j;
bad:;
    int e = errno;
    print_cancel(j);
    errno = e ? e : ENOMEM;
    return NULL;
}

static void flush_page(PrintJob *j)
{
    if (j->open && j->file && prt_raster_page(&j->r, j->s) != 0) j->bad = 1;
    if (j->file) {
        l2d_canvas_free(j->c);
        j->c = NULL;
    }
    j->open = 0;
}

L2dCanvas *print_page(PrintJob *j, double w, double h)
{
    flush_page(j);
    j->seen++;
    if (j->bad || !(w > 0) || !(h > 0)) return NULL;
    if ((j->o.from > 0 && j->seen < j->o.from) || (j->o.to > 0 && j->seen > j->o.to)) return j->none;
    if (!j->fixed) {                            /* a file: the page as it is */
        j->open = 1;
        j->f.pages++;
        return j->c = pdf_page(j->pdf, w, h);
    }
    if (!j->started) {
        choose_media(j, &j->p, w, h);
        if (j->file) {
            int sides = j->p.duplex ? j->o.sides : PRINT_ONE_SIDE;
            if (prt_raster_begin(&j->r, j->file, !(j->p.formats & PRINT_PWG), j->f.media, j->p.dpi, (j->o.gray && j->p.gray) || !j->p.rgb, sides, j->p.back) != 0 ||
                !(j->s = l2d_surface_new(j->r.w, j->r.h))) {
                j->bad = 1;
                errno = ENOMEM;
                return NULL;
            }
        }
        j->started = 1;
    }
    if (j->pdf) j->c = pdf_page(j->pdf, j->pw, j->ph);
    else {
        l2d_surface_fill(j->s, 0xFFFFFFFF);
        j->c = l2d_canvas_new(j->s);
        if (j->c) l2d_scale(j->c, j->r.dpi / 72.0, j->r.dpi / 72.0);
    }
    if (!j->c) return NULL;
    j->open = 1;
    j->f.pages++;
    /* On the paper: turned if it lies across, smaller if it is too large, in
       the middle. Of the same size but for a rounding: as it is. */
    int across = (w > h) != (j->pw > j->ph) && fabs(w - h) > 1;
    double a = across ? h : w, b = across ? w : h, k = 1;
    if (a > j->pw + 4 || b > j->ph + 4) k = fmin(j->pw / a, j->ph / b);
    l2d_translate(j->c, (j->pw - a * k) / 2, (j->ph - b * k) / 2);
    l2d_scale(j->c, k, k);
    if (across) {
        l2d_translate(j->c, h, 0);
        l2d_rotate(j->c, acos(-1) / 2);
    }
    return j->c;
}

void print_paper(PrintJob *j, double *w, double *h)
{
    if (j->fixed && !j->started) choose_media(j, &j->p, 0, 0);
    *w = j->fixed ? j->pw : PDF_A4_WIDTH;
    *h = j->fixed ? j->ph : PDF_A4_HEIGHT;
}

PdfOut *print_pdf(PrintJob *j) { return j->fixed ? NULL : j->pdf; }
int print_pages(const PrintJob *j) { return j->f.pages; }

static void job_free(PrintJob *j)
{
    if (j->file) l2d_canvas_free(j->c);
    l2d_canvas_free(j->none);
    l2d_surface_free(j->s);
    free(j);
}

void print_cancel(PrintJob *j)
{
    char t[420];
    if (!j) return;
    if (j->pdf) pdf_cancel(j->pdf);
    if (j->started && j->file) prt_raster_end(&j->r);
    if (j->file) fclose(j->file);
    if (*j->base) {
        snprintf(t, sizeof t, "%s.dat", j->base);
        unlink(t);
    }
    job_free(j);
}

int print_end(PrintJob *j)
{
    flush_page(j);
    if (j->bad || !j->f.pages) {
        int e = j->bad ? errno : EINVAL;
        print_cancel(j);
        errno = e;
        return -1;
    }
    int bad = 0;
    if (j->pdf) bad = pdf_finish(j->pdf) != 0;
    if (j->file) bad = prt_raster_end(&j->r) != 0, bad |= fclose(j->file) != 0;
    j->pdf = NULL;
    j->file = NULL;
    j->started = 0;
    j->c = NULL;
    if (!bad && *j->base) bad = job_write(j) != 0;
    if (bad) {
        int e = errno;
        print_cancel(j);
        errno = e ? e : EIO;
        return -1;
    }
    job_free(j);
    return 0;
}

int print_send_file(const PrintPrinter *p, const PrintOptions *o, const char *title, const char *path, int format)
{
    PrintOptions usual = { 0 };
    char t[420], b[16384];
    if (!(p->formats & format) || (format != PRINT_PDF && format != PRINT_JPEG)) return -2;
    struct PrintJob *j = calloc(1, sizeof *j);
    FILE *in = fopen(path, "rb"), *out = NULL;
    if (!o) o = &usual;
    int bad = !j || !in || job_file(j, p, o, title) != 0;
    if (!bad) {
        snprintf(t, sizeof t, "%s.dat", j->base);
        snprintf(j->f.format, sizeof j->f.format, "%s", format == PRINT_PDF ? "application/pdf" : "image/jpeg");
        snprintf(j->f.media, sizeof j->f.media, "%.63s", o->media);
        bad = !(out = fopen(t, "wb"));
    }
    for (size_t n; !bad && (n = fread(b, 1, sizeof b, in)) > 0; ) bad = fwrite(b, 1, n, out) != n;
    if (in) bad |= ferror(in) != 0, fclose(in);
    if (out) {
        bad |= fclose(out) != 0;
        if (!bad) bad = job_write(j) != 0;
        if (bad) unlink(t);
    }
    free(j);
    return bad ? -1 : 0;
}

/* ---- The queue -------------------------------------------------------------------------- */

static int newest(const void *a, const void *b) { return strcmp(((const PrintStatus *)b)->id, ((const PrintStatus *)a)->id); }

int print_queue(PrintStatus **out)
{
    char dir[300], path[620], t[20];
    int n = 0;
    *out = NULL;
    DIR *d = prt_spool_dir(dir, sizeof dir) == 0 ? opendir(dir) : NULL;
    for (struct dirent *e; d && (e = readdir(d)); ) {
        size_t k = strlen(e->d_name);
        struct jobfile f;
        if (k < 5 || strcmp(e->d_name + k - 4, ".job")) continue;
        snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
        if (prt_job_read(path, &f) != 0) continue;
        PrintStatus *q = realloc(*out, (size_t)(n + 1) * sizeof *q);
        if (!q) break;
        *out = q;
        q += n++;
        memset(q, 0, sizeof *q);
        memcpy(q->id, f.id, sizeof q->id);
        memcpy(q->title, f.title, sizeof q->title);
        memcpy(q->printer, f.printer, sizeof q->printer);
        q->pages = f.pages;
        q->time = f.time;
        strcpy(path + strlen(path) - 3, "state");
        char *s = prt_read_text(path);
        if (s) {
            prt_read_line(s, "state", t, sizeof t);
            q->state = atoi(t);
            prt_read_line(s, "what", q->what, sizeof q->what);
        }
        free(s);
    }
    if (d) closedir(d);
    if (n) qsort(*out, (size_t)n, sizeof **out, newest);
    return n;
}

int print_queue_cancel(const char *id)
{
    char dir[300], p[420], t[20];
    if (!*id || strchr(id, '/') || strchr(id, '.') || prt_spool_dir(dir, sizeof dir) != 0) return -1;
    snprintf(p, sizeof p, "%s/%s.state", dir, id);
    char *s = prt_read_text(p);
    int state = PRINT_WAITING;
    if (s && prt_read_line(s, "state", t, sizeof t)) state = atoi(t);
    free(s);
    if (state < PRINT_DONE) {                   /* printd sees to it */
        snprintf(p, sizeof p, "%s/%s.cancel", dir, id);
        return prt_write_text(p, "\n");
    }
    static const char *const ends[] = { "job", "dat", "state", "cancel", "sent" };
    for (int i = 0; i < 5; i++) {
        snprintf(p, sizeof p, "%s/%s.%s", dir, id, ends[i]);
        unlink(p);
    }
    return 0;
}

/* ---- Sending (printd) ----------------------------------------------------------------------- */

struct watch { char cancel[420]; time_t last; };
static int cancelled(void *data)
{
    struct watch *w = data;
    time_t t = time(NULL);
    if (t == w->last) return 0;
    w->last = t;
    return access(w->cancel, F_OK) == 0;
}

static void begin(struct ippbuf *b, int op, const char *uri)
{
    struct passwd *pw = getpwuid(getuid());
    prt_ipp_begin(b, op, uri);
    prt_ipp_str(b, IPP_NAME, "requesting-user-name", pw && pw->pw_name ? pw->pw_name : "user");
}

/* What a printer's word for its state means; the words it has are a list
   (RFC 8011, 5.4.12), what is not in it is shown as it came. */
static void reason(const char *r, char *out, size_t n)
{
    static const struct { const char *r, *what; } t[] = {
        { "media-needed", N_("It is out of paper.") }, { "media-empty", N_("It is out of paper.") }, { "media-jam", N_("Paper is stuck in it.") },
        { "toner-empty", N_("It is out of toner.") }, { "marker-supply-empty", N_("It is out of ink.") }, { "cover-open", N_("Its cover is open.") }, { "door-open", N_("Its door is open.") },
        { "paused", N_("It is paused.") }, { "output-area-full", N_("Its tray is full.") }, { "input-tray-missing", N_("Its paper tray is missing.") },
        { "unsupported-document-format", N_("The printer does not take this kind of document.") }, { "document-format-error", N_("The printer cannot read the document.") },
        { "job-canceled-at-device", N_("It was cancelled at the printer.") }, { "aborted-by-system", N_("The printer gave up.") },
    };
    *out = 0;
    for (size_t i = 0; i < sizeof t / sizeof *t; i++)
        if (!strncmp(r, t[i].r, strlen(t[i].r))) snprintf(out, n, "%s", _(t[i].what));
}

static void first_reason(const struct ippans *a, const char *attr, char *out, size_t n)
{
    char t[200];
    const struct ippval *v;
    *out = 0;
    for (int i = 0; !*out && (v = prt_ipp_find(a, attr, i)); i++) {
        prt_ipp_copy(v, t, sizeof t);
        reason(t, out, n);
    }
}

/* Follow a job the printer has. As prt_job_send. */
static int follow(const char *uri, int number, struct watch *w, void (*told)(void *, int, const char *), void *data)
{
    struct ippbuf b;
    struct ippans a;
    char why[300], what[200], was[200] = "\1";
    int silent = 0, asked = 0;
    for (int wait = 1; ; wait = wait < 5 ? wait + 1 : 5) {
        for (int i = 0; i < wait; i++) {
            if (cancelled(w) && !asked) {
                asked = 1;
                begin(&b, IPP_CANCEL_JOB, uri);
                prt_ipp_int(&b, IPP_INTEGER, "job-id", number);
                if (prt_ipp_call(uri, &b, NULL, NULL, NULL, &a, why, sizeof why) == 0) prt_ipp_free(&a);
                break;
            }
            sleep(1);
        }
        begin(&b, IPP_GET_JOB, uri);
        prt_ipp_int(&b, IPP_INTEGER, "job-id", number);
        prt_ipp_str(&b, IPP_KEYWORD, "requested-attributes", "job-state");
        prt_ipp_str(&b, IPP_KEYWORD, NULL, "job-state-reasons");
        if (prt_ipp_call(uri, &b, NULL, NULL, NULL, &a, why, sizeof why) != 0) {
            if (asked) return -3;
            if (++silent < 24) continue;        /* two minutes: it has the job, no harm done */
            told(data, PRINT_DONE, _("The printer took it, and no longer answers."));
            return 0;
        }
        silent = 0;
        if (a.status >= 0x0100) {               /* some forget a job as soon as it is done */
            prt_ipp_free(&a);
            return asked ? -3 : 0;
        }
        int state = prt_ipp_number(prt_ipp_find(&a, "job-state", 0), 9);
        first_reason(&a, "job-state-reasons", what, sizeof what);
        prt_ipp_free(&a);
        if (state == 9) return 0;
        if (state == 7) {
            told(data, PRINT_CANCELLED, what);
            return -3;
        }
        if (state == 8) {
            told(data, PRINT_FAILED, *what ? what : _("The printer gave up."));
            return -1;
        }
        if (!*what && (state == 6 || state == 4 || state == 3)) {       /* why does it not go on? */
            begin(&b, IPP_GET_PRINTER, uri);
            prt_ipp_str(&b, IPP_KEYWORD, "requested-attributes", "printer-state-reasons");
            if (prt_ipp_call(uri, &b, NULL, NULL, NULL, &a, why, sizeof why) == 0) first_reason(&a, "printer-state-reasons", what, sizeof what), prt_ipp_free(&a);
        }
        if (strcmp(what, was)) told(data, PRINT_PRINTING, what);
        memcpy(was, what, sizeof was);
    }
}

int prt_job_send(const char *dir, const struct jobfile *f, void (*told)(void *, int, const char *), void *data)
{
    struct watch w = { .last = 0 };
    struct ippbuf b;
    struct ippans a;
    char dat[420], sent[420], uri[400], why[300] = "", t[40];
    snprintf(w.cancel, sizeof w.cancel, "%s/%s.cancel", dir, f->id);
    snprintf(dat, sizeof dat, "%s/%s.dat", dir, f->id);
    snprintf(sent, sizeof sent, "%s/%s.sent", dir, f->id);
    snprintf(uri, sizeof uri, "%s", f->uri);
    if (cancelled(&w)) return -3;
    /* After a restart: does the printer have it already? */
    int turn = 0, turns = f->can_copies >= f->copies ? 1 : f->copies, number = 0;
    char *s = prt_read_text(sent);
    if (s) {
        if (prt_read_line(s, "uri", why, sizeof why) && *why) snprintf(uri, sizeof uri, "%s", why);
        prt_read_line(s, "turn", t, sizeof t), turn = atoi(t);
        prt_read_line(s, "number", t, sizeof t), number = atoi(t);
    }
    free(s);
    *why = 0;
    for (int again = 0; turn < turns; turn++) {
        int r = 0;
        if (number <= 0) {
            told(data, PRINT_SENDING, "");
            begin(&b, IPP_PRINT_JOB, uri);
            prt_ipp_str(&b, IPP_NAME, "job-name", f->title);
            prt_ipp_str(&b, IPP_MIME, "document-format", f->format);
            prt_ipp_group(&b, IPP_JOB);
            if (turns == 1 && f->copies > 1) prt_ipp_int(&b, IPP_INTEGER, "copies", f->copies);
            if (*f->sides) prt_ipp_str(&b, IPP_KEYWORD, "sides", f->sides);
            if (*f->media) prt_ipp_str(&b, IPP_KEYWORD, "media", f->media);
            if (f->gray) prt_ipp_str(&b, IPP_KEYWORD, "print-color-mode", "monochrome");
            r = prt_ipp_call(uri, &b, dat, cancelled, &w, &a, why, sizeof why);
            if (r == -2 && *f->service && !again) {     /* has it another address now? */
                PrintPrinter *p;
                int n = print_find(&p, 3000), found = 0;
                for (int i = 0; i < n; i++)
                    if (!strcmp(p[i].service, f->service) && strcmp(p[i].uri, uri)) {
                        memcpy(uri, p[i].uri, sizeof uri);
                        found = 1;
                    }
                if (n >= 0) free(p);
                again = 1;
                if (found) {
                    turn--;
                    continue;
                }
            }
            if (r == -3) return -3;
            if (r != 0) {
                told(data, r == -2 ? PRINT_WAITING : PRINT_FAILED, why);
                return r;
            }
            if (a.status >= 0x0100) {
                int busy = a.status == 0x0507 || a.status == 0x0506;
                prt_ipp_status(a.status, why, sizeof why);
                prt_ipp_free(&a);
                told(data, busy ? PRINT_WAITING : PRINT_FAILED, why);
                return busy ? -2 : -1;
            }
            number = prt_ipp_number(prt_ipp_find(&a, "job-id", 0), 0);
            prt_ipp_free(&a);
            char line[500];
            snprintf(line, sizeof line, "uri=%s\nturn=%d\nnumber=%d\n", uri, turn, number);
            prt_write_text(sent, line);
        }
        told(data, PRINT_PRINTING, "");
        if (number > 0 && (r = follow(uri, number, &w, told, data)) != 0) return r;
        number = 0;
    }
    return 0;
}
