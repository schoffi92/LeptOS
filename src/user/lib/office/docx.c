/*
 * docx.c - reading DOCX (ECMA-376, "WordprocessingML") into the model.
 *
 * Properties are applied in Word's order: the document's defaults, the
 * table's style, the paragraph's style (the ones it is based on first), the
 * list's level, the character style, and what the place itself says.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "model.h"

struct rel { const char *id, *type, *target; int external; struct rel *next; };
struct field { int show, kind; struct cprops c; char code[512]; const char *link; };    /* show: behind "separate" */
struct counter { const char *abstract; int n[9], begun[9]; struct counter *next; };
struct started { const char *num; int level; struct started *next; };

struct dx {
    OfDoc *d;
    const char *footnotes_at, *endnotes_at;     /* their parts' names */
    OfNode *styles, *numbering, *settings, *theme, *footnotes, *endnotes;
    struct rel *rels;                   /* of the part being read */
    struct cprops c0;
    struct pprops p0;
    struct counter *counters;
    struct started *started;
    struct field field[8];
    int nfield;
    const char *link;                   /* of a w:hyperlink */
    const char *note_label;             /* in a note: what footnoteRef shows */
    int nfoot, nend;
    struct blocks ends;                 /* the endnotes */
    const char *major, *minor;
    int hyphenate, even;
    struct block *section_from;         /* the last block before the section now read */
    struct section *sections;           /* the last one read */
    int depth;
    struct blocks *boxes;               /* text boxes met in this paragraph */
};

/* ---- Values ----------------------------------------------------------------------- */

static int on(const OfNode *n)          /* <w:b/>: yes, unless it says no */
{
    const char *v = of_attr(n, "w:val");
    return !v || (strcmp(v, "0") && strcmp(v, "false") && strcmp(v, "off") && strcmp(v, "none"));
}

static double raw_length(const char *s, double unit)
{
    char *end;
    if (!s)
        return 0;
    double v = strtod(s, &end);
    if (!strncmp(end, "pt", 2)) return v;
    if (!strncmp(end, "cm", 2)) return v * 72 / 2.54;
    if (!strncmp(end, "mm", 2)) return v * 72 / 25.4;
    if (!strncmp(end, "in", 2)) return v * 72;
    if (!strncmp(end, "px", 2)) return v * 0.75;
    return v * unit;
}
/* A length: a number of `unit` points, or with its own unit ("2.5cm"). */
static double length(const char *s, double unit) { return doc_sane(raw_length(s, unit)); }
static double twips(const OfNode *n, const char *attr) { return length(of_attr(n, attr), 0.05); }

static uint32_t color(const char *s, uint32_t automatic)
{
    static const struct { const char *name; uint32_t rgb; } names[] = {
        { "black", 0x000000 }, { "blue", 0x0000FF }, { "cyan", 0x00FFFF }, { "green", 0x00FF00 }, { "magenta", 0xFF00FF },
        { "red", 0xFF0000 }, { "yellow", 0xFFFF00 }, { "white", 0xFFFFFF }, { "darkBlue", 0x000080 },
        { "darkCyan", 0x008080 }, { "darkGreen", 0x008000 }, { "darkMagenta", 0x800080 }, { "darkRed", 0x800000 },
        { "darkYellow", 0x808000 }, { "darkGray", 0x808080 }, { "lightGray", 0xC0C0C0 },
    };
    for (size_t i = 0; s && i < sizeof names / sizeof *names; i++)
        if (!strcmp(s, names[i].name))
            return 0xFF000000 | names[i].rgb;
    char *end;
    unsigned long v = s ? strtoul(s, &end, 16) : 0;
    return s && end == s + 6 ? 0xFF000000 | (uint32_t)v : automatic;
}

/* A shading's colour; 0: none. */
static uint32_t shading(const OfNode *shd)
{
    uint32_t fill = color(of_attr(shd, "w:fill"), 0);
    const char *v = of_attr(shd, "w:val");
    int pct = v && !strncmp(v, "pct", 3) ? atoi(v + 3) : v && !strcmp(v, "solid") ? 100 : 0;
    if (pct <= 0)
        return fill;
    uint32_t c = color(of_attr(shd, "w:color"), 0xFF000000), out = 0xFF000000;
    if (!fill)
        fill = 0xFFFFFFFF;
    for (int s = 0; s < 24; s += 8)
        out |= ((c >> s & 255) * (uint32_t)pct + (fill >> s & 255) * (uint32_t)(100 - pct)) / 100 << s;
    return out;
}

static void border(const OfNode *n, struct border *b)
{
    const char *v = of_attr(n, "w:val");
    if (!n)
        return;
    if (!v || !strcmp(v, "nil") || !strcmp(v, "none")) {
        b->width = 0;
        return;
    }
    b->width = fmax(length(of_attr(n, "w:sz"), 0.125), 0.25);
    b->color = color(of_attr(n, "w:color"), 0xFF000000);
    b->style = !strcmp(v, "double") ? LINE_DOUBLE : !strcmp(v, "dotted") ? LINE_DOTTED : strstr(v, "ash") ? LINE_DASHED : LINE_SINGLE;
}

static const char *side(const OfNode *n, const char *a, const char *b)
{
    const char *v = of_attr(n, a);
    return v ? v : of_attr(n, b);
}

/* ---- Character and paragraph properties ------------------------------------------------ */

static void read_rpr(struct dx *x, const OfNode *r, struct cprops *c)
{
    const char *moved = NULL;
    for (const OfNode *n = r ? r->child : NULL; n; n = n->next) {
        const char *name = n->name && !strncmp(n->name, "w:", 2) ? n->name + 2 : "", *v = of_attr(n, "w:val");
        if (!strcmp(name, "rFonts")) {
            const char *t = side(n, "w:asciiTheme", "w:hAnsiTheme"), *f = side(n, "w:ascii", "w:hAnsi");
            if (t && (!strncmp(t, "major", 5) ? x->major : x->minor))
                c->family = !strncmp(t, "major", 5) ? x->major : x->minor;
            else if (f)
                c->family = doc_str(x->d, f);
        } else if (!strcmp(name, "sz")) {
            c->size = doc_font_size(length(v, 0.5), c->size);
        } else if (!strcmp(name, "b")) {
            c->bold = on(n);
        } else if (!strcmp(name, "i")) {
            c->italic = on(n);
        } else if (!strcmp(name, "u")) {
            c->underline = v && on(n);
        } else if (!strcmp(name, "strike") || !strcmp(name, "dstrike")) {
            c->strike = on(n);
        } else if (!strcmp(name, "caps")) {
            c->caps = on(n) ? CAPS_ALL : 0;
        } else if (!strcmp(name, "smallCaps")) {
            c->caps = on(n) ? CAPS_SMALL : 0;
        } else if (!strcmp(name, "vanish")) {
            c->hidden = on(n);
        } else if (!strcmp(name, "color")) {
            c->color = color(v, 0xFF000000);
        } else if (!strcmp(name, "highlight")) {
            c->background = v && strcmp(v, "none") ? color(v, 0) : 0;
        } else if (!strcmp(name, "shd")) {
            c->background = shading(n);
        } else if (!strcmp(name, "spacing")) {
            c->spacing = twips(n, "w:val");
        } else if (!strcmp(name, "position")) {
            moved = v;                  /* (the size may come after it) */
        } else if (!strcmp(name, "vertAlign")) {
            c->vert = v && (!strcmp(v, "superscript") || !strcmp(v, "subscript"));
            c->rise = !c->vert ? 0 : !strcmp(v, "superscript") ? 0.33 : -0.14;
        } else if (!strcmp(name, "lang")) {
            if (v)
                c->lang = doc_str(x->d, v);
        }
    }
    if (moved && c->size > 0)
        c->rise = length(moved, 0.5) / c->size;
}

static int by_place(const void *a, const void *b)
{
    double d = ((const TlTab *)a)->at - ((const TlTab *)b)->at;
    return d < 0 ? -1 : d > 0;
}

