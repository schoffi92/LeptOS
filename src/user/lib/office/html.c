/*
 * html.c - HTML as a document: what mails are written in. One long page.
 *
 * Read: the text elements, lists, quotes, links, pictures, tables (which
 * most mails are laid out with), `style` attributes and the old attributes
 * (bgcolor, align, width...). Not read: style sheets, scripts, forms,
 * anything placed freely. Nothing is ever fetched: pictures come from the
 * caller, by their address.
 */
#define _GNU_SOURCE                     /* strcasestr */
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "model.h"

#define DEEP    200                     /* elements in elements */
#define COLUMNS 64
#define CELLS   20000
#define PX      0.75                    /* points */

struct hcell {
    struct cell c;                      /* (first: a hcell is a cell) */
    struct blocks b;
    double want;                        /* points; negative: that part of the table, 1 is all; 0: not said */
};
struct htable {
    struct table t;                     /* (first) */
    double want, pad, spacing;
    struct border border;
    int busy[COLUMNS];                  /* rows a cell above still covers */
    int col;
    struct row *row, *last_row;
    struct cell *last;
    int valign;
};

struct element {
    char tag[12];
    struct cprops c;
    int align, pre, hidden, number;     /* number: a list's next; -1: bullets, 0: no list */
    double left, right, after, line;
    uint32_t background;                /* for its paragraphs */
    struct border bar;                  /* at their left */
    const char *link;
    struct blocks *to;
    struct htable *table;               /* its cells go there */
};

struct html {
    OfDoc *d;
    const char *p, *e;
    struct element stack[DEEP];
    int n;
    struct para *para;
    int space, some;                    /* a space waits; the paragraph has something */
    double gap;                         /* above the next paragraph */
    const char *label;                  /* the next paragraph's bullet */
    int cells;
    double width;
};

/* ---- Letters ------------------------------------------------------------------------- */

static uint32_t named(const char *s, size_t n)
{
    static const char latin[] =         /* U+00A0 on */
        "nbsp iexcl cent pound curren yen brvbar sect uml copy ordf laquo not shy reg macr deg plusmn sup2 sup3 acute micro para middot cedil sup1 ordm raquo frac14 frac12 frac34 iquest "
        "Agrave Aacute Acirc Atilde Auml Aring AElig Ccedil Egrave Eacute Ecirc Euml Igrave Iacute Icirc Iuml ETH Ntilde Ograve Oacute Ocirc Otilde Ouml times Oslash Ugrave Uacute Ucirc Uuml Yacute THORN szlig "
        "agrave aacute acirc atilde auml aring aelig ccedil egrave eacute ecirc euml igrave iacute icirc iuml eth ntilde ograve oacute ocirc otilde ouml divide oslash ugrave uacute ucirc uuml yacute thorn yuml ";
    static const struct { const char *name; uint32_t c; } more[] = {
        { "amp", '&' }, { "lt", '<' }, { "gt", '>' }, { "quot", '"' }, { "apos", '\'' }, { "euro", 0x20AC }, { "ndash", 0x2013 }, { "mdash", 0x2014 }, { "lsquo", 0x2018 }, { "rsquo", 0x2019 },
        { "sbquo", 0x201A }, { "ldquo", 0x201C }, { "rdquo", 0x201D }, { "bdquo", 0x201E }, { "hellip", 0x2026 }, { "bull", 0x2022 }, { "trade", 0x2122 }, { "dagger", 0x2020 }, { "Dagger", 0x2021 },
        { "permil", 0x2030 }, { "lsaquo", 0x2039 }, { "rsaquo", 0x203A }, { "ensp", 0x2002 }, { "emsp", 0x2003 }, { "thinsp", 0x2009 }, { "zwnj", 0x200C }, { "zwj", 0x200D }, { "larr", 0x2190 },
        { "uarr", 0x2191 }, { "rarr", 0x2192 }, { "darr", 0x2193 }, { "harr", 0x2194 }, { "minus", 0x2212 }, { "infin", 0x221E }, { "asymp", 0x2248 }, { "ne", 0x2260 }, { "le", 0x2264 }, { "ge", 0x2265 },
        { "OElig", 0x152 }, { "oelig", 0x153 }, { "Scaron", 0x160 }, { "scaron", 0x161 }, { "Yuml", 0x178 }, { "fnof", 0x192 }, { "circ", 0x2C6 }, { "tilde", 0x2DC }, { "hearts", 0x2665 }, { "check", 0x2713 },
    };
    uint32_t c = 0xA0;
    for (const char *p = latin; *p; c++) {
        size_t k = strcspn(p, " ");
        if (k == n && !memcmp(p, s, n))
            return c;
        p += k + 1;
    }
    for (size_t i = 0; i < sizeof more / sizeof *more; i++)
        if (strlen(more[i].name) == n && !memcmp(more[i].name, s, n))
            return more[i].c;
    return 0;
}

/* The letter at p (an & begins it): how long it is there; *c 0: none. */
static size_t entity(const char *p, const char *e, uint32_t *c)
{
    size_t n = 1;
    *c = 0;
    if (p + 2 < e && p[1] == '#') {
        int hex = (p[2] | 32) == 'x';
        n = hex ? 3 : 2;
        size_t from = n;
        for (; p + n < e && n < 12 && (hex ? isxdigit((unsigned char)p[n]) : isdigit((unsigned char)p[n])); n++)
            *c = *c * (hex ? 16 : 10) + (uint32_t)(isdigit((unsigned char)p[n]) ? p[n] - '0' : (p[n] | 32) - 'a' + 10);
        if (n == from || !*c || *c > 0x10FFFF || (*c >= 0xD800 && *c < 0xE000))
            *c = 0xFFFD;
        if (*c >= 128 && *c < 160) {    /* Windows' letters, by mistake */
            static const uint16_t w[32] = { 0x20AC, 0x81, 0x201A, 0x192, 0x201E, 0x2026, 0x2020, 0x2021, 0x2C6, 0x2030, 0x160, 0x2039, 0x152, 0x8D, 0x17D, 0x8F,
                                            0x90, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x2DC, 0x2122, 0x161, 0x203A, 0x153, 0x9D, 0x17E, 0x178 };
            *c = w[*c - 128];
        }
    } else {
        while (p + n < e && n < 12 && isalnum((unsigned char)p[n])) n++;
        *c = named(p + 1, n - 1);
        if (!*c)
            return 1;
    }
    return n + (p + n < e && p[n] == ';');
}

/* ---- Attributes and styles -------------------------------------------------------------- */

struct tag { const char *s, *e; };      /* between its name and its > */

