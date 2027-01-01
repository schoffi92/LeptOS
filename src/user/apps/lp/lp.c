/*
 * lp - print files (docs/printing.md).
 *
 *   lp FILE...                  print them on the usual printer
 *   lp -d PRINTER FILE          on this one (its name, or an ipp:// address)
 *   lp -n 2 -t TITLE FILE       two copies; the job's title
 *   lp -o sides=two-sided-long-edge -o media=A5 -o gray -o pages=2-5 FILE
 *   lp -O OUT.pdf FILE          as a PDF file
 *   lp --dialog FILE            ask in a window (what programs run)
 *   lp --find                   printers on this network
 *   lp --printers               the user's printers, the usual one first
 *   lp --queue                  the jobs
 *   lp --cancel ID
 *
 * Text (UTF-8, or Latin-1), pictures, and PDF and JPEG files as they are if
 * the printer takes them. Without a file: standard input.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <getopt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include "image.h"
#include "libintl.h"
#include "mgf.h"
#include "print.h"

const size_t posix_stack_size = 2u << 20;

#define _(s) gettext(s)

struct doc { char *t; size_t n; struct image *img; L2dSurface *s; };

/* ---- A text's pages -------------------------------------------------------------- */

#define SIZE 10.0
#define LINE 12.5

static L2dFont *mono;

/* Latin-1 made UTF-8, if it is not UTF-8. */
static void as_utf8(struct doc *d)
{
    const uint8_t *p = (const uint8_t *)d->t;
    size_t i = 0, high = 0;
    while (i < d->n) {
        int k = p[i] < 0x80 ? 0 : p[i] >= 0xC2 && p[i] < 0xE0 ? 1 : p[i] >= 0xE0 && p[i] < 0xF0 ? 2 : p[i] >= 0xF0 && p[i] < 0xF5 ? 3 : -1;
        for (int q = 1; k > 0 && q <= k; q++)
            if (i + (size_t)q >= d->n || (p[i + (size_t)q] & 0xC0) != 0x80) k = -1;
        if (k < 0) break;
        i += (size_t)k + 1;
    }
    if (i == d->n)
        return;
    for (i = 0; i < d->n; i++) high += p[i] >= 0x80;
    char *o = malloc(d->n + high + 1), *w = o;
    if (!o)
        return;
    for (i = 0; i < d->n; i++)
        if (p[i] < 0x80) *w++ = (char)p[i];
        else {
            *w++ = (char)(0xC0 | p[i] >> 6);
            *w++ = (char)(0x80 | (p[i] & 0x3F));
        }
    *w = 0;
    free(d->t);
    d->n = (size_t)(w - o);
    d->t = o;
}

static int draw_text(struct doc *d, PrintJob *j)
{
    double w, h;
    if (!mono) mono = l2d_font_open("/usr/share/font/DejaVuSansMono.ttf", 0);
    if (!mono) {
        errno = ENOENT;
        return -1;
    }
    print_paper(j, &w, &h);
    double margin = 54, step = l2d_font_advance(mono, l2d_font_glyph(mono, 'm')) * SIZE;
    if (w < 300) margin = 28;
    int cols = (int)((w - 2 * margin) / step + 0.001), rows = (int)((h - 2 * margin) / LINE + 0.001);
    if (cols < 1 || rows < 1 || cols > 900) {
        errno = EINVAL;
        return -1;
    }
    char line[4000];
    const char *s = d->t, *end = d->t + d->n;
    int page = 0, first = 1;
    while (first || s < end) {
        L2dCanvas *c = print_page(j, w, h);
        if (!c) return -1;
        page++;
        first = 0;
        for (int row = 0; row < rows && s < end; row++) {
            int col = 0, feed = 0;
            size_t k = 0;
            const char *space = NULL;           /* where the line may be broken, and what is out by then */
            size_t space_k = 0;
            while (s < end && *s != '\n' && *s != '\f') {
                if (*s == '\r' || ((uint8_t)*s < 32 && *s != '\t')) {
                    s++;
                    continue;
                }
                if (col >= cols) {
                    if (*s != ' ' && space) s = space, k = space_k;
                    while (s < end && *s == ' ') s++;
                    break;
                }
                if (*s == '\t') {
                    do line[k++] = ' ', col++; while (col % 8 && col < cols);
                    s++;
                } else {
                    int blank = *s == ' ';
                    do line[k++] = *s++; while (s < end && ((uint8_t)*s & 0xC0) == 0x80);
                    col++;
                    if (blank) space = s, space_k = k;
                    if (k > sizeof line - 16) break;
                }
                if (s < end && s[-1] == '\t') space = s, space_k = k;
            }
            if (s < end && *s == '\n') s++;
            else if (s < end && *s == '\f') s++, feed = 1;
            line[k] = 0;
            l2d_text(c, mono, SIZE, margin, margin + row * LINE + SIZE, line, 0xFF000000);
            if (feed) break;
        }
        if (page > 1 || s < end) {
            char t[20];
            snprintf(t, sizeof t, "%d", page);
            l2d_text(c, mono, 8, (w - l2d_text_width(mono, 8, t)) / 2, h - margin / 2, t, 0xFF000000);
        }
    }
    return 0;
}

