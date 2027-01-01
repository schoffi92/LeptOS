/* ask.c - see print.h: what a printer can do, papers, the user's printers. */
#define _GNU_SOURCE
#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include "print_in.h"

int print_address(const char *typed, char uri[400])
{
    while (*typed == ' ') typed++;
    size_t n = strlen(typed);
    while (n && typed[n - 1] == ' ') n--;
    const char *scheme = "ipp://", *rest = strstr(typed, "://");
    if (rest) {
        if (!strncasecmp(typed, "ipps://", 7) || !strncasecmp(typed, "https://", 8)) scheme = "ipps://";
        else if (strncasecmp(typed, "ipp://", 6) && strncasecmp(typed, "http://", 7)) return -1;
        n -= (size_t)(rest + 3 - typed);
        typed = rest + 3;
    }
    size_t host = strcspn(typed, "/");
    if (host > n) host = n;
    if (!host || n > 330) return -1;
    for (size_t i = 0; i < n; i++)
        if ((uint8_t)typed[i] <= 32 || strchr("\"<>\\^`{|}@", typed[i])) return -1;
    snprintf(uri, 400, "%s%.*s%s", scheme, (int)n, typed, n > host + 1 ? "" : n > host ? "ipp/print" : "/ipp/print");
    return 0;
}

/* ---- Papers ------------------------------------------------------------------------- */

int print_media_size(const char *m, double *w, double *h)
{
    const char *s = strrchr(m, '_');
    char *e;
    if (!s) return -1;
    double a = strtod(s + 1, &e), b;
    if (*e != 'x') return -1;
    b = strtod(e + 1, &e);
    double unit = !strncmp(e, "mm", 2) ? 72 / 25.4 : !strncmp(e, "in", 2) ? 72 : 0;
    if (!unit || !(a > 0) || !(b > 0) || a * unit > 7200 || b * unit > 14400) return -1;
    *w = a * unit;
    *h = b * unit;
    return 0;
}

void print_media_name(const char *m, char *out, size_t n)
{
    static const char *const known[][2] = {
        { "iso_a4_210x297mm", "A4" }, { "iso_a3_297x420mm", "A3" }, { "iso_a5_148x210mm", "A5" }, { "iso_a6_105x148mm", "A6" }, { "iso_b5_176x250mm", "B5 (ISO)" }, { "jis_b5_182x257mm", "B5 (JIS)" },
        { "na_letter_8.5x11in", "Letter" }, { "na_legal_8.5x14in", "Legal" }, { "na_executive_7.25x10.5in", "Executive" }, { "na_ledger_11x17in", "Tabloid" }, { "na_invoice_5.5x8.5in", "Statement" },
        { "iso_dl_110x220mm", N_("Envelope DL") }, { "iso_c5_162x229mm", N_("Envelope C5") }, { "iso_c6_114x162mm", N_("Envelope C6") }, { "na_number-10_4.125x9.5in", N_("Envelope No. 10") },
        { "na_index-4x6_4x6in", N_("Photo 10 x 15 cm") }, { "na_5x7_5x7in", N_("Photo 13 x 18 cm") },
    };
    for (size_t i = 0; i < sizeof known / sizeof *known; i++)
        if (!strcmp(m, known[i][0])) {
            snprintf(out, n, "%s", _(known[i][1]));
            return;
        }
    const char *a = strchr(m, '_'), *b = strrchr(m, '_');
    if (a && b > a) snprintf(out, n, "%.*s (%s)", (int)(b - a - 1), a + 1, b + 1);
    else snprintf(out, n, "%s", m);
}

/* ---- What it can do ---------------------------------------------------------------------- */

static void resolution(PrintPrinter *p, int dpi)        /* 300 is enough, and small; else the nearest one above, or the best */
{
    if (dpi < 100 || dpi > 1200) return;
    if (!p->dpi || (p->dpi < 300 ? dpi > p->dpi : dpi >= 300 && dpi < p->dpi)) p->dpi = dpi;
}

