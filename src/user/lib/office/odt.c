/*
 * odt.c - reading ODT (OpenDocument 1.x text) into the model.
 *
 * Two files hold it: content.xml, the text with styles made for it by the
 * writer ("automatic" ones), and styles.xml, the named styles, the pages'
 * layouts, headers and footers (with automatic styles of their own).
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "model.h"

struct counter { const char *style; int n[10]; struct counter *next; };
struct master { const char *name; struct section *section; struct master *next; };

struct ox {
    OfDoc *d;
    OfNode *content, *styles;
    const OfNode *autos;                /* the automatic styles of the file being read */
    struct cprops c0;
    struct pprops p0;
    struct counter *counters;
    struct master *masters;
    struct section *section;            /* the one the text is in */
    int nfoot, nend, depth;
    struct blocks ends, *boxes;
    int space;                          /* the last character was a space, or none yet */
    int break_next;
    int body;
};

/* ---- Values ----------------------------------------------------------------------- */

static double raw_length(const char *s, double whole)   /* whole: what 100% is */
{
    char *end;
    if (!s)
        return 0;
    double v = strtod(s, &end);
    if (!strncmp(end, "cm", 2)) return v * 72 / 2.54;
    if (!strncmp(end, "mm", 2)) return v * 72 / 25.4;
    if (!strncmp(end, "in", 2)) return v * 72;
    if (!strncmp(end, "pc", 2)) return v * 12;
    if (!strncmp(end, "px", 2)) return v * 0.75;
    if (*end == '%') return v / 100 * whole;
    return v;
}

static double length(const char *s, double whole) { return doc_sane(raw_length(s, whole)); }

static uint32_t color(const char *s, uint32_t otherwise)
{
    char *end;
    if (!s || *s != '#')
        return otherwise;
    unsigned long v = strtoul(s + 1, &end, 16);
    return end == s + 7 ? 0xFF000000 | (uint32_t)v : otherwise;
}

static int is(const char *a, const char *b) { return a && b && !strcmp(a, b); }

/* "0.5pt solid #000000" */
static void border(const char *s, struct border *b)
{
    if (!s)
        return;
    const char *c = strchr(s, '#');
    b->width = strstr(s, "none") || strstr(s, "hidden") ? 0 : length(s, 1);
    if (b->width <= 0 && !strncmp(s, "thin", 4))
        b->width = 0.75;
    b->color = color(c, 0xFF000000);
    b->style = strstr(s, "double") ? LINE_DOUBLE : strstr(s, "dashed") ? LINE_DASHED : strstr(s, "dotted") ? LINE_DOTTED : LINE_SINGLE;
    if (b->style == LINE_DOUBLE)
        b->width /= 3;
}

static void borders(const OfNode *n, struct border b[4])
{
    static const char *const names[] = { "fo:border-top", "fo:border-right", "fo:border-bottom", "fo:border-left" };
    for (int i = 0; i < 4; i++) {
        border(of_attr(n, "fo:border"), &b[i]);
        border(of_attr(n, names[i]), &b[i]);
    }
}

static void sides(const OfNode *n, const char *all, const char *const names[4], double v[4])
{
    for (int i = 0; i < 4; i++) {
        if (of_attr(n, all))
            v[i] = length(of_attr(n, all), 0);
        if (of_attr(n, names[i]))
            v[i] = length(of_attr(n, names[i]), 0);
    }
}
static const char *const paddings[] = { "fo:padding-top", "fo:padding-right", "fo:padding-bottom", "fo:padding-left" };
static const char *const margins[] = { "fo:margin-top", "fo:margin-right", "fo:margin-bottom", "fo:margin-left" };

/* ---- Styles ------------------------------------------------------------------------- */

static const OfNode *find(const OfNode *in, const char *family, const char *name)
{
    for (const OfNode *s = of_child(in, "style:style"); s; s = of_next(s, "style:style"))
        if (is(of_attr(s, "style:family"), family) && is(of_attr(s, "style:name"), name))
            return s;
    return NULL;
}

static const OfNode *style(struct ox *x, const char *family, const char *name)
{
    const OfNode *s = name ? find(x->autos, family, name) : NULL;
    return s || !name ? s : find(of_find(x->styles, "office:document-styles/office:styles"), family, name);
}

/* The family's default and the style with its parents, the farthest first. */
static int chain(struct ox *x, const char *family, const char *name, const OfNode *out[16])
{
    int n = 0;
    for (const OfNode *s = style(x, family, name); s && n < 15; s = style(x, family, of_attr(s, "style:parent-style-name")))
        out[n++] = s;
    for (const OfNode *s = of_find(x->styles, "office:document-styles/office:styles/style:default-style"); s; s = of_next(s, "style:default-style"))
        if (is(of_attr(s, "style:family"), family)) {
            out[n++] = s;
            break;
        }
    for (int i = 0; i < n / 2; i++) {
        const OfNode *t = out[i];
        out[i] = out[n - 1 - i];
        out[n - 1 - i] = t;
    }
    return n;
}

static const char *font(struct ox *x, const char *name)
{
    const OfNode *in[] = { of_find(x->content, "office:document-content/office:font-face-decls"),
                           of_find(x->styles, "office:document-styles/office:font-face-decls") };
    const char *family = NULL;
    for (int i = 0; i < 2; i++)
        for (const OfNode *f = of_child(in[i], "style:font-face"); f && !family; f = of_next(f, "style:font-face"))
            if (is(of_attr(f, "style:name"), name))
                family = of_attr(f, "svg:font-family");
    if (family)
        name = family;
    if (*name == '\'' || *name == '"') {
        size_t n = strcspn(name + 1, "'\"");
        return doc_strn(x->d, name + 1, n);
    }
    return doc_strn(x->d, name, strcspn(name, ",;"));
}