static void read_tabs(const OfNode *tabs, struct pprops *p)
{
    for (const OfNode *t = of_child(tabs, "w:tab"); t; t = of_next(t, "w:tab")) {
        const char *v = of_attr(t, "w:val"), *lead = of_attr(t, "w:leader");
        double at = twips(t, "w:pos");
        int i = 0;
        while (i < p->ntabs && fabs(p->tabs[i].at - at) > 0.5)
            i++;
        if (v && !strcmp(v, "clear")) {
            if (i < p->ntabs)
                p->tabs[i] = p->tabs[--p->ntabs];
            continue;
        }
        if (i == TABS || (v && !strcmp(v, "bar")))
            continue;
        p->tabs[i] = (TlTab){ at, !v ? TL_TAB_LEFT : !strcmp(v, "right") || !strcmp(v, "end") ? TL_TAB_RIGHT
                                  : !strcmp(v, "center") ? TL_TAB_CENTER : !strcmp(v, "decimal") ? TL_TAB_DECIMAL : TL_TAB_LEFT,
                              !lead ? 0 : !strcmp(lead, "dot") ? '.' : !strcmp(lead, "hyphen") ? '-'
                                  : !strcmp(lead, "underscore") || !strcmp(lead, "heavy") ? '_' : !strcmp(lead, "middleDot") ? 0xB7 : 0 };
        if (i == p->ntabs)
            p->ntabs++;
    }
    qsort(p->tabs, (size_t)p->ntabs, sizeof *p->tabs, by_place);
}

static int num_id(struct dx *x, const char *id)         /* its place in numbering.xml, from 1 */
{
    int i = 1;
    for (const OfNode *n = of_find(x->numbering, "w:numbering/w:num"); n && id; n = of_next(n, "w:num"), i++)
        if (of_attr(n, "w:numId") && !strcmp(of_attr(n, "w:numId"), id))
            return i;
    return 0;
}

static void read_ppr(struct dx *x, const OfNode *pp, struct pprops *p)
{
    const char *v, *w;
    for (const OfNode *n = pp ? pp->child : NULL; n; n = n->next) {
        const char *name = n->name && !strncmp(n->name, "w:", 2) ? n->name + 2 : "";
        v = of_attr(n, "w:val");
        if (!strcmp(name, "jc")) {
            p->align = !v ? TL_LEFT : !strcmp(v, "center") ? TL_CENTER : !strcmp(v, "right") || !strcmp(v, "end") ? TL_RIGHT
                     : !strcmp(v, "both") || !strcmp(v, "distribute") ? TL_JUSTIFY : TL_LEFT;
        } else if (!strcmp(name, "ind")) {
            if ((w = side(n, "w:start", "w:left")) != NULL)
                p->left = length(w, 0.05);
            if ((w = side(n, "w:end", "w:right")) != NULL)
                p->right = length(w, 0.05);
            if ((w = of_attr(n, "w:hanging")) != NULL)
                p->first = -length(w, 0.05);
            else if ((w = of_attr(n, "w:firstLine")) != NULL)
                p->first = length(w, 0.05);
        } else if (!strcmp(name, "spacing")) {
            if ((w = of_attr(n, "w:before")) != NULL)
                p->before = length(w, 0.05);
            if ((w = of_attr(n, "w:after")) != NULL)
                p->after = length(w, 0.05);
            if ((w = of_attr(n, "w:beforeAutospacing")) != NULL && atoi(w))
                p->before = 14;
            if ((w = of_attr(n, "w:afterAutospacing")) != NULL && atoi(w))
                p->after = 14;
            if ((w = of_attr(n, "w:line")) != NULL) {
                const char *rule = of_attr(n, "w:lineRule");
                p->line_exact = rule && !strcmp(rule, "exact");
                p->line_height = rule && strcmp(rule, "auto") ? length(w, 0.05) : 0;
                p->line_factor = p->line_height > 0 ? 1 : fmin(fmax(doc_sane(atof(w)) / 240, 0.06), 100);
            }
        } else if (!strcmp(name, "tabs")) {
            read_tabs(n, p);
        } else if (!strcmp(name, "keepNext")) {
            p->keep_next = on(n);
        } else if (!strcmp(name, "keepLines")) {
            p->keep_lines = on(n);
        } else if (!strcmp(name, "widowControl")) {
            p->widow = on(n);
        } else if (!strcmp(name, "pageBreakBefore")) {
            p->page_break = on(n);
        } else if (!strcmp(name, "contextualSpacing")) {
            p->contextual = on(n);
        } else if (!strcmp(name, "shd")) {
            p->background = shading(n);
        } else if (!strcmp(name, "outlineLvl")) {
            p->outline = v && atoi(v) < 9 ? atoi(v) + 1 : 0;
        } else if (!strcmp(name, "pBdr")) {
            static const char *const sides[] = { "w:top", "w:right", "w:bottom", "w:left" };
            for (int i = 0; i < 4; i++) {
                const OfNode *b = of_child(n, sides[i]);
                border(b, &p->border[i]);
                if (of_attr(b, "w:space"))
                    p->border_gap = length(of_attr(b, "w:space"), 1);
            }
        } else if (!strcmp(name, "numPr")) {
            const OfNode *id = of_child(n, "w:numId"), *lvl = of_child(n, "w:ilvl");
            if (id)
                p->list = num_id(x, of_attr(id, "w:val"));
            if (lvl && of_attr(lvl, "w:val"))
                p->level = atoi(of_attr(lvl, "w:val"));
            if (p->level < 0 || p->level > 8)
                p->level = 0;
        }
    }
}

/* ---- Styles -------------------------------------------------------------------------------- */

static const OfNode *style(struct dx *x, const char *type, const char *id)      /* id NULL: the default one */
{
    for (const OfNode *s = of_find(x->styles, "w:styles/w:style"); s; s = of_next(s, "w:style")) {
        const char *t = of_attr(s, "w:type"), *i = of_attr(s, "w:styleId"), *def = of_attr(s, "w:default");
        if (t && strcmp(t, type))
            continue;
        if (id ? i && !strcmp(i, id) : def && (*def == '1' || *def == 't'))
            return s;
    }
    return NULL;
}

/* The style and those it is based on, the farthest first. */
static int chain(struct dx *x, const char *type, const char *id, const OfNode *out[16])
{
    int n = 0;
    const OfNode *s = style(x, type, id);
    if (!s && id && strcmp(type, "character"))
        s = style(x, type, NULL);
    for (; s && n < 16; n++) {
        const OfNode *base = of_child(s, "w:basedOn");
        out[n] = s;
        s = base && of_attr(base, "w:val") ? style(x, type, of_attr(base, "w:val")) : NULL;
    }
    for (int i = 0; i < n / 2; i++) {
        const OfNode *t = out[i];
        out[i] = out[n - 1 - i];
        out[n - 1 - i] = t;
    }
    return n;
}

/* What a table's style adds to the paragraphs of a cell. */
struct tstyle { const OfNode *part[24]; int n; };

/* ---- Lists ------------------------------------------------------------------------------------ */

static const OfNode *find_id(const OfNode *first, const char *name, const char *attr, const char *id)
{
    for (const OfNode *n = first; n; n = of_next(n, name))
        if (id && of_attr(n, attr) && !strcmp(of_attr(n, attr), id))
            return n;
    return NULL;
}

static const OfNode *abstract_of(struct dx *x, const OfNode *num)
{
    const OfNode *root = of_child(x->numbering, "w:numbering"), *a = NULL;
    for (int hop = 0; hop < 4 && num; hop++) {
        const char *id = of_attr(of_child(num, "w:abstractNumId"), "w:val");
        a = find_id(of_child(root, "w:abstractNum"), "w:abstractNum", "w:abstractNumId", id);
        const OfNode *link = of_child(a, "w:numStyleLink");
        if (!link)
            break;                      /* or: as that list style's */
        const OfNode *s = style(x, "numbering", of_attr(link, "w:val"));
        num = find_id(of_child(root, "w:num"), "w:num", "w:numId", of_attr(of_find(s, "w:pPr/w:numPr/w:numId"), "w:val"));
    }
    return a;
}