/* An attribute's value, entities undone; NULL: not there. At most n - 1 bytes. */
static char *attr(const struct tag *t, const char *name, char *out, size_t n)
{
    size_t k = strlen(name), o = 0;
    for (const char *p = t->s; p < t->e;) {
        while (p < t->e && (isspace((unsigned char)*p) || *p == '/')) p++;
        const char *a = p;
        while (p < t->e && *p != '=' && !isspace((unsigned char)*p) && *p != '/') p++;
        size_t len = (size_t)(p - a);
        while (p < t->e && isspace((unsigned char)*p)) p++;
        const char *v = p, *ve = p;
        if (p < t->e && *p == '=') {
            for (p++; p < t->e && isspace((unsigned char)*p); p++)
                ;
            char q = p < t->e && (*p == '"' || *p == '\'') ? *p++ : 0;
            v = p;
            while (p < t->e && (q ? *p != q : !isspace((unsigned char)*p))) p++;
            ve = p;
            if (q && p < t->e) p++;
        } else if (!len) {
            p++;
            continue;
        }
        if (len != k || strncasecmp(a, name, k))
            continue;
        while (v < ve && o + 5 < n) {
            uint32_t c;
            if (*v == '&') {
                size_t m = entity(v, ve, &c);
                if (c) {
                    o += (size_t)doc_encode(c, out + o);
                    v += m;
                    continue;
                }
            }
            out[o++] = *v++;
        }
        out[o] = '\0';
        return out;
    }
    return NULL;
}

/* A property of a style attribute: the last one counts. */
static int prop(const char *style, const char *name, char *out, size_t n)
{
    size_t k = strlen(name);
    int got = 0;
    for (const char *p = style; p && *p;) {
        while (*p == ';' || isspace((unsigned char)*p)) p++;
        const char *v = p + strcspn(p, ":;");
        size_t len = (size_t)(v - p);
        while (len && isspace((unsigned char)p[len - 1])) len--;
        const char *e = v;
        int in = 0;
        for (; *e && (in || *e != ';'); e++) in += (*e == '(') - (*e == ')' && in);
        if (*v == ':' && len == k && !strncasecmp(p, name, k)) {
            for (v++; isspace((unsigned char)*v); v++)
                ;
            size_t m = (size_t)(e - v);
            const char *bang = memchr(v, '!', m);
            if (bang) m = (size_t)(bang - v);
            while (m && isspace((unsigned char)v[m - 1])) m--;
            snprintf(out, n, "%.*s", (int)(m < n ? m : n - 1), v);
            got = 1;
        }
        p = e;
    }
    return got;
}

static int color(const char *s, uint32_t *out)          /* 0xAARRGGBB; 0: none */
{
    static const struct { const char *name; uint32_t c; } names[] = {
        { "black", 0 }, { "white", 0xFFFFFF }, { "red", 0xFF0000 }, { "green", 0x008000 }, { "blue", 0x0000FF }, { "gray", 0x808080 }, { "grey", 0x808080 }, { "silver", 0xC0C0C0 },
        { "maroon", 0x800000 }, { "yellow", 0xFFFF00 }, { "olive", 0x808000 }, { "lime", 0x00FF00 }, { "aqua", 0x00FFFF }, { "cyan", 0x00FFFF }, { "teal", 0x008080 }, { "navy", 0x000080 },
        { "fuchsia", 0xFF00FF }, { "magenta", 0xFF00FF }, { "purple", 0x800080 }, { "orange", 0xFFA500 }, { "darkgray", 0xA9A9A9 }, { "darkgrey", 0xA9A9A9 }, { "lightgray", 0xD3D3D3 },
        { "lightgrey", 0xD3D3D3 }, { "whitesmoke", 0xF5F5F5 }, { "brown", 0xA52A2A }, { "pink", 0xFFC0CB }, { "gold", 0xFFD700 }, { "darkblue", 0x00008B }, { "darkred", 0x8B0000 }, { "darkgreen", 0x006400 },
    };
    while (isspace((unsigned char)*s)) s++;
    if (*s == '#' || strspn(s, "0123456789abcdefABCDEF") == 6) {
        const char *h = s + (*s == '#');
        size_t n = strspn(h, "0123456789abcdefABCDEF");
        unsigned long v = strtoul(h, NULL, 16);
        if (n == 6) *out = 0xFF000000 | (uint32_t)v;
        else if (n == 3) *out = 0xFF000000 | (uint32_t)((v >> 8 & 15) * 0x110000 + (v >> 4 & 15) * 0x1100 + (v & 15) * 0x11);
        else return 0;
        return 1;
    }
    if (!strncasecmp(s, "rgb", 3)) {
        double v[4] = { 0, 0, 0, 1 };
        const char *p = strchr(s, '(');
        for (int i = 0; p && i < 4 && *p && *p != ')'; i++) {
            char *e;
            p++;
            v[i] = strtod(p, &e);
            if (*e == '%') v[i] *= i < 3 ? 2.55 : 0.01;
            p = e + strcspn(e, ",/) 0123456789.");
            while (*p == ' ' && strchr(" ,/", p[1])) p++;
        }
        for (int i = 0; i < 4; i++) v[i] = v[i] > 0 ? fmin(v[i], i < 3 ? 255 : 1) : 0;
        *out = v[3] < 0.05 ? 0 : 0xFF000000 | (uint32_t)v[0] << 16 | (uint32_t)v[1] << 8 | (uint32_t)v[2];
        return 1;
    }
    size_t n = strcspn(s, " ;");
    if (n == 11 && !strncasecmp(s, "transparent", n)) {
        *out = 0;
        return 1;
    }
    for (size_t i = 0; i < sizeof names / sizeof *names; i++)
        if (strlen(names[i].name) == n && !strncasecmp(names[i].name, s, n)) {
            *out = 0xFF000000 | names[i].c;
            return 1;
        }
    return 0;
}

/* A length in points; a part of something negative (-1: all of it). NAN: not one. */
static double length(const char *s, double em)
{
    char *e;
    double v = strtod(s, &e);
    if (e == s || !isfinite(v))
        return NAN;
    while (*e == ' ') e++;
    if (*e == '%') return v < 0 ? 0 : -fmin(v, 100) / 100;
    if (!strncasecmp(e, "pt", 2)) return doc_sane(v);
    if (!strncasecmp(e, "em", 2) || !strncasecmp(e, "rem", 3)) return doc_sane(v * (*e == 'r' ? 11 : em));
    if (!strncasecmp(e, "cm", 2)) return doc_sane(v * 72 / 2.54);
    if (!strncasecmp(e, "in", 2)) return doc_sane(v * 72);
    return doc_sane(v * PX);
}