static void read_text(struct ox *x, const OfNode *t, struct cprops *c)
{
    for (const char **a = t ? t->attrs : NULL; a && a[0]; a += 2) {
        const char *n = a[0], *v = a[1];
        if (is(n, "style:font-name") || is(n, "fo:font-family")) {
            c->family = font(x, v);
        } else if (is(n, "fo:font-size")) {
            c->size = doc_font_size(length(v, c->size), c->size);
        } else if (is(n, "fo:font-weight")) {
            c->bold = is(v, "bold") || atoi(v) >= 600;
        } else if (is(n, "fo:font-style")) {
            c->italic = !is(v, "normal");
        } else if (is(n, "style:text-underline-style")) {
            c->underline = !is(v, "none");
        } else if (is(n, "style:text-line-through-style") || is(n, "style:text-line-through-type")) {
            c->strike = !is(v, "none");
        } else if (is(n, "fo:color")) {
            c->color = color(v, c->color);
        } else if (is(n, "style:use-window-font-color")) {
            if (is(v, "true"))
                c->color = 0xFF000000;
        } else if (is(n, "fo:background-color")) {
            c->background = color(v, 0);
        } else if (is(n, "fo:letter-spacing")) {
            c->spacing = is(v, "normal") ? 0 : length(v, 0);
        } else if (is(n, "fo:text-transform")) {
            c->caps = is(v, "uppercase") ? CAPS_ALL : 0;
        } else if (is(n, "fo:font-variant")) {
            c->caps = is(v, "small-caps") ? CAPS_SMALL : 0;
        } else if (is(n, "text:display")) {
            c->hidden = is(v, "none");
        } else if (is(n, "style:text-position")) {
            int super = !strncmp(v, "super", 5), sub = !strncmp(v, "sub", 3);
            c->rise = super ? 0.33 : sub ? -0.14 : doc_sane(atof(v)) / 100;
            c->vert = super || sub || (strchr(v, ' ') && atof(strchr(v, ' ')) < 100);
        } else if (is(n, "fo:language")) {
            c->lang = is(v, "none") ? NULL : doc_str(x->d, v);
        } else if (is(n, "fo:hyphenate")) {
            c->hyphenate = is(v, "true");
        }
    }
}

static void read_paragraph(const OfNode *n, struct pprops *p)
{
    const char *v;
    if (!n)
        return;
    double m[4] = { p->before, p->right, p->after, p->left };
    sides(n, "fo:margin", margins, m);
    p->before = m[TOP];
    p->right = m[RIGHT];
    p->after = m[BOTTOM];
    p->left = m[LEFT];
    if ((v = of_attr(n, "fo:text-indent")) != NULL)
        p->first = length(v, 0);
    if ((v = of_attr(n, "fo:text-align")) != NULL)
        p->align = is(v, "center") ? TL_CENTER : is(v, "end") || is(v, "right") ? TL_RIGHT : is(v, "justify") ? TL_JUSTIFY : TL_LEFT;
    if ((v = of_attr(n, "fo:line-height")) != NULL) {
        p->line_exact = !strchr(v, '%') && !is(v, "normal");
        p->line_factor = strchr(v, '%') ? fmin(fmax(doc_sane(atof(v)) / 100, 0.06), 100) : 1;
        p->line_height = p->line_exact ? length(v, 0) : 0;
    }
    if ((v = of_attr(n, "style:line-height-at-least")) != NULL) {
        p->line_exact = 0;
        p->line_factor = 1;
        p->line_height = length(v, 0);
    }
    if ((v = of_attr(n, "fo:keep-with-next")) != NULL)
        p->keep_next = is(v, "always");
    if ((v = of_attr(n, "fo:keep-together")) != NULL)
        p->keep_lines = is(v, "always");
    if ((v = of_attr(n, "fo:widows")) != NULL || (v = of_attr(n, "fo:orphans")) != NULL)
        p->widow = atoi(v) > 1;
    if ((v = of_attr(n, "fo:break-before")) != NULL)
        p->page_break = is(v, "page");
    if ((v = of_attr(n, "style:contextual-spacing")) != NULL)
        p->contextual = is(v, "true");
    if ((v = of_attr(n, "fo:background-color")) != NULL)
        p->background = color(v, 0);
    borders(n, p->border);
    double pad[4] = { p->border_gap, p->border_gap, p->border_gap, p->border_gap };
    sides(n, "fo:padding", paddings, pad);
    p->border_gap = pad[LEFT];
    const OfNode *tabs = of_child(n, "style:tab-stops");
    if (tabs)
        p->ntabs = 0;
    for (const OfNode *t = of_child(tabs, "style:tab-stop"); t && p->ntabs < TABS; t = of_next(t, "style:tab-stop")) {
        const char *type = of_attr(t, "style:type"), *lead = of_attr(t, "style:leader-text"), *ls = of_attr(t, "style:leader-style");
        p->tabs[p->ntabs++] = (TlTab){ length(of_attr(t, "style:position"), 0),
                                       is(type, "right") ? TL_TAB_RIGHT : is(type, "center") ? TL_TAB_CENTER : is(type, "char") ? TL_TAB_DECIMAL : TL_TAB_LEFT,
                                       lead && *lead != ' ' ? (uint32_t)(unsigned char)*lead : ls && !is(ls, "none") ? (is(ls, "dotted") ? '.' : '_') : 0 };
    }
}

/* ---- Lists -------------------------------------------------------------------------------- */

struct list { const OfNode *style; struct counter *k; int level; int label; int skip; };

static const OfNode *list_style(struct ox *x, const char *name)
{
    const OfNode *in[] = { x->autos, of_find(x->styles, "office:document-styles/office:styles") };
    for (int i = 0; i < 2 && name; i++)
        for (const OfNode *s = of_child(in[i], "text:list-style"); s; s = of_next(s, "text:list-style"))
            if (is(of_attr(s, "style:name"), name))
                return s;
    return NULL;
}

static const OfNode *level_of(const OfNode *style, int level)
{
    for (const OfNode *l = style ? style->child : NULL; l; l = l->next)
        if (of_attr(l, "text:level") && atoi(of_attr(l, "text:level")) == level + 1)
            return l;
    return NULL;
}

static const char *format(const char *f)
{
    return !f || !*f ? "none" : *f == 'i' ? "lowerRoman" : *f == 'I' ? "upperRoman" : *f == 'a' ? "lowerLetter" : *f == 'A' ? "upperLetter" : "decimal";
}