int print_ask(PrintPrinter *p, char *why, size_t nwhy)
{
    static const char *const want[] = {
        "printer-name", "printer-info", "printer-make-and-model", "printer-location", "printer-state", "printer-state-reasons", "document-format-supported", "media-supported", "media-ready", "media-default",
        "sides-supported", "color-supported", "copies-supported", "pwg-raster-document-resolution-supported", "pwg-raster-document-type-supported", "pwg-raster-document-sheet-back", "urf-supported" };
    struct ippbuf b;
    struct ippans a;
    const struct ippval *v;
    char t[300];
    for (int version = 2; ; version = 1) {
        prt_ipp_begin(&b, IPP_GET_PRINTER, p->uri);
        if (b.p) b.p[0] = (uint8_t)version, b.p[1] = version == 1;
        for (size_t i = 0; i < sizeof want / sizeof *want; i++) prt_ipp_str(&b, IPP_KEYWORD, i ? NULL : "requested-attributes", want[i]);
        int r = prt_ipp_call(p->uri, &b, NULL, NULL, NULL, &a, why, nwhy);
        if (r != 0) return -1;
        if (a.status != 0x0503 || version == 1) break;
        prt_ipp_free(&a);
    }
    if (a.status >= 0x0100) {
        prt_ipp_status(a.status, why, nwhy);
        prt_ipp_free(&a);
        return -1;
    }
    p->formats = p->dpi = p->gray = p->rgb = p->nmedia = p->back = 0;
    if (prt_ipp_has(&a, "document-format-supported", "application/pdf")) p->formats |= PRINT_PDF;
    if (prt_ipp_has(&a, "document-format-supported", "image/pwg-raster")) p->formats |= PRINT_PWG;
    if (prt_ipp_has(&a, "document-format-supported", "image/urf")) p->formats |= PRINT_URF;
    if (prt_ipp_has(&a, "document-format-supported", "image/jpeg")) p->formats |= PRINT_JPEG;
    if (p->formats & PRINT_PWG) {
        for (int i = 0; (v = prt_ipp_find(&a, "pwg-raster-document-resolution-supported", i)); i++)
            if (v->tag == IPP_RESOLUTION && v->n == 9 && !memcmp(v->p, v->p + 4, 4) && v->p[8] == 3) resolution(p, prt_ipp_number(v, 0));
        p->gray = prt_ipp_has(&a, "pwg-raster-document-type-supported", "sgray_8");
        p->rgb = prt_ipp_has(&a, "pwg-raster-document-type-supported", "srgb_8");
        prt_ipp_copy(prt_ipp_find(&a, "pwg-raster-document-sheet-back", 0), t, sizeof t);
        p->back = !strcmp(t, "flipped") ? PRINT_FLIPPED : !strcmp(t, "rotated") ? PRINT_ROTATED : !strcmp(t, "manual-tumble") ? PRINT_MANUAL_TUMBLE : PRINT_NORMAL;
        if (!p->gray && !p->rgb) p->formats &= ~PRINT_PWG;      /* one bit a pixel: not ours */
    }
    if ((p->formats & PRINT_URF) && !(p->formats & PRINT_PWG))
        for (int i = 0; (v = prt_ipp_find(&a, "urf-supported", i)); i++) {
            prt_ipp_copy(v, t, sizeof t);
            if (!strcmp(t, "W8")) p->gray = 1;
            else if (!strncmp(t, "SRGB24", 6)) p->rgb = 1;
            else if (!strncmp(t, "DM", 2)) p->back = atoi(t + 2) == 2 ? PRINT_FLIPPED : atoi(t + 2) == 3 ? PRINT_ROTATED : atoi(t + 2) == 4 ? PRINT_MANUAL_TUMBLE : PRINT_NORMAL;
            else if (!strncmp(t, "RS", 2))
                for (char *s = t + 2, *e; *s; s = *e ? e + 1 : e) {
                    int dpi = (int)strtol(s, &e, 10);
                    if (e == s) break;
                    resolution(p, dpi);
                }
        }
    if (!p->dpi) p->dpi = 300;
    if (!p->gray && !p->rgb) p->rgb = 1;
    p->color = prt_ipp_number(prt_ipp_find(&a, "color-supported", 0), 0) != 0;
    p->duplex = prt_ipp_has(&a, "sides-supported", "two-sided-long-edge");
    p->copies = prt_ipp_number(prt_ipp_find(&a, "copies-supported", 0), 1);
    p->state = prt_ipp_number(prt_ipp_find(&a, "printer-state", 0), 3);
    prt_ipp_copy(prt_ipp_find(&a, "printer-make-and-model", 0), t, sizeof t);
    if (*t) snprintf(p->model, sizeof p->model, "%.127s", t);
    prt_ipp_copy(prt_ipp_find(&a, "printer-location", 0), t, sizeof t);
    if (*t) snprintf(p->place, sizeof p->place, "%.127s", t);
    if (!*p->name) {
        prt_ipp_copy(prt_ipp_find(&a, "printer-info", 0), t, sizeof t);
        if (!*t) prt_ipp_copy(prt_ipp_find(&a, "printer-name", 0), t, sizeof t);
        snprintf(p->name, sizeof p->name, "%.127s", *t ? t : p->model);
    }
    *p->trouble = 0;
    for (int i = 0; (v = prt_ipp_find(&a, "printer-state-reasons", i)); i++) {
        prt_ipp_copy(v, t, sizeof t);
        size_t k = strlen(p->trouble);
        if (strcmp(t, "none") && k + 3 < sizeof p->trouble) snprintf(p->trouble + k, sizeof p->trouble - k, "%s%s", k ? ", " : "", t);
    }
    /* What is in it first, then what it could take. */
    double w, h;
    p->media_default = -1;
    for (int turn = 0; turn < 2; turn++)
        for (int i = 0; (v = prt_ipp_find(&a, turn ? "media-supported" : "media-ready", i)) && p->nmedia < PRINT_MEDIA; i++) {
            prt_ipp_copy(v, t, sizeof t);
            int there = strlen(t) >= 64 || !strncmp(t, "custom_", 7) || print_media_size(t, &w, &h) != 0;
            for (int k = 0; k < p->nmedia; k++) there |= !strcmp(p->media[k], t);
            if (!there) snprintf(p->media[p->nmedia++], 64, "%.63s", t);
        }
    prt_ipp_copy(prt_ipp_find(&a, "media-default", 0), t, sizeof t);
    for (int k = 0; k < p->nmedia; k++)
        if (!strcmp(p->media[k], t)) p->media_default = k;
    prt_ipp_free(&a);
    p->asked = 1;
    if (!(p->formats & (PRINT_PDF | PRINT_PWG | PRINT_URF))) {
        snprintf(why, nwhy, "%s", _("This printer takes neither PDF nor PWG raster: LeptOS cannot print on it."));
        return -1;
    }
    return 0;
}