/* margin, padding: all of it, or a side. Parts of the width count as 0. */
static void sides(const char *style, const char *name, double em, double v[4])
{
    static const char *const side[] = { "top", "right", "bottom", "left" };
    char t[120], one[40];
    if (prop(style, name, t, sizeof t)) {
        double k[4];
        int n = 0;
        for (char *rest, *w = strtok_r(t, " ", &rest); w && n < 4; w = strtok_r(NULL, " ", &rest)) {
            double x = length(w, em);
            k[n++] = x > 0 ? x : 0;
        }
        if (n) {
            v[0] = k[0];
            v[1] = n > 1 ? k[1] : k[0];
            v[2] = n > 2 ? k[2] : k[0];
            v[3] = n > 3 ? k[3] : v[1];
        }
    }
    for (int i = 0; i < 4; i++) {
        snprintf(one, sizeof one, "%s-%s", name, side[i]);
        if (prop(style, one, t, sizeof t)) {
            double x = length(t, em);
            v[i] = x > 0 ? x : 0;
        }
    }
}

static int border(const char *style, const char *name, double em, struct border *b)
{
    char t[120];
    if (!prop(style, name, t, sizeof t))
        return 0;
    struct border r = { 0.75, 0xFF000000, LINE_SINGLE };
    if (strstr(t, "none") || strstr(t, "hidden") || t[0] == '0') r.width = 0;
    if (strstr(t, "dash")) r.style = LINE_DASHED;
    if (strstr(t, "dotted")) r.style = LINE_DOTTED;
    if (strstr(t, "double")) r.style = LINE_DOUBLE;
    for (char *rest, *w = strtok_r(t, " ", &rest); w; w = strtok_r(NULL, " ", &rest)) {
        uint32_t c;
        double x = isdigit((unsigned char)*w) || *w == '.' ? length(w, em) : NAN;
        if (x >= 0 && r.width > 0) r.width = fmin(x, 20);
        else if (!strncasecmp(w, "rgb", 3)) ;
        else if (color(w, &c)) r.color = c;
    }
    if (prop(style, name, t, sizeof t) && strstr(t, "rgb")) color(strstr(t, "rgb"), &r.color);
    if (!r.color) r.width = 0;
    *b = r;
    return 1;
}

static int is(const char *a, const char *b) { return !strcasecmp(a, b); }
static int among(const char *tag, const char *list)     /* "p div": one of these words */
{
    size_t n = strlen(tag);
    for (const char *p = list; *p;) {
        size_t k = strcspn(p, " ");
        if (k == n && !memcmp(p, tag, n))
            return 1;
        p += k + (p[k] == ' ');
    }
    return 0;
}

/* ---- Paragraphs ------------------------------------------------------------------------------ */

static struct element *top(struct html *x) { return &x->stack[x->n - 1]; }

static void end_para(struct html *x)
{
    if (x->para && x->para->last && x->para->last->kind == R_TEXT && !strcmp(x->para->last->text, "\n") && x->para->runs != x->para->last) {
        /* A <br> at the end of a block makes no line of its own. */
        struct run *r = x->para->runs;
        while (r->next != x->para->last) r = r->next;
        r->next = NULL;
        x->para->last = r;
    }
    x->para = NULL;
    x->space = x->some = 0;
}

static void gap(struct html *x, double h) { x->gap = fmax(x->gap, fmin(h, 200)); }

static struct para *para(struct html *x)
{
    if (x->para)
        return x->para;
    struct element *s = top(x);
    int first = !s->to->first;
    struct para *p = x->para = doc_add_para(x->d, s->to);
    p->c = s->c;
    p->p.align = s->align;
    p->p.left = fmin(s->left, 300);
    p->p.right = fmin(s->right, 300);
    p->p.before = first ? 0 : x->gap;
    p->p.line_factor = s->line > 0 ? s->line : 1.1;
    p->p.background = s->background;
    p->p.border[LEFT] = s->bar;
    if (s->bar.width > 0) p->p.border_gap = 6;
    if (x->label) {
        p->label = x->label;
        p->label_c = s->c;
        p->label_c.underline = p->label_c.strike = 0;
        p->label_tab = 1;
        p->p.first = -16;
        p->p.tabs[0] = (TlTab){ .at = p->p.left };
        p->p.ntabs = 1;
        x->label = NULL;
    }
    x->gap = 0;
    return p;
}

/* The space that waits belongs to what was before it: a link does not begin
   with one. */
static void put_space(struct html *x)
{
    if (x->space && x->some && x->para && x->para->last) {
        struct run *r = x->para->last;
        doc_add_text(x->d, x->para, &r->c, r->link, " ");
    }
    x->space = 0;
}

static void text(struct html *x, const char *p, const char *e)
{
    struct element *s = top(x);
    char *t = malloc((size_t)(e - p) * 3 + 8), *o = t;  /* (an entity is no shorter than its letter, but for a few) */
    if (!t) {
        x->d->failed = 1;
        return;
    }
    if (s->table)                       /* between cells */
        p = e;
    while (p < e) {
        uint32_t c = 0;
        size_t n = 1;
        if (*p == '&') n = entity(p, e, &c);
        if (!c && !s->pre && isspace((unsigned char)*p)) {
            x->space = 1;
            p++;
            continue;
        }
        if (!c && s->pre && *p == '\r') {
            p++;
            continue;
        }
        if (c == 0xFEFF || c == 0x200B || c == 0xAD) {
            p += n;
            continue;
        }
        if (x->space && o == t && !s->pre) put_space(x);
        else if (x->space && x->some && !s->pre) *o++ = ' ';
        x->space = 0;
        x->some = 1;
        if (c) o += doc_encode(c, o);
        else if ((unsigned char)*p < 32 && *p != '\n' && *p != '\t') *o++ = ' ';
        else *o++ = *p;
        p += n;
    }
    *o = '\0';
    if (o > t)
        doc_add_text(x->d, para(x), &s->c, s->link, t);
    free(t);
}