/* The label of level `level`, its number counted already; and its indents. */
static void label(struct ox *x, struct para *p, const OfNode *style, struct counter *k, int level, int shown, int indents)
{
    const OfNode *l = level_of(style, level);
    char s[200] = "", one[40];
    if (!l)
        return;
    struct cprops c = p->c;
    c.underline = c.strike = 0;
    const char *cs = of_attr(l, "text:style-name");
    const OfNode *st[16];
    int n = cs ? chain(x, "text", cs, st) : 0;
    for (int i = 0; i < n; i++)
        if (!of_is(st[i], "style:default-style"))
            read_text(x, of_child(st[i], "style:text-properties"), &c);
    if (of_is(l, "text:list-level-style-bullet")) {
        const char *b = of_attr(l, "text:bullet-char");
        read_text(x, of_child(l, "style:text-properties"), &c);
        if (b) {
            const unsigned char *u = (const unsigned char *)b;
            uint32_t ch = u[0] >= 0xE0 && u[0] < 0xF0 && u[1] ? (u[0] & 15u) << 12 | (u[1] & 63u) << 6 | (u[2] & 63u) : 0;
            uint32_t as = ch ? doc_symbol(ch, c.family) : 0;
            if (as != ch) {
                doc_encode(as, s);
                c.family = NULL;
            } else {
                snprintf(s, sizeof s, "%s", b);
            }
        }
    } else if (of_is(l, "text:list-level-style-number") || of_is(l, "text:outline-level-style")) {
        const char *pre = of_attr(l, "style:num-prefix"), *suf = of_attr(l, "style:num-suffix"), *show = of_attr(l, "text:display-levels");
        const char *own = of_attr(l, "style:num-format");
        int from = level + 1 - (show ? atoi(show) : 1);
        size_t at = (size_t)snprintf(s, sizeof s, "%s", pre ? pre : "");
        for (int i = from < 0 ? 0 : from; i <= level && own && *own; i++) {
            const OfNode *li = level_of(style, i);
            doc_number(k->n[i] ? k->n[i] : 1, format(of_attr(li, "style:num-format")), one, sizeof one);
            if (at < sizeof s)
                at += (size_t)snprintf(s + at, sizeof s - at, "%s%s", one, i < level && *one ? "." : "");
        }
        if (at < sizeof s)
            snprintf(s + at, sizeof s - at, "%s", suf ? suf : "");
    }
    const OfNode *lp = of_child(l, "style:list-level-properties"), *al = of_child(lp, "style:list-level-label-alignment");
    p->label_tab = 1;
    if (al) {
        const char *by = of_attr(al, "text:label-followed-by");
        p->label_tab = is(by, "space") ? 0 : is(by, "nothing") ? -1 : 1;
        if (indents && of_attr(al, "fo:margin-left"))
            p->p.left = length(of_attr(al, "fo:margin-left"), 0);
        if (indents && of_attr(al, "fo:text-indent"))
            p->p.first = length(of_attr(al, "fo:text-indent"), 0);
        const char *stop = of_attr(al, "text:list-tab-stop-position");
        if (stop && shown && p->label_tab == 1 && p->p.ntabs < TABS && fabs(length(stop, 0) - p->p.left) > 0.5) {
            int i = p->p.ntabs++;
            for (; i > 0 && p->p.tabs[i - 1].at > length(stop, 0); i--)
                p->p.tabs[i] = p->p.tabs[i - 1];
            p->p.tabs[i] = (TlTab){ length(stop, 0), TL_TAB_LEFT, 0 };
        }
    } else if (lp) {
        double before = length(of_attr(lp, "text:space-before"), 0), wide = length(of_attr(lp, "text:min-label-width"), 0);
        p->p.left += before + wide;
        p->p.first = -wide;
        if (wide <= 0)
            p->label_tab = 0;
    }
    if (shown && *s) {
        p->label = doc_str(x->d, s);
        p->label_c = c;
    }
}

static struct counter *counter(struct ox *x, const char *style)
{
    struct counter *k = x->counters;
    while (k && strcmp(k->style, style))
        k = k->next;
    if (!k) {
        k = doc_new(x->d, sizeof *k);
        k->style = doc_str(x->d, style);
        k->next = x->counters;
        x->counters = k;
    }
    return k;
}

/* The next number of a level. */
static void count(struct counter *k, const OfNode *style, int level, const char *start)
{
    const char *s = of_attr(level_of(style, level), "text:start-value");
    if (start)
        k->n[level] = atoi(start);
    else
        k->n[level] = k->n[level] ? k->n[level] + 1 : s ? atoi(s) : 1;
    for (int i = level + 1; i < 10; i++)
        k->n[i] = 0;
}

/* ---- Text ----------------------------------------------------------------------------------- */

static void read_blocks(struct ox *x, const OfNode *in, struct blocks *to, struct list *list);

/* Runs of white space are one space, and none begins a paragraph. */
static void put_text(struct ox *x, struct para *p, const struct cprops *c, const char *link, const char *s)
{
    size_t n = strlen(s), k = 0;
    char *t = malloc(n + 1);
    if (!t) {
        x->d->failed = 1;
        return;
    }
    for (; *s; s++) {
        int space = *s == ' ' || *s == '\t' || *s == '\n' || *s == '\r';
        if (!space || !x->space)
            t[k++] = space ? ' ' : *s;
        x->space = space;
    }
    t[k] = '\0';
    doc_add_text(x->d, p, c, link, t);
    free(t);
}

