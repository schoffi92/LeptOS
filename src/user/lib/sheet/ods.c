/*
 * ods.c - ODS files (OpenDocument 1.2), read and written.
 *
 * A number format here is a code ("#,##0.00;[Red]-#,##0.00"); an ODS has a
 * small tree for each section of one. read_format() and put_format() turn
 * one into the other.
 */
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "officefile.h"
#include "sheet_in.h"

static void *need(void *p)
{
    if (!p)
        abort();
    return p;
}

static long num(const char *s, long other) { return s && *s ? strtol(s, NULL, 10) : other; }
static int same(const char *a, const char *b) { return a && !strcmp(a, b); }
static int among(long v, long lo, long hi) { return (int)(v < lo ? lo : v > hi ? hi : v); }

/* "2.5cm" in points. */
static double length(const char *s, double other)
{
    char *e;
    if (!s)
        return other;
    double v = strtod(s, &e);
    if (e == s || !(fabs(v) < 1e6))
        return other;
    return !strncmp(e, "cm", 2) ? v * 72 / 2.54 : !strncmp(e, "mm", 2) ? v * 72 / 25.4 : !strncmp(e, "in", 2) ? v * 72 :
           !strncmp(e, "px", 2) ? v * 0.75 : !strncmp(e, "pc", 2) ? v * 12 : v;
}
static long color(const char *s) { return s && *s == '#' && strlen(s) == 7 ? strtol(s + 1, NULL, 16) : -1; }

/* ---- Reading: styles ------------------------------------------------------------------ */

struct known { const char *name; const OfNode *node; };
struct list { struct known *v; int n, cap; };
static void list_add(struct list *l, const char *name, const OfNode *n)
{
    if (!name)
        return;
    if (l->n == l->cap) {
        l->cap = l->cap ? l->cap * 2 : 64;
        l->v = need(realloc(l->v, (size_t)l->cap * sizeof *l->v));
    }
    l->v[l->n++] = (struct known){ name, n };
}
static int by_name(const void *a, const void *b) { return strcmp(((const struct known *)a)->name, ((const struct known *)b)->name); }
static const OfNode *list_get(const struct list *l, const char *name)
{
    struct known k = { name, NULL }, *f = name && l->n ? bsearch(&k, l->v, (size_t)l->n, sizeof k, by_name) : NULL;
    return f ? f->node : NULL;
}

struct oread {
    ShBook *b;
    OfZip *z;
    struct list cells, columns, rows, tables, formats, pages, masters;
    int *ids;                           /* of cells' styles: ours, -1: not looked at yet */
    const OfNode *plain;                /* the default cell style */
};

/* Between quotes, unless all of it is plain. */
static void put_literal(struct out *o, const char *s)
{
    size_t plain = 0;
    while (s[plain] && ((s[plain] & 0x80) || strchr(" -+/():$,.", s[plain])))
        plain++;
    if (!s[plain]) {
        out_str(o, s);
        return;
    }
    while (*s) {
        size_t n = strcspn(s, "\"");
        if (n) {
            out_char(o, '"');
            out_bytes(o, s, n);
            out_char(o, '"');
        }
        s += n;
        if (*s) {
            out_str(o, "\\\"");
            s++;
        }
    }
}

static void read_format(const struct oread *x, const OfNode *f, struct out *o, int depth);

static void digits(struct out *o, const OfNode *n)
{
    int whole = among(num(of_attr(n, "number:min-integer-digits"), 0), 0, 20), places = among(num(of_attr(n, "number:decimal-places"), 0), 0, 20),
        least = among(num(of_attr(n, "number:min-decimal-places"), places), 0, places);
    if (same(of_attr(n, "number:decimal-replacement"), ""))
        least = 0;
    if (same(of_attr(n, "number:grouping"), "true")) {
        out_str(o, "#,");
        for (int i = whole < 3 ? 3 : whole; i > 0; i--)
            out_char(o, i > whole ? '#' : '0');
    } else if (!whole) {
        out_char(o, '#');
    } else {
        while (whole-- > 0)
            out_char(o, '0');
    }
    if (places)
        out_char(o, '.');
    for (int i = 0; i < places; i++)
        out_char(o, i < least ? '0' : '#');
    for (double by = strtod(of_attr(n, "number:display-factor") ? of_attr(n, "number:display-factor") : "1", NULL); by >= 1000; by /= 1000)
        out_char(o, ',');
}

static void read_format(const struct oread *x, const OfNode *f, struct out *o, int depth)
{
    if (!f || depth > 2)
        return;
    int maps = 0;
    for (const OfNode *m = of_child(f, "style:map"); m; m = of_next(m, "style:map"))
        maps++;
    int i = 0;
    for (const OfNode *m = of_child(f, "style:map"); m; m = of_next(m, "style:map"), i++) {
        const char *c = of_attr(m, "style:condition");
        c = c && !strncmp(c, "value()", 7) ? c + 7 : "";
        int usual = maps == 1 ? !strcmp(c, ">=0") : maps == 2 ? !strcmp(c, i ? "<0" : ">0") : maps == 3 ? !strcmp(c, i == 0 ? ">0" : i == 1 ? "<0" : "=0") : 0;
        if (!usual && *c && strlen(c) < 30) {
            out_char(o, '[');
            out_str(o, *c == '!' ? "<>" : c);
            if (*c == '!')
                out_str(o, c + 1 + (c[1] == '='));
            out_char(o, ']');
        }
        read_format(x, list_get(&x->formats, of_attr(m, "style:apply-style-name")), o, depth + 1);
        out_char(o, ';');
    }
    static const struct { long rgb; const char *name; } named[] = { { 0xFF0000, "[Red]" }, { 0x0000FF, "[Blue]" }, { 0x00FF00, "[Green]" }, { 0xFFFF00, "[Yellow]" },
                                                                    { 0xFF00FF, "[Magenta]" }, { 0x00FFFF, "[Cyan]" }, { 0xFFFFFF, "[White]" }, { 0, "[Black]" } };
    long rgb = color(of_attr(of_child(f, "style:text-properties"), "fo:color"));
    for (size_t k = 0; rgb >= 0 && k < sizeof named / sizeof *named; k++)
        if (named[k].rgb == rgb)
            out_str(o, named[k].name);
    int over = same(of_attr(f, "number:truncate-on-overflow"), "false");
    for (const OfNode *n = f->child; n; n = n->next) {
        int full = same(of_attr(n, "number:style"), "long");
        const char *open = over ? "[" : "", *close = over ? "]" : "";
        if (of_is(n, "number:text")) {
            char *t = of_text(n);
            if (of_is(f, "number:percentage-style") && t && strchr(t, '%')) {
                char *q = strchr(t, '%');
                *q = '\0';
                put_literal(o, t);
                out_char(o, '%');
                put_literal(o, q + 1);
            } else {
                put_literal(o, t ? t : "");
            }
            free(t);
        } else if (of_is(n, "number:number")) {
            if (!of_attr(n, "number:decimal-places") && !of_attr(n, "number:grouping") && num(of_attr(n, "number:min-integer-digits"), 1) == 1)
                out_str(o, "General");
            else
                digits(o, n);
        } else if (of_is(n, "number:scientific-number")) {
            digits(o, n);
            out_str(o, "E+");
            for (int k = among(num(of_attr(n, "number:min-exponent-digits"), 2), 1, 9); k > 0; k--)
                out_char(o, '0');
        } else if (of_is(n, "number:fraction")) {
            int up = among(num(of_attr(n, "number:min-numerator-digits"), 1), 1, 7), down = among(num(of_attr(n, "number:min-denominator-digits"), 1), 1, 7);
            const char *fixed = of_attr(n, "number:denominator-value");
            if (of_attr(n, "number:min-integer-digits"))
                out_str(o, num(of_attr(n, "number:min-integer-digits"), 0) ? "0 " : "# ");
            while (up-- > 0)
                out_char(o, '?');
            out_char(o, '/');
            if (fixed && strspn(fixed, "0123456789") == strlen(fixed))
                out_str(o, fixed);
            else
                while (down-- > 0)
                    out_char(o, '?');
        } else if (of_is(n, "number:currency-symbol")) {
            char *t = of_text(n);
            if (t && *t && !strpbrk(t, "]-")) {
                out_str(o, "[$");
                out_str(o, t);
                out_char(o, ']');
            }
            free(t);
        } else if (of_is(n, "number:text-content")) {
            out_char(o, '@');
        } else if (of_is(n, "number:boolean")) {
            out_str(o, "General");
        } else if (of_is(n, "number:year")) {
            out_str(o, full ? "yyyy" : "yy");
        } else if (of_is(n, "number:month")) {
            int text = same(of_attr(n, "number:textual"), "true");
            out_str(o, text ? full ? "mmmm" : "mmm" : full ? "mm" : "m");
        } else if (of_is(n, "number:day")) {
            out_str(o, full ? "dd" : "d");
        } else if (of_is(n, "number:day-of-week")) {
            out_str(o, full ? "dddd" : "ddd");
        } else if (of_is(n, "number:hours") || of_is(n, "number:minutes") || of_is(n, "number:seconds")) {
            char t[8];
            int c = n->name[7];
            snprintf(t, sizeof t, full ? "%c%c" : "%c", c, c);
            out_str(o, open);
            out_str(o, t);
            out_str(o, close);
            over = 0;                   /* only the first counts on */
            int places = c == 's' ? among(num(of_attr(n, "number:decimal-places"), 0), 0, 9) : 0;
            if (places)
                out_char(o, '.');
            while (places-- > 0)
                out_char(o, '0');
        } else if (of_is(n, "number:am-pm")) {
            out_str(o, "AM/PM");
        }
    }
}

static void read_border(ShBorder *b, const char *s)     /* "0.06pt solid #000000" */
{
    if (!s)
        return;
    memset(b, 0, sizeof *b);
    if (!strcmp(s, "none") || strstr(s, "hidden"))
        return;
    const char *hash = strchr(s, '#');
    double w = isdigit((unsigned char)*s) || *s == '.' ? length(s, 0.75) : 0.75;
    b->line = strstr(s, "double") ? SH_LINE_DOUBLE : strstr(s, "dash") ? SH_LINE_DASHED : strstr(s, "dotted") ? SH_LINE_DOTTED :
              w > 2 ? SH_LINE_THICK : w > 1.1 ? SH_LINE_MEDIUM : SH_LINE_THIN;
    b->color = hash ? (uint32_t)(strtol(hash + 1, NULL, 16) & 0xFFFFFF) : 0;
}