/* ---- Files of lines ----------------------------------------------------------------------------- */

char *prt_read_text(const char *path)
{
    FILE *f = fopen(path, "rb");
    char *s = f ? malloc(65537) : NULL;
    size_t n = s ? fread(s, 1, 65536, f) : 0;
    if (f) fclose(f);
    if (s) s[n] = 0;
    return s;
}

int prt_write_text(const char *path, const char *text)
{
    char t[600];
    if (snprintf(t, sizeof t, "%s.new", path) >= (int)sizeof t) return -1;
    FILE *f = fopen(t, "wb");
    if (!f) return -1;
    int bad = fputs(text, f) < 0;
    bad |= fflush(f) != 0 || fsync(fileno(f)) != 0;
    bad |= fclose(f) != 0;
    if (!bad && rename(t, path) == 0) return 0;
    unlink(t);
    return -1;
}

int prt_read_line(const char *text, const char *key, char *out, size_t n)
{
    size_t k = strlen(key);
    for (const char *s = text; s && *s; s = strchr(s, '\n'), s = s ? s + 1 : NULL)
        if (!strncmp(s, key, k) && s[k] == '=') {
            size_t len = strcspn(s + k + 1, "\n");
            snprintf(out, n, "%.*s", (int)(len < n ? len : n - 1), s + k + 1);
            return 1;
        }
    *out = 0;
    return 0;
}

static int own_file(char *out, size_t n, int make)
{
    const char *h = getenv("HOME");
    if (!h || !*h || snprintf(out, n, "%s/.config", h) >= (int)n - 10) return -1;
    if (make) mkdir(out, 0755);
    strcat(out, "/printers");
    return 0;
}

int print_printers(PrintPrinter **out)
{
    char path[400], *s = NULL;
    int n = 0;
    *out = NULL;
    if (own_file(path, sizeof path, 0) == 0) s = prt_read_text(path);
    for (char *p = s; p && *p; ) {              /* name, address, service, model with tabs between */
        char *e = p + strcspn(p, "\n"), *f[4] = { p, "", "", "" };
        if (*e) *e++ = 0;
        for (int i = 1; i < 4; i++) {
            char *t = strchr(f[i - 1], '\t');
            if (!t) break;
            *t = 0;
            f[i] = t + 1;
        }
        PrintPrinter *q = *f[1] ? realloc(*out, (size_t)(n + 1) * sizeof *q) : NULL;
        if (q) {
            *out = q;
            memset(&q[n], 0, sizeof *q);
            q[n].media_default = -1;
            snprintf(q[n].name, sizeof q->name, "%s", f[0]);
            snprintf(q[n].uri, sizeof q->uri, "%s", f[1]);
            snprintf(q[n].service, sizeof q->service, "%s", f[2]);
            snprintf(q[n++].model, sizeof q->model, "%s", f[3]);
        }
        p = e;
    }
    free(s);
    return n;
}

int print_printers_save(const PrintPrinter *p, int n)
{
    char path[400], *s = calloc(1, (size_t)n * 900 + 1);
    size_t k = 0;
    if (!s || own_file(path, sizeof path, 1) != 0) {
        free(s);
        return -1;
    }
    for (int i = 0; i < n; i++) {
        const char *const f[4] = { p[i].name, p[i].uri, p[i].service, p[i].model };
        for (int q = 0; q < 4; q++) {
            for (const char *c = f[q]; *c; c++) s[k++] = (uint8_t)*c < 32 ? ' ' : *c;   /* (a found name may have anything in it) */
            s[k++] = q < 3 ? '\t' : '\n';
        }
    }
    int r = prt_write_text(path, s);
    free(s);
    return r;
}