static const OfNode *level_of(struct dx *x, int list, int level, const OfNode **num, const OfNode **abstract)
{
    char l[4];
    const OfNode *n = of_find(x->numbering, "w:numbering/w:num");
    for (int i = 1; i < list && n; i++)
        n = of_next(n, "w:num");
    *num = n;
    *abstract = abstract_of(x, n);
    snprintf(l, sizeof l, "%d", level);
    const OfNode *over = find_id(of_child(n, "w:lvlOverride"), "w:lvlOverride", "w:ilvl", l);
    const OfNode *own = of_child(over, "w:lvl");
    return own ? own : find_id(of_child(*abstract, "w:lvl"), "w:lvl", "w:ilvl", l);
}

static int start_of(const OfNode *lvl)
{
    const char *v = of_attr(of_child(lvl, "w:start"), "w:val");
    return v ? atoi(v) : 1;
}

/* The next number of the list, and the paragraph's label. */
static void number(struct dx *x, struct para *p, const struct cprops *mark)
{
    const OfNode *num, *abs, *lvl = level_of(x, p->p.list, p->p.level, &num, &abs);
    const char *aid = of_attr(abs, "w:abstractNumId"), *nid = of_attr(num, "w:numId");
    int level = p->p.level;
    if (!lvl || !aid || !nid)
        return;
    struct counter *k = x->counters;
    while (k && strcmp(k->abstract, aid))
        k = k->next;
    if (!k) {
        k = doc_new(x->d, sizeof *k);
        k->abstract = aid;
        k->next = x->counters;
        x->counters = k;
    }
    /* A list with its own start begins there the first time it is met. */
    char l[4];
    snprintf(l, sizeof l, "%d", level);
    const OfNode *over = of_child(find_id(of_child(num, "w:lvlOverride"), "w:lvlOverride", "w:ilvl", l), "w:startOverride");
    if (over) {
        struct started *s = x->started;
        while (s && (strcmp(s->num, nid) || s->level != level))
            s = s->next;
        if (!s) {
            s = doc_new(x->d, sizeof *s);
            *s = (struct started){ nid, level, x->started };
            x->started = s;
            k->n[level] = atoi(of_attr(over, "w:val") ? of_attr(over, "w:val") : "1") - 1;
            k->begun[level] = 1;
        }
    }
    if (!k->begun[level]) {
        k->n[level] = start_of(lvl) - 1;
        k->begun[level] = 1;
    }
    k->n[level]++;
    for (int i = level + 1; i < 9; i++)
        k->begun[i] = 0;

    const char *t = of_attr(of_child(lvl, "w:lvlText"), "w:val"), *suff = of_attr(of_child(lvl, "w:suff"), "w:val");
    const char *fmt = of_attr(of_child(lvl, "w:numFmt"), "w:val");
    int legal = of_child(lvl, "w:isLgl") != NULL, bullet = fmt && !strcmp(fmt, "bullet");
    struct cprops c = *mark;
    c.underline = 0;
    read_rpr(x, of_child(lvl, "w:rPr"), &c);
    OfOut o = { 0 };
    for (; t && *t; ) {
        if (*t == '%' && t[1] >= '1' && t[1] <= '9') {
            int i = t[1] - '1';
            const OfNode *n2, *a2, *of = i == level ? lvl : level_of(x, p->p.list, i, &n2, &a2);
            char s[32];
            if (!k->begun[i]) {
                k->n[i] = start_of(of);
                k->begun[i] = 1;
            }
            const char *f = of_attr(of_child(of, "w:numFmt"), "w:val");
            doc_number(k->n[i], legal && f && strcmp(f, "decimalZero") ? "decimal" : f, s, sizeof s);
            of_put(&o, s);
            t += 2;
        } else {
            uint32_t ch;
            int n = (unsigned char)*t < 0x80 ? 1 : (unsigned char)*t < 0xE0 ? 2 : (unsigned char)*t < 0xF0 ? 3 : 4;
            char s[8] = { 0 };
            strncpy(s, t, (size_t)n);
            ch = n == 1 ? (uint32_t)*t : n == 3 && s[1] && s[2] ? ((uint32_t)s[0] & 15) << 12 | ((uint32_t)s[1] & 63) << 6 | ((uint32_t)s[2] & 63) : 0;
            if (bullet && ch && doc_symbol(ch, c.family) != ch)
                doc_encode(doc_symbol(ch, c.family), s);
            of_put(&o, s);
            t += strnlen(t, (size_t)n);
        }
    }
    if (bullet && c.family && (!strncasecmp(c.family, "symbol", 6) || !strncasecmp(c.family, "wingdings", 9)))
        c.family = NULL;
    if (o.p && *o.p)
        p->label = doc_str(x->d, o.p);
    p->label_c = c;
    p->label_tab = !suff || !strcmp(suff, "tab") ? 1 : !strcmp(suff, "nothing") ? -1 : 0;
    free(o.p);
}

/* ---- Relationships ------------------------------------------------------------------------------- */

/* The part `target` names, seen from the part `from`. */
static const char *resolve(OfDoc *d, const char *from, const char *target)
{
    char path[600];
    const char *slash = strrchr(from, '/');
    int base = slash ? (int)(slash - from) : 0;
    if (*target == '/')
        return doc_str(d, target + 1);
    while (!strncmp(target, "../", 3)) {
        target += 3;
        while (base > 0 && from[--base] != '/')
            ;
    }
    if (!strncmp(target, "./", 2))
        target += 2;
    snprintf(path, sizeof path, "%.*s%s%s", base, from, base ? "/" : "", target);
    return doc_str(d, path);
}

static struct rel *read_rels(OfDoc *d, const char *part)
{
    char path[600];
    const char *slash = strrchr(part, '/');
    int base = slash ? (int)(slash - part) + 1 : 0;
    struct rel *all = NULL;
    snprintf(path, sizeof path, "%.*s_rels/%s.rels", base, part, part + base);
    OfNode *t = of_xml_read(d->zip, path);
    for (const OfNode *r = of_find(t, "rel:Relationships/rel:Relationship"); r; r = of_next(r, "rel:Relationship")) {
        const char *id = of_attr(r, "Id"), *to = of_attr(r, "Target"), *mode = of_attr(r, "TargetMode");
        if (!id || !to)
            continue;
        struct rel *e = doc_new(d, sizeof *e);
        e->id = doc_str(d, id);
        e->type = doc_str(d, of_attr(r, "Type"));
        e->external = mode && !strcmp(mode, "External");
        e->target = e->external ? doc_str(d, to) : resolve(d, part, to);
        e->next = all;
        all = e;
    }
    of_xml_free(t);
    return all;
}

static const struct rel *rel(struct dx *x, const char *id)
{
    const struct rel *r = x->rels;
    while (r && (!id || strcmp(r->id, id)))
        r = r->next;
    return r;
}

/* The document's styles, notes...: their part is the relation's of that
   type. Word itself always says "styles.xml", Word in a browser does not. */
static const char *part_named(struct dx *x, const char *from, const char *type, const char *usual)
{
    size_t k = strlen(type);
    for (const struct rel *r = x->rels; r; r = r->next) {
        size_t n = r->type ? strlen(r->type) : 0;
        if (n > k && !strcmp(r->type + n - k, type) && r->type[n - k - 1] == '/' && !r->external)
            return r->target;
    }
    return resolve(x->d, from, usual);
}

/* ---- Text ------------------------------------------------------------------------------------------- */

static void read_blocks(struct dx *x, const OfNode *in, struct blocks *to, const struct tstyle *ts, int body);

static const char *link_now(struct dx *x)
{
    for (int i = x->nfield - 1; i >= 0; i--)
        if (x->field[i].show && x->field[i].link)
            return x->field[i].link;
    return x->link;
}