static void read_frame(struct ox *x, const OfNode *fr, struct para *p, const struct cprops *c, const char *link)
{
    const OfNode *img = of_child(fr, "draw:image"), *box = of_child(fr, "draw:text-box"), *st[16];
    if (box) {
        if (x->boxes && x->depth < 6) {
            int space = x->space;
            x->depth++;
            read_blocks(x, box, x->boxes, NULL);
            x->depth--;
            x->space = space;
        }
        return;
    }
    if (!img && !of_child(fr, "draw:object"))
        return;
    /* Of several forms of one picture (SVG and PNG), one we can show. */
    const char *file = NULL;
    for (const OfNode *i = img; i; i = of_next(i, "draw:image")) {
        const char *h = of_attr(i, "xlink:href"), *dot = h ? strrchr(h, '.') : NULL;
        if (h && (!file || is(dot, ".png") || is(dot, ".jpg") || is(dot, ".jpeg")))
            file = h;
    }
    const char *anchor = of_attr(fr, "text:anchor-type"), *v;
    struct run *r = doc_add_run(x->d, p, R_IMAGE, c);
    struct picture *pic = r->picture = doc_new(x->d, sizeof *pic);
    r->link = link;
    if (file && !strncmp(file, "./", 2))
        file += 2;
    pic->file = file ? doc_str(x->d, file) : NULL;
    pic->w = length(of_attr(fr, "svg:width"), 0);
    pic->h = length(of_attr(fr, "svg:height"), 0);
    pic->x = pic->y = NAN;
    x->space = 0;
    if (is(anchor, "as-char"))
        return;
    int n = chain(x, "graphic", of_attr(fr, "draw:style-name"), st);
    const char *wrap = NULL, *hp = NULL, *hr = NULL, *vp = NULL, *vr = NULL, *run = NULL;
    double gap[4] = { 0 };
    for (int i = 0; i < n; i++) {
        const OfNode *g = of_child(st[i], "style:graphic-properties");
        if ((v = of_attr(g, "style:wrap")) != NULL) wrap = v;
        if ((v = of_attr(g, "style:run-through")) != NULL) run = v;
        if ((v = of_attr(g, "style:horizontal-pos")) != NULL) hp = v;
        if ((v = of_attr(g, "style:horizontal-rel")) != NULL) hr = v;
        if ((v = of_attr(g, "style:vertical-pos")) != NULL) vp = v;
        if ((v = of_attr(g, "style:vertical-rel")) != NULL) vr = v;
        sides(g, "fo:margin", margins, gap);
        if ((v = of_attr(g, "fo:clip")) != NULL && !strncmp(v, "rect(", 5)) {
            /* The parts cut off as lengths of the picture's own size: near enough by what is shown. */
            double cut[4] = { 0 };
            const char *q = v + 5;
            for (int k = 0; k < 4 && q; k++) {
                cut[k] = length(q, 0);
                q = strpbrk(q, ", ");
                q = q ? q + strspn(q, ", ") : NULL;
            }
            double w = pic->w + cut[RIGHT] + cut[LEFT], h = pic->h + cut[TOP] + cut[BOTTOM];
            if (w > 0 && h > 0) {
                pic->crop[TOP] = cut[TOP] / h;
                pic->crop[BOTTOM] = cut[BOTTOM] / h;
                pic->crop[LEFT] = cut[LEFT] / w;
                pic->crop[RIGHT] = cut[RIGHT] / w;
            }
        }
    }
    int page = is(anchor, "page");
    pic->gap = fmax(gap[LEFT], gap[RIGHT]);
    pic->behind = is(run, "background");
    pic->place = !wrap || is(wrap, "none") ? PLACE_BLOCK : is(wrap, "run-through") ? PLACE_FREE
               : is(hp, "right") || is(wrap, "left") ? PLACE_RIGHT : is(hp, "center") ? PLACE_BLOCK : PLACE_LEFT;
    pic->x_page = page || is(hr, "page") ? 1 : is(hr, "page-content") ? 2 : 0;
    pic->y_page = page || is(vr, "page") ? 1 : is(vr, "page-content") ? 2 : 0;
    if (is(hp, "center"))
        pic->x_page |= 4;
    else if (is(hp, "right") || is(hp, "outside"))
        pic->x_page |= 8;
    else if (!is(hp, "left") && of_attr(fr, "svg:x"))
        pic->x = length(of_attr(fr, "svg:x"), 0);
    if (!is(vp, "top") && of_attr(fr, "svg:y"))
        pic->y = length(of_attr(fr, "svg:y"), 0);
    else
        pic->y_page = 0;
}

static int drawn(const OfNode *n)
{
    static const char *const shapes[] = { "draw:frame", "draw:g", "draw:a", "draw:custom-shape", "draw:rect", "draw:ellipse", "draw:circle",
                                          "draw:line", "draw:polyline", "draw:polygon", "draw:path", "draw:connector", "draw:caption" };
    for (size_t i = 0; i < sizeof shapes / sizeof *shapes; i++)
        if (of_is(n, shapes[i]))
            return 1;
    return 0;
}

/* A drawn shape, or a group of them: the text in it, as a text box's. */
static void read_shape(struct ox *x, const OfNode *in, struct para *p, const struct cprops *c, const char *link)
{
    if (of_is(in, "draw:frame")) {
        read_frame(x, in, p, c, link);
    } else if (of_is(in, "draw:g") || of_is(in, "draw:a")) {
        for (const OfNode *e = in->child; e; e = e->next)
            if (drawn(e))
                read_shape(x, e, p, c, link);
    } else if (x->boxes && x->depth < 6) {
        char *t = of_text(in);
        if (t && t[strspn(t, " \t\r\n")]) {
            int space = x->space;
            x->depth++;
            read_blocks(x, in, x->boxes, NULL);
            x->depth--;
            x->space = space;
        }
        free(t);
    }
}

static void read_note(struct ox *x, const OfNode *n, struct para *p, const struct cprops *c)
{
    int end = is(of_attr(n, "text:note-class"), "endnote");
    char *cite = of_text(of_child(n, "text:note-citation"));
    const OfNode *body = of_child(n, "text:note-body");
    struct blocks here = { 0 }, *to = end ? &x->ends : &here, *boxes = x->boxes;
    struct block *was = to->last;
    char num[32];
    doc_number(end ? ++x->nend : ++x->nfoot, end ? "lowerRoman" : "decimal", num, sizeof num);
    const char *label = doc_str(x->d, cite && *cite ? cite : num);
    int was_body = x->body;
    free(cite);
    x->body = 0;
    if (body && x->depth < 6) {
        x->depth++;
        read_blocks(x, body, to, NULL);
        x->depth--;
    }
    x->body = was_body;
    x->boxes = boxes;
    x->space = 0;
    struct cprops up = *c;
    up.vert = 1;
    up.rise = 0.33;
    /* The number, before the note's own text. */
    struct block *first = was ? was->next : to->first;
    if (first && first->kind == B_PARA) {
        struct para *q = first->para;
        q->label = label;
        q->label_c = q->c;
        q->label_tab = 0;
    }
    struct run *r = doc_add_run(x->d, p, end ? R_TEXT : R_NOTE, &up);
    r->text = label;
    if (!end) {
        r->note = doc_new(x->d, sizeof *r->note);
        r->note->blocks = here.first;
        r->note->label = label;
    }
}