static void read_look(const struct oread *x, const OfNode *n, ShStyle *st, int depth)
{
    const char *v;
    if (!n || depth > 20)
        return;
    if ((v = of_attr(n, "style:parent-style-name")) != NULL)
        read_look(x, list_get(&x->cells, v), st, depth + 1);
    const OfNode *t = of_child(n, "style:text-properties"), *c = of_child(n, "style:table-cell-properties"), *p = of_child(n, "style:paragraph-properties");
    v = of_attr(t, "style:font-name");
    if (!v) v = of_attr(t, "fo:font-family");
    if (v) {
        char name[sizeof st->font];
        snprintf(name, sizeof name, "%s", v + (*v == '\''));
        name[strcspn(name, "';,")] = '\0';
        snprintf(st->font, sizeof st->font, "%s", strcmp(name, x->b->font) ? name : "");
    }
    if ((v = of_attr(t, "fo:font-size")) != NULL && !strchr(v, '%')) {
        double size = length(v, 0);
        if (size >= 1 && size <= 409)
            st->size = size == x->b->size ? 0 : (float)size;
    }
    if ((v = of_attr(t, "fo:font-weight")) != NULL) st->bold = !strcmp(v, "bold") || num(v, 0) >= 600;
    if ((v = of_attr(t, "fo:font-style")) != NULL) st->italic = strcmp(v, "normal") != 0;
    if ((v = of_attr(t, "style:text-underline-style")) != NULL) st->underline = strcmp(v, "none") != 0;
    if ((v = of_attr(t, "style:text-line-through-style")) != NULL) st->strike = strcmp(v, "none") != 0;
    if ((v = of_attr(t, "fo:color")) != NULL) st->color = color(v) > 0 ? color(v) : -1;
    if ((v = of_attr(c, "fo:background-color")) != NULL) st->fill = color(v);
    if ((v = of_attr(c, "fo:wrap-option")) != NULL) st->wrap = !strcmp(v, "wrap");
    if ((v = of_attr(c, "style:vertical-align")) != NULL) st->valign = !strcmp(v, "top") ? SH_VALIGN_TOP : !strcmp(v, "middle") ? SH_VALIGN_MIDDLE : SH_VALIGN_BOTTOM;
    if ((v = of_attr(c, "style:cell-protect")) != NULL) st->unlocked = !strcmp(v, "none");
    if ((v = of_attr(c, "style:text-align-source")) != NULL && !strcmp(v, "value-type")) st->align = SH_ALIGN_AUTO;
    else if ((v = of_attr(p, "fo:text-align")) != NULL)
        st->align = !strcmp(v, "center") ? SH_ALIGN_CENTER : !strcmp(v, "end") || !strcmp(v, "right") ? SH_ALIGN_RIGHT : !strcmp(v, "justify") ? SH_ALIGN_JUSTIFY : SH_ALIGN_LEFT;
    if ((v = of_attr(p, "fo:margin-left")) != NULL) st->indent = (uint8_t)among((long)(length(v, 0) / 10 + 0.5), 0, 50);
    static const char *const sides[] = { "fo:border-left", "fo:border-right", "fo:border-top", "fo:border-bottom" };
    for (int i = 0; i < 4; i++) {
        read_border(&st->border[i], of_attr(c, "fo:border"));
        read_border(&st->border[i], of_attr(c, sides[i]));
    }
    if ((v = of_attr(n, "style:data-style-name")) != NULL) {
        struct out o = { 0 };
        read_format(x, list_get(&x->formats, v), &o, 0);
        snprintf(st->format, sizeof st->format, "%.*s", o.n == 7 && !memcmp(o.p, "General", 7) ? 0 : (int)o.n, o.p ? o.p : "");
        free(o.p);
    }
}

static int style_named(struct oread *x, const char *name)
{
    struct known k = { name, NULL }, *f = name && x->cells.n ? bsearch(&k, x->cells.v, (size_t)x->cells.n, sizeof k, by_name) : NULL;
    if (!f)
        return 0;
    int *id = &x->ids[f - x->cells.v];
    if (*id < 0) {
        ShStyle st;
        sh_style_init(&st);
        read_look(x, x->plain, &st, 0);
        read_look(x, f->node, &st, 0);
        *id = style_id(x->b, &st);
    }
    return *id;
}

static void gather(struct oread *x, const OfNode *styles)
{
    for (const OfNode *n = styles ? styles->child : NULL; n; n = n->next) {
        const char *name = of_attr(n, "style:name"), *family = of_attr(n, "style:family");
        if (of_is(n, "style:style") && family)
            list_add(!strcmp(family, "table-cell") ? &x->cells : !strcmp(family, "table-column") ? &x->columns :
                     !strcmp(family, "table-row") ? &x->rows : &x->tables, name, n);
        else if (of_is(n, "style:default-style") && same(family, "table-cell"))
            x->plain = n;
        else if (of_is(n, "style:page-layout"))
            list_add(&x->pages, name, n);
        else if (of_is(n, "style:master-page"))
            list_add(&x->masters, name, n);
        else if (n->name && !strncmp(n->name, "number:", 7))
            list_add(&x->formats, name, n);
    }
}

/* ---- Reading: cells -------------------------------------------------------------------- */

struct inside { OfOut o; int rich, fields; };
static void put_inside(struct inside *t, const OfNode *n)
{
    static const char *const fields[][2] = { { "text:page-number", "&P" }, { "text:page-count", "&N" }, { "text:date", "&D" }, { "text:time", "&T" },
                                             { "text:sheet-name", "&A" }, { "text:title", "&F" }, { "text:file-name", "&F" } };
    for (n = n ? n->child : NULL; n; n = n->next) {
        if (!n->name) {
            for (const char *p = n->text; *p; p++) {
                size_t l = strcspn(p, "&");
                of_putf(&t->o, "%.*s", (int)l, p);
                p += l;
                if (!*p)
                    break;
                of_put(&t->o, t->fields ? "&&" : "&");
            }
            continue;
        }
        if (of_is(n, "text:s")) {
            for (int i = among(num(of_attr(n, "text:c"), 1), 1, 1000); i > 0; i--)
                of_put(&t->o, " ");
            continue;
        }
        if (of_is(n, "text:tab")) { of_put(&t->o, "\t"); continue; }
        if (of_is(n, "text:line-break")) { of_put(&t->o, "\n"); continue; }
        if (of_is(n, "office:annotation")) continue;
        int field = 0;
        for (size_t i = 0; t->fields && i < sizeof fields / sizeof *fields; i++)
            if (of_is(n, fields[i][0])) {
                of_put(&t->o, fields[i][1]);
                field = 1;
            }
        if (field)
            continue;
        t->rich |= of_is(n, "text:span") ? 1 : of_is(n, "text:a") ? 2 : 0;
        put_inside(t, n);
    }
}

static char *paragraphs(const OfNode *cell, int fields, int *rich)
{
    struct inside t = { { 0 }, 0, fields };
    int n = 0;
    for (const OfNode *p = of_child(cell, "text:p"); p; p = of_next(p, "text:p")) {
        if (n++)
            of_put(&t.o, "\n");
        put_inside(&t, p);
    }
    of_put(&t.o, "");
    if (rich)
        *rich = t.rich;
    return need(t.o.p);
}

/* "Sheet1.$A$1:.B5", with or without a sheet at the second: as own reads it. */
static struct expr *area(ShBook *b, const char *s)
{
    if (!s || !*s || strlen(s) > 1000)
        return NULL;
    char *t = need(malloc(strlen(s) + 8)), *o = t;
    int quoted = 0, second = 0;
    *o++ = '[';
    if (!strchr(s, '.'))
        *o++ = '.';
    for (; *s && (quoted || *s != ' '); s++) {
        if (*s == '\'')
            quoted = !quoted;
        if (second) {                   /* its sheet is passed over */
            if (*s == '.' && !quoted) {
                *o++ = '.';
                second = 0;
            }
            continue;
        }
        *o++ = *s;
        if (*s == ':' && !quoted) {
            second = strchr(s, '.') != NULL;
            if (!second)
                *o++ = '.';
        }
    }
    strcpy(o, "]");
    struct expr *e = expr_parse(b, t, D_ODF, NULL, 0);
    free(t);
    if (e && e->root->op != X_REF) {
        expr_free(e);
        e = NULL;
    }
    return e;
}

static void copy_area(ShBook *b, char *to, size_t n, const char *s)
{
    struct expr *e = area(b, s);
    *to = '\0';
    if (e) {
        struct out o = { 0 };
        expr_print(&o, b, e, D_USER);
        if (o.n < n)
            snprintf(to, n, "%.*s", (int)o.n, o.p ? o.p : "");
        free(o.p);
        expr_free(e);
    }
}

static void read_chart(struct oread *x, ShSheet *s, const OfNode *frame, int row, int col)
{
    ShBook *b = x->b;
    const OfNode *object = of_child(frame, "draw:object");
    const char *href = of_attr(object, "xlink:href");
    char path[300];
    if (!href) {
        b->lost |= of_child(frame, "draw:image") ? SH_LOST_PICTURES : 0;
        return;
    }
    if (!strncmp(href, "./", 2))
        href += 2;
    snprintf(path, sizeof path, "%s/content.xml", href);
    OfNode *t = of_xml_read(x->z, path);
    const OfNode *doc = of_child(t, "office:document-content"), *c = of_find(doc, "office:body/office:chart/chart:chart"), *plot = of_child(c, "chart:plot-area");
    const char *kind = of_attr(c, "chart:class");
    ShChart out;
    memset(&out, 0, sizeof out);
    out.type = !kind || !strcmp(kind, "chart:bar") ? SH_COLUMNS_CHART : !strcmp(kind, "chart:line") ? SH_LINE_CHART : !strcmp(kind, "chart:area") ? SH_AREA_CHART :
               !strcmp(kind, "chart:circle") || !strcmp(kind, "chart:ring") ? SH_PIE_CHART : !strcmp(kind, "chart:scatter") ? SH_SCATTER_CHART : -1;
    struct list styles = { 0 };
    const OfNode *all = of_child(doc, "office:automatic-styles");
    for (const OfNode *n = of_child(all, "style:style"); n; n = of_next(n, "style:style"))
        list_add(&styles, of_attr(n, "style:name"), n);
    if (styles.n)
        qsort(styles.v, (size_t)styles.n, sizeof *styles.v, by_name);
    const OfNode *look = of_child(list_get(&styles, of_attr(plot, "chart:style-name")), "style:chart-properties");
    if (same(of_attr(look, "chart:vertical"), "true") && out.type == SH_COLUMNS_CHART) out.type = SH_BARS_CHART;
    out.stacked = same(of_attr(look, "chart:percentage"), "true") ? SH_PERCENT : same(of_attr(look, "chart:stacked"), "true") ? SH_STACKED : SH_NOT_STACKED;
    char *w = of_child(c, "chart:title") ? paragraphs(of_child(c, "chart:title"), 0, NULL) : NULL;
    snprintf(out.title, sizeof out.title, "%s", w ? w : "");
    free(w);
    out.legend = of_child(c, "chart:legend") != NULL;
    char labels[128] = "";
    for (const OfNode *a = of_child(plot, "chart:axis"); a; a = of_next(a, "chart:axis")) {
        const char *d = of_attr(a, "chart:dimension");
        const OfNode *title = of_child(a, "chart:title");
        if (title) {
            w = paragraphs(title, 0, NULL);
            if (same(d, "x")) snprintf(out.xtitle, sizeof out.xtitle, "%s", w);
            else snprintf(out.ytitle, sizeof out.ytitle, "%s", w);
            free(w);
        }
        if (of_child(a, "chart:categories"))
            copy_area(b, labels, sizeof labels, of_attr(of_child(a, "chart:categories"), "table:cell-range-address"));
    }
    for (const OfNode *e = of_child(plot, "chart:series"); e && out.n < SH_SERIES; e = of_next(e, "chart:series")) {
        int k = out.n;
        copy_area(b, out.series[k].values, sizeof out.series[k].values, of_attr(e, "chart:values-cell-range-address"));
        if (!*out.series[k].values)
            continue;
        copy_area(b, out.series[k].name, sizeof out.series[k].name, of_attr(e, "chart:label-cell-address"));
        copy_area(b, out.series[k].labels, sizeof out.series[k].labels, of_attr(of_child(e, "chart:domain"), "table:cell-range-address"));
        if (!*out.series[k].labels)
            snprintf(out.series[k].labels, sizeof out.series[k].labels, "%s", out.type == SH_SCATTER_CHART && k ? out.series[0].labels : labels);
        const OfNode *g = of_child(list_get(&styles, of_attr(e, "chart:style-name")), "style:graphic-properties");
        const char *rgb = of_attr(g, out.type == SH_LINE_CHART ? "svg:stroke-color" : "draw:fill-color");
        out.series[k].color = color(rgb);
        out.n++;
    }
    free(styles.v);
    of_xml_free(t);

    double at_x = length(of_attr(frame, "svg:x"), 0), at_y = length(of_attr(frame, "svg:y"), 0);
    /* From the corner to the cell it is over. */
    for (; col < SH_COLS - 1; col++) {
        double v = sh_col_width(s, col);
        v = v < 0 ? 0 : v > 0 ? v : s->p->width;
        if (at_x < v) break;
        at_x -= v;
    }
    for (; row < SH_ROWS - 1; row++) {
        double v = sh_row_height(s, row);
        v = v < 0 ? 0 : v > 0 ? v : s->p->height;
        if (at_y < v) break;
        at_y -= v;
    }
    out.row = row;
    out.col = col;
    out.dx = at_x > 0 ? at_x : 0;
    out.dy = at_y > 0 ? at_y : 0;
    out.width = length(of_attr(frame, "svg:width"), 360);
    out.height = length(of_attr(frame, "svg:height"), 216);
    if (!c || !out.n || out.type < 0 || sh_set_chart(s, sh_charts(s), &out) != 0)
        b->lost |= SH_LOST_CHARTS;
}