/* A field's result is being read that we make ourselves, or its code. */
static int silent(struct dx *x)
{
    for (int i = 0; i < x->nfield; i++)
        if (!x->field[i].show || x->field[i].kind)
            return 1;
    return 0;
}

static void field_code(struct dx *x, struct field *f)
{
    char word[32] = "", arg[400] = "";
    int local = strstr(f->code, "\\l ") != NULL;
    sscanf(f->code, " %31s", word);
    if (!strcasecmp(word, "PAGE"))
        f->kind = R_PAGE;
    else if (!strcasecmp(word, "NUMPAGES") || !strcasecmp(word, "SECTIONPAGES"))
        f->kind = R_PAGES;
    else if (!strcasecmp(word, "HYPERLINK")) {
        const char *q = strchr(f->code, '"');
        if (q && sscanf(q + 1, "%398[^\"]", arg + 1) == 1) {
            const char *before = strstr(f->code, "\\l");
            *arg = '#';
            f->link = doc_str(x->d, local && before && before < q ? arg : arg + 1);
        }
    }
}

static void field_char(struct dx *x, struct para *p, const char *type, const struct cprops *c)
{
    if (type && !strcmp(type, "begin")) {
        if (x->nfield < 8)
            x->field[x->nfield] = (struct field){ .c = *c };
        x->nfield += x->nfield < 8;
    } else if (x->nfield && type) {
        struct field *f = &x->field[x->nfield - 1];
        if (!f->show)
            field_code(x, f);
        if (!f->show && f->kind) {
            struct field *all = x->field;
            int outer = x->nfield - 1, hush = 0;
            for (int i = 0; i < outer; i++)
                hush |= !all[i].show || all[i].kind;
            if (!hush)
                doc_add_run(x->d, p, f->kind, c);
        }
        f->show = 1;
        if (!strcmp(type, "end"))
            x->nfield--;
    }
}

static struct picture *new_picture(struct dx *x, struct para *p, const struct cprops *c, const char *embed, double w, double h)
{
    const struct rel *r = rel(x, embed);
    struct run *n = doc_add_run(x->d, p, R_IMAGE, c);
    n->link = link_now(x);
    n->picture = doc_new(x->d, sizeof *n->picture);
    n->picture->file = r && !r->external ? r->target : NULL;
    n->picture->w = w;
    n->picture->h = h;
    n->picture->x = n->picture->y = NAN;
    return n->picture;
}

static const OfNode *deep(const OfNode *n, const char *name)    /* the first so named, however deep */
{
    for (const OfNode *c = n ? n->child : NULL; c; c = c->next) {
        if (of_is(c, name))
            return c;
        const OfNode *f = deep(c, name);
        if (f)
            return f;
    }
    return NULL;
}

/* The text boxes in a drawing: a group has several. */
static void text_box(struct dx *x, const OfNode *in)
{
    for (const OfNode *t = in->child; t && x->boxes && x->depth < 6; t = t->next) {
        if (of_is(t, "w:txbxContent")) {
            x->depth++;
            read_blocks(x, t, x->boxes, NULL, 0);
            x->depth--;
        } else if (!of_is(t, "mc:Fallback")) {      /* (the same once more, for old programs) */
            text_box(x, t);
        }
    }
}

static void read_drawing(struct dx *x, const OfNode *dr, struct para *p, const struct cprops *c)
{
    const OfNode *in = of_child(dr, "wp:inline"), *an = of_child(dr, "wp:anchor"), *at = in ? in : an, *n;
    const OfNode *ext = of_child(at, "wp:extent"), *blip = deep(at, "a:blip"), *crop = deep(at, "a:srcRect");
    static const char *const cut[] = { "t", "r", "b", "l" };
    if (!at)
        return;
    if (deep(at, "w:txbxContent")) {
        text_box(x, at);
        if (!blip)
            return;
    }
    if (!blip && !deep(at, "c:chart"))
        return;                         /* a line, an empty shape */
    struct picture *pic = new_picture(x, p, c, of_attr(blip, "r:embed"), length(of_attr(ext, "cx"), 1 / 12700.0),
                                      length(of_attr(ext, "cy"), 1 / 12700.0));
    for (int i = 0; i < 4 && crop; i++)
        if (of_attr(crop, cut[i]))
            pic->crop[i] = doc_sane(atof(of_attr(crop, cut[i])) / 100000);
    if (!an)
        return;
    const OfNode *ph = of_child(an, "wp:positionH"), *pv = of_child(an, "wp:positionV");
    const char *behind = of_attr(an, "behindDoc"), *rh = of_attr(ph, "relativeFrom"), *rv = of_attr(pv, "relativeFrom");
    char *align = of_text(of_child(ph, "wp:align"));
    pic->behind = behind && (*behind == '1' || *behind == 't');
    pic->gap = fmax(length(of_attr(an, "distL"), 1 / 12700.0), length(of_attr(an, "distR"), 1 / 12700.0));
    pic->x_page = rh && !strcmp(rh, "page") ? 1 : 2;
    pic->y_page = rv && !strcmp(rv, "page") ? 1 : rv && !strcmp(rv, "margin") ? 2 : 0;
    if ((n = of_child(ph, "wp:posOffset")) != NULL && n->child)
        pic->x = length(n->child->text, 1 / 12700.0);
    if ((n = of_child(pv, "wp:posOffset")) != NULL && n->child)
        pic->y = length(n->child->text, 1 / 12700.0);
    if (of_child(an, "wp:wrapNone")) {
        pic->place = PLACE_FREE;
    } else if (of_child(an, "wp:wrapTopAndBottom")) {
        pic->place = PLACE_BLOCK;
    } else if (align && *align) {
        pic->place = !strcmp(align, "right") || !strcmp(align, "outside") ? PLACE_RIGHT
                   : !strcmp(align, "center") ? PLACE_BLOCK : PLACE_LEFT;
    } else {
        pic->place = PLACE_LEFT;        /* the layout looks which side has the room */
    }
    if (align && !strcmp(align, "center"))
        pic->x_page |= 4;
    else if (align && (!strcmp(align, "right") || !strcmp(align, "outside")))
        pic->x_page |= 8;
    free(align);
    align = of_text(of_child(pv, "wp:align"));
    if (align && *align) {
        pic->y = 0;
        pic->y_page = (pic->y_page ? pic->y_page : 2) | (!strcmp(align, "center") ? 4 : !strcmp(align, "bottom") ? 8 : 0);
    }
    free(align);
}

/* Pictures of old files (VML). */
static void read_vml(struct dx *x, const OfNode *n, struct para *p, const struct cprops *c)
{
    const OfNode *data = deep(n, "v:imagedata");
    if (deep(n, "w:txbxContent"))
        text_box(x, n);
    if (!data)
        return;
    const char *css = of_attr(data->parent, "style"), *w = css ? strstr(css, "width:") : NULL, *h = css ? strstr(css, "height:") : NULL;
    new_picture(x, p, c, of_attr(data, "r:id"), w ? length(w + 6, 1) : 0, h ? length(h + 7, 1) : 0);
}

static void read_note(struct dx *x, const OfNode *ref, struct para *p, const struct cprops *c, int end)
{
    const OfNode *root = end ? of_child(x->endnotes, "w:endnotes") : of_child(x->footnotes, "w:footnotes");
    const char *name = end ? "w:endnote" : "w:footnote";
    const OfNode *n = find_id(of_child(root, name), name, "w:id", of_attr(ref, "w:id"));
    char label[32];
    if (!n || x->note_label)
        return;
    doc_number(end ? ++x->nend : ++x->nfoot, end ? "lowerRoman" : "decimal", label, sizeof label);
    x->note_label = doc_str(x->d, label);
    struct blocks here = { 0 }, *boxes = x->boxes;
    struct rel *rels = x->rels;
    struct field f[8];
    int nf = x->nfield;
    const char *link = x->link;
    memcpy(f, x->field, sizeof f);
    x->nfield = 0;
    x->link = NULL;
    x->rels = read_rels(x->d, end ? x->endnotes_at : x->footnotes_at);
    read_blocks(x, n, end ? &x->ends : &here, NULL, 0);
    x->rels = rels;
    x->boxes = boxes;
    x->nfield = nf;
    x->link = link;
    memcpy(x->field, f, sizeof f);
    struct cprops up = *c;
    if (!up.vert) {
        up.vert = 1;
        up.rise = 0.33;
    }
    struct run *r = doc_add_run(x->d, p, end ? R_TEXT : R_NOTE, &up);
    r->text = x->note_label;
    if (!end) {
        r->note = doc_new(x->d, sizeof *r->note);
        r->note->blocks = here.first;
        r->note->label = x->note_label;
    }
    x->note_label = NULL;
}

