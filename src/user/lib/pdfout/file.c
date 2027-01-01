/* file.c - the PDF file: its objects, pages, contents list and end. */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <zlib.h>

#include "pdf_internal.h"

/* ---- Text in memory --------------------------------------------------------- */

void buf_add(struct buf *b, const void *p, size_t n)
{
    if (b->n + n + 1 > b->cap) {
        size_t cap = b->cap ? b->cap : 256;
        while (cap < b->n + n + 1)
            cap *= 2;
        char *q = realloc(b->p, cap);
        if (!q) {
            b->failed = 1;
            return;
        }
        b->p = q;
        b->cap = cap;
    }
    memcpy(b->p + b->n, p, n);
    b->n += n;
    b->p[b->n] = '\0';
}

void buf_f(struct buf *b, const char *how, ...)
{
    char s[512];
    va_list a;
    va_start(a, how);
    int n = vsnprintf(s, sizeof s, how, a);
    va_end(a);
    if (n < 0 || n >= (int)sizeof s)
        b->failed = 1;
    else
        buf_add(b, s, (size_t)n);
}

/* PDF knows no exponents, and the locale's decimal comma would be wrong. */
void buf_num(struct buf *b, double v)
{
    char s[40];
    if (!isfinite(v))
        v = 0;
    v = v > 1e9 ? 1e9 : v < -1e9 ? -1e9 : v;
    long long k = llround(fabs(v) * 10000);
    int n = snprintf(s, sizeof s, "%s%lld", v < 0 && k ? "-" : "", k / 10000), d = (int)(k % 10000);
    if (d) {
        n += snprintf(s + n, sizeof s - (size_t)n, ".%04d", d);
        while (s[n - 1] == '0')
            n--;
    }
    s[n++] = ' ';
    buf_add(b, s, (size_t)n);
}

void buf_text(struct buf *b, const char *s)
{
    int ascii = 1;
    for (const char *p = s; *p; p++)
        ascii = ascii && *p >= ' ' && *p < 127;
    if (ascii) {
        buf_add(b, "(", 1);
        for (; *s; s++) {
            if (strchr("()\\", *s))
                buf_add(b, "\\", 1);
            buf_add(b, s, 1);
        }
        buf_add(b, ")", 1);
        return;
    }
    buf_add(b, "<FEFF", 5);             /* UTF-16 */
    while (*s) {
        const uint8_t *p = (const uint8_t *)s;
        uint32_t c = p[0];
        int n = c < 0x80 ? 0 : (c & 0xE0) == 0xC0 ? 1 : (c & 0xF0) == 0xE0 ? 2 : (c & 0xF8) == 0xF0 ? 3 : -1, i;
        c = n < 0 ? 0xFFFD : n ? c & (0x3Fu >> n) : c;
        for (i = 1; i <= n && (p[i] & 0xC0) == 0x80; i++)
            c = c << 6 | (p[i] & 0x3F);
        if (n > 0 && i <= n)
            c = 0xFFFD;
        s += i;
        if (n <= 0)
            s = (const char *)p + 1;
        if (c >= 0x10000 && c <= 0x10FFFF)
            buf_f(b, "%04X%04X", (unsigned)(0xD800 + ((c - 0x10000) >> 10)), (unsigned)(0xDC00 + ((c - 0x10000) & 0x3FF)));
        else
            buf_f(b, "%04X", (unsigned)(c > 0xFFFF ? 0xFFFD : c));
    }
    buf_add(b, ">", 1);
}

void buf_free(struct buf *b)
{
    free(b->p);
    memset(b, 0, sizeof *b);
}

/* ---- Objects ---------------------------------------------------------------- */

int pdf_room(PdfOut *o, void **v, int n, int *cap, size_t size)
{
    if (n < *cap)
        return 0;
    int c = *cap ? *cap * 2 : 16;
    void *p = realloc(*v, (size_t)c * size);
    if (!p) {
        o->failed = 1;
        return -1;
    }
    *v = p;
    *cap = c;
    return 0;
}

int pdf_object(PdfOut *o)
{
    if (pdf_room(o, (void **)&o->at, o->nobjects, &o->capobjects, sizeof *o->at) != 0)
        return 0;
    o->at[o->nobjects++] = 0;
    return o->nobjects;
}

void pdf_begin(PdfOut *o, int object)
{
    if (object > 0)
        o->at[object - 1] = ftell(o->f);
    fprintf(o->f, "%d 0 obj\n", object);
}

void pdf_end(PdfOut *o) { fputs("\nendobj\n", o->f); }