static void read_inline(struct ox *x, const OfNode *in, struct para *p, const struct cprops *base, const char *link)
{
    for (const OfNode *e = in->child; e && !x->d->failed; e = e->next) {
        if (e->text) {
            put_text(x, p, base, link, e->text);
        } else if (of_is(e, "text:span") || of_is(e, "text:a")) {
            struct cprops c = *base;
            const OfNode *st[16];
            const char *to = of_attr(e, "xlink:href"), *sn = of_attr(e, "text:style-name");
            int n = sn ? chain(x, "text", sn, st) : 0;
            for (int i = 0; i < n; i++)
                if (!of_is(st[i], "style:default-style"))
                    read_text(x, of_child(st[i], "style:text-properties"), &c);
            read_inline(x, e, p, &c, of_is(e, "text:a") && to ? doc_str(x->d, to) : link);
        } else if (of_is(e, "text:s")) {
            const char *k = of_attr(e, "text:c");
            for (int i = k ? atoi(k) : 1; i > 0 && i < 1000; i--)
                doc_add_text(x->d, p, base, link, " ");
            x->space = 0;
        } else if (of_is(e, "text:tab")) {
            doc_add_text(x->d, p, base, link, "\t");
            x->space = 0;
        } else if (of_is(e, "text:line-break")) {
            doc_add_text(x->d, p, base, NULL, "\n");
            x->space = 1;
        } else if (of_is(e, "text:soft-hyphen")) {
            doc_add_text(x->d, p, base, link, "\xC2\xAD");
        } else if (of_is(e, "text:bookmark") || of_is(e, "text:bookmark-start") || of_is(e, "text:reference-mark-start")) {
            if (of_attr(e, "text:name"))
                doc_add_run(x->d, p, R_ANCHOR, base)->text = doc_str(x->d, of_attr(e, "text:name"));
        } else if (of_is(e, "text:note")) {
            read_note(x, e, p, base);
        } else if (of_is(e, "text:page-number") &&
                   (!of_attr(e, "text:select-page") || is(of_attr(e, "text:select-page"), "current"))) {
            doc_add_run(x->d, p, R_PAGE, base);
            x->space = 0;
        } else if (of_is(e, "text:page-count")) {
            doc_add_run(x->d, p, R_PAGES, base);
            x->space = 0;
        } else if (of_is(e, "draw:a")) {
            const char *to = of_attr(e, "xlink:href");
            read_inline(x, e, p, base, to ? doc_str(x->d, to) : link);
        } else if (drawn(e)) {
            read_shape(x, e, p, base, link);
        } else if (of_is(e, "text:ruby")) {
            if (of_child(e, "text:ruby-base"))
                read_inline(x, of_child(e, "text:ruby-base"), p, base, link);
        } else if (of_is(e, "office:annotation") || of_is(e, "text:bookmark-end") || of_is(e, "text:tracked-changes")) {
            continue;
        } else if (e->name && !strncmp(e->name, "text:", 5)) {
            read_inline(x, e, p, base, link);           /* a date, a cross reference...: as last shown */
        }
    }
}

static struct section *master(struct ox *x, const char *name);

static void read_para(struct ox *x, const OfNode *in, struct blocks *to, struct list *list)
{
    const OfNode *st[16];
    const char *name = of_attr(in, "text:style-name"), *mp = NULL, *pn = NULL, *ls = NULL, *v;
    struct cprops c = x->c0;
    struct pprops q = x->p0;
    int n = chain(x, "paragraph", name, st), own_margin = 0, after = 0, level = 0;
    for (int i = 0; i < n; i++) {
        const OfNode *pp = of_child(st[i], "style:paragraph-properties");
        read_paragraph(pp, &q);
        read_text(x, of_child(st[i], "style:text-properties"), &c);
        if ((v = of_attr(st[i], "style:list-style-name")) != NULL)
            ls = v;
        if ((v = of_attr(st[i], "style:default-outline-level")) != NULL)
            level = atoi(v);
        if (is(of_attr(pp, "fo:break-after"), "page"))
            after = 1;
        if (i == n - 1) {
            own_margin = of_attr(pp, "fo:margin-left") != NULL;
            pn = of_attr(pp, "style:page-number");
        }
        if ((v = of_attr(st[i], "style:master-page-name")) != NULL)
            mp = *v ? v : NULL;
    }
    struct para *p = doc_add_para(x->d, to);
    struct block *b = to->last;
    p->style = n ? doc_str(x->d, of_attr(st[n - 1], "style:parent-style-name") && find(x->autos, "paragraph", name)
                                    ? of_attr(st[n - 1], "style:parent-style-name") : name) : NULL;
    if (x->break_next)
        q.page_break = 1;
    x->break_next = after;
    p->p = q;
    p->c = c;
    if (of_is(in, "text:h")) {
        v = of_attr(in, "text:outline-level");
        level = v ? atoi(v) : level ? level : 1;
        level = level < 1 ? 1 : level > 9 ? 9 : level;
        p->p.outline = level;
        const OfNode *os = of_find(x->styles, "office:document-styles/office:styles/text:outline-style");
        const char *nf = of_attr(level_of(os, level - 1), "style:num-format");
        if (!list && os && nf && *nf && !is(of_attr(in, "text:is-list-header"), "true")) {
            struct counter *k = counter(x, "\001outline");
            count(k, os, level - 1, of_attr(in, "text:start-value"));
            label(x, p, os, k, level - 1, 1, !own_margin);
        }
    }
    if (list) {
        const OfNode *s = list->style;
        if (!s && ls)
            s = list_style(x, ls);
        if (s) {
            if (!list->k)
                list->k = counter(x, of_attr(s, "style:name"));
            label(x, p, s, list->k, list->level, list->label, !own_margin);
        }
        list->label = 0;
    }
    if (x->body && !x->depth) {
        if (mp || !x->section) {
            struct section *m = master(x, mp);
            if (m) {
                x->section = m;
                if (pn && atoi(pn) > 0) {
                    x->section = doc_new(x->d, sizeof *m);
                    *x->section = *m;
                    x->section->number = atoi(pn);
                } else if (mp && to->first != b) {
                    /* The same pages again: still a new page. */
                    x->section = doc_new(x->d, sizeof *m);
                    *x->section = *m;
                }
            }
        }
    }
    struct blocks boxes = { 0 }, *outer = x->boxes;
    x->boxes = &boxes;
    x->space = 1;
    read_inline(x, in, p, &c, NULL);
    x->boxes = outer;
    if (boxes.first) {
        to->last->next = boxes.first;
        to->last = boxes.last;
    }
}