/* ---- A picture: one page, as large as it gets, but not blown up ---------------------- */

static int draw_picture(struct doc *d, PrintJob *j)
{
    double w, h, margin = 24;
    print_paper(j, &w, &h);
    double iw = d->img->width, ih = d->img->height;
    if ((iw > ih) != (w > h)) {
        double t = w;
        w = h;
        h = t;
    }
    L2dCanvas *c = print_page(j, w, h);
    if (!c) return -1;
    double k = (w - 2 * margin) / iw;
    if ((h - 2 * margin) / ih < k) k = (h - 2 * margin) / ih;
    if (k > 72.0 / 75) k = 72.0 / 75;
    l2d_image(c, d->s, (w - iw * k) / 2, (h - ih * k) / 2, iw * k, ih * k);
    return 0;
}

static int draw(void *data, PrintJob *j)
{
    struct doc *d = data;
    return d->img ? draw_picture(d, j) : draw_text(d, j);
}

/* ---- Files ------------------------------------------------------------------------------ */

static int load(struct doc *d, const char *path)
{
    memset(d, 0, sizeof *d);
    FILE *f = strcmp(path, "-") ? fopen(path, "rb") : stdin;
    if (!f) return -1;
    for (size_t cap = 0, n = 1; n; ) {
        if (d->n + 1 >= cap) {
            char *p = cap > (256u << 20) ? NULL : realloc(d->t, cap = cap ? cap * 2 : 65536);
            if (!p) {
                errno = ENOMEM;
                break;
            }
            d->t = p;
        }
        n = fread(d->t + d->n, 1, cap - d->n - 1, f);
        d->n += n;
    }
    int bad = ferror(f) || !feof(f) || !d->t;
    if (f != stdin) fclose(f);
    if (bad) return -1;
    d->t[d->n] = 0;
    return 0;
}

static int kind(const struct doc *d)
{
    if (d->n > 4 && !memcmp(d->t, "%PDF", 4)) return PRINT_PDF;
    if (d->n > 3 && !memcmp(d->t, "\xFF\xD8\xFF", 3)) return PRINT_JPEG;
    return 0;
}

static int prepare(struct doc *d, char *why, size_t n)
{
    int w, h;
    const char *format;
    if (image_info_memory(d->t, d->n, &w, &h, &format) == 0) {
        int err = 0;
        d->img = image_load_memory(d->t, d->n, &err);
        d->s = d->img ? l2d_surface_from_rgba(d->img->pixels, d->img->width, d->img->height) : NULL;
        if (!d->s) {
            snprintf(why, n, "%s", image_strerror(d->img ? IMAGE_ENOMEM : err));
            return -1;
        }
        return 0;
    }
    if (d->n && memchr(d->t, 0, d->n)) {
        snprintf(why, n, "%s", _("This is neither text nor a picture nor a PDF. The program that made it can print it."));
        return -1;
    }
    as_utf8(d);
    return 0;
}

static void drop(struct doc *d)
{
    l2d_surface_free(d->s);
    if (d->img) image_free(d->img);
    free(d->t);
    memset(d, 0, sizeof *d);
}