void pdf_stream(PdfOut *o, int object, const char *dict, const void *data, size_t n, int compress)
{
    uLongf size = compress ? compressBound((uLong)n) : 0;
    Bytef *z = compress ? malloc(size) : NULL;
    if (z && compress2(z, &size, data, (uLong)n, 6) != Z_OK) {
        free(z);
        z = NULL;
    }
    pdf_begin(o, object);
    fprintf(o->f, "<<%s%s/Length %zu>>\nstream\n", dict, z ? "/Filter/FlateDecode" : "", z ? (size_t)size : n);
    fwrite(z ? z : data, 1, z ? (size_t)size : n, o->f);
    fputs("\nendstream", o->f);
    pdf_end(o);
    free(z);
}

static void write_buf(PdfOut *o, int object, struct buf *b)
{
    pdf_begin(o, object);
    if (b->failed || !b->p)
        o->failed = 1;
    else
        fwrite(b->p, 1, b->n, o->f);
    pdf_end(o);
    buf_free(b);
}

/* ---- The file ------------------------------------------------------------------ */

PdfOut *pdf_create(const char *path)
{
    PdfOut *o = calloc(1, sizeof *o);
    if (!o)
        return NULL;
    o->path = strdup(path);
    o->f = o->path ? fopen(path, "wb") : NULL;
    if (!o->f) {
        free(o->path);
        free(o);
        return NULL;
    }
    /* Bytes above 127 in a comment: "this is not a text file". */
    fputs("%PDF-1.7\n%\xE2\xE3\xCF\xD3\n", o->f);
    o->catalog = pdf_object(o);
    o->pages = pdf_object(o);
    return o;
}

int pdf_page_count(const PdfOut *o) { return o->npages; }

void pdf_info(PdfOut *o, const PdfInfo *i)
{
    struct buf b = { 0 };
    const struct { const char *key, *text; } k[] = {
        { "Title", i->title }, { "Author", i->author }, { "Subject", i->subject }, { "Keywords", i->keywords },
        { "Creator", i->creator }, { "Producer", "LeptOS libpdfout" },
    };
    if (!o->info)
        o->info = pdf_object(o);
    buf_f(&b, "<<");
    for (size_t n = 0; n < sizeof k / sizeof *k; n++)
        if (k[n].text && *k[n].text) {
            buf_f(&b, "/%s", k[n].key);
            buf_text(&b, k[n].text);
        }
    if (i->created) {
        struct tm t;
        char when[40];
        gmtime_r(&i->created, &t);
        strftime(when, sizeof when, "%Y%m%d%H%M%S", &t);
        buf_f(&b, "/CreationDate(D:%sZ)", when);
    }
    buf_f(&b, ">>");
    write_buf(o, o->info, &b);
    free(o->lang);
    o->lang = i->lang ? strdup(i->lang) : NULL;
}

void pdf_outline(PdfOut *o, int level, const char *title, int page, double y)
{
    if (pdf_room(o, (void **)&o->entries, o->nentries, &o->capentries, sizeof *o->entries) != 0)
        return;
    int most = o->nentries ? o->entries[o->nentries - 1].level + 1 : 0;
    level = level < 0 ? 0 : level > most ? most : level;
    o->entries[o->nentries++] = (struct pdf_entry){ level, page, y, strdup(title) };
}

/* The contents list; its object, 0 if there is none. */
void buf_hex(struct buf *b, const char *s)
{
    buf_add(b, "<", 1);
    for (; *s; s++)
        buf_f(b, "%02X", (unsigned char)*s);
    buf_add(b, ">", 1);
}

void pdf_anchor(PdfOut *o, const char *name, int page, double y)
{
    if (pdf_room(o, (void **)&o->anchors, o->nanchors, &o->capanchors, sizeof *o->anchors) != 0)
        return;
    struct pdf_anchor *a = &o->anchors[o->nanchors];
    *a = (struct pdf_anchor){ strdup(name), page, y };
    o->nanchors += a->name != NULL;
    o->failed |= a->name == NULL;
}

static int by_name(const void *a, const void *b)
{
    return strcmp(((const struct pdf_anchor *)a)->name, ((const struct pdf_anchor *)b)->name);
}

/* The names, sorted, as the format wants them; the first of two alike. */
static int write_anchors(PdfOut *o)
{
    struct buf b = { 0 };
    if (!o->nanchors)
        return 0;
    int n = pdf_object(o);
    qsort(o->anchors, (size_t)o->nanchors, sizeof *o->anchors, by_name);
    buf_f(&b, "<</Names[");
    for (int i = 0; i < o->nanchors; i++) {
        const struct pdf_anchor *a = &o->anchors[i];
        if (a->page < 1 || a->page > o->npages || (i && !strcmp(a->name, a[-1].name)))
            continue;
        buf_hex(&b, a->name);
        buf_f(&b, "[%d 0 R/XYZ null ", o->page[a->page - 1]);
        buf_num(&b, o->page_height[a->page - 1] - a->y);
        buf_f(&b, "null]\n");
    }
    buf_f(&b, "]>>");
    write_buf(o, n, &b);
    return n;
}