static void picture(struct html *x, const struct tag *t)
{
    struct element *s = top(x);
    char src[4000], v[200], style[1500];
    double w = NAN, h = NAN;
    if (s->table || !attr(t, "src", src, sizeof src) || !*src)
        return;
    if (!attr(t, "style", style, sizeof style)) *style = '\0';
    if (attr(t, "width", v, sizeof v)) w = length(v, 0);
    if (attr(t, "height", v, sizeof v)) h = length(v, 0);
    if (prop(style, "width", v, sizeof v)) w = length(v, s->c.size);
    if (prop(style, "height", v, sizeof v)) h = length(v, s->c.size);
    if ((prop(style, "display", v, sizeof v) && is(v, "none")) || (w >= 0 && w < 2) || (h >= 0 && h < 2))
        return;                         /* one dot: somebody counts readers */
    if (h < 0) h = NAN;
    size_t n = 0;
    void *data = x->d->fetch ? x->d->fetch(x->d->fetch_data, src, &n) : NULL;
    L2dSurface *pixels = data ? doc_decode(data, n) : NULL;
    free(data);
    if (!pixels) {                      /* its words instead */
        if (!strncasecmp(src, "http:", 5) || !strncasecmp(src, "https:", 6)) x->d->remote++;
        if (attr(t, "alt", src, sizeof src) && *src) {
            struct cprops c = s->c;
            c.color = 0xFF707070;
            for (char *q = src; *q; q++)
                if ((unsigned char)*q < 32) *q = ' ';
            put_space(x);
            doc_add_text(x->d, para(x), &c, s->link, src);
            x->space = 0;
            x->some = 1;
        }
        return;
    }
    struct picture *p = doc_new(x->d, sizeof *p);
    double pw = pixels->width, ph = pixels->height;
    l2d_surface_free(pixels);           /* (read again when it is seen) */
    p->file = doc_str(x->d, src);
    p->x = p->y = NAN;
    p->place = PLACE_INLINE;
    double max = NAN;
    if (prop(style, "max-width", v, sizeof v)) max = length(v, s->c.size);
    if (w < 0) w *= -x->width;
    if (isnan(w)) w = isnan(h) ? pw * PX : h * pw / ph;
    if (max > 0) w = fmin(w, max);
    if (isnan(h) || max > 0) h = w * ph / pw;
    p->w = fmin(fmax(w, 1), 2000);
    p->h = fmin(fmax(h, 1), 4000);
    put_space(x);
    struct run *r = doc_add_run(x->d, para(x), R_IMAGE, &s->c);
    r->picture = p;
    r->link = s->link;
    x->some = 1;
    x->space = 0;
}

/* ---- Tables --------------------------------------------------------------------------------------- */

static struct htable *add_table(struct html *x, const struct tag *t, const char *style)
{
    struct element *s = top(x);
    struct htable *h = doc_new(x->d, sizeof *h);
    char v[100];
    double em = s->c.size;
    doc_add_table(x->d, s->to);
    s->to->last->table = &h->t;
    h->pad = PX;
    h->spacing = 0;
    if (attr(t, "cellpadding", v, sizeof v)) h->pad = fmin(fmax(length(v, em), 0), 72);
    if (attr(t, "cellspacing", v, sizeof v)) h->spacing = fmin(fmax(length(v, em), 0), 72);
    if (attr(t, "border", v, sizeof v) && atoi(v) > 0) h->border = (struct border){ 0.75, 0xFFA0A0A0, LINE_SINGLE };
    if (attr(t, "width", v, sizeof v)) h->want = length(v, em);
    if (prop(style, "width", v, sizeof v)) h->want = length(v, em);
    if (isnan(h->want)) h->want = 0;
    h->t.align = s->align == TL_CENTER ? TL_CENTER : TL_LEFT;   /* <center>, <td align=center> */
    if (attr(t, "align", v, sizeof v)) h->t.align = is(v, "center") ? TL_CENTER : is(v, "right") ? TL_RIGHT : TL_LEFT;
    if (prop(style, "margin", v, sizeof v) && strstr(v, "auto")) h->t.align = TL_CENTER;
    h->t.indent = fmin(s->left, 300);
    h->t.before = s->to->first == s->to->last ? 0 : x->gap;
    h->t.fits = 1;
    double m[4] = { h->t.before };
    sides(style, "margin", em, m);
    h->t.before = fmin(fmax(m[0], h->t.before), 200);
    x->gap = 0;
    return h;
}

static void add_row(struct html *x, struct htable *h, const struct tag *t, const char *style)
{
    char v[60];
    struct row *r = doc_new(x->d, sizeof *r);
    if (h->last_row) h->last_row->next = r;
    else h->t.rows = r;
    h->last_row = h->row = r;
    h->last = NULL;
    h->col = 0;
    h->valign = 1;
    if (t && attr(t, "valign", v, sizeof v)) h->valign = is(v, "top") ? 0 : is(v, "bottom") ? 2 : 1;
    if (t && attr(t, "height", v, sizeof v)) r->height = fmin(fmax(length(v, 0), 0), 2000);
    if (style && prop(style, "height", v, sizeof v)) r->height = fmin(fmax(length(v, 0), 0), 2000);
}

static struct hcell *add_cell(struct html *x, struct htable *h, const struct tag *t, const char *style, uint32_t background)
{
    char v[100];
    double em = top(x)->c.size, high = NAN;
    if (!h->row) add_row(x, h, NULL, NULL);
    if (h->col == 0 && !h->last)
        for (int i = 0; i < COLUMNS; i++)
            if (h->busy[i]) h->busy[i]--;
    while (h->col < COLUMNS && h->busy[h->col]) h->col++;
    if (h->col >= COLUMNS || ++x->cells > CELLS)
        return NULL;
    struct hcell *k = doc_new(x->d, sizeof *k);
    struct cell *c = &k->c;
    if (h->last) h->last->next = c;
    else h->row->cells = c;
    h->last = c;
    c->col = h->col;
    c->span = attr(t, "colspan", v, sizeof v) ? atoi(v) : 1;
    c->rows = attr(t, "rowspan", v, sizeof v) ? atoi(v) : 1;
    if (c->span < 1) c->span = 1;
    if (c->span > COLUMNS - c->col) c->span = COLUMNS - c->col;
    for (int i = c->col + 1; i < c->col + c->span; i++)
        if (h->busy[i]) c->span = i - c->col;
    if (c->rows < 1) c->rows = 1;
    if (c->rows > 500) c->rows = 500;
    for (int i = c->col; i < c->col + c->span; i++) h->busy[i] = c->rows;
    h->col += c->span;
    if (h->col > h->t.ncols) h->t.ncols = h->col;
    c->background = background;
    for (int i = 0; i < 4; i++) {
        static const char *const sides_[] = { "border-top", "border-right", "border-bottom", "border-left" };
        c->pad[i] = h->pad + h->spacing / 2;
        c->border[i] = h->border;
        border(style, "border", em, &c->border[i]);
        border(style, sides_[i], em, &c->border[i]);
    }
    sides(style, "padding", em, c->pad);
    doc_sane_pads(c->pad);
    if (attr(t, "width", v, sizeof v)) k->want = length(v, em);
    if (prop(style, "width", v, sizeof v)) k->want = length(v, em);
    if (isnan(k->want)) k->want = 0;
    if (attr(t, "height", v, sizeof v)) high = length(v, em);
    if (prop(style, "height", v, sizeof v)) high = length(v, em);
    if (high > 0 && c->rows == 1) h->row->height = fmax(h->row->height, fmin(high, 2000));
    c->valign = h->valign;
    if (attr(t, "valign", v, sizeof v) || prop(style, "vertical-align", v, sizeof v)) c->valign = is(v, "top") ? 0 : is(v, "bottom") ? 2 : 1;
    return k;
}