static void read_list(struct ox *x, const OfNode *in, struct blocks *to, struct list *outer)
{
    const char *name = of_attr(in, "text:style-name");
    struct list l = { .level = outer ? outer->level + 1 : 0 };
    l.style = name ? list_style(x, name) : outer ? outer->style : NULL;
    if (l.level > 9)
        l.level = 9;
    if (l.style) {
        l.k = outer && !name ? outer->k : counter(x, of_attr(l.style, "style:name"));
        if (!l.k)
            l.k = counter(x, of_attr(l.style, "style:name"));
        if (!outer && !is(of_attr(in, "text:continue-numbering"), "true") && !of_attr(in, "text:continue-list"))
            memset(l.k->n, 0, sizeof l.k->n);
    }
    for (const OfNode *i = in->child; i; i = i->next) {
        int item = of_is(i, "text:list-item");
        if (!item && !of_is(i, "text:list-header"))
            continue;
        /* An item that only holds a deeper list has no number of its own. */
        const OfNode *first = i->child;
        while (first && first->text)
            first = first->next;
        l.label = item && !of_is(first, "text:list");
        if (l.label && l.k)
            count(l.k, l.style, l.level, of_attr(i, "text:start-value"));
        read_blocks(x, i, to, &l);
    }
}

/* ---- Tables -------------------------------------------------------------------------------------- */

struct reading { struct table *t; struct row **end; int r, ncols; const char *col_style[256]; };

static void read_row(struct ox *x, const OfNode *in, struct reading *g, int header)
{
    const OfNode *st[16];
    struct row *row = doc_new(x->d, sizeof *row);
    struct cell **last = &row->cells;
    int n = chain(x, "table-row", of_attr(in, "table:style-name"), st), col = 0;
    for (int i = 0; i < n; i++) {
        const OfNode *rp = of_child(st[i], "style:table-row-properties");
        const char *h = of_attr(rp, "style:row-height"), *m = of_attr(rp, "style:min-row-height"), *k = of_attr(rp, "fo:keep-together");
        if (h || m) {
            row->height = fmin(length(h ? h : m, 0), 1584);
            row->exact = h != NULL && !is(of_attr(rp, "style:use-optimal-row-height"), "true");
        }
        if (k)
            row->together = is(k, "always");
    }
    row->header = header;
    *g->end = row;
    g->end = &row->next;
    for (const OfNode *k = in->child; k && col < g->ncols; k = k->next) {
        int covered = of_is(k, "table:covered-table-cell");
        const char *rep = of_attr(k, "table:number-columns-repeated"), *cs = of_attr(k, "table:number-columns-spanned"),
                   *rs = of_attr(k, "table:number-rows-spanned");
        if (!covered && !of_is(k, "table:table-cell"))
            continue;
        for (int i = rep ? atoi(rep) : 1; i > 0 && col < g->ncols && !x->d->failed; i--) {
            if (covered) {
                col++;
                continue;
            }
            struct cell *c = doc_new(x->d, sizeof *c);
            const char *sn = of_attr(k, "table:style-name");
            *last = c;
            last = &c->next;
            c->col = col;
            c->span = cs && atoi(cs) > 0 ? atoi(cs) : 1;
            if (c->span > g->ncols - c->col)
                c->span = g->ncols - c->col;
            c->rows = rs && atoi(rs) > 0 ? atoi(rs) : 1;
            if (c->rows > 100000)
                c->rows = 100000;
            if (!sn)
                sn = of_attr(in, "table:default-cell-style-name");
            if (!sn)
                sn = g->col_style[col];
            n = chain(x, "table-cell", sn, st);
            for (int j = 0; j < n; j++) {
                const OfNode *cp = of_child(st[j], "style:table-cell-properties");
                const char *v = of_attr(cp, "style:vertical-align");
                borders(cp, c->border);
                sides(cp, "fo:padding", paddings, c->pad);
                if (of_attr(cp, "fo:background-color"))
                    c->background = color(of_attr(cp, "fo:background-color"), 0);
                if (v)
                    c->valign = is(v, "middle") ? 1 : is(v, "bottom") ? 2 : 0;
            }
            doc_sane_pads(c->pad);
            struct blocks b = { 0 };
            if (x->depth < 8) {
                x->depth++;
                read_blocks(x, k, &b, NULL);
                x->depth--;
            }
            c->blocks = b.first;
            col++;                      /* the ones it covers are in the file */
        }
    }
    g->r++;
}

static void read_columns(struct ox *x, const OfNode *in, struct reading *g)
{
    for (const OfNode *e = in->child; e; e = e->next) {
        if (of_is(e, "table:table-column")) {
            const char *rep = of_attr(e, "table:number-columns-repeated");
            const OfNode *st[16];
            double w = 0;
            int n = chain(x, "table-column", of_attr(e, "table:style-name"), st);
            for (int i = 0; i < n; i++) {
                const char *v = of_attr(of_child(st[i], "style:table-column-properties"), "style:column-width");
                if (v)
                    w = length(v, 0);
            }
            for (int i = rep ? atoi(rep) : 1; i > 0 && g->ncols < 256; i--) {
                g->col_style[g->ncols] = of_attr(e, "table:default-cell-style-name");
                g->t->width[g->ncols++] = w;
            }
        } else if (of_is(e, "table:table-columns") || of_is(e, "table:table-header-columns") || of_is(e, "table:table-column-group")) {
            read_columns(x, e, g);
        }
    }
}