static void read_run(struct dx *x, const OfNode *r, struct para *p, const struct cprops *base)
{
    struct cprops c = *base;
    const OfNode *rp = of_child(r, "w:rPr"), *rs = of_child(rp, "w:rStyle");
    const OfNode *st[16];
    int n = rs ? chain(x, "character", of_attr(rs, "w:val"), st) : 0;
    char s[8];
    for (int i = 0; i < n; i++)
        read_rpr(x, of_child(st[i], "w:rPr"), &c);
    read_rpr(x, rp, &c);
    for (const OfNode *e = r->child; e && !x->d->failed; e = e->next) {
        const char *name = e->name ? e->name : "", *v;
        if (!strcmp(name, "w:fldChar")) {
            field_char(x, p, of_attr(e, "w:fldCharType"), &c);
            continue;
        }
        if (!strcmp(name, "w:instrText")) {
            char *t = of_text(e);
            if (x->nfield && !x->field[x->nfield - 1].show && t)
                strncat(x->field[x->nfield - 1].code, t, sizeof x->field[0].code - 1 - strlen(x->field[x->nfield - 1].code));
            free(t);
            continue;
        }
        if (silent(x))
            continue;
        if (!strcmp(name, "w:t")) {
            char *t = of_text(e);
            /* Characters of the old symbol fonts have places of their own. */
            if (t && c.family && (!strncasecmp(c.family, "symbol", 6) || !strncasecmp(c.family, "wingdings", 9))) {
                struct cprops plain = c;
                plain.family = NULL;
                for (const char *q = t; *q; ) {
                    int k = (unsigned char)*q < 0x80 ? 1 : (unsigned char)*q < 0xE0 ? 2 : (unsigned char)*q < 0xF0 ? 3 : 4;
                    uint32_t ch = k == 1 ? (uint32_t)*q : k == 2 ? ((uint32_t)*q & 31) << 6 | ((uint32_t)q[1] & 63)
                                : k == 3 && q[1] ? ((uint32_t)*q & 15) << 12 | ((uint32_t)q[1] & 63) << 6 | ((uint32_t)q[2] & 63) : 0xFFFD;
                    doc_encode(doc_symbol(ch, c.family), s);
                    doc_add_text(x->d, p, &plain, link_now(x), s);
                    q += strnlen(q, (size_t)k);
                }
            } else if (t) {
                doc_add_text(x->d, p, &c, link_now(x), t);
            }
            free(t);
        } else if (!strcmp(name, "w:tab") || !strcmp(name, "w:ptab")) {
            doc_add_text(x->d, p, &c, link_now(x), "\t");
        } else if (!strcmp(name, "w:br")) {
            v = of_attr(e, "w:type");
            if (v && !strcmp(v, "page"))
                doc_add_run(x->d, p, R_BREAK, &c);
            else
                doc_add_text(x->d, p, &c, NULL, "\n");
        } else if (!strcmp(name, "w:cr")) {
            doc_add_text(x->d, p, &c, NULL, "\n");
        } else if (!strcmp(name, "w:noBreakHyphen")) {
            doc_add_text(x->d, p, &c, link_now(x), "\xE2\x80\x91");
        } else if (!strcmp(name, "w:softHyphen")) {
            doc_add_text(x->d, p, &c, link_now(x), "\xC2\xAD");
        } else if (!strcmp(name, "w:sym")) {
            v = of_attr(e, "w:char");
            const char *f = of_attr(e, "w:font");
            struct cprops plain = c;
            plain.family = NULL;
            doc_encode(doc_symbol(v ? (uint32_t)strtoul(v, NULL, 16) : 0xFFFD, f), s);
            doc_add_text(x->d, p, &plain, link_now(x), s);
        } else if (!strcmp(name, "w:drawing")) {
            read_drawing(x, e, p, &c);
        } else if (!strcmp(name, "w:pict") || !strcmp(name, "w:object")) {
            read_vml(x, e, p, &c);
        } else if (!strcmp(name, "mc:AlternateContent")) {
            const OfNode *a = deep(of_child(e, "mc:Choice"), "w:drawing"), *b = deep(of_child(e, "mc:Fallback"), "w:pict");
            if (a)
                read_drawing(x, a, p, &c);
            else if (b)
                read_vml(x, b, p, &c);
        } else if (!strcmp(name, "w:footnoteReference")) {
            read_note(x, e, p, &c, 0);
        } else if (!strcmp(name, "w:endnoteReference")) {
            read_note(x, e, p, &c, 1);
        } else if ((!strcmp(name, "w:footnoteRef") || !strcmp(name, "w:endnoteRef")) && x->note_label) {
            doc_add_text(x->d, p, &c, NULL, x->note_label);
        }
    }
}

static void read_inline(struct dx *x, const OfNode *in, struct para *p, const struct cprops *c)
{
    for (const OfNode *e = in->child; e && !x->d->failed; e = e->next) {
        const char *name = e->name ? e->name : "";
        if (!strcmp(name, "w:r")) {
            read_run(x, e, p, c);
        } else if (!strcmp(name, "w:hyperlink")) {
            const struct rel *r = rel(x, of_attr(e, "r:id"));
            const char *a = of_attr(e, "w:anchor"), *old = x->link;
            char s[300];
            snprintf(s, sizeof s, "%s%s%s", r ? r->target : "", a ? "#" : "", a ? a : "");
            x->link = *s ? doc_str(x->d, s) : NULL;
            read_inline(x, e, p, c);
            x->link = old;
        } else if (!strcmp(name, "w:fldSimple")) {
            struct field f = { .c = *c };
            snprintf(f.code, sizeof f.code, "%s", of_attr(e, "w:instr") ? of_attr(e, "w:instr") : "");
            field_code(x, &f);
            if (f.kind && !silent(x))
                doc_add_run(x->d, p, f.kind, c);
            else if (!f.kind)
                read_inline(x, e, p, c);
        } else if (!strcmp(name, "w:bookmarkStart")) {
            const char *a = of_attr(e, "w:name");
            if (a)
                doc_add_run(x->d, p, R_ANCHOR, c)->text = doc_str(x->d, a);
        } else if (!strcmp(name, "w:sdt")) {
            const OfNode *k = of_child(e, "w:sdtContent");
            if (k)
                read_inline(x, k, p, c);
        } else if (!strcmp(name, "w:ins") || !strcmp(name, "w:smartTag") || !strcmp(name, "w:customXml") || !strcmp(name, "w:moveTo")) {
            read_inline(x, e, p, c);
        } else if (!strcmp(name, "m:oMath") || !strcmp(name, "m:oMathPara")) {
            char *t = of_text(e);       /* a formula: its characters, in one line */
            struct cprops i = *c;
            i.italic = 1;
            if (t)
                doc_add_text(x->d, p, &i, NULL, t);
            free(t);
        }
    }
}

static struct section *read_section(struct dx *x, const OfNode *s);

static void end_section(struct dx *x, const OfNode *s, struct blocks *to)
{
    struct section *n = read_section(x, s);
    for (struct block *b = x->section_from ? x->section_from->next : to->first; b; b = b->next)
        b->section = n;
    x->section_from = to->last;
}