/* Frames wait until all sizes are known. */
struct frame { const OfNode *node; ShSheet *s; int row, col; };
struct frames { struct frame *v; int n; };
static void frame_add(struct frames *f, const OfNode *n, ShSheet *s, int row, int col)
{
    f->v = need(realloc(f->v, (size_t)(f->n + 1) * sizeof *f->v));
    f->v[f->n++] = (struct frame){ n, s, row, col };
}

struct place { ShSheet *s; int row, col; ShRange *merge; int nmerge; struct frames *frames; };

static double span(const char *s)       /* "PT10H30M00.5S" in days */
{
    double v = 0, sign = 1;
    int time = 0;
    if (*s == '-') { sign = -1; s++; }
    for (s += *s == 'P'; *s;) {
        char *e;
        if (*s == 'T') { time = 1; s++; continue; }
        double n = strtod(s, &e);
        if (e == s || !*e) break;
        v += n * (*e == 'D' ? 1 : *e == 'H' ? 1 / 24.0 : *e == 'M' && time ? 1 / 1440.0 : *e == 'S' ? 1 / 86400.0 : 0);
        s = e + 1;
    }
    return sign * v;
}

static double date(const ShBook *b, const char *s)      /* "2027-01-05T10:00:00" */
{
    int y = 0, m = 0, d = 0, h = 0, mi = 0;
    double sec = 0;
    if (sscanf(s, "%d-%d-%dT%d:%d:%lf", &y, &m, &d, &h, &mi, &sec) < 3 || m < 1 || m > 12 || d < 1 || d > 31)
        return NAN;
    return (double)days_of(y, m, d) - b->epoch + h / 24.0 + mi / 1440.0 + sec / 86400;
}

static void read_cell(struct oread *x, struct place *p, const OfNode *c, int row, int col)
{
    ShBook *b = x->b;
    const char *type = of_attr(c, "office:value-type"), *odd = of_attr(c, "calcext:value-type"), *f = of_attr(c, "table:formula"), *v = of_attr(c, "office:value");
    ShValue got = { 0 };
    char *text = NULL;
    if (same(odd, "error")) {
        text = paragraphs(c, 0, NULL);
        got.type = SH_ERROR;
        got.error = SH_ERR_VALUE;
        for (int i = 1; i <= SH_ERR_NA; i++)
            if (!strcmp(text, sh_error_name(i)))
                got.error = i;
    } else if (!type) {
        if (!f)
            return;
    } else if (!strcmp(type, "string")) {
        int rich = 0;
        const char *whole = of_attr(c, "office:string-value");
        text = whole && !of_child(c, "text:p") ? need(strdup(whole)) : paragraphs(c, 0, &rich);
        b->lost |= (rich & 1 ? SH_LOST_RICH_TEXT : 0) | (rich & 2 ? SH_LOST_LINKS : 0);
        got.type = SH_TEXT;
        got.text = text;
    } else if (!strcmp(type, "boolean")) {
        got.type = SH_BOOL;
        got.number = same(of_attr(c, "office:boolean-value"), "true");
    } else {
        got.type = SH_NUMBER;
        got.number = !strcmp(type, "date") ? date(b, of_attr(c, "office:date-value") ? of_attr(c, "office:date-value") : "") :
                     !strcmp(type, "time") ? span(of_attr(c, "office:time-value") ? of_attr(c, "office:time-value") : "") : v ? strtod(v, NULL) : 0;
        if (got.number - got.number != 0) {
            got.type = SH_TEXT;
            got.text = text = paragraphs(c, 0, NULL);
        }
    }
    if (f) {
        const char *q = strchr(f, '=');
        q = q ? q + 1 : f;
        struct expr *e = expr_parse(b, q, !strncmp(f, "msoxl:", 6) ? D_XLSX : D_ODF, NULL, 0);
        if (!e)
            e = need(expr_raw(q));
        e->array = of_attr(c, "table:number-matrix-columns-spanned") != NULL;
        put_content(p->s, row, col, (struct content){ .kind = K_FORMULA, .expr = e });
        if (got.type != SH_EMPTY)
            set_result(cell_at(p->s, row, col), &got);
    } else {
        put_content(p->s, row, col, (struct content){ .kind = (uint8_t)got.type, .error = (uint8_t)got.error, .number = got.number,
                                                       .text = got.type == SH_TEXT ? need(strdup(got.text)) : NULL });
    }
    free(text);
}

static void read_columns(struct oread *x, struct place *p, const OfNode *n)
{
    for (n = n->child; n; n = n->next) {
        if (of_is(n, "table:table-columns") || of_is(n, "table:table-column-group") || of_is(n, "table:table-header-columns")) {
            read_columns(x, p, n);
        } else if (of_is(n, "table:table-column")) {
            int times = among(num(of_attr(n, "table:number-columns-repeated"), 1), 1, SH_COLS);
            const char *hidden = of_attr(n, "table:visibility");
            const OfNode *look = of_child(list_get(&x->columns, of_attr(n, "table:style-name")), "style:table-column-properties");
            double w = length(of_attr(look, "style:column-width"), 0);
            int style = style_named(x, of_attr(n, "table:default-cell-style-name"));
            if (fabs(w - p->s->p->width) < 0.05)
                w = 0;
            if (hidden && strcmp(hidden, "visible"))
                w = -1;
            for (int i = 0; i < times && p->col < SH_COLS; i++, p->col++)
                if (w != 0 || style)
                    put_colprop(p->s, p->col, (float)w, style);
        }
    }
}

#define MOST_REPEATED 3000000L          /* cells made of one row */

static void read_row(struct oread *x, struct place *p, const OfNode *r)
{
    ShSheet *s = p->s;
    int times = among(num(of_attr(r, "table:number-rows-repeated"), 1), 1, SH_ROWS), row = p->row;
    if (row >= SH_ROWS)
        return;
    if (times > SH_ROWS - row)
        times = SH_ROWS - row;
    p->row += times;
    const char *hidden = of_attr(r, "table:visibility");
    const OfNode *look = of_child(list_get(&x->rows, of_attr(r, "table:style-name")), "style:table-row-properties");
    double h = same(of_attr(look, "style:use-optimal-row-height"), "true") ? 0 : length(of_attr(look, "style:row-height"), 0);
    if (fabs(h - s->p->height) < 0.05)
        h = 0;
    if (hidden && strcmp(hidden, "visible"))
        h = -1;
    /* Empty to the end of the sheet: files say so in one row repeated a
       million times. */
    int anything = 0, last = row + times >= SH_ROWS - 1 || times > 10000;
    for (const OfNode *c = r->child; c; c = c->next)
        anything |= c->name && (of_attr(c, "office:value-type") || of_attr(c, "table:formula") || of_attr(c, "table:number-columns-spanned") || c->child);
    if (last && !anything)
        return;
    /* A row repeated is that many cells: as many as there is memory for. */
    int style = style_named(x, of_attr(r, "table:default-cell-style-name"));
    long cells = 1;
    for (const OfNode *c = r->child; anything && c; c = c->next)
        if (c->name && (of_attr(c, "office:value-type") || of_attr(c, "table:formula")))
            cells += among(num(of_attr(c, "table:number-columns-repeated"), 1), 1, SH_COLS);
    long room = anything ? MOST_REPEATED / cells : SH_ROWS;
    if (times > room) {
        times = room < 1 ? 1 : (int)room;
        x->b->lost |= SH_LOST_OTHER;
    }
    if (h != 0 || style)
        for (int i = 0; i < times; i++)
            put_rowprop(s, row + i, (float)h, style);
    int col = 0;
    for (const OfNode *c = r->child; c && col < SH_COLS; c = c->next) {
        int covered = of_is(c, "table:covered-table-cell");
        if (!covered && !of_is(c, "table:table-cell"))
            continue;
        int across = among(num(of_attr(c, "table:number-columns-repeated"), 1), 1, SH_COLS - col), full = of_attr(c, "office:value-type") || of_attr(c, "table:formula");
        const char *name = of_attr(c, "table:style-name");
        int own = name ? style_named(x, name) : -1, w = among(num(of_attr(c, "table:number-columns-spanned"), 1), 1, SH_COLS - col),
            d = among(num(of_attr(c, "table:number-rows-spanned"), 1), 1, SH_ROWS - row);
        for (const OfNode *g = c->child; g; g = g->next) {
            if (of_is(g, "draw:frame"))
                frame_add(p->frames, g, s, row, col);
            if (of_is(g, "office:annotation"))
                x->b->lost |= SH_LOST_COMMENTS;
        }
        if (of_attr(c, "table:content-validation-name"))
            x->b->lost |= SH_LOST_VALIDATION;
        if (w > 1 || d > 1) {
            p->merge = need(realloc(p->merge, (size_t)(p->nmerge + 1) * sizeof *p->merge));
            p->merge[p->nmerge++] = (ShRange){ row, col, row + d - 1, col + w - 1 };
        }
        if (!full && own >= 0 && across > 1000 && col + across >= SH_COLS / 2) {        /* looks to the end of the row */
            for (int i = 0; i < times && own; i++)
                if (style_of(s, row + i, SH_COLS - 1) != own)
                    put_rowprop(s, row + i, (float)h, own);
        } else if (full || own >= 0) {
            for (int i = 0; i < times; i++)
                for (int k = 0; k < across; k++) {
                    if (own >= 0 && style_of(s, row + i, col + k) != own)
                        put_style(s, row + i, col + k, own);
                    if (full)           /* (also what joined cells hide: formulas count it) */
                        read_cell(x, p, c, row + i, col + k);
                }
        }
        col += across;
    }
}