/* ---- Printers ------------------------------------------------------------------------------ */

static int find_printer(const char *name, PrintPrinter *out)
{
    PrintPrinter *p;
    int n = print_printers(&p), at = -1;
    for (int i = 0; i < n && at < 0; i++)
        if (!name || !strcasecmp(p[i].name, name)) at = i;
    if (at >= 0) *out = p[at];
    free(p);
    if (at >= 0) return 0;
    memset(out, 0, sizeof *out);
    if (name && strstr(name, "://") && print_address(name, out->uri) == 0) return 0;
    if (name) fprintf(stderr, _("lp: there is no printer called %s\n"), name);
    else fprintf(stderr, "%s\n", _("lp: there is no printer yet: Settings, Printers"));
    return -1;
}

static int list_printers(int found)
{
    PrintPrinter *p;
    int n = found ? print_find(&p, 3000) : print_printers(&p);
    if (n < 0) {
        fprintf(stderr, "lp: %s\n", strerror(errno));
        return 1;
    }
    for (int i = 0; i < n; i++) printf("%-30s %s%s%s\n", p[i].name, p[i].uri, *p[i].model ? "  " : "", p[i].model);
    if (!n) fprintf(stderr, "%s\n", found ? _("lp: no printer answered") : _("lp: there is no printer yet: Settings, Printers"));
    free(p);
    return n ? 0 : 1;
}

static int show_queue(void)
{
    const char *const states[] = { _("waiting"), _("sending"), _("printing"), _("done"), _("failed"), _("cancelled") };
    PrintStatus *q;
    int n = print_queue(&q);
    for (int i = 0; i < n; i++)
        printf("%s  %-10s %s: %s%s%s\n", q[i].id, states[q[i].state >= 0 && q[i].state <= PRINT_CANCELLED ? q[i].state : 0], q[i].printer, q[i].title, *q[i].what ? " - " : "", q[i].what);
    free(q);
    return 0;
}

/* "A4", "letter", or a printer's name for it. */
static int media_of(const PrintPrinter *p, const char *name, char out[64])
{
    char t[100];
    double w, h;
    for (int i = 0; i < p->nmedia; i++) {
        print_media_name(p->media[i], t, sizeof t);
        if (!strcasecmp(t, name) || !strcmp(p->media[i], name)) {
            snprintf(out, 64, "%s", p->media[i]);
            return 0;
        }
    }
    if (strlen(name) < 64 && print_media_size(name, &w, &h) == 0) {
        snprintf(out, 64, "%s", name);
        return 0;
    }
    return -1;
}

static int usage(void)
{
    fprintf(stderr, "%s", _("usage: lp [-d PRINTER] [-n COPIES] [-t TITLE] [-o OPTION] [-O OUT.pdf] [--dialog] [FILE...]\n"
                            "       lp --find | --printers | --queue | --cancel ID\n"
                            "options: sides=one-sided|two-sided-long-edge|two-sided-short-edge, media=A4, gray, pages=2-5\n"));
    return 2;
}