static void read_para(struct dx *x, const OfNode *in, struct blocks *to, const struct tstyle *ts, int body)
{
    const OfNode *pp = of_child(in, "w:pPr"), *ps = of_child(pp, "w:pStyle"), *st[16];
    struct para *p = doc_add_para(x->d, to);
    struct cprops c = x->c0;
    struct pprops q = x->p0;
    struct blocks boxes = { 0 }, *outer = x->boxes;
    for (int i = 0; ts && i < ts->n; i++) {
        read_ppr(x, of_child(ts->part[i], "w:pPr"), &q);
        read_rpr(x, of_child(ts->part[i], "w:rPr"), &c);
    }
    int n = chain(x, "paragraph", of_attr(ps, "w:val"), st);
    for (int i = 0; i < n; i++) {
        /* A list named by a style: its level's indents come before the style's own. */
        const OfNode *own = of_child(st[i], "w:pPr"), *num, *abs;
        if (of_child(own, "w:numPr")) {
            struct pprops probe = q;
            read_ppr(x, own, &probe);
            if (probe.list)
                read_ppr(x, of_child(level_of(x, probe.list, probe.level, &num, &abs), "w:pPr"), &q);
        }
        read_ppr(x, own, &q);
        read_rpr(x, of_child(st[i], "w:rPr"), &c);
    }
    if (of_child(pp, "w:numPr")) {
        struct pprops probe = q;
        const OfNode *num, *abs;
        read_ppr(x, pp, &probe);
        if (probe.list)
            read_ppr(x, of_child(level_of(x, probe.list, probe.level, &num, &abs), "w:pPr"), &q);
        else
            q.left = q.first = 0;
    }
    read_ppr(x, pp, &q);
    p->p = q;
    const char *drop = of_attr(of_child(pp, "w:framePr"), "w:dropCap");
    p->drop = drop && strcmp(drop, "none") != 0;
    p->style = n ? doc_str(x->d, of_attr(st[n - 1], "w:styleId")) : NULL;
    p->c = c;
    read_rpr(x, of_child(pp, "w:rPr"), &p->c);
    if (q.list)
        number(x, p, &p->c);
    x->boxes = &boxes;
    read_inline(x, in, p, &c);
    x->boxes = outer;
    if (boxes.first) {                  /* a text box's text comes after the paragraph */
        to->last->next = boxes.first;
        to->last = boxes.last;
    }
    const OfNode *sect = body ? of_child(pp, "w:sectPr") : NULL;
    if (sect)
        end_section(x, sect, to);
}

/* ---- Tables --------------------------------------------------------------------------------------------- */

struct tlook { int first_row, last_row, first_col, last_col, bands, cols; };

static void read_look(const OfNode *n, struct tlook *l)
{
    const char *v = of_attr(n, "w:val"), *a;
    unsigned bits = v ? (unsigned)strtoul(v, NULL, 16) : 0;
    *l = (struct tlook){ !!(bits & 0x20), !!(bits & 0x40), !!(bits & 0x80), !!(bits & 0x100), !(bits & 0x200), !(bits & 0x400) };
    if ((a = of_attr(n, "w:firstRow")) != NULL) l->first_row = atoi(a);
    if ((a = of_attr(n, "w:lastRow")) != NULL) l->last_row = atoi(a);
    if ((a = of_attr(n, "w:firstColumn")) != NULL) l->first_col = atoi(a);
    if ((a = of_attr(n, "w:lastColumn")) != NULL) l->last_col = atoi(a);
    if ((a = of_attr(n, "w:noHBand")) != NULL) l->bands = !atoi(a);
    if ((a = of_attr(n, "w:noVBand")) != NULL) l->cols = !atoi(a);
}

/* The six lines of a table: 0..3 the sides, 4 and 5 between rows and columns. */
static void read_tborders(const OfNode *n, struct border b[6])
{
    static const char *const names[6][2] = { { "w:top", "w:top" }, { "w:right", "w:end" }, { "w:bottom", "w:bottom" },
                                             { "w:left", "w:start" }, { "w:insideH", "w:insideH" }, { "w:insideV", "w:insideV" } };
    for (int i = 0; i < 6; i++) {
        const OfNode *e = of_child(n, names[i][0]);
        border(e ? e : of_child(n, names[i][1]), &b[i]);
    }
}

static void read_margins(const OfNode *n, double pad[4])
{
    static const char *const names[4][2] = { { "w:top", "w:top" }, { "w:right", "w:end" }, { "w:bottom", "w:bottom" }, { "w:left", "w:start" } };
    for (int i = 0; i < 4; i++) {
        const OfNode *e = of_child(n, names[i][0]);
        if (!e)
            e = of_child(n, names[i][1]);
        if (e)
            pad[i] = twips(e, "w:w");
    }
}

/* A number of columns in a file: 0 to 256. */
static int columns(const char *v)
{
    int n = v ? atoi(v) : 0;
    return n < 0 ? 0 : n > 256 ? 256 : n;
}

static int count_cols(const OfNode *row)
{
    const char *b = of_attr(of_find(row, "w:trPr/w:gridBefore"), "w:val");
    int n = columns(b);
    for (const OfNode *c = row->child; c && n < 256; c = c->next) {
        const OfNode *tc = of_is(c, "w:sdt") ? of_find(c, "w:sdtContent/w:tc") : of_is(c, "w:tc") ? c : NULL;
        const char *s = of_attr(of_find(tc, "w:tcPr/w:gridSpan"), "w:val");
        if (tc)
            n += columns(s) ? columns(s) : 1;
    }
    return n;
}