static void read_rows(struct oread *x, struct place *p, const OfNode *n)
{
    for (n = n->child; n; n = n->next) {
        if (of_is(n, "table:table-row")) {
            read_row(x, p, n);
        } else if (of_is(n, "table:table-header-rows")) {
            int from = p->row;
            read_rows(x, p, n);
            if (p->row > from && p->s->p->page.title0 < 0) {
                p->s->p->page.title0 = from;
                p->s->p->page.title1 = p->row - 1;
            }
        } else if (of_is(n, "table:table-rows") || of_is(n, "table:table-row-group")) {
            if (of_is(n, "table:table-row-group"))
                x->b->lost |= SH_LOST_OTHER;
            read_rows(x, p, n);
        }
    }
}

/* A sheet's usual sizes: ODS does not say them. The columns after the last
   used one have the one, and rows as high as they need the other. */
static void usual_sizes(const struct oread *x, ShSheet *s, const OfNode *n, int *found)
{
    for (n = n->child; n; n = n->next) {
        if (of_is(n, "table:table-column")) {
            double w = length(of_attr(of_child(list_get(&x->columns, of_attr(n, "table:style-name")), "style:table-column-properties"), "style:column-width"), 0);
            if (w > 0)
                s->p->width = w;
        } else if (of_is(n, "table:table-row") && !*found) {
            const OfNode *l = of_child(list_get(&x->rows, of_attr(n, "table:style-name")), "style:table-row-properties");
            double h = same(of_attr(l, "style:use-optimal-row-height"), "true") ? length(of_attr(l, "style:row-height"), 0) : 0;
            if (h >= 5 && h < 20) {
                s->p->height = h;
                *found = 1;
            }
        } else if (n->name && (!strncmp(n->name, "table:table-column", 18) || !strncmp(n->name, "table:table-row", 15) || !strncmp(n->name, "table:table-header", 18))) {
            usual_sizes(x, s, n, found);
        }
    }
}

static void read_margin(char *to, size_t n, const OfNode *h)
{
    static const char *const parts[][2] = { { "style:region-left", "&L" }, { "style:region-center", "&C" }, { "style:region-right", "&R" } };
    *to = '\0';
    if (!h || same(of_attr(h, "style:display"), "false"))
        return;
    for (int i = -1; i < 3; i++) {
        const OfNode *e = i < 0 ? h : of_child(h, parts[i][0]);
        if (!of_child(e, "text:p"))
            continue;
        char *t = paragraphs(e, 1, NULL);
        size_t l = strlen(to);
        if (*t)
            snprintf(to + l, n - l, "%s%s", i < 0 ? "&C" : parts[i][1], t);
        free(t);
    }
}

static void read_page(struct oread *x, ShSheet *s, const OfNode *table)
{
    const OfNode *m = list_get(&x->masters, of_attr(list_get(&x->tables, of_attr(table, "table:style-name")), "style:master-page-name"));
    if (!m) m = list_get(&x->masters, "Default");
    const OfNode *l = list_get(&x->pages, of_attr(m, "style:page-layout-name")), *p = of_child(l, "style:page-layout-properties");
    ShPage *g = &s->p->page;
    const char *v;
    read_margin(g->header, sizeof g->header, of_child(m, "style:header"));
    read_margin(g->footer, sizeof g->footer, of_child(m, "style:footer"));
    if (!p)
        return;
    double w = length(of_attr(p, "fo:page-width"), 595.3), h = length(of_attr(p, "fo:page-height"), 841.9), all = length(of_attr(p, "fo:margin"), 56.7);
    if (w < 72 || h < 72)
        w = 595.3, h = 841.9;
    g->landscape = same(of_attr(p, "style:print-orientation"), "landscape");
    g->width = g->landscape && w > h ? h : w;
    g->height = g->landscape && w > h ? w : h;
    g->left = length(of_attr(p, "fo:margin-left"), all);
    g->right = length(of_attr(p, "fo:margin-right"), all);
    g->top = length(of_attr(p, "fo:margin-top"), all);
    g->bottom = length(of_attr(p, "fo:margin-bottom"), all);
    if ((v = of_attr(p, "style:scale-to")) != NULL) g->scale = among(num(v, 100), 10, 400) / 100.0;
    if ((v = of_attr(p, "style:scale-to-X")) != NULL) g->fit_width = among(num(v, 0), 0, 1000);
    if ((v = of_attr(p, "style:scale-to-Y")) != NULL) g->fit_height = among(num(v, 0), 0, 10000);
    if ((v = of_attr(p, "style:print")) != NULL) {
        g->gridlines = strstr(v, "grid") != NULL;
        g->headings = strstr(v, "headers") != NULL;
    }
    g->center = (v = of_attr(p, "style:table-centering")) && (!strcmp(v, "horizontal") || !strcmp(v, "both"));
}

static void read_settings(ShBook *b, OfZip *z)
{
    OfNode *t = of_xml_read(z, "settings.xml");
    const OfNode *set = of_child(of_find(t, "office:document-settings/office:settings"), "config:config-item-set");
    for (; set && !strstr(of_attr(set, "config:name") ? of_attr(set, "config:name") : "", "view-settings"); set = of_next(set, "config:config-item-set"))
        ;
    const OfNode *map = of_child(of_find(set, "config:config-item-map-indexed/config:config-item-map-entry"), "config:config-item-map-named");
    for (const OfNode *e = of_child(map, "config:config-item-map-entry"); e; e = of_next(e, "config:config-item-map-entry")) {
        ShSheet *s = of_attr(e, "config:name") ? sh_sheet_named(b, of_attr(e, "config:name")) : NULL;
        int hm = 0, vm = 0, hp = 0, vp = 0;
        for (const OfNode *i = of_child(e, "config:config-item"); s && i; i = of_next(i, "config:config-item")) {
            const char *name = of_attr(i, "config:name");
            char *v = of_text(i);
            if (same(name, "HorizontalSplitMode")) hm = (int)num(v, 0);
            if (same(name, "VerticalSplitMode")) vm = (int)num(v, 0);
            if (same(name, "HorizontalSplitPosition")) hp = (int)num(v, 0);
            if (same(name, "VerticalSplitPosition")) vp = (int)num(v, 0);
            if (same(name, "ShowGrid")) s->p->nogrid = same(v, "false");
            free(v);
        }
        if (s) {
            s->fcols = hm == 2 ? among(hp, 0, 200) : 0;
            s->frows = vm == 2 ? among(vp, 0, 1000) : 0;
        }
    }
    of_xml_free(t);
}

int ods_read(ShBook *b, const char *path, char *why, size_t n)
{
    struct oread x = { .b = b, .z = of_zip_open(path) };
    if (!x.z)
        return -1;
    OfNode *looks = of_xml_read(x.z, "styles.xml"), *t = of_xml_read(x.z, "content.xml");
    const OfNode *doc = of_child(t, "office:document-content"), *book = of_find(doc, "office:body/office:spreadsheet"), *top = of_child(looks, "office:document-styles");
    int good = 0;
    if (!of_child(book, "table:table")) {
        size_t size;
        uint8_t *m = of_zip_read(x.z, "META-INF/manifest.xml", &size);
        if (n)
            snprintf(why, n, "%s", m && strstr((char *)m, "encryption-data") ? "it has a password" : "the file is damaged");
        free(m);
        goto out;
    }
    gather(&x, of_child(top, "office:styles"));
    gather(&x, of_child(top, "office:automatic-styles"));
    gather(&x, of_child(top, "office:master-styles"));
    gather(&x, of_child(doc, "office:automatic-styles"));
    struct list *lists[] = { &x.cells, &x.columns, &x.rows, &x.tables, &x.formats, &x.pages, &x.masters };
    for (int i = 0; i < 7; i++)
        if (lists[i]->n)
            qsort(lists[i]->v, (size_t)lists[i]->n, sizeof *lists[i]->v, by_name);
    x.ids = need(malloc((size_t)(x.cells.n + 1) * sizeof *x.ids));
    for (int i = 0; i < x.cells.n; i++)
        x.ids[i] = -1;

    /* The book's font: of the default style, or of the one called so. */
    const OfNode *base[2] = { x.plain, list_get(&x.cells, "Default") };
    for (int i = 0; i < 2; i++) {
        const OfNode *p = of_child(base[i], "style:text-properties");
        const char *font = of_attr(p, "style:font-name") ? of_attr(p, "style:font-name") : of_attr(p, "fo:font-family");
        char name[64];
        snprintf(name, sizeof name, "%s", font ? font + (*font == '\'') : "");
        name[strcspn(name, "';,")] = '\0';
        sh_set_book_font(b, name, length(of_attr(p, "fo:font-size"), 0));
    }
    const char *null = of_attr(of_find(book, "table:calculation-settings/table:null-date"), "table:date-value");
    if (null && !strncmp(null, "1904", 4))
        b->epoch = 1462;

    int count = 0;
    for (const OfNode *e = of_child(book, "table:table"); e && count < 1000; e = of_next(e, "table:table"), count++) {
        const char *name = of_attr(e, "table:name");
        ShSheet *s;
        if (!count) {
            s = b->sheet[0];
            if (name)
                sh_sheet_rename(s, name);
        } else if (!(s = sh_sheet_add(b, -1, name)) && !(s = sh_sheet_add(b, -1, NULL))) {
            break;
        }
        const OfNode *look = of_child(list_get(&x.tables, of_attr(e, "table:style-name")), "style:table-properties");
        s->p->hidden = same(of_attr(look, "table:display"), "false");
    }
    /* Names before formulas; each table can have its own. */
    const OfNode *with = book;
    for (int at = -1; with && at < b->nsheet; at++) {
        ShSheet *own = at < 0 ? NULL : b->sheet[at];
        const OfNode *names = of_child(with, "table:named-expressions");
        for (const OfNode *d = names ? names->child : NULL; d; d = d->next) {
            const char *name = of_attr(d, "table:name"), *f = of_attr(d, "table:expression");
            if (f && !strncmp(f, "of:", 3))
                f += 3;
            struct expr *v = f ? expr_parse(b, f + (*f == '='), D_ODF, NULL, 0) : area(b, of_attr(d, "table:cell-range-address"));
            if (!name || !v) {
                expr_free(v);
                continue;
            }
            b->name = need(realloc(b->name, (size_t)(b->nname + 1) * sizeof *b->name));
            b->name[b->nname++] = (struct named){ need(strdup(name)), own, v };
        }
        with = with == book ? of_child(book, "table:table") : of_next(with, "table:table");
    }
    struct frames frames = { 0 };
    int i = 0;
    for (const OfNode *e = of_child(book, "table:table"); e && i < b->nsheet; e = of_next(e, "table:table"), i++) {
        struct place p = { .s = b->sheet[i], .frames = &frames };
        read_page(&x, p.s, e);
        int found = 0;
        usual_sizes(&x, p.s, e, &found);
        read_columns(&x, &p, e);
        read_rows(&x, &p, e);
        if (p.nmerge)
            put_merges(p.s, p.merge, p.nmerge);
        free(p.merge);
        const OfNode *shapes = of_child(e, "table:shapes");
        for (const OfNode *g = shapes ? shapes->child : NULL; g; g = g->next)
            if (of_is(g, "draw:frame"))
                frame_add(&frames, g, p.s, 0, 0);
        if (of_attr(e, "table:print-ranges") || same(of_attr(e, "table:protected"), "true"))
            b->lost |= SH_LOST_OTHER;
        if (of_child(e, "calcext:conditional-formats"))
            b->lost |= SH_LOST_CONDITIONAL;
    }
    for (i = 0; i < frames.n; i++)
        read_chart(&x, frames.v[i].s, frames.v[i].node, frames.v[i].row, frames.v[i].col);
    free(frames.v);
    const OfNode *ranges = of_child(book, "table:database-ranges");
    for (const OfNode *d = of_child(ranges, "table:database-range"); d; d = of_next(d, "table:database-range")) {
        struct expr *e = same(of_attr(d, "table:display-filter-buttons"), "true") ? area(b, of_attr(d, "table:target-range-address")) : NULL;
        if (e && e->root->ref.sheet) {
            const struct ref *r = &e->root->ref;
            r->sheet->p->filter = 1;
            r->sheet->p->fr = (ShRange){ r->r0, r->c0, r->r1, r->c1 };
        }
        expr_free(e);
    }
    if (of_child(book, "table:data-pilot-tables"))
        b->lost |= SH_LOST_PIVOT;
    read_settings(b, x.z);
    for (i = 0; i < b->nsheet && b->sheet[i]->p->hidden; i++)
        ;
    if (i == b->nsheet)
        b->sheet[0]->p->hidden = 0;
    good = 1;
out:
    of_xml_free(t);
    of_xml_free(looks);
    free(x.cells.v);
    free(x.columns.v);
    free(x.rows.v);
    free(x.tables.v);
    free(x.formats.v);
    free(x.pages.v);
    free(x.masters.v);
    free(x.ids);
    of_zip_close(x.z);
    return good ? 0 : -1;
}