/* A letter's width in Arial, a thousand to its size. */
static double letter(unsigned char c, const struct cprops *k)
{
    static const uint16_t w[95] = {
        278, 278, 355, 556, 556, 889, 667, 191, 333, 333, 389, 584, 278, 333, 278, 278, 556, 556, 556, 556, 556, 556, 556, 556, 556, 556, 278, 278, 584, 584, 584, 556,
        1015, 667, 667, 722, 722, 667, 611, 778, 722, 278, 500, 667, 556, 833, 722, 778, 667, 778, 722, 667, 611, 722, 667, 944, 667, 667, 611, 278, 278, 278, 469, 556,
        333, 556, 556, 500, 556, 556, 278, 556, 556, 222, 222, 500, 222, 833, 556, 556, 556, 556, 333, 500, 278, 556, 500, 722, 500, 500, 500, 334, 260, 334, 584,
    };
    if (!strcmp(k->family, "Courier New")) return 0.6 * k->size;
    return (c >= 32 && c < 127 ? w[c - 32] : 600) / 1000.0 * k->size * (k->bold ? 1.08 : 1);
}

/* How wide a cell's things would be on lines of their own, roughly; *least:
   with every line broken. (fit_columns looks closer at the words.) */
static double natural(const struct block *b, double *least)
{
    double most = 0;
    *least = 0;
    for (; b; b = b->next) {
        double w = 0, l;
        if (b->kind == B_TABLE) {
            const struct htable *h = (const struct htable *)b->table;
            for (const struct row *r = h->t.rows; r; r = r->next) {
                double sum = 0, lsum = 0;
                for (const struct cell *c = r->cells; c; c = c->next) {
                    double cl, cw = natural(((const struct hcell *)c)->b.first, &cl);
                    double want = ((const struct hcell *)c)->want;
                    sum += fmax(cw, want) + c->pad[LEFT] + c->pad[RIGHT];
                    lsum += cl + c->pad[LEFT] + c->pad[RIGHT];
                }
                w = fmax(w, sum);
                *least = fmax(*least, lsum);
            }
            most = fmax(most, fmax(w, h->want));
            continue;
        }
        w = l = b->para->p.left + b->para->p.right;
        for (const struct run *r = b->para->runs; r; r = r->next) {
            if (r->kind == R_IMAGE) {
                w += r->picture->w;
                *least = fmax(*least, l + fmin(r->picture->w, 150));
            } else if (r->kind == R_TEXT) {
                for (const char *s = r->text; *s; s++) {
                    if (*s == '\n') {
                        most = fmax(most, w);
                        w = l;
                    } else if ((*s & 0xC0) != 0x80) {
                        w += letter((unsigned char)*s, &r->c);
                    }
                }
                *least = fmax(*least, l + fmin(w - l, r->c.size * 3));
            }
        }
        most = fmax(most, w + 1);
    }
    return most;
}

/* The columns' widths, from outside in: a table gets what its cell has. */
static void set_widths(struct html *x, struct blocks *in, double room, int depth)
{
    for (struct block *b = in->first; b; b = b->next) {
        if (b->kind == B_PARA) {
            double most = fmax(room - b->para->p.left - b->para->p.right, 12);
            for (struct run *r = b->para->runs; r; r = r->next)
                if (r->kind == R_IMAGE && r->picture->w > most) {
                    r->picture->h *= most / r->picture->w;
                    r->picture->w = most;
                }
            continue;
        }
        struct htable *h = (struct htable *)b->table;
        int n = h->t.ncols;
        double want[COLUMNS] = { 0 }, least[COLUMNS] = { 0 }, sum = 0, lsum = 0, fixed = 0;
        int said[COLUMNS] = { 0 };
        double have = fmax(room - h->t.indent, 12), target = h->want > 0 ? fmin(h->want, have) : h->want < 0 ? -h->want * have : 0;
        if (!n) {                       /* no cell at all */
            struct cell *c = doc_new(x->d, sizeof(struct hcell));
            struct row *r = doc_new(x->d, sizeof *r);
            c->span = c->rows = 1;
            r->cells = c;
            h->t.rows = r;
            h->t.ncols = n = 1;
        }
        for (int pass = 0; pass < 2; pass++)
            for (const struct row *r = h->t.rows; r; r = r->next)
                for (const struct cell *c = r->cells; c; c = c->next) {
                    const struct hcell *k = (const struct hcell *)c;
                    if ((c->span > 1) != pass)
                        continue;
                    double l, w = natural(k->b.first, &l) + c->pad[LEFT] + c->pad[RIGHT], s = k->want;
                    l += c->pad[LEFT] + c->pad[RIGHT];
                    if (s < 0) s *= -(target > 0 ? target : have);
                    if (!pass) {
                        if (s > 0 && !(k->want < 0 && target <= 0 && n == 1)) {
                            want[c->col] = said[c->col] ? fmax(want[c->col], s) : s;
                            said[c->col] = 1;
                        } else if (!said[c->col]) {
                            want[c->col] = fmax(want[c->col], w);
                        }
                        least[c->col] = fmax(least[c->col], l);
                    } else {            /* what it needs beyond its columns, the last takes */
                        double got = 0, lgot = 0;
                        for (int i = c->col; i < c->col + c->span; i++) got += want[i], lgot += least[i];
                        if (fmax(s, fmin(w, have)) > got) want[c->col + c->span - 1] += fmax(s, fmin(w, have)) - got;
                        if (l > lgot) least[c->col + c->span - 1] += l - lgot;
                    }
                }
        for (int i = 0; i < n; i++) {
            want[i] = fmax(want[i], fmax(least[i], 1));
            sum += want[i];
            lsum += least[i];
            if (said[i]) fixed += want[i];
        }
        if (target <= 0) target = fmin(sum, have);
        if (sum > target) {             /* each gives of what it can */
            double k = sum - lsum > 0.01 ? fmax(0, target - lsum) / (sum - lsum) : 0;
            for (int i = 0; i < n; i++) want[i] = least[i] + (want[i] - least[i]) * fmin(k, 1);
        } else if (sum < target) {      /* those that said nothing grow */
            double open = sum - fixed;
            for (int i = 0; i < n; i++)
                if (open <= 0.01 || !said[i]) want[i] += (target - sum) * want[i] / (open <= 0.01 ? sum : open);
        }
        h->t.width = doc_new(x->d, (size_t)n * sizeof(double));
        for (int i = 0; i < n; i++) h->t.width[i] = fmax(want[i], 1);
        for (struct row *r = h->t.rows; r; r = r->next)
            for (struct cell *c = r->cells; c; c = c->next) {
                struct hcell *k = (struct hcell *)c;
                double w = -c->pad[LEFT] - c->pad[RIGHT];
                for (int i = c->col; i < c->col + c->span; i++) w += h->t.width[i];
                if (depth < DEEP) set_widths(x, &k->b, fmax(w, 8), depth + 1);
                c->blocks = k->b.first;
            }
    }
}