static void read_table(struct dx *x, const OfNode *in, struct blocks *to)
{
    OfDoc *d = x->d;
    const OfNode *tp = of_child(in, "w:tblPr"), *st[16], *n;
    struct table *t = doc_add_table(d, to);
    struct border lines[6] = { { 0 } };
    double pad[4] = { 0, 5.4, 0, 5.4 };
    struct tlook look;
    int ns = chain(x, "table", of_attr(of_child(tp, "w:tblStyle"), "w:val"), st), nrows = 0, cols = 0, r = 0;
    for (int i = 0; i < ns; i++) {
        read_tborders(of_find(st[i], "w:tblPr/w:tblBorders"), lines);
        read_margins(of_find(st[i], "w:tblPr/w:tblCellMar"), pad);
    }
    read_tborders(of_child(tp, "w:tblBorders"), lines);
    read_margins(of_child(tp, "w:tblCellMar"), pad);
    read_look(of_child(tp, "w:tblLook"), &look);
    const char *jc = of_attr(of_child(tp, "w:jc"), "w:val");
    t->align = !jc ? TL_LEFT : !strcmp(jc, "center") ? TL_CENTER : !strcmp(jc, "right") || !strcmp(jc, "end") ? TL_RIGHT : TL_LEFT;
    t->indent = twips(of_child(tp, "w:tblInd"), "w:w") - pad[LEFT];     /* the text, not the line, is at the margin */

    const char *fixed = of_attr(of_child(tp, "w:tblLayout"), "w:type");
    t->fits = !fixed || strcmp(fixed, "fixed");
    const OfNode *fl = of_child(tp, "w:tblpPr");
    if (fl) {
        const char *spec = of_attr(fl, "w:tblpXSpec"), *va = of_attr(fl, "w:vertAnchor");
        t->place = spec && (!strcmp(spec, "right") || !strcmp(spec, "outside")) ? PLACE_RIGHT : PLACE_LEFT;
        t->gap = fmax(twips(fl, "w:leftFromText"), twips(fl, "w:rightFromText"));
        t->y = va && !strcmp(va, "text") ? fmax(twips(fl, "w:tblpY"), 0) : 0;
    }

    /* The rows, also those inside a content control. */
    int most = 0;
    for (n = in->child; n; n = n->next)
        for (const OfNode *e = of_is(n, "w:sdt") || of_is(n, "w:ins") ? n->child : n; e; e = e == n ? NULL : e->next)
            for (const OfNode *k = of_is(e, "w:sdtContent") ? e->child : e; k; k = k == e ? NULL : k->next)
                most += of_is(k, "w:tr");
    const OfNode **rows = calloc((size_t)most + 1, sizeof *rows);
    for (n = in->child; n; n = n->next) {
        const OfNode *e = of_is(n, "w:sdt") || of_is(n, "w:ins") ? of_find(n, of_is(n, "w:sdt") ? "w:sdtContent/w:tr" : "w:tr") : of_is(n, "w:tr") ? n : NULL;
        for (; e && rows && nrows < most; e = e == n ? NULL : of_next(e, "w:tr")) {
            int k = count_cols(e);
            rows[nrows++] = e;
            cols = k > cols ? k : cols;
        }
    }
    int grid = 0;
    for (n = of_find(in, "w:tblGrid/w:gridCol"); n; n = of_next(n, "w:gridCol"))
        grid++;
    cols = cols > grid ? cols : grid;
    if (cols > 256)
        cols = 256;
    if (!cols)
        cols = 1;
    t->ncols = cols;
    t->width = doc_new(d, (size_t)cols * sizeof *t->width);
    int i = 0;
    for (n = of_find(in, "w:tblGrid/w:gridCol"); n && i < cols; n = of_next(n, "w:gridCol"))
        t->width[i++] = twips(n, "w:w");

    struct cell **above = calloc((size_t)cols, sizeof *above);  /* what a cell goes on from */
    struct row **end = &t->rows;
    for (r = 0; r < nrows && above && !d->failed; r++) {
        const OfNode *trp = of_child(rows[r], "w:trPr"), *h = of_child(trp, "w:trHeight");
        struct row *row = doc_new(d, sizeof *row);
        struct cell **last = &row->cells;
        const char *before = of_attr(of_child(trp, "w:gridBefore"), "w:val"), *rule = of_attr(h, "w:hRule");
        *end = row;
        end = &row->next;
        row->height = fmin(twips(h, "w:val"), 1584);
        row->exact = rule && !strcmp(rule, "exact");
        row->header = of_child(trp, "w:tblHeader") && on(of_child(trp, "w:tblHeader"));
        row->together = of_child(trp, "w:cantSplit") && on(of_child(trp, "w:cantSplit"));
        int col = columns(before);
        for (const OfNode *k = rows[r]->child; k && col < cols && !d->failed; k = k->next) {
            const OfNode *tc = of_is(k, "w:sdt") ? of_find(k, "w:sdtContent/w:tc") : of_is(k, "w:tc") ? k : NULL;
            const OfNode *cp = of_child(tc, "w:tcPr"), *merge = of_child(cp, "w:vMerge");
            const char *span = of_attr(of_child(cp, "w:gridSpan"), "w:val"), *mv = of_attr(merge, "w:val");
            if (!tc)
                continue;
            int w = columns(span) ? columns(span) : 1;
            if (col + w > cols)
                w = cols - col;
            if (merge && (!mv || strcmp(mv, "restart")) && above[col]) {
                above[col]->rows++;     /* the cell above goes on */
                col += w;
                continue;
            }
            struct cell *c = doc_new(d, sizeof *c);
            *last = c;
            last = &c->next;
            c->col = col;
            c->span = w;
            c->rows = 1;
            /* The parts of the table's style that hold here, the weakest first. */
            struct tstyle ts = { .n = 0 };
            const char *parts[8];
            int np = 0, first = look.first_row && r == 0, body_row = r - look.first_row, body_col = col - look.first_col;
            if (look.cols && body_col >= 0) parts[np++] = body_col % 2 ? "band2Vert" : "band1Vert";
            if (look.bands && !first) parts[np++] = body_row % 2 ? "band2Horz" : "band1Horz";
            if (look.last_col && col + w == cols) parts[np++] = "lastCol";
            if (look.first_col && col == 0) parts[np++] = "firstCol";
            if (look.last_row && r == nrows - 1) parts[np++] = "lastRow";
            if (first) parts[np++] = "firstRow";
            if (first && look.first_col && col == 0) parts[np++] = "nwCell";
            struct border line[6];
            memcpy(line, lines, sizeof line);
            memcpy(c->pad, pad, sizeof pad);
            struct border own[4] = { r == 0 ? line[TOP] : line[4], col + w == cols ? line[RIGHT] : line[5],
                                     r == nrows - 1 ? line[BOTTOM] : line[4], col == 0 ? line[LEFT] : line[5] };
            for (int s = 0; s < ns; s++) {
                ts.part[ts.n++] = st[s];
                if (of_find(st[s], "w:tcPr/w:shd"))
                    c->background = shading(of_find(st[s], "w:tcPr/w:shd"));
            }
            for (int q = 0; q < np; q++)
                for (int s = 0; s < ns; s++) {
                    const OfNode *cs = find_id(of_child(st[s], "w:tblStylePr"), "w:tblStylePr", "w:type", parts[q]);
                    if (!cs)
                        continue;
                    if (ts.n < 24)
                        ts.part[ts.n++] = cs;
                    if (of_find(cs, "w:tcPr/w:shd"))
                        c->background = shading(of_find(cs, "w:tcPr/w:shd"));
                    struct border e[6];
                    const OfNode *cb = of_find(cs, "w:tcPr/w:tcBorders");
                    memcpy(e, own, sizeof own);
                    e[4] = own[TOP];
                    e[5] = own[LEFT];
                    read_tborders(cb, e);
                    memcpy(own, e, sizeof own);
                    /* Between the rows or columns of the part itself. */
                    if (of_child(cb, "w:insideV") && !strstr(parts[q], "Col") && !strstr(parts[q], "Vert")) {
                        if (col > 0) own[LEFT] = e[5];
                        if (col + w < cols) own[RIGHT] = e[5];
                    }
                    if (of_child(cb, "w:insideH") && !strstr(parts[q], "Row") && !strstr(parts[q], "Horz")) {
                        if (r > 0) own[TOP] = e[4];
                        if (r < nrows - 1) own[BOTTOM] = e[4];
                    }
                }
            struct border e[6];
            memcpy(e, own, sizeof own);
            read_tborders(of_child(cp, "w:tcBorders"), e);
            memcpy(c->border, e, sizeof own);
            read_margins(of_child(cp, "w:tcMar"), c->pad);
            doc_sane_pads(c->pad);
            if (of_child(cp, "w:shd"))
                c->background = shading(of_child(cp, "w:shd"));
            const char *va = of_attr(of_child(cp, "w:vAlign"), "w:val");
            c->valign = !va ? 0 : !strcmp(va, "center") ? 1 : !strcmp(va, "bottom") ? 2 : 0;
            struct blocks in_cell = { 0 };
            if (x->depth < 8) {
                x->depth++;
                read_blocks(x, tc, &in_cell, &ts, 0);
                x->depth--;
            }
            c->blocks = in_cell.first;
            for (int q = col; q < col + w; q++)
                above[q] = merge ? c : NULL;
            /* No grid in the file: the width the cell asks for. */
            if (w == 1 && t->width[col] <= 0)
                t->width[col] = twips(of_child(cp, "w:tcW"), "w:w");
            col += w;
        }
    }
    free(above);
    free(rows);
}

static void read_blocks(struct dx *x, const OfNode *in, struct blocks *to, const struct tstyle *ts, int body)
{
    for (const OfNode *n = in->child; n && !x->d->failed; n = n->next) {
        if (of_is(n, "w:p"))
            read_para(x, n, to, ts, body);
        else if (of_is(n, "w:tbl"))
            read_table(x, n, to);
        else if (of_is(n, "w:sdt") && of_child(n, "w:sdtContent"))
            read_blocks(x, of_child(n, "w:sdtContent"), to, ts, body);
        else if (of_is(n, "w:ins") || of_is(n, "w:customXml") || of_is(n, "w:smartTag"))
            read_blocks(x, n, to, ts, body);
        else if (of_is(n, "w:sectPr") && body)
            end_section(x, n, to);
    }
}