static int write_outline(PdfOut *o)
{
    if (!o->nentries)
        return 0;
    int root = pdf_object(o), first = o->nobjects + 1, top = 0, last = 0;
    for (int i = 0; i < o->nentries; i++)
        pdf_object(o);
    if (o->failed)
        return 0;
    for (int i = 0; i < o->nentries; i++) {
        const struct pdf_entry *e = &o->entries[i];
        int up = -1, prev = -1, next = -1, child = -1, end = -1, below = 0;
        for (int j = i - 1; j >= 0 && up < 0; j--) {
            if (o->entries[j].level < e->level)
                up = j;
            else if (o->entries[j].level == e->level && prev < 0)
                prev = j;
        }
        for (int j = i + 1; j < o->nentries && o->entries[j].level >= e->level; j++) {
            if (o->entries[j].level == e->level) {
                next = j;
                break;
            }
            if (o->entries[j].level == e->level + 1) {
                child = child < 0 ? j : child;
                end = j;
                below++;
            }
        }
        if (e->level == 0) {
            top++;
            last = i;
        }
        struct buf b = { 0 };
        buf_f(&b, "<</Title");
        buf_text(&b, e->title ? e->title : "");
        buf_f(&b, "/Parent %d 0 R", up < 0 ? root : first + up);
        if (prev >= 0)
            buf_f(&b, "/Prev %d 0 R", first + prev);
        if (next >= 0)
            buf_f(&b, "/Next %d 0 R", first + next);
        if (child >= 0)
            buf_f(&b, "/First %d 0 R/Last %d 0 R/Count -%d", first + child, first + end, below);
        if (e->page >= 1 && e->page <= o->npages) {
            buf_f(&b, "/Dest[%d 0 R/XYZ null ", o->page[e->page - 1]);
            buf_num(&b, o->page_height[e->page - 1] - e->y);
            buf_f(&b, "null]");
        }
        buf_f(&b, ">>");
        write_buf(o, first + i, &b);
    }
    struct buf b = { 0 };
    buf_f(&b, "<</Type/Outlines/First %d 0 R/Last %d 0 R/Count %d>>", first, first + last, top);
    write_buf(o, root, &b);
    return root;
}

static void release(PdfOut *o)
{
    for (int i = 0; i < o->nfonts; i++) {
        l2d_font_free(o->fonts[i].font);
        free(o->fonts[i].ch);
    }
    for (int i = 0; i < o->nentries; i++)
        free(o->entries[i].title);
    for (int i = 0; i < o->nanchors; i++)
        free(o->anchors[i].name);
    free(o->anchors);
    free(o->fonts);
    free(o->images);
    free(o->states);
    free(o->entries);
    free(o->page);
    free(o->page_height);
    free(o->at);
    free(o->lang);
    free(o->path);
    free(o);
}

int pdf_finish(PdfOut *o)
{
    struct buf b = { 0 };
    if (!o->npages)
        pdf_page(o, PDF_A4_WIDTH, PDF_A4_HEIGHT);       /* a PDF has at least one */
    pdf_page_end(o);
    pdf_fonts_write(o);
    int outline = write_outline(o), names = write_anchors(o);
    buf_f(&b, "<</Type/Pages/Count %d/Kids[", o->npages);
    for (int i = 0; i < o->npages; i++)
        buf_f(&b, "%d 0 R%s", o->page[i], i % 10 == 9 ? "\n" : " ");
    buf_f(&b, "]>>");
    write_buf(o, o->pages, &b);
    buf_f(&b, "<</Type/Catalog/Pages %d 0 R", o->pages);
    if (outline)
        buf_f(&b, "/Outlines %d 0 R/PageMode/UseOutlines", outline);
    if (names)
        buf_f(&b, "/Names<</Dests %d 0 R>>", names);
    if (o->lang) {
        buf_f(&b, "/Lang");
        buf_text(&b, o->lang);
    }
    buf_f(&b, ">>");
    write_buf(o, o->catalog, &b);

    long xref = ftell(o->f);
    fprintf(o->f, "xref\n0 %d\n0000000000 65535 f \n", o->nobjects + 1);
    for (int i = 0; i < o->nobjects; i++)
        fprintf(o->f, "%010ld 00000 %c \n", o->at[i], o->at[i] ? 'n' : 'f');
    fprintf(o->f, "trailer\n<</Size %d/Root %d 0 R", o->nobjects + 1, o->catalog);
    if (o->info)
        fprintf(o->f, "/Info %d 0 R", o->info);
    fprintf(o->f, ">>\nstartxref\n%ld\n%%%%EOF\n", xref);
    int bad = o->failed || xref < 0 || ferror(o->f);
    bad = fclose(o->f) != 0 || bad;
    if (bad)
        unlink(o->path);
    release(o);
    return bad ? -1 : 0;
}

void pdf_cancel(PdfOut *o)
{
    if (!o)
        return;
    pdf_page_end(o);
    fclose(o->f);
    unlink(o->path);
    release(o);
}