/* ---- Elements ---------------------------------------------------------------------------------------- */

static const char blocks_[] = "p div h1 h2 h3 h4 h5 h6 ul ol li dl dt dd blockquote pre center table tr td th tbody thead tfoot caption address article section header footer main nav aside figure figcaption "
                              "form fieldset hr body html";

/* What an element's style says; block: it has paragraphs of its own. */
static void look(struct html *x, struct element *s, const struct tag *t, const char *style, int block)
{
    char v[200];
    uint32_t c;
    double parent = s->c.size, m[4] = { 0 }, p[4] = { 0 };
    if (prop(style, "font-size", v, sizeof v)) {
        double z = length(v, parent);
        static const struct { const char *name; double z; } sizes[] = { { "small", 9.5 }, { "x-small", 7.5 }, { "xx-small", 6.75 }, { "medium", 12 }, { "large", 13.5 }, { "x-large", 18 }, { "xx-large", 24 } };
        for (size_t i = 0; i < sizeof sizes / sizeof *sizes; i++)
            if (is(v, sizes[i].name)) z = sizes[i].z;
        if (z < 0) z *= -parent;
        if (strchr(v, '%')) z = parent * fmin(fmax(atof(v), 10), 1000) / 100;
        if (z == 0) s->hidden = 1;
        if (z > 0) s->c.size = fmin(fmax(z, 1), 96);
    }
    if (prop(style, "font-weight", v, sizeof v)) s->c.bold = !strncasecmp(v, "bold", 4) || atoi(v) >= 600;
    if (prop(style, "font-style", v, sizeof v)) s->c.italic = is(v, "italic") || is(v, "oblique");
    if (prop(style, "text-decoration", v, sizeof v) || prop(style, "text-decoration-line", v, sizeof v)) {
        s->c.underline = strstr(v, "underline") != NULL;
        s->c.strike = strstr(v, "line-through") != NULL;
    }
    if (prop(style, "text-transform", v, sizeof v)) s->c.caps = is(v, "uppercase") ? CAPS_ALL : 0;
    if (prop(style, "color", v, sizeof v) && color(v, &c) && c) s->c.color = c;
    if (prop(style, "font-family", v, sizeof v)) {
        char *q = v + strspn(v, " '\"");
        q[strcspn(q, ",'\"")] = '\0';
        int mono = strcasestr(q, "mono") || strcasestr(q, "courier") || strcasestr(q, "consol") || strcasestr(q, "menlo");
        int serif = is(q, "serif") || strcasestr(q, "times") || strcasestr(q, "georgia") || strcasestr(q, "garamond");
        s->c.family = mono ? "Courier New" : serif ? "Times New Roman" : is(q, "calibri") || is(q, "cambria") ? doc_str(x->d, q) : "Arial";
    }
    if (prop(style, "line-height", v, sizeof v)) {
        char *e;
        double k = strtod(v, &e);
        while (*e == ' ') e++;
        if (e != v && !*e) s->line = k / 1.15;
        else if (*e == '%') s->line = k / 115;
        else if (length(v, s->c.size) > 0) s->line = length(v, s->c.size) / s->c.size / 1.15;
        s->line = s->line > 0.6 ? fmin(s->line, 4) : 1;
    }
    if (prop(style, "text-align", v, sizeof v) || (block && attr(t, "align", v, sizeof v) && !is(s->tag, "table")))
        s->align = is(v, "center") ? TL_CENTER : is(v, "right") || is(v, "end") ? TL_RIGHT : is(v, "justify") ? TL_JUSTIFY : TL_LEFT;
    if ((prop(style, "display", v, sizeof v) && is(v, "none")) || (prop(style, "visibility", v, sizeof v) && is(v, "hidden")) ||
        (prop(style, "opacity", v, sizeof v) && atof(v) < 0.05) || (prop(style, "max-height", v, sizeof v) && length(v, 1) == 0))
        s->hidden = 1;
    int got = attr(t, "bgcolor", v, sizeof v) && color(v, &c);
    if (prop(style, "background-color", v, sizeof v)) got = color(v, &c);
    else if (prop(style, "background", v, sizeof v))
        for (char *w = v; *w; w += strcspn(w, " "), w += strspn(w, " "))
            if (color(w, &c)) { got = 1; break; }
    if (got && block) {
        if (c) s->background = c;
    } else if (got) {
        s->c.background = c;
    }
    if (!block)
        return;
    sides(style, "margin", s->c.size, m);
    if (is(s->tag, "table")) s->after = m[2];
    sides(style, "padding", s->c.size, p);
    if (!among(s->tag, "td th table tr body html")) {
        s->left += m[3] + p[3];
        s->right += m[1] + p[1];
        int said = prop(style, "margin", v, sizeof v) || prop(style, "margin-top", v, sizeof v);
        if (said || p[0] > 0) x->gap = said ? fmin(m[0] + p[0], 100) : fmax(x->gap, p[0]);
        said = prop(style, "margin", v, sizeof v) || prop(style, "margin-bottom", v, sizeof v);
        s->after = said ? m[2] + p[2] : fmax(s->after, p[2]);
        struct border b;
        if ((border(style, "border-left", s->c.size, &b) || border(style, "border", s->c.size, &b)) && b.width > 0) s->bar = b;
        if (border(style, "border-top", s->c.size, &b) && b.width > 0) {        /* a line across */
            struct para *q = doc_add_para(x->d, s->to);
            q->c = s->c;
            q->c.size = 2;
            q->p = (struct pprops){ .line_factor = 1, .left = fmin(s->left, 300), .before = x->gap, .after = 2 };
            q->p.border[TOP] = b;
            x->gap = 0;
        }
    }
}

static void close_top(struct html *x)
{
    struct element *s = top(x);
    if (among(s->tag, blocks_)) {
        end_para(x);
        gap(x, s->after);
        if (is(s->tag, "td") || is(s->tag, "th")) x->gap = 0;
        x->label = NULL;
    }
    x->n--;
}

/* Close the nearest element of that name, and what is open in it; not
   beyond a cell or table it is in. */