/* ---- Sections, headers ------------------------------------------------------------------------------------ */

static struct block *read_part(struct dx *x, const char *id, const char *root)
{
    const struct rel *r = rel(x, id);
    OfNode *t = r && !r->external ? of_xml_read(x->d->zip, r->target) : NULL;
    struct blocks b = { 0 };
    if (t && of_child(t, root)) {
        struct rel *old = x->rels;
        int nf = x->nfield;
        x->rels = read_rels(x->d, r->target);
        x->nfield = 0;
        read_blocks(x, of_child(t, root), &b, NULL, 0);
        x->nfield = nf;
        x->rels = old;
        if (!b.first)
            doc_add_para(x->d, &b)->c = x->c0;
    }
    of_xml_free(t);
    return b.first;
}

static struct section *read_section(struct dx *x, const OfNode *s)
{
    struct section *n = doc_new(x->d, sizeof *n), *before = x->sections;
    const OfNode *size = of_child(s, "w:pgSz"), *mar = of_child(s, "w:pgMar"), *num = of_child(s, "w:pgNumType");
    const char *type = of_attr(of_child(s, "w:type"), "w:val");
    n->w = size ? twips(size, "w:w") : 612;
    n->h = size ? twips(size, "w:h") : 792;
    n->top = mar ? fabs(twips(mar, "w:top")) : 72;
    n->bottom = mar ? fabs(twips(mar, "w:bottom")) : 72;
    n->left = mar ? twips(mar, "w:left") + twips(mar, "w:gutter") : 72;
    n->right = mar ? twips(mar, "w:right") : 72;
    n->header_at = mar ? twips(mar, "w:header") : 36;
    n->footer_at = mar ? twips(mar, "w:footer") : 36;
    if (!(n->w >= 36 && n->w <= 14400 && n->h >= 36 && n->h <= 14400)) {
        n->w = 612;
        n->h = 792;
    }
    if (n->left + n->right > n->w - 18)
        n->left = n->right = n->w / 10;
    if (n->top + n->bottom > n->h - 18)
        n->top = n->bottom = n->h / 10;
    n->same_page = type && !strcmp(type, "continuous") && before && before->w == n->w && before->h == n->h;
    n->first_page = of_child(s, "w:titlePg") && on(of_child(s, "w:titlePg"));
    n->even_pages = x->even;
    n->number = of_attr(num, "w:start") ? atoi(of_attr(num, "w:start")) : 0;
    n->number_format = doc_str(x->d, of_attr(num, "w:fmt"));
    if (before) {                       /* what is not said is as before */
        memcpy(n->head, before->head, sizeof n->head);
        memcpy(n->foot, before->foot, sizeof n->foot);
    }
    for (const OfNode *e = s->child; e; e = e->next) {
        const char *t = of_attr(e, "w:type");
        int which = !t || !strcmp(t, "default") ? DEFAULT : !strcmp(t, "first") ? FIRST : EVEN;
        if (of_is(e, "w:headerReference"))
            n->head[which] = read_part(x, of_attr(e, "r:id"), "w:hdr");
        else if (of_is(e, "w:footerReference"))
            n->foot[which] = read_part(x, of_attr(e, "r:id"), "w:ftr");
    }
    x->sections = n;
    return n;
}

/* ---- The file ---------------------------------------------------------------------------------------------- */

static const char *main_part(OfDoc *d)
{
    OfNode *t = of_xml_read(d->zip, "_rels/.rels");
    const char *found = "word/document.xml";
    for (const OfNode *r = of_find(t, "rel:Relationships/rel:Relationship"); r; r = of_next(r, "rel:Relationship")) {
        const char *type = of_attr(r, "Type"), *to = of_attr(r, "Target");
        size_t n = type ? strlen(type) : 0;
        if (to && n > 15 && !strcmp(type + n - 15, "/officeDocument"))
            found = resolve(d, "", to);
    }
    of_xml_free(t);
    return found;
}

static char *trimmed(OfDoc *d, const OfNode *n)
{
    char *t = n ? of_text(n) : NULL, *k = t && *t ? doc_str(d, t) : NULL;
    free(t);
    return k;
}

int docx_read(OfDoc *d, char *why, size_t n)
{
    struct dx *x = calloc(1, sizeof *x);
    const char *part = main_part(d);
    size_t size;
    uint8_t *data = of_zip_read(d->zip, part, &size);
    char error[120] = "";
    OfNode *doc = data ? of_xml_parse(data, size, error, sizeof error) : NULL;
    const OfNode *body = of_find(doc, "w:document/w:body"), *s;
    free(data);
    if (!x || !body) {
        if (*error)
            snprintf(why, n, "damaged: %s, %s", part, error);
        else
            snprintf(why, n, "not a DOCX or ODT document");
        of_xml_free(doc);
        free(x);
        return -1;
    }
    x->d = d;
    x->rels = read_rels(d, part);
    x->styles = of_xml_read(d->zip, part_named(x, part, "styles", "styles.xml"));
    x->numbering = of_xml_read(d->zip, part_named(x, part, "numbering", "numbering.xml"));
    x->settings = of_xml_read(d->zip, part_named(x, part, "settings", "settings.xml"));
    x->theme = of_xml_read(d->zip, part_named(x, part, "theme", "theme/theme1.xml"));
    x->footnotes = of_xml_read(d->zip, x->footnotes_at = part_named(x, part, "footnotes", "footnotes.xml"));
    x->endnotes = of_xml_read(d->zip, x->endnotes_at = part_named(x, part, "endnotes", "endnotes.xml"));
    x->major = doc_str(d, of_attr(deep(deep(x->theme, "a:majorFont"), "a:latin"), "typeface"));
    x->minor = doc_str(d, of_attr(deep(deep(x->theme, "a:minorFont"), "a:latin"), "typeface"));

    const OfNode *set = of_child(x->settings, "w:settings");
    s = of_child(set, "w:defaultTabStop");
    if (s && twips(s, "w:val") > 1)
        d->tab_every = twips(s, "w:val");
    x->even = of_child(set, "w:evenAndOddHeaders") && on(of_child(set, "w:evenAndOddHeaders"));
    x->c0 = (struct cprops){ .family = "Times New Roman", .size = 10, .color = 0xFF000000 };
    x->c0.hyphenate = of_child(set, "w:autoHyphenation") && on(of_child(set, "w:autoHyphenation"));
    x->p0 = (struct pprops){ .line_factor = 1, .widow = 1 };
    read_rpr(x, of_find(x->styles, "w:styles/w:docDefaults/w:rPrDefault/w:rPr"), &x->c0);
    read_ppr(x, of_find(x->styles, "w:styles/w:docDefaults/w:pPrDefault/w:pPr"), &x->p0);
    d->lang = x->c0.lang;

    read_blocks(x, body, &d->body, NULL, 1);
    if (d->body.last != x->section_from || !d->body.first) {
        if (!d->body.first)
            doc_add_para(d, &d->body)->c = x->c0;
        OfNode none = { 0 };
        end_section(x, &none, &d->body);
    }
    if (x->ends.first) {                /* the endnotes, behind the text */
        for (struct block *b = x->ends.first; b; b = b->next)
            b->section = x->sections;
        d->body.last->next = x->ends.first;
        d->body.last = x->ends.last;
    }
    OfNode *core = of_xml_read(d->zip, "docProps/core.xml");
    s = of_child(core, "cp:coreProperties");
    d->title = trimmed(d, of_child(s, "dc:title"));
    d->author = trimmed(d, of_child(s, "dc:creator"));
    d->subject = trimmed(d, of_child(s, "dc:subject"));
    of_xml_free(core);
    of_xml_free(doc);
    of_xml_free(x->styles);
    of_xml_free(x->numbering);
    of_xml_free(x->settings);
    of_xml_free(x->theme);
    of_xml_free(x->footnotes);
    of_xml_free(x->endnotes);
    free(x);
    return 0;
}