/* ---- Writing: formats ------------------------------------------------------------------ */

static const char *rgb_name(const char *s, size_t n)
{
    static const char *const names[][2] = { { "Red", "#ff0000" }, { "Blue", "#0000ff" }, { "Green", "#00ff00" }, { "Yellow", "#ffff00" },
                                            { "Magenta", "#ff00ff" }, { "Cyan", "#00ffff" }, { "White", "#ffffff" }, { "Black", "#000000" } };
    for (int i = 0; i < 8; i++)
        if (strlen(names[i][0]) == n && !strncasecmp(names[i][0], s, n))
            return names[i][1];
    return NULL;
}

static void flush(OfOut *o, OfOut *text)
{
    if (text->n) {
        of_put(o, "<number:text>");
        of_put_text(o, text->p);
        of_put(o, "</number:text>");
        text->n = 0;
        text->p[0] = '\0';
    }
}
static void literal(OfOut *t, const char *s, size_t n) { of_putf(t, "%.*s", (int)n, s); }

/* One section as an element named name; maps: what goes in at its end.
   Returns where the section ends. */
static const char *put_section(OfOut *o, const char *s, const char *name, const char *maps)
{
    static const char *const elements[] = { "number", "percentage", "currency", "date", "time", "text" };
    enum { NUMBER, PERCENT, CURRENCY, DATE, TIME, TEXT } kind = NUMBER;
    int what, whole = 0, places = 0, least = 0, group = 0, exp = 0, up = 0, down = 0, slash = 0, gaps = 0, point = 0, thousands = 0, over = 0, days = 0, clock = 0, fixed = 0;
    const char *from, *q, *shade = NULL;
    size_t len;
    /* First what it is and how many digits. */
    for (q = format_piece(s, &what, &from, &len); what != FP_END; q = format_piece(q, &what, &from, &len)) {
        if (what == FP_DATE || what == FP_ELAPSED) {
            char c = (char)tolower((unsigned char)*from);
            if (strchr("hs", c) || what == FP_ELAPSED) clock = 1;
            else if (c != 'm' || len > 2) days = 1;
            over |= what == FP_ELAPSED;
        } else if (what == FP_AMPM) clock = 1;
        else if (what == FP_PERCENT) kind = PERCENT;
        else if (what == FP_CURRENCY) kind = CURRENCY;
        else if (what == FP_AT) kind = TEXT;
        else if (what == FP_BRACKET && rgb_name(from, len)) shade = rgb_name(from, len);
        else if (what == FP_EXP) exp = 1;
        else if (what == FP_SLASH) slash = 1;
        else if (what == FP_POINT) point = 1;
        else if (what == FP_COMMA) thousands++;
        else if (what == FP_TEXT && slash && len == 1 && isdigit((unsigned char)*from)) fixed = fixed * 10 + *from - '0';
        else if (what == FP_TEXT && up && *from == ' ' && strchr(q, '/')) up = 0, gaps = whole + 1;
        else if (what == FP_DIGIT) {
            group |= thousands;
            thousands = 0;
            if (slash) down++;
            else if (exp) exp++;
            else if (point) { places++; if (*from == '0') least = places; }
            else { whole += *from == '0'; up++; }
        }
    }
    if (clock || days || (kind == NUMBER && *s && strchr("mM", *s)))
        kind = days || !clock ? DATE : TIME;
    of_putf(o, "<number:%s-style style:name=\"%s\"%s%s>", elements[kind], name, maps && !*maps ? " style:volatile=\"true\"" : "",
            kind == TIME && over ? " number:truncate-on-overflow=\"false\"" : "");
    if (shade)
        of_putf(o, "<style:text-properties fo:color=\"%s\"/>", shade);
    OfOut t = { 0 };
    int done = 0, last = 0;
    for (q = format_piece(s, &what, &from, &len); what != FP_END; q = format_piece(q, &what, &from, &len)) {
        if (kind == DATE || kind == TIME) {
            char c = what == FP_DATE || what == FP_ELAPSED ? (char)tolower((unsigned char)*from) : 0;
            const char *full = len > 1 ? " number:style=\"long\"" : "";
            if (!c && what != FP_AMPM) {
                if (what == FP_POINT && *q == '0' && last == 's')
                    continue;
                if (what != FP_DIGIT && what != FP_BRACKET && len)
                    literal(&t, from, len);
                continue;
            }
            flush(o, &t);
            if (what == FP_AMPM) {
                of_put(o, "<number:am-pm/>");
                continue;
            }
            if (c == 'm' && what == FP_DATE && len < 3) {       /* a month, or minutes */
                int w2;
                const char *f2, *r = q;
                size_t l2;
                do
                    r = format_piece(r, &w2, &f2, &l2);
                while (w2 != FP_END && w2 != FP_DATE && w2 != FP_ELAPSED);
                if (last == 'h' || (w2 != FP_END && tolower((unsigned char)*f2) == 's'))
                    c = 'n';
            } else if (c == 'm' && what == FP_ELAPSED) {
                c = 'n';
            }
            switch (c) {
            case 'y': case 'e': of_putf(o, "<number:year%s/>", len > 2 || c == 'e' ? full : ""); break;
            case 'm': of_putf(o, "<number:month%s%s/>", len > 2 ? " number:textual=\"true\"" : "", len == 2 || len == 4 ? " number:style=\"long\"" : ""); break;
            case 'd': of_putf(o, len > 2 ? "<number:day-of-week%s/>" : "<number:day%s/>", len == 2 || len == 4 ? " number:style=\"long\"" : ""); break;
            case 'h': of_putf(o, "<number:hours%s/>", full); break;
            case 'n': of_putf(o, "<number:minutes%s/>", full); break;
            case 's': {
                int k = 0;
                while (*q == '.' && q[1 + k] == '0')
                    k++;
                of_putf(o, "<number:seconds%s", full);
                if (k) of_putf(o, " number:decimal-places=\"%d\"", k);
                of_put(o, "/>");
                break;
            }
            }
            last = c;
            continue;
        }
        switch (what) {
        case FP_TEXT:
            if (slash && done && len == 1 && isdigit((unsigned char)*from))
                break;
            if (slash && gaps && *from == ' ' && strchr(q, '/'))
                break;
            literal(&t, from, len);
            break;
        case FP_PERCENT: literal(&t, "%", 1); break;
        case FP_CURRENCY:
            flush(o, &t);
            of_put(o, "<number:currency-symbol>");
            literal(&t, from, len);
            of_put_text(o, t.p);
            t.n = 0;
            of_put(o, "</number:currency-symbol>");
            break;
        case FP_AT:
            flush(o, &t);
            of_put(o, "<number:text-content/>");
            break;
        case FP_GENERAL:
            flush(o, &t);
            of_put(o, "<number:number number:min-integer-digits=\"1\"/>");
            break;
        case FP_DIGIT: case FP_POINT:
            if (done++)
                break;
            flush(o, &t);
            if (slash) {
                of_put(o, "<number:fraction");
                if (gaps) of_putf(o, " number:min-integer-digits=\"%d\"", gaps - 1);
                of_putf(o, " number:min-numerator-digits=\"%d\"", up > 0 ? up : 1);
                if (fixed) of_putf(o, " number:denominator-value=\"%d\"/>", fixed);
                else of_putf(o, " number:min-denominator-digits=\"%d\"/>", down > 0 ? down : 1);
                break;
            }
            of_putf(o, "<number:%s number:decimal-places=\"%d\" number:min-decimal-places=\"%d\" number:min-integer-digits=\"%d\"", exp ? "scientific-number" : "number", places, least, whole);
            if (group) of_put(o, " number:grouping=\"true\"");
            if (exp) of_putf(o, " number:min-exponent-digits=\"%d\" number:forced-exponent-sign=\"true\"", exp > 1 ? exp - 1 : 1);
            if (thousands && !exp) {
                double by = 1;
                for (int i = 0; i < thousands && i < 5; i++)
                    by *= 1000;
                of_putf(o, " number:display-factor=\"%.0f\"", by);
            }
            of_put(o, "/>");
            break;
        }
    }
    flush(o, &t);
    free(t.p);
    of_put(o, maps ? maps : "");
    of_putf(o, "</number:%s-style>", elements[kind]);
    return q;
}

static void put_format(OfOut *o, const char *code, int id)
{
    const char *part[4], *s = code;
    int n = 0, what;
    char cond[4][40] = { "" }, name[32];
    while (n < 4) {
        const char *from, *q = s;
        size_t len;
        part[n] = s;
        do {
            q = format_piece(q, &what, &from, &len);
            if (what == FP_BRACKET && len < 30 && len && strchr("<>=", *from))
                snprintf(cond[n], sizeof cond[n], "%.*s", (int)len, from);
        } while (what != FP_END);
        n++;
        if (*q != ';')
            break;
        s = q + 1;
    }
    /* A fourth is for texts; ODF has that apart: left out. The last is the
       style itself, and the ones before it are reached by conditions. */
    if (n > 3)
        n = 3;
    OfOut maps = { 0 };
    of_put(&maps, "");
    for (int i = 0; i < n - 1; i++) {
        const char *c = *cond[i] ? cond[i] : n == 2 ? ">=0" : i ? "<0" : ">0";
        snprintf(name, sizeof name, "N%dP%d", id, i);
        put_section(o, part[i], name, "");
        of_put(&maps, "<style:map style:condition=\"value()");
        of_put_text(&maps, strncmp(c, "<>", 2) ? c : "!=");
        if (!strncmp(c, "<>", 2))
            of_put_text(&maps, c + 2);
        of_putf(&maps, "\" style:apply-style-name=\"%s\"/>", name);
    }
    snprintf(name, sizeof name, "N%d", id);
    put_section(o, part[n - 1], name, maps.n ? maps.p : NULL);
    free(maps.p);
}