static void close_tag(struct html *x, const char *tag)
{
    int i = x->n - 1, cell = !among(tag, "td th tr table tbody thead tfoot body html");
    for (; i > 0 && !is(x->stack[i].tag, tag); i--)
        if ((cell && among(x->stack[i].tag, "td th table")) || (is(x->stack[i].tag, "table") && !among(tag, "body html")))
            return;
    while (i > 0 && x->n > i) close_top(x);
}

static void open_tag(struct html *x, const char *tag, const struct tag *t, int single)
{
    char style[3000], v[4000];
    if (!attr(t, "style", style, sizeof style)) *style = '\0';
    int block = among(tag, blocks_);

    /* What ends by itself. */
    if (is(tag, "li")) {
        for (int i = x->n - 1; i > 0 && !among(x->stack[i].tag, "ul ol td th"); i--)
            if (is(x->stack[i].tag, "li")) { close_tag(x, "li"); break; }
    } else if (among(tag, "dt dd")) {
        if (among(top(x)->tag, "dt dd")) close_top(x);
    } else if (among(tag, "td th tr tbody thead tfoot")) {
        int i = x->n - 1;
        while (i > 0 && !is(x->stack[i].tag, "table")) i--;
        if (i == 0) return;             /* no table around it */
        while (x->n - 1 > i && !(among(tag, "td th") && is(top(x)->tag, "tr"))) close_top(x);
    } else if (block && is(top(x)->tag, "p")) {
        close_top(x);
    }
    if (is(tag, "body") || is(tag, "html")) {
        uint32_t c;
        struct element *s = top(x);     /* (the page itself: the look only) */
        snprintf(s->tag, sizeof s->tag, "%s", "body");
        look(x, s, t, style, 1);
        if ((attr(t, "bgcolor", v, sizeof v) || prop(style, "background-color", v, sizeof v) || prop(style, "background", v, sizeof v)) && color(v, &c) && c) x->d->paper = c;
        if (attr(t, "text", v, sizeof v) && color(v, &c) && c) s->c.color = c;
        s->background = 0;
        s->hidden = 0;
        return;
    }
    if (block) end_para(x);
    if (is(tag, "br")) {
        struct para *p = para(x);
        doc_add_text(x->d, p, &top(x)->c, NULL, "\n");
        x->space = 0;
        x->some = 0;
        return;
    }
    if (is(tag, "img")) {
        if (!top(x)->hidden) picture(x, t);
        return;
    }
    if (is(tag, "hr")) {
        struct element *s = top(x);
        if (s->table || s->hidden) return;
        struct para *q = doc_add_para(x->d, s->to);
        q->c = s->c;
        q->c.size = 2;
        q->p = (struct pprops){ .line_factor = 1, .left = fmin(s->left, 300), .before = fmax(x->gap, 6), .after = 6 };
        q->p.border[TOP] = (struct border){ 0.75, 0xFFB0B0B0, LINE_SINGLE };
        x->gap = 0;
        return;
    }
    if (single || among(tag, "meta link input wbr area base col source embed param") || x->n == DEEP)
        return;

    struct element *was = top(x), *s = &x->stack[x->n++];
    *s = *was;
    snprintf(s->tag, sizeof s->tag, "%s", tag);
    s->after = 0;
    s->table = among(tag, "tr tbody thead tfoot") ? was->table : block ? NULL : was->table;
    if (block) s->number = was->number;
    if (*tag == 'h' && isdigit((unsigned char)tag[1])) {
        static const double size[] = { 2, 1.5, 1.17, 1, 0.83, 0.75 };
        double k = tag[1] >= '1' && tag[1] <= '6' ? size[tag[1] - '1'] : 1;
        s->c.size *= k;
        s->c.bold = 1;
        gap(x, s->c.size * 0.7);
        s->after = s->c.size * 0.6;
    } else if (among(tag, "p dl figure")) {
        gap(x, s->c.size);
        s->after = s->c.size;
    } else if (among(tag, "ul ol")) {
        int inner = 0;
        for (int i = x->n - 2; i > 0 && !among(x->stack[i].tag, "td th"); i--) inner |= among(x->stack[i].tag, "ul ol");
        s->number = *tag == 'u' ? -1 : attr(t, "start", v, sizeof v) ? atoi(v) : 1;
        s->left += 24;
        if (!inner) gap(x, s->c.size * 0.8), s->after = s->c.size * 0.8;
    } else if (is(tag, "li")) {
        if (was->number > 0) {
            char k[16], kind[8] = "";
            attr(t, "type", kind, sizeof kind);
            if (attr(t, "value", v, sizeof v)) was->number = atoi(v);
            doc_number(was->number++, *kind == 'a' ? "lowerLetter" : *kind == 'A' ? "upperLetter" : *kind == 'i' ? "lowerRoman" : "decimal", k, sizeof k - 2);
            strcat(k, ".");
            x->label = doc_str(x->d, k);
        } else {
            x->label = "\xE2\x80\xA2";
        }
        if (prop(style, "list-style", v, sizeof v) || prop(style, "list-style-type", v, sizeof v))
            if (strstr(v, "none")) x->label = NULL;
    } else if (is(tag, "dd")) {
        s->left += 24;
    } else if (is(tag, "blockquote")) {
        gap(x, 6);
        s->after = 6;
        s->left += 12;
        s->bar = (struct border){ 1.5, 0xFFB8C4D8, LINE_SINGLE };
        if (attr(t, "type", v, sizeof v) && is(v, "cite")) s->c.color = 0xFF5A6A80;
    } else if (is(tag, "pre")) {
        gap(x, 6);
        s->after = 6;
        s->pre = 1;
        s->c.family = "Courier New";
        s->c.size *= 0.9;
        if (x->p < x->e && *x->p == '\r') x->p++;
        if (x->p < x->e && *x->p == '\n') x->p++;
    } else if (is(tag, "center")) {
        s->align = TL_CENTER;
    } else if (among(tag, "b strong")) {
        s->c.bold = 1;
    } else if (among(tag, "i em cite var dfn")) {
        s->c.italic = 1;
    } else if (among(tag, "u ins")) {
        s->c.underline = 1;
    } else if (among(tag, "s strike del")) {
        s->c.strike = 1;
    } else if (among(tag, "code tt kbd samp")) {
        s->c.family = "Courier New";
        s->c.size *= 0.9;
    } else if (is(tag, "small")) {
        s->c.size = fmax(s->c.size * 0.83, 5);
    } else if (is(tag, "big")) {
        s->c.size = fmin(s->c.size * 1.2, 96);
    } else if (among(tag, "sup sub")) {
        s->c.vert = 1;
        s->c.rise = is(tag, "sup") ? 0.33 : -0.15;
    } else if (is(tag, "mark")) {
        s->c.background = 0xFFFFF59D;
    } else if (is(tag, "a")) {
        if (attr(t, "href", v, sizeof v)) {
            char *h = v + strspn(v, " \t\r\n");
            if (!strncasecmp(h, "http://", 7) || !strncasecmp(h, "https://", 8) || !strncasecmp(h, "mailto:", 7)) {
                s->link = doc_str(x->d, h);
                s->c.color = 0xFF1A5FB4;
                s->c.underline = 1;
            }
        }
    } else if (is(tag, "font")) {
        uint32_t c;
        static const double size[] = { 7.5, 10, 12, 13.5, 18, 24, 36 };
        if (attr(t, "color", v, sizeof v) && color(v, &c) && c) s->c.color = c;
        if (attr(t, "size", v, sizeof v)) {
            int k = *v == '+' || *v == '-' ? 3 + atoi(v) : atoi(v);
            s->c.size = size[(k < 1 ? 1 : k > 7 ? 7 : k) - 1];
        }
        if (attr(t, "face", v, sizeof v) && strcasestr(v, "courier")) s->c.family = "Courier New";
    }
    if (is(tag, "th")) s->c.bold = 1, s->align = TL_CENTER;
    if (among(tag, "td th table")) s->background = 0;
    look(x, s, t, style, block);

    if (is(tag, "table")) {
        if (was->table) {               /* between two cells: it is lost its place */
            s->hidden = 1;
            return;
        }
        if (s->hidden) return;
        uint32_t under = s->background;
        x->stack[x->n - 1].align = was->align;
        x->n--;
        struct htable *h = add_table(x, t, style);
        x->n++;
        s->table = h;
        s->background = under;          /* for its cells */
        s->left = s->right = 0;
        s->bar.width = 0;
        s->number = 0;
        if (!prop(style, "text-align", v, sizeof v)) s->align = TL_LEFT;
    } else if (is(tag, "tr")) {
        if (s->table && !s->hidden) add_row(x, s->table, t, style);
    } else if (among(tag, "td th")) {
        struct htable *h = was->table;
        struct hcell *k = h && !s->hidden ? add_cell(x, h, t, style, s->background ? s->background : was->background) : NULL;
        if (!k) {
            s->hidden = 1;
            return;
        }
        s->to = &k->b;
        s->table = NULL;
        s->background = 0;
        s->left = s->right = 0;
        x->gap = 0;
    } else if (is(tag, "caption")) {
        s->hidden = 1;
    }
}