int main(int argc, char **argv)
{
    static const struct option longs[] = { { "dialog", 0, 0, 1 }, { "find", 0, 0, 2 }, { "printers", 0, 0, 3 }, { "queue", 0, 0, 4 }, { "cancel", 1, 0, 5 }, { "help", 0, 0, 'h' }, { 0, 0, 0, 0 } };
    const char *dest = getenv("LPDEST"), *title = NULL, *pdf = NULL, *media = NULL;
    PrintOptions o = { 0 };
    int c, dialog = 0, bad = 0;
    textdomain("lp");
    if (dest && !*dest) dest = NULL;
    while ((c = getopt_long(argc, argv, "cd:mn:o:O:st:wh", longs, NULL)) != -1)
        switch (c) {
        case 'c': case 'm': case 's': case 'w': break;          /* (always a copy; notices are notifications) */
        case 'd': dest = optarg; break;
        case 'n': o.copies = atoi(optarg); if (o.copies < 1 || o.copies > 999) return usage(); break;
        case 't': title = optarg; break;
        case 'O': pdf = optarg; break;
        case 'o':
            if (!strncmp(optarg, "sides=", 6)) {
                const char *s = optarg + 6;
                o.sides = !strcmp(s, "two-sided-long-edge") ? PRINT_LONG_EDGE : !strcmp(s, "two-sided-short-edge") ? PRINT_SHORT_EDGE : PRINT_ONE_SIDE;
                if (!o.sides && strcmp(s, "one-sided")) return usage();
            } else if (!strncmp(optarg, "media=", 6)) media = optarg + 6;
            else if (!strcmp(optarg, "gray")) o.gray = 1;
            else if (!strncmp(optarg, "pages=", 6)) {
                int k = sscanf(optarg + 6, "%d-%d", &o.from, &o.to);
                if (k < 1 || o.from < 1) return usage();
                if (k == 1 && !strchr(optarg, '-')) o.to = o.from;
            } else return usage();
            break;
        case 1: dialog = 1; break;
        case 2: return list_printers(1);
        case 3: return list_printers(0);
        case 4: return show_queue();
        case 5: 
            if (print_queue_cancel(optarg) == 0) return 0;
            fprintf(stderr, "lp: %s: %s\n", optarg, strerror(errno));
            return 1;
        default: return usage();
        }
    static char *const input[] = { "-", NULL };
    char *const *files = optind < argc ? &argv[optind] : input;
    PrintPrinter p = { 0 };
    char why[400];
    if (dialog) mgf_init(argc, argv);
    else if (!pdf) {
        if (find_printer(dest, &p) != 0) return 1;
        if (print_ask(&p, why, sizeof why) != 0) {
            fprintf(stderr, "lp: %s: %s\n", *p.name ? p.name : p.uri, why);
            return 1;
        }
        if (media && media_of(&p, media, o.media) != 0) {
            fprintf(stderr, _("lp: the printer has no paper called %s\n"), media);
            return 1;
        }
    }
    if (pdf && optind + 1 < argc) return usage();
    for (; *files; files++) {
        struct doc d;
        const char *name = strrchr(*files, '/');
        name = title ? title : !strcmp(*files, "-") ? _("Standard input") : name ? name + 1 : *files;
        *why = 0;
        int r = load(&d, *files);
        if (r != 0) snprintf(why, sizeof why, "%s", strerror(errno));
        int k = r == 0 ? kind(&d) : 0, sent = 0;
        if (r == 0 && k && !dialog && !pdf && strcmp(*files, "-") && !o.from && !o.to) {
            r = print_send_file(&p, &o, name, *files, k);
            sent = r != -2;
            if (r == -1) snprintf(why, sizeof why, "%s", strerror(errno));
            if (r == -2) r = 0;
        }
        if (r == 0 && !sent && k == PRINT_PDF) {
            snprintf(why, sizeof why, "%s", dialog || pdf || (p.formats & PRINT_PDF) ? _("a PDF is printed whole, from its file, and without the dialog") : _("the printer does not take PDF files: print it from the PDF viewer"));
            r = -1;
        }
        if (r == 0 && !sent) r = prepare(&d, why, sizeof why);
        if (r == 0 && !sent && dialog) {
            PrintDocument doc = { .title = name, .program = "lp", .draw = draw, .data = &d };
            r = print_document(NULL, &doc) < 0 ? -1 : 0;
            if (r != 0) *why = 0;               /* (told in a window) */
        } else if (r == 0 && !sent) {
            PrintJob *j = print_begin(pdf ? NULL : &p, &o, name, pdf);
            if (j && draw(&d, j) != 0) {
                int e = errno;
                print_cancel(j);
                j = NULL;
                errno = e;
            } else if (j && print_end(j) != 0) j = NULL;
            if (!j) {
                snprintf(why, sizeof why, "%s", errno == EINVAL ? _("there are no pages") : strerror(errno));
                r = -1;
            }
        }
        drop(&d);
        if (r != 0) {
            bad = 1;
            if (dialog && *why) mgf_message(NULL, "error", "ok", why);
            else if (*why) fprintf(stderr, "lp: %s: %s\n", *files, why);
        }
    }
    return bad;
}