/* ---- Writing: the rest ------------------------------------------------------------------- */

#define HEAD "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
#define OASIS "urn:oasis:names:tc:opendocument:xmlns:"
#define SPACES " xmlns:office=\"" OASIS "office:1.0\" xmlns:style=\"" OASIS "style:1.0\" xmlns:text=\"" OASIS "text:1.0\" xmlns:table=\"" OASIS "table:1.0\"" \
    " xmlns:draw=\"" OASIS "drawing:1.0\" xmlns:fo=\"" OASIS "xsl-fo-compatible:1.0\" xmlns:svg=\"" OASIS "svg-compatible:1.0\" xmlns:number=\"" OASIS "datastyle:1.0\"" \
    " xmlns:chart=\"" OASIS "chart:1.0\" xmlns:xlink=\"http://www.w3.org/1999/xlink\" xmlns:of=\"urn:oasis:names:tc:opendocument:xmlns:of:1.2\"" \
    " xmlns:calcext=\"urn:org:documentfoundation:names:experimental:calc:xmlns:calcext:1.0\" xmlns:config=\"" OASIS "config:1.0\" office:version=\"1.2\""

static int add(OfZipOut *z, const char *name, OfOut *o)
{
    int bad = o->failed || of_zip_add(z, name, o->p, o->n, 1) != 0;
    free(o->p);
    memset(o, 0, sizeof *o);
    return bad ? -1 : 0;
}

static void put_num(OfOut *o, double v)
{
    char t[64];
    num_text(v, t, sizeof t, '.');
    of_put(o, t);
}

/* A text as paragraphs; spaces after a space need an element. */
static void put_paragraphs(OfOut *o, const char *s)
{
    of_put(o, "<text:p>");
    int gap = 1;
    while (*s) {
        size_t n = strcspn(s, "\n\t ");
        if (n) {
            char *t = need(strndup(s, n));
            of_put_text(o, t);
            free(t);
            gap = 0;
            s += n;
        } else if (*s == '\n') {
            of_put(o, "</text:p><text:p>");
            gap = 1;
            s++;
        } else if (*s == '\t') {
            of_put(o, "<text:tab/>");
            gap = 0;
            s++;
        } else {
            of_put(o, gap || !s[1] || s[1] == '\n' ? "<text:s/>" : " ");
            gap = 1;
            s++;
        }
    }
    of_put(o, "</text:p>");
}

static void put_expr(OfOut *o, const ShBook *b, const struct expr *e)
{
    struct out t = { 0 };
    expr_print(&t, b, e, D_ODF);
    out_bytes(&t, "", 1);
    of_put_text(o, t.p ? t.p : "");
    free(t.p);
}

/* "$Sheet1.$A$1:.$B$2": outside formulas there are no brackets, and the
   second place says its sheet as well. */
static void put_area(OfOut *o, const ShSheet *own, const struct ref *r)
{
    struct ref full = *r;
    struct out t = { 0 };
    if (!full.sheet)
        full.sheet = (ShSheet *)(uintptr_t)own;
    if (full.flags & R_ROWS) full.c0 = 0, full.c1 = SH_COLS - 1;
    if (full.flags & R_COLS) full.r0 = 0, full.r1 = SH_ROWS - 1;
    full.flags = (full.flags & ~(unsigned)(R_ROWS | R_COLS)) | R_ABS_R0 | R_ABS_C0 | R_ABS_R1 | R_ABS_C1;
    ref_print(&t, &full, D_ODF);
    out_bytes(&t, "", 1);
    if (t.p && t.n > 3) {
        char *s = t.p + (*t.p == '['), *dot = NULL, *end = s + strlen(s), *colon = NULL;
        int quoted = 0;
        if (end > s && end[-1] == ']')
            *--end = '\0';
        for (char *p = s; *p; p++) {
            if (*p == '\'') quoted = !quoted;
            else if (!quoted && *p == '.' && !dot) dot = p;
            else if (!quoted && *p == ':' && dot) colon = p;
        }
        if (colon && dot) {
            *colon = '\0';
            of_put_text(o, s);
            of_put(o, ":");
            char *place = colon + 1 + strspn(colon + 1, ".");
            *dot = '\0';
            of_put_text(o, s);
            of_put(o, ".");
            of_put_text(o, place);
        } else {
            of_put_text(o, s);
        }
    }
    free(t.p);
}

/* What a number is by its format: a date must be written as one. */
enum { AS_FLOAT, AS_PERCENT, AS_CURRENCY, AS_DATE, AS_TIME };
static int kind_of(const char *code)
{
    int what, r = AS_FLOAT;
    const char *from;
    size_t len;
    for (const char *q = format_piece(code, &what, &from, &len); what != FP_END; q = format_piece(q, &what, &from, &len)) {
        if (what == FP_PERCENT) return AS_PERCENT;
        if (what == FP_CURRENCY) return AS_CURRENCY;
        if (what == FP_ELAPSED || what == FP_AMPM) r = r ? r : AS_TIME;
        if (what == FP_DATE) {
            if (strchr("ydeYDE", *from) || len > 2) return AS_DATE;
            r = AS_TIME;
        }
    }
    return r;
}

static void put_value(OfOut *o, const ShBook *b, int kind, double v)
{
    if (kind == AS_DATE && v + b->epoch >= 1 && v + b->epoch < 2958466) {
        /* Whole seconds, or as a plain number: no digits get lost. */
        double sec = floor((v - floor(v)) * 86400 + 0.5);
        if (fabs((v - floor(v)) * 86400 - sec) < 1e-4) {
            int y, m, d, s = (int)sec;
            day_parts((long)(floor(v) + b->epoch) + (s == 86400), &y, &m, &d);
            s %= 86400;
            of_putf(o, " office:value-type=\"date\" office:date-value=\"%04d-%02d-%02d", y, m, d);
            if (s) of_putf(o, "T%02d:%02d:%02d", s / 3600, s / 60 % 60, s % 60);
            of_put(o, "\"");
            return;
        }
    }
    if (kind == AS_TIME && v >= 0 && v < 1e5) {
        double sec = floor(v * 86400 + 0.5);
        if (fabs(v * 86400 - sec) < 1e-4) {
            long long s = (long long)sec;
            of_putf(o, " office:value-type=\"time\" office:time-value=\"PT%02lldH%02lldM%02lldS\"", s / 3600, s / 60 % 60, s % 60);
            return;
        }
    }
    of_putf(o, " office:value-type=\"%s\" office:value=\"", kind == AS_PERCENT ? "percentage" : kind == AS_CURRENCY ? "currency" : "float");
    put_num(o, v);
    of_put(o, "\"");
}

static const ShRange *merge_at(const ShSheet *s, int row, int col, int *first)
{
    for (int i = 0; i < s->nmerge; i++) {
        const ShRange *m = &s->merge[i];
        if (row >= m->r0 && row <= m->r1 && col >= m->c0 && col <= m->c1) {
            *first = row == m->r0 && col == m->c0;
            return m;
        }
    }
    return NULL;
}

static void put_empty(OfOut *o, int n, int style)
{
    if (n <= 0)
        return;
    of_put(o, "<table:table-cell");
    if (style >= 0) of_putf(o, " table:style-name=\"ce%d\"", style);
    if (n > 1) of_putf(o, " table:number-columns-repeated=\"%d\"", n);
    of_put(o, "/>");
}

static void put_cell(OfOut *o, ShSheet *s, int row, int col, const struct cell *c, const uint8_t *kinds, const ShRange *m, int first)
{
    const ShBook *b = s->book;
    int covered = m && !first, style = c ? c->style : style_of(s, row, col);
    of_putf(o, "<table:%s table:style-name=\"ce%d\"", covered ? "covered-table-cell" : "table-cell", style);
    if (first)
        of_putf(o, " table:number-columns-spanned=\"%d\" table:number-rows-spanned=\"%d\"", m->c1 - m->c0 + 1, m->r1 - m->r0 + 1);
    ShValue v = c ? sh_value(s, row, col) : (ShValue){ 0 };
    if (c && c->k.kind == K_FORMULA) {
        if (c->k.expr->array)
            of_put(o, " table:number-matrix-columns-spanned=\"1\" table:number-matrix-rows-spanned=\"1\"");
        of_put(o, " table:formula=\"of:=");
        put_expr(o, b, c->k.expr);
        of_put(o, "\"");
    }
    switch (v.type) {
    case SH_NUMBER: put_value(o, b, kinds[style], v.number); break;
    case SH_BOOL: of_putf(o, " office:value-type=\"boolean\" office:boolean-value=\"%s\"", v.number != 0 ? "true" : "false"); break;
    case SH_TEXT: of_put(o, " office:value-type=\"string\" calcext:value-type=\"string\""); break;
    case SH_ERROR: of_put(o, " office:value-type=\"string\" office:string-value=\"\" calcext:value-type=\"error\""); break;
    default: of_put(o, "/>"); return;
    }
    of_put(o, ">");
    if (v.type == SH_TEXT) {
        put_paragraphs(o, v.text);
    } else if (v.type == SH_ERROR) {
        put_paragraphs(o, sh_error_name(v.error));
    } else {
        char shown[SH_SHOWN];
        sh_shown(s, row, col, shown, sizeof shown, NULL);
        put_paragraphs(o, shown);
    }
    of_putf(o, "</table:%s>", covered ? "covered-table-cell" : "table-cell");
}

/* Widths and heights are styles too: one for each that is used. */
struct sizes { double *v; int n; };
static int size_id(struct sizes *z, double v)
{
    for (int i = 0; i < z->n; i++)
        if (z->v[i] == v)
            return i;
    z->v = need(realloc(z->v, (size_t)(z->n + 1) * sizeof *z->v));
    z->v[z->n] = v;
    return z->n++;
}