static void read_rows(struct ox *x, const OfNode *in, struct reading *g, int header)
{
    for (const OfNode *e = in->child; e && g->r < 100000; e = e->next) {
        if (of_is(e, "table:table-row")) {
            const char *rep = of_attr(e, "table:number-rows-repeated");
            for (int i = rep ? atoi(rep) : 1; i > 0 && g->r < 100000 && !x->d->failed; i--)
                read_row(x, e, g, header);
        } else if (of_is(e, "table:table-header-rows")) {
            read_rows(x, e, g, 1);
        } else if (of_is(e, "table:table-rows") || of_is(e, "table:table-row-group")) {
            read_rows(x, e, g, header);
        }
    }
}

static void read_table(struct ox *x, const OfNode *in, struct blocks *to)
{
    const OfNode *st[16];
    struct table *t = doc_add_table(x->d, to);
    struct reading *g = calloc(1, sizeof *g);
    if (!g) {
        x->d->failed = 1;
        return;
    }
    double m[4] = { 0 };
    const char *align = NULL, *v;
    int n = chain(x, "table", of_attr(in, "table:style-name"), st);
    for (int i = 0; i < n; i++) {
        const OfNode *tp = of_child(st[i], "style:table-properties");
        sides(tp, "fo:margin", margins, m);
        if ((v = of_attr(tp, "table:align")) != NULL)
            align = v;
        if (is(of_attr(tp, "fo:break-before"), "page"))
            t->page_break = 1;
    }
    t->page_break |= x->break_next;
    x->break_next = 0;
    t->before = m[TOP];
    t->after = m[BOTTOM];
    t->indent = is(align, "left") || is(align, "margins") ? m[LEFT] : 0;
    t->align = is(align, "center") ? TL_CENTER : is(align, "right") ? TL_RIGHT : TL_LEFT;
    t->width = doc_new(x->d, 256 * sizeof *t->width);
    g->t = t;
    g->end = &t->rows;
    read_columns(x, in, g);
    if (!g->ncols)
        g->ncols = 1;
    t->ncols = g->ncols;
    read_rows(x, in, g, 0);
    free(g);
}

/* ---- The text ------------------------------------------------------------------------------------- */

static void read_blocks(struct ox *x, const OfNode *in, struct blocks *to, struct list *list)
{
    for (const OfNode *n = in->child; n && !x->d->failed; n = n->next) {
        struct block *was = to->last;
        if (!n->name)
            continue;
        if (of_is(n, "text:p") || of_is(n, "text:h")) {
            read_para(x, n, to, list);
        } else if (of_is(n, "text:list")) {
            read_list(x, n, to, list);
        } else if (of_is(n, "table:table")) {
            read_table(x, n, to);
        } else if (drawn(n)) {                          /* one that belongs to a page */
            struct para *p = doc_add_para(x->d, to);
            struct blocks boxes = { 0 }, *outer = x->boxes;
            p->p = x->p0;
            p->c = x->c0;
            p->c.size = 1;
            x->boxes = &boxes;
            read_shape(x, n, p, &p->c, NULL);
            x->boxes = outer;
            if (boxes.first) {
                to->last->next = boxes.first;
                to->last = boxes.last;
            }
        } else if (of_is(n, "text:section") || of_is(n, "text:index-body") || of_is(n, "text:index-title") ||
                   (strlen(n->name) > 9 && (!strcmp(n->name + strlen(n->name) - 5, "index") || of_is(n, "text:table-of-content") ||
                                            of_is(n, "text:bibliography")))) {
            if (!is(of_attr(n, "text:display"), "none"))
                read_blocks(x, n, to, list);
        }
        if (x->body && !x->depth) {
            if (!x->section)
                x->section = master(x, NULL);
            for (struct block *b = was ? was->next : to->first; b; b = b->next)
                if (!b->section)
                    b->section = x->section;
        }
    }
}

static struct block *read_edge(struct ox *x, const OfNode *in)
{
    struct blocks b = { 0 };
    const OfNode *autos = x->autos;
    int body = x->body;
    if (!in || is(of_attr(in, "style:display"), "false"))
        return NULL;
    x->autos = of_find(x->styles, "office:document-styles/office:automatic-styles");
    x->body = 0;
    read_blocks(x, in, &b, NULL);
    x->body = body;
    x->autos = autos;
    return b.first;
}