static void read_all(struct html *x)
{
    while (x->p < x->e && !x->d->failed) {
        const char *p = x->p;
        if (*p != '<' || p + 1 >= x->e || !(isalpha((unsigned char)p[1]) || strchr("/!?", p[1]) != NULL) || !p[1]) {
            const char *e = memchr(p + 1, '<', (size_t)(x->e - p - 1));
            x->p = e ? e : x->e;
            if (!top(x)->hidden) text(x, p, x->p);
            continue;
        }
        if (x->e - p >= 4 && !memcmp(p, "<!--", 4)) {
            const char *e = p + 4;
            while (e < x->e && !(x->e - e >= 3 && !memcmp(e, "-->", 3))) e++;
            x->p = e < x->e ? e + 3 : x->e;
            continue;
        }
        int end = p[1] == '/';
        const char *n = p + 1 + end, *s = n;
        while (s < x->e && isalnum((unsigned char)*s)) s++;
        struct tag t = { s, s };
        char q = 0;
        for (; t.e < x->e && (*t.e != '>' || q); t.e++) {
            if (q ? *t.e == q : (*t.e == '"' || *t.e == '\'') && t.e[-1] == '=') q = q ? 0 : *t.e;
        }
        if (t.e == x->e && q) {         /* a quote never closed: to the next > */
            for (t.e = s; t.e < x->e && *t.e != '>'; t.e++)
                ;
        }
        x->p = t.e < x->e ? t.e + 1 : x->e;
        char tag[12] = "";
        for (size_t i = 0; i < sizeof tag - 1 && n + i < s; i++) tag[i] = (char)tolower((unsigned char)n[i]);
        if (!*tag)
            continue;
        if (!end && among(tag, "script style title head noscript template svg math select textarea object video audio canvas iframe")) {
            if (is(tag, "head") || (t.e > t.s && t.e[-1] == '/')) continue;     /* (what is in a head is skipped by itself) */
            size_t k = strlen(tag);
            const char *e = x->p;
            while (e < x->e && !(x->e - e > (long)k + 1 && e[0] == '<' && e[1] == '/' && !strncasecmp(e + 2, tag, k))) e++;
            while (e < x->e && *e != '>') e++;
            x->p = e < x->e ? e + 1 : x->e;
            continue;
        }
        if (!end) {
            open_tag(x, tag, &t, t.e > t.s && t.e[-1] == '/' && !among(tag, "p div td a span b i table tr"));
        } else if (is(tag, "br")) {
            open_tag(x, "br", &t, 1);
        } else if (!is(tag, "body") && !is(tag, "html")) {
            close_tag(x, tag);
        }
    }
    while (x->n > 1) close_top(x);
    end_para(x);
}

OfDoc *doc_from_html(const char *html, size_t n, double width, DocFetch fetch, void *data)
{
    OfDoc *d = calloc(1, sizeof *d);
    struct html *x = calloc(1, sizeof *x);
    if (!d || !x) {
        free(d);
        free(x);
        return NULL;
    }
    d->tab_every = 36;
    d->format = "HTML";
    d->fetch = fetch;
    d->fetch_data = data;
    d->paper = 0xFFFFFFFF;
    x->d = d;
    x->p = html;
    x->e = html + n;
    if (width < 60) width = 60;
    if (width > 4000) width = 4000;
    struct section *s = doc_new(d, sizeof *s);
    *s = (struct section){ .w = width, .h = 20000, .top = 9, .bottom = 9, .left = 9, .right = 9, .number_format = "decimal" };
    x->width = width - 18;
    x->n = 1;
    x->stack[0] = (struct element){ .tag = "body", .c = { .family = "Arial", .size = 11, .color = 0xFF1C1C1C }, .to = &d->body };
    read_all(x);
    if (!d->body.first) doc_add_para(d, &d->body)->c = x->stack[0].c;
    set_widths(x, &d->body, x->width, 0);
    for (struct block *b = d->body.first; b; b = b->next) b->section = s;
    free(x);
    if (d->failed) {
        doc_close(d);
        return NULL;
    }
    return d;
}

int doc_remote(const OfDoc *d) { return d->remote; }