static void put_table(OfOut *o, ShSheet *s, int index, const uint8_t *kinds, struct sizes *widths, struct sizes *heights, int *object)
{
    ShBook *b = s->book;
    const struct props *p = s->p;
    of_put(o, "<table:table table:name=\"");
    of_put_text(o, s->name);
    of_putf(o, "\" table:style-name=\"ta%d\">", index + 1);
    if (p->nchart) {
        of_put(o, "<table:shapes>");
        for (int i = 0; i < p->nchart; i++) {
            const ShChart *c = &p->chart[i].c;
            double x = c->dx, y = c->dy;
            for (int k = 0; k < c->col; k++) { double w = sh_col_width(s, k); x += w < 0 ? 0 : w > 0 ? w : p->width; }
            for (int k = 0; k < c->row; k++) { double h = sh_row_height(s, k); y += h < 0 ? 0 : h > 0 ? h : p->height; }
            of_putf(o, "<draw:frame draw:z-index=\"%d\" svg:x=\"%.2fpt\" svg:y=\"%.2fpt\" svg:width=\"%.2fpt\" svg:height=\"%.2fpt\"><draw:object xlink:href=\"./Object %d\" xlink:type=\"simple\" xlink:show=\"embed\" xlink:actuate=\"onLoad\"/></draw:frame>",
                    i, x, y, c->width, c->height, ++*object);
        }
        of_put(o, "</table:shapes>");
    }
    /* Runs of columns alike. The default style of a column is that of its
       cells that say nothing; ours always say it. */
    for (int i = 0, j; i < SH_COLS; i = j) {
        double w = i < s->ncol ? s->col[i].width : 0;
        int style = i < s->ncol ? s->col[i].style : 0;
        for (j = i + 1; j < SH_COLS && (j < s->ncol ? s->col[j].width : 0) == w && (j < s->ncol ? s->col[j].style : 0) == style; j++)
            if (i >= s->ncol) {
                j = SH_COLS;
                break;
            }
        of_putf(o, "<table:table-column table:style-name=\"co%d\"", size_id(widths, w > 0 ? w : p->width));
        if (j - i > 1) of_putf(o, " table:number-columns-repeated=\"%d\"", j - i);
        of_putf(o, "%s table:default-cell-style-name=\"ce%d\"/>", w < 0 ? " table:visibility=\"collapse\"" : "", style);
    }
    int last = s->nrow, merged = 0;
    for (int i = 0; i < s->nmerge; i++)
        if (s->merge[i].r1 >= last)
            last = s->merge[i].r1 + 1;
    if (p->page.title1 >= last)
        last = p->page.title1 + 1;
    int empty = 0;                      /* rows with nothing, not written yet */
    int plain = size_id(heights, -p->height);        /* below 0: as high as it needs */
    for (int i = 0; i <= last; i++) {
        const struct row *r = i < s->nrow ? s->row[i] : NULL;
        merged = 0;
        for (int k = 0; k < s->nmerge && !merged; k++)
            merged = i >= s->merge[k].r0 && i <= s->merge[k].r1;
        int nothing = i < last && (!r || (!r->n && r->height == 0 && !r->style)) && !merged;
        int border = p->page.title0 >= 0 && (i == p->page.title0 || i == p->page.title1 + 1);
        if (empty && (!nothing || border || i == last)) {
            of_putf(o, "<table:table-row table:style-name=\"ro%d\" table:number-rows-repeated=\"%d\"><table:table-cell table:number-columns-repeated=\"%d\"/></table:table-row>", plain, empty, SH_COLS);
            empty = 0;
        }
        if (p->page.title0 >= 0 && i == p->page.title1 + 1) of_put(o, "</table:table-header-rows>");
        if (i == last)
            break;
        if (i == p->page.title0) of_put(o, "<table:table-header-rows>");
        if (nothing) {
            empty++;
            continue;
        }
        double h = r ? r->height : 0;
        of_putf(o, "<table:table-row table:style-name=\"ro%d\"%s>", size_id(heights, h > 0 ? h : -p->height), h < 0 ? " table:visibility=\"collapse\"" : "");
        int col = 0, k = 0, style = r && r->style ? r->style : -1;
        while (col < SH_COLS) {
            const struct cell *c = r && k < r->n ? r->cell[k] : NULL;
            int next = c ? c->col : SH_COLS, first = 0;
            const ShRange *m = NULL;
            if (merged)                 /* the nearest merged cell before that one */
                for (int g = 0; g < s->nmerge; g++) {
                    const ShRange *a = &s->merge[g];
                    if (i >= a->r0 && i <= a->r1 && a->c1 >= col && (a->c0 > col ? a->c0 : col) < next)
                        next = a->c0 > col ? a->c0 : col;
                }
            put_empty(o, next - col, style);
            col = next;
            if (col >= SH_COLS)
                break;
            if (merged)
                m = merge_at(s, i, col, &first);
            if (c && c->col == col)
                k++;
            else
                c = NULL;
            put_cell(o, s, i, col, c, kinds, m, first);
            col++;
        }
        of_put(o, "</table:table-row>");
    }
    if (!last)
        of_putf(o, "<table:table-row table:style-name=\"ro%d\"><table:table-cell/></table:table-row>", plain);
    int any = 0;
    for (int i = 0; i < b->nname; i++) {
        if (b->name[i].sheet != s)
            continue;
        of_put(o, any++ ? "" : "<table:named-expressions>");
        of_put(o, "<table:named-expression table:name=\"");
        of_put_text(o, b->name[i].name);
        of_put(o, "\" table:expression=\"of:");
        put_expr(o, b, b->name[i].expr);
        of_put(o, "\"/>");
    }
    of_put(o, any ? "</table:named-expressions></table:table>" : "</table:table>");
}

static void put_look(OfOut *o, const ShBook *b, const ShStyle *s, int id)
{
    static const char *const lines[] = { "none", "0.75pt solid", "1.5pt solid", "2.5pt solid", "0.75pt dashed", "0.75pt dotted", "2.25pt double" };
    static const char *const sides[] = { "left", "right", "top", "bottom" };
    static const char *const aligns[] = { "", "start", "center", "end", "justify" };
    of_putf(o, "<style:style style:name=\"ce%d\" style:family=\"table-cell\" style:parent-style-name=\"Default\"", id);
    if (*s->format) of_putf(o, " style:data-style-name=\"N%d\"", 1000 + id);
    of_putf(o, "><style:table-cell-properties style:text-align-source=\"%s\"", s->align ? "fix" : "value-type");
    if (s->fill >= 0) of_putf(o, " fo:background-color=\"#%06lx\"", s->fill & 0xFFFFFF);
    if (s->wrap) of_put(o, " fo:wrap-option=\"wrap\"");
    if (s->valign != SH_VALIGN_BOTTOM) of_putf(o, " style:vertical-align=\"%s\"", s->valign == SH_VALIGN_TOP ? "top" : "middle");
    if (s->unlocked) of_put(o, " style:cell-protect=\"none\"");
    for (int i = 0; i < 4; i++) {
        if (s->border[i].line) of_putf(o, " fo:border-%s=\"%s #%06x\"", sides[i], lines[s->border[i].line % 7], (unsigned)s->border[i].color & 0xFFFFFF);
        if (s->border[i].line == SH_LINE_DOUBLE) of_putf(o, " style:border-line-width-%s=\"0.75pt 0.75pt 0.75pt\"", sides[i]);
    }
    of_put(o, "/>");
    if (s->align || s->indent)
        of_putf(o, "<style:paragraph-properties fo:text-align=\"%s\" fo:margin-left=\"%dpt\"/>", s->align ? aligns[s->align % 5] : "start", s->indent * 10);
    of_put(o, "<style:text-properties");
    if (*s->font) {
        of_put(o, " fo:font-family=\"");
        of_put_text(o, s->font);
        of_put(o, "\"");
    }
    if (s->size > 0) of_putf(o, " fo:font-size=\"%gpt\"", s->size);
    if (s->bold) of_put(o, " fo:font-weight=\"bold\"");
    if (s->italic) of_put(o, " fo:font-style=\"italic\"");
    if (s->underline) of_put(o, " style:text-underline-style=\"solid\" style:text-underline-width=\"auto\" style:text-underline-color=\"font-color\"");
    if (s->strike) of_put(o, " style:text-line-through-style=\"solid\"");
    if (s->color >= 0) of_putf(o, " fo:color=\"#%06lx\"", s->color & 0xFFFFFF);
    of_put(o, "/></style:style>");
    (void)b;
}

static void put_margin(OfOut *o, const char *element, const char *s)
{
    static const char *const regions[] = { "left", "center", "right" };
    OfOut part[3] = { { 0 } };
    int at = 1;
    if (!*s)
        return;
    for (; *s; s++) {
        if (*s != '&' || !s[1]) {
            char t[2] = { *s, 0 };
            if (*s == '&' || *s == '<' || *s == '>') of_put_text(&part[at], t);
            else of_put(&part[at], t);
            continue;
        }
        switch (toupper((unsigned char)*++s)) {
        case 'L': at = 0; break;
        case 'C': at = 1; break;
        case 'R': at = 2; break;
        case 'P': of_put(&part[at], "<text:page-number>1</text:page-number>"); break;
        case 'N': of_put(&part[at], "<text:page-count>1</text:page-count>"); break;
        case 'D': of_put(&part[at], "<text:date/>"); break;
        case 'T': of_put(&part[at], "<text:time/>"); break;
        case 'F': of_put(&part[at], "<text:title/>"); break;
        case 'A': of_put(&part[at], "<text:sheet-name/>"); break;
        case '&': of_put(&part[at], "&amp;"); break;
        }
    }
    of_putf(o, "<style:%s>", element);
    for (int i = 0; i < 3; i++) {
        of_putf(o, "<style:region-%s><text:p>%s</text:p></style:region-%s>", regions[i], part[i].p ? part[i].p : "", regions[i]);
        free(part[i].p);
    }
    of_putf(o, "</style:%s>", element);
}

static void write_styles(const ShBook *b, OfOut *o)
{
    of_put(o, HEAD "<office:document-styles" SPACES "><office:styles><style:default-style style:family=\"table-cell\"><style:text-properties fo:font-family=\"");
    of_put_text(o, b->font);
    of_putf(o, "\" fo:font-size=\"%gpt\"/></style:default-style><style:style style:name=\"Default\" style:family=\"table-cell\"/></office:styles><office:automatic-styles>", b->size);
    for (int i = 0; i < b->nsheet; i++) {
        const ShPage *g = &b->sheet[i]->p->page;
        of_putf(o, "<style:page-layout style:name=\"pm%d\"><style:page-layout-properties fo:page-width=\"%.2fpt\" fo:page-height=\"%.2fpt\" style:print-orientation=\"%s\""
                   " fo:margin-left=\"%.2fpt\" fo:margin-right=\"%.2fpt\" fo:margin-top=\"%.2fpt\" fo:margin-bottom=\"%.2fpt\"", i + 1,
                g->landscape ? g->height : g->width, g->landscape ? g->width : g->height, g->landscape ? "landscape" : "portrait", g->left, g->right, g->top, g->bottom);
        if (g->fit_width || g->fit_height) {
            if (g->fit_width) of_putf(o, " style:scale-to-X=\"%d\"", g->fit_width);
            if (g->fit_height) of_putf(o, " style:scale-to-Y=\"%d\"", g->fit_height);
        } else if (g->scale != 1) {
            of_putf(o, " style:scale-to=\"%d%%\"", (int)(g->scale * 100 + 0.5));
        }
        if (g->center) of_put(o, " style:table-centering=\"horizontal\"");
        of_putf(o, " style:print=\"objects charts drawings zero-values%s%s\"/></style:page-layout>", g->gridlines ? " grid" : "", g->headings ? " headers" : "");
    }
    of_put(o, "</office:automatic-styles><office:master-styles>");
    for (int i = 0; i < b->nsheet; i++) {
        const ShPage *g = &b->sheet[i]->p->page;
        of_putf(o, "<style:master-page style:name=\"mp%d\" style:page-layout-name=\"pm%d\">", i + 1, i + 1);
        put_margin(o, "header", g->header);
        put_margin(o, "footer", g->footer);
        of_put(o, "</style:master-page>");
    }
    of_put(o, "</office:master-styles></office:document-styles>");
}