/* The pages a master page describes; name NULL: the first one's. */
static struct section *master(struct ox *x, const char *name)
{
    static const struct { const char *head, *foot; int which; } edges[] = {
        { "style:header", "style:footer", DEFAULT }, { "style:header-left", "style:footer-left", EVEN },
        { "style:header-first", "style:footer-first", FIRST }, { "loext:header-first", "loext:footer-first", FIRST },
    };
    const OfNode *all = of_find(x->styles, "office:document-styles/office:master-styles"), *m = NULL, *l = NULL;
    for (const OfNode *e = of_child(all, "style:master-page"); e; e = of_next(e, "style:master-page"))
        if ((!name && !m) || (name && is(of_attr(e, "style:name"), name)) || (!name && is(of_attr(e, "style:name"), "Standard")))
            m = e;
    if (name && !m)
        return master(x, NULL);
    const char *own = m ? of_attr(m, "style:name") : "";
    for (struct master *k = x->masters; k; k = k->next)
        if (!strcmp(k->name, own ? own : ""))
            return k->section;
    struct section *s = doc_new(x->d, sizeof *s);
    struct master *k = doc_new(x->d, sizeof *k);
    *k = (struct master){ doc_str(x->d, own ? own : ""), s, x->masters };
    x->masters = k;
    *s = (struct section){ .w = 595.3, .h = 841.9, .top = 56.7, .bottom = 56.7, .left = 56.7, .right = 56.7 };
    const char *ln = of_attr(m, "style:page-layout-name");
    for (const OfNode *e = of_child(of_find(x->styles, "office:document-styles/office:automatic-styles"), "style:page-layout"); e;
         e = of_next(e, "style:page-layout"))
        if (is(of_attr(e, "style:name"), ln))
            l = e;
    const OfNode *p = of_child(l, "style:page-layout-properties");
    double edge[4] = { s->top, s->right, s->bottom, s->left };
    sides(p, "fo:margin", margins, edge);
    double w = length(of_attr(p, "fo:page-width"), 0), h = length(of_attr(p, "fo:page-height"), 0);
    if (w >= 36 && w <= 14400)
        s->w = w;
    if (h >= 36 && h <= 14400)
        s->h = h;
    s->left = edge[LEFT];
    s->right = edge[RIGHT];
    s->header_at = edge[TOP];
    s->footer_at = edge[BOTTOM];
    s->number_format = doc_str(x->d, format(of_attr(p, "style:num-format") ? of_attr(p, "style:num-format") : "1"));
    double room[2] = { 0, 0 };          /* the header's own space, the footer's */
    const OfNode *hf[] = { of_find(l, "style:header-style/style:header-footer-properties"),
                           of_find(l, "style:footer-style/style:header-footer-properties") };
    for (int i = 0; i < 2; i++) {
        const char *h = of_attr(hf[i], "svg:height"), *min = of_attr(hf[i], "fo:min-height");
        room[i] = length(h ? h : min, 0) + length(of_attr(hf[i], i ? "fo:margin-top" : "fo:margin-bottom"), 0);
    }
    for (size_t i = 0; i < sizeof edges / sizeof *edges; i++) {
        struct block *h = read_edge(x, of_child(m, edges[i].head)), *f = read_edge(x, of_child(m, edges[i].foot));
        if (h)
            s->head[edges[i].which] = h;
        if (f)
            s->foot[edges[i].which] = f;
        if ((h || f) && edges[i].which == FIRST)
            s->first_page = 1;
        if ((h || f) && edges[i].which == EVEN)
            s->even_pages = 1;
    }
    if (s->even_pages) {                /* what differs on one side only */
        if (!s->head[EVEN]) s->head[EVEN] = s->head[DEFAULT];
        if (!s->foot[EVEN]) s->foot[EVEN] = s->foot[DEFAULT];
    }
    if (s->first_page) {
        if (!s->head[FIRST]) s->head[FIRST] = s->head[DEFAULT];
        if (!s->foot[FIRST]) s->foot[FIRST] = s->foot[DEFAULT];
    }
    s->top = edge[TOP] + (s->head[DEFAULT] ? room[0] : 0);
    s->bottom = edge[BOTTOM] + (s->foot[DEFAULT] ? room[1] : 0);
    if (s->left + s->right > s->w - 18)
        s->left = s->right = s->w / 10;
    if (s->top + s->bottom > s->h - 18)
        s->top = s->bottom = s->h / 10;
    const char *next = of_attr(m, "style:next-style-name");
    if (next && !is(next, own))
        s->after = master(x, next);
    return s;
}

static char *trimmed(OfDoc *d, const OfNode *n)
{
    char *t = n ? of_text(n) : NULL, *k = t && *t ? doc_str(d, t) : NULL;
    free(t);
    return k;
}

int odt_read(OfDoc *d, char *why, size_t n)
{
    struct ox *x = calloc(1, sizeof *x);
    size_t size;
    char error[120] = "";
    uint8_t *data = of_zip_read(d->zip, "content.xml", &size);
    OfNode *content = data ? of_xml_parse(data, size, error, sizeof error) : NULL, *manifest;
    const OfNode *body = of_find(content, "office:document-content/office:body/office:text");
    free(data);
    if (!x || !body) {
        /* With a password, content.xml is there, but not XML. */
        manifest = of_xml_read(d->zip, "META-INF/manifest.xml");
        int secret = 0;
        for (const OfNode *e = of_find(manifest, "manifest:manifest/manifest:file-entry"); e; e = of_next(e, "manifest:file-entry"))
            secret |= of_child(e, "manifest:encryption-data") != NULL;
        of_xml_free(manifest);
        if (secret)
            snprintf(why, n, "locked with a password");
        else
            snprintf(why, n, "damaged: content.xml, %s", *error ? error : "missing");
        of_xml_free(content);
        free(x);
        return -1;
    }
    x->d = d;
    x->content = content;
    x->styles = of_xml_read(d->zip, "styles.xml");
    x->autos = of_find(content, "office:document-content/office:automatic-styles");
    x->c0 = (struct cprops){ .family = "Times New Roman", .size = 12, .color = 0xFF000000 };
    x->p0 = (struct pprops){ .line_factor = 1, .widow = 1 };
    for (const OfNode *s = of_find(x->styles, "office:document-styles/office:styles/style:default-style"); s; s = of_next(s, "style:default-style")) {
        const char *tab = of_attr(of_child(s, "style:paragraph-properties"), "style:tab-stop-distance");
        if (is(of_attr(s, "style:family"), "paragraph")) {
            struct cprops c = x->c0;
            read_text(x, of_child(s, "style:text-properties"), &c);
            d->lang = c.lang;
            if (tab && length(tab, 0) > 1)
                d->tab_every = length(tab, 0);
        }
    }
    x->body = 1;
    read_blocks(x, body, &d->body, NULL);
    if (!d->body.first) {
        doc_add_para(d, &d->body)->c = x->c0;
        d->body.first->section = master(x, NULL);
    }
    if (x->ends.first) {
        for (struct block *b = x->ends.first; b; b = b->next)
            b->section = d->body.last->section;
        d->body.last->next = x->ends.first;
        d->body.last = x->ends.last;
    }
    OfNode *meta = of_xml_read(d->zip, "meta.xml");
    const OfNode *m = of_find(meta, "office:document-meta/office:meta");
    d->title = trimmed(d, of_child(m, "dc:title"));
    d->author = trimmed(d, of_child(m, "dc:creator") ? of_child(m, "dc:creator") : of_child(m, "meta:initial-creator"));
    d->subject = trimmed(d, of_child(m, "dc:subject"));
    of_xml_free(meta);
    of_xml_free(content);
    of_xml_free(x->styles);
    free(x);
    return 0;
}