static void put_attr_area(OfOut *o, const char *name, const ShSheet *own, const struct expr *e)
{
    if (!e || e->root->op != X_REF || e->root->ref.flags & R_BAD)
        return;
    of_putf(o, " %s=\"", name);
    put_area(o, own, &e->root->ref);
    of_put(o, "\"");
}

static void put_chart_title(OfOut *o, const char *t)
{
    if (*t) {
        of_put(o, "<chart:title>");
        put_paragraphs(o, t);
        of_put(o, "</chart:title>");
    }
}

static void write_chart(const ShSheet *s, const struct chart *c, OfOut *o)
{
    static const char *const classes[] = { "bar", "bar", "line", "area", "circle", "scatter" };
    int type = c->c.type;
    of_put(o, HEAD "<office:document-content" SPACES "><office:automatic-styles>");
    of_putf(o, "<style:style style:name=\"plot\" style:family=\"chart\"><style:chart-properties chart:vertical=\"%s\"%s%s%s/></style:style>", type == SH_BARS_CHART ? "true" : "false",
            c->c.stacked == SH_STACKED ? " chart:stacked=\"true\"" : "", c->c.stacked == SH_PERCENT ? " chart:percentage=\"true\"" : "",
            type == SH_SCATTER_CHART ? " chart:symbol-type=\"automatic\" chart:lines=\"false\"" : "");
    of_put(o, "<style:style style:name=\"axis\" style:family=\"chart\"><style:chart-properties chart:display-label=\"true\"/></style:style>");
    for (int k = 0; k < c->c.n; k++) {
        unsigned long rgb = (unsigned long)(c->c.series[k].color >= 0 ? c->c.series[k].color : sh_chart_color(k)) & 0xFFFFFF;
        of_putf(o, "<style:style style:name=\"ser%d\" style:family=\"chart\">", k);
        if (type == SH_SCATTER_CHART)
            of_put(o, "<style:chart-properties chart:symbol-type=\"automatic\"/>");
        if (type != SH_PIE_CHART) of_putf(o, "<style:graphic-properties draw:stroke=\"%s\" svg:stroke-width=\"2pt\" svg:stroke-color=\"#%06lx\" draw:fill=\"solid\" draw:fill-color=\"#%06lx\"/>",
                type == SH_LINE_CHART ? "solid" : "none", rgb, rgb);
        of_put(o, "</style:style>");
    }
    of_putf(o, "</office:automatic-styles><office:body><office:chart><chart:chart svg:width=\"%.2fpt\" svg:height=\"%.2fpt\" xlink:href=\"..\" xlink:type=\"simple\" chart:class=\"chart:%s\">",
            c->c.width, c->c.height, classes[type]);
    put_chart_title(o, c->c.title);
    if (c->c.legend)
        of_put(o, "<chart:legend chart:legend-position=\"end\"/>");
    of_put(o, "<chart:plot-area chart:style-name=\"plot\"><chart:axis chart:dimension=\"x\" chart:name=\"primary-x\" chart:style-name=\"axis\">");
    put_chart_title(o, c->c.xtitle);
    if (type != SH_SCATTER_CHART && c->c.n && c->e[0][2]) {
        of_put(o, "<chart:categories");
        put_attr_area(o, "table:cell-range-address", s, c->e[0][2]);
        of_put(o, "/>");
    }
    of_put(o, "</chart:axis><chart:axis chart:dimension=\"y\" chart:name=\"primary-y\" chart:style-name=\"axis\">");
    put_chart_title(o, c->c.ytitle);
    of_put(o, "<chart:grid chart:class=\"major\"/></chart:axis>");
    for (int k = 0; k < c->c.n; k++) {
        of_putf(o, "<chart:series chart:style-name=\"ser%d\" chart:class=\"chart:%s\"", k, classes[type]);
        put_attr_area(o, "chart:values-cell-range-address", s, c->e[k][1]);
        put_attr_area(o, "chart:label-cell-address", s, c->e[k][0]);
        of_put(o, ">");
        if (type == SH_SCATTER_CHART && c->e[k][2]) {
            of_put(o, "<chart:domain");
            put_attr_area(o, "table:cell-range-address", s, c->e[k][2]);
            of_put(o, "/>");
        }
        of_put(o, "</chart:series>");
    }
    of_put(o, "</chart:plot-area></chart:chart></office:chart></office:body></office:document-content>");
}

static void write_settings(const ShBook *b, OfOut *o)
{
#define ITEM(name, type, value) "<config:config-item config:name=\"" name "\" config:type=\"" type "\">" value "</config:config-item>"
    of_put(o, HEAD "<office:document-settings" SPACES "><office:settings><config:config-item-set config:name=\"ooo:view-settings\"><config:config-item-map-indexed config:name=\"Views\">"
              "<config:config-item-map-entry>" ITEM("ViewId", "string", "view1") "<config:config-item-map-named config:name=\"Tables\">");
    for (int i = 0; i < b->nsheet; i++) {
        const ShSheet *s = b->sheet[i];
        of_put(o, "<config:config-item-map-entry config:name=\"");
        of_put_text(o, s->name);
        of_putf(o, "\">" ITEM("HorizontalSplitMode", "short", "%d") ITEM("VerticalSplitMode", "short", "%d") ITEM("HorizontalSplitPosition", "int", "%d") ITEM("VerticalSplitPosition", "int", "%d"),
                s->fcols ? 2 : 0, s->frows ? 2 : 0, s->fcols, s->frows);
        of_putf(o, ITEM("ActiveSplitRange", "short", "%d") ITEM("PositionRight", "int", "%d") ITEM("PositionBottom", "int", "%d") ITEM("ShowGrid", "boolean", "%s") "</config:config-item-map-entry>",
                s->fcols && s->frows ? 3 : s->fcols ? 1 : 2, s->fcols, s->frows, s->p->nogrid ? "false" : "true");
    }
    of_put(o, "</config:config-item-map-named></config:config-item-map-entry></config:config-item-map-indexed></config:config-item-set></office:settings></office:document-settings>");
}

int ods_write(ShBook *b, const char *path)
{
    static const char kind[] = "application/vnd.oasis.opendocument.spreadsheet";
    OfZipOut *z = of_zip_create(path);
    OfOut o = { 0 }, body = { 0 }, manifest = { 0 };
    struct sizes widths = { 0 }, heights = { 0 };
    int bad = 0, object = 0;
    if (!z)
        return -1;
    bad |= of_zip_add(z, "mimetype", kind, sizeof kind - 1, 0) != 0;
    uint8_t *kinds = need(malloc((size_t)b->nstyle));
    for (int i = 0; i < b->nstyle; i++)
        kinds[i] = (uint8_t)kind_of(b->style[i].format);
    for (int i = 0; i < b->nsheet; i++)
        put_table(&body, b->sheet[i], i, kinds, &widths, &heights, &object);
    free(kinds);

    of_put(&o, HEAD "<office:document-content" SPACES "><office:automatic-styles>");
    for (int i = 0; i < widths.n; i++)
        of_putf(&o, "<style:style style:name=\"co%d\" style:family=\"table-column\"><style:table-column-properties style:column-width=\"%.2fpt\"/></style:style>", i, widths.v[i]);
    for (int i = 0; i < heights.n; i++) {
        if (heights.v[i] > 0)
            of_putf(&o, "<style:style style:name=\"ro%d\" style:family=\"table-row\"><style:table-row-properties style:row-height=\"%.2fpt\" style:use-optimal-row-height=\"false\"/></style:style>", i, heights.v[i]);
        else
            of_putf(&o, "<style:style style:name=\"ro%d\" style:family=\"table-row\"><style:table-row-properties style:row-height=\"%.2fpt\" style:use-optimal-row-height=\"true\"/></style:style>", i, -heights.v[i]);
    }
    for (int i = 0; i < b->nsheet; i++)
        of_putf(&o, "<style:style style:name=\"ta%d\" style:family=\"table\" style:master-page-name=\"mp%d\"><style:table-properties table:display=\"%s\"/></style:style>", i + 1, i + 1,
                b->sheet[i]->p->hidden ? "false" : "true");
    for (int i = 0; i < b->nstyle; i++) {
        if (*b->style[i].format)
            put_format(&o, b->style[i].format, 1000 + i);
        put_look(&o, b, &b->style[i], i);
    }
    of_put(&o, "</office:automatic-styles><office:body><office:spreadsheet>");
    if (b->epoch != 0)
        of_put(&o, "<table:calculation-settings><table:null-date table:date-value=\"1904-01-01\"/></table:calculation-settings>");
    of_put(&body, "");
    of_put(&o, body.p);
    o.failed |= body.failed;
    free(body.p);
    int any = 0;
    for (int i = 0; i < b->nname; i++) {
        if (b->name[i].sheet)
            continue;
        of_put(&o, any++ ? "" : "<table:named-expressions>");
        of_put(&o, "<table:named-expression table:name=\"");
        of_put_text(&o, b->name[i].name);
        of_put(&o, "\" table:expression=\"of:");
        put_expr(&o, b, b->name[i].expr);
        of_put(&o, "\"/>");
    }
    of_put(&o, any ? "</table:named-expressions>" : "");
    any = 0;
    for (int i = 0; i < b->nsheet; i++) {
        const struct props *p = b->sheet[i]->p;
        if (!p->filter)
            continue;
        struct ref r = { b->sheet[i], p->fr.r0, p->fr.c0, p->fr.r1, p->fr.c1, R_AREA };
        of_put(&o, any++ ? "" : "<table:database-ranges>");
        of_putf(&o, "<table:database-range table:name=\"__Anonymous_Sheet_DB__%d\" table:display-filter-buttons=\"true\" table:target-range-address=\"", i);
        put_area(&o, b->sheet[i], &r);
        of_put(&o, "\"/>");
    }
    of_put(&o, any ? "</table:database-ranges>" : "");
    of_put(&o, "</office:spreadsheet></office:body></office:document-content>");
    bad |= add(z, "content.xml", &o);
    write_styles(b, &o);
    bad |= add(z, "styles.xml", &o);
    write_settings(b, &o);
    bad |= add(z, "settings.xml", &o);

#define ENTRY "<manifest:file-entry manifest:full-path=\"%s\" manifest:media-type=\"%s\"/>"
    of_put(&manifest, HEAD "<manifest:manifest xmlns:manifest=\"" OASIS "manifest:1.0\" manifest:version=\"1.2\">");
    of_putf(&manifest, ENTRY ENTRY ENTRY ENTRY, "/", kind, "content.xml", "text/xml", "styles.xml", "text/xml", "settings.xml", "text/xml");
    object = 0;
    for (int i = 0; i < b->nsheet; i++)
        for (int k = 0; k < b->sheet[i]->p->nchart; k++) {
            char name[64];
            snprintf(name, sizeof name, "Object %d/", ++object);
            of_putf(&manifest, ENTRY, name, "application/vnd.oasis.opendocument.chart");
            snprintf(name, sizeof name, "Object %d/content.xml", object);
            of_putf(&manifest, ENTRY, name, "text/xml");
            write_chart(b->sheet[i], &b->sheet[i]->p->chart[k], &o);
            bad |= add(z, name, &o);
        }
    of_put(&manifest, "</manifest:manifest>");
    bad |= add(z, "META-INF/manifest.xml", &manifest);
    free(widths.v);
    free(heights.v);
    if (of_zip_finish(z) != 0 || bad) {
        remove(path);
        return -1;
    }
    return 0;
}
