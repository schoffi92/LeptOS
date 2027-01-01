/*
 * xlsx.c - XLSX files (ECMA-376, SpreadsheetML), read and written.
 *
 * Read: values, formulas (shared ones too), styles, sizes, merged cells,
 * frozen panes, names, filters, paper, charts. What is left out is noted in
 * the book's `lost`, so that a program can say so before it saves.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "officefile.h"
#include "sheet_in.h"

#define EMU 12700.0                     /* a point */

static void *need(void *p)
{
    if (!p)
        abort();
    return p;
}

/* ---- Reading --------------------------------------------------------------------- */

struct rel { char id[40], type[40]; char *target; int outside; };
struct rels { struct rel *v; int n; };

struct xread {
    ShBook *b;
    OfZip *z;
    char **str;                         /* shared strings */
    int nstr;
    int *xf, nxf;                       /* cellXfs: our style of each */
    long theme[12];
};

static long num(const char *s, long other) { return s && *s ? strtol(s, NULL, 10) : other; }
static double real(const char *s, double other) { return s && *s ? strtod(s, NULL) : other; }
static int yes(const char *s, int other) { return !s ? other : !strcmp(s, "1") || !strcasecmp(s, "true") || !strcmp(s, "on"); }
static int among(long v, long lo, long hi) { return (int)(v < lo ? lo : v > hi ? hi : v); }

/* "../drawings/a.xml" as seen from "xl/worksheets/sheet1.xml". */
static char *resolve(const char *part, const char *target)
{
    char *o = need(malloc(strlen(part) + strlen(target) + 2));
    if (*target == '/') {
        strcpy(o, target + 1);
        return o;
    }
    strcpy(o, part);
    char *end = strrchr(o, '/');
    end = end ? end + 1 : o;
    *end = '\0';
    while (!strncmp(target, "../", 3) || !strncmp(target, "./", 2)) {
        if (target[1] == '/') {
            target += 2;
            continue;
        }
        target += 3;
        if (end > o)
            end[-1] = '\0';
        end = strrchr(o, '/');
        end = end ? end + 1 : o;
        *end = '\0';
    }
    strcat(o, target);
    return o;
}

static struct rels read_rels(struct xread *x, const char *part)
{
    struct rels r = { 0 };
    char path[400];
    const char *slash = strrchr(part, '/');
    int base = slash ? (int)(slash + 1 - part) : 0;
    snprintf(path, sizeof path, "%.*s_rels/%s.rels", base, part, part + base);
    OfNode *t = of_xml_read(x->z, path);
    for (OfNode *e = of_child(of_child(t, "rel:Relationships"), "rel:Relationship"); e; e = of_next(e, "rel:Relationship")) {
        const char *id = of_attr(e, "Id"), *type = of_attr(e, "Type"), *target = of_attr(e, "Target"), *mode = of_attr(e, "TargetMode");
        if (!id || !type || !target)
            continue;
        r.v = need(realloc(r.v, (size_t)(r.n + 1) * sizeof *r.v));
        struct rel *n = &r.v[r.n++];
        const char *last = strrchr(type, '/');
        snprintf(n->id, sizeof n->id, "%s", id);
        snprintf(n->type, sizeof n->type, "%s", last ? last + 1 : type);
        n->outside = mode && !strcmp(mode, "External");
        n->target = n->outside ? need(strdup(target)) : resolve(part, target);
    }
    of_xml_free(t);
    return r;
}
static void rels_free(struct rels *r)
{
    for (int i = 0; i < r->n; i++)
        free(r->v[i].target);
    free(r->v);
}
static const char *rel_id(const struct rels *r, const char *id)
{
    for (int i = 0; id && i < r->n; i++)
        if (!strcmp(r->v[i].id, id))
            return r->v[i].target;
    return NULL;
}
static const char *rel_type(const struct rels *r, const char *type)
{
    for (int i = 0; i < r->n; i++)
        if (!strcmp(r->v[i].type, type))
            return r->v[i].target;
    return NULL;
}

/* "_x000D_" is a character XML cannot say. In place. */
static char *unescape(char *s)
{
    char *o = s;
    for (const char *p = s; *p;) {
        if (p[0] == '_' && p[1] == 'x' && strspn(p + 2, "0123456789abcdefABCDEF") >= 4 && p[6] == '_') {
            uint32_t c = (uint32_t)strtoul((char[]){ p[2], p[3], p[4], p[5], 0 }, NULL, 16);
            p += 7;
            if (c && c != '\r' && (c < 0xD800 || c > 0xDFFF))
                o += utf8_put(o, c);
        } else {
            *o++ = *p++;
        }
    }
    *o = '\0';
    return s;
}

/* A string item: plain, or in pieces with looks of their own. */
static char *item_text(struct xread *x, const OfNode *si)
{
    char *t;
    if (!of_child(si, "x:r")) {
        t = of_text(of_child(si, "x:t"));
        return unescape(t ? t : need(strdup("")));
    }
    OfOut o = { 0 };
    int pieces = 0;
    for (const OfNode *r = si->child; r; r = r->next) {
        const OfNode *u = of_is(r, "x:r") ? of_child(r, "x:t") : of_is(r, "x:t") ? r : NULL;
        if (!u)
            continue;
        t = of_text(u);
        of_put(&o, t ? t : "");
        free(t);
        pieces++;
    }
    if (pieces > 1)
        x->b->lost |= SH_LOST_RICH_TEXT;
    of_put(&o, "");
    return unescape(o.p ? o.p : need(strdup("")));
}

static void read_strings(struct xread *x, const char *part)
{
    OfNode *t = part ? of_xml_read(x->z, part) : NULL;
    int cap = 0;
    for (OfNode *si = of_child(of_child(t, "x:sst"), "x:si"); si; si = of_next(si, "x:si")) {
        if (x->nstr == cap) {
            cap = cap ? cap * 2 : 256;
            x->str = need(realloc(x->str, (size_t)cap * sizeof *x->str));
        }
        x->str[x->nstr++] = item_text(x, si);
    }
    of_xml_free(t);
}

/* ---- Styles */

static void read_theme(struct xread *x, const char *part)
{
    static const long usual[12] = { 0xFFFFFF, 0x000000, 0xE7E6E6, 0x44546A, 0x4472C4, 0xED7D31, 0xA5A5A5, 0xFFC000, 0x5B9BD5, 0x70AD47, 0x0563C1, 0x954F72 };
    /* The styles count light before dark, whatever stands first there. */
    static const char *const names[12] = { "a:lt1", "a:dk1", "a:lt2", "a:dk2", "a:accent1", "a:accent2", "a:accent3", "a:accent4", "a:accent5", "a:accent6", "a:hlink", "a:folHlink" };
    memcpy(x->theme, usual, sizeof usual);
    OfNode *t = part ? of_xml_read(x->z, part) : NULL;
    const OfNode *s = of_find(t, "a:theme/a:themeElements/a:clrScheme");
    for (int i = 0; s && i < 12; i++) {
        const OfNode *c = of_child(s, names[i]);
        const char *v = of_attr(of_child(c, "a:srgbClr"), "val");
        if (!v)
            v = of_attr(of_child(c, "a:sysClr"), "lastClr");
        if (v)
            x->theme[i] = strtol(v, NULL, 16) & 0xFFFFFF;
    }
    of_xml_free(t);
}

static long tinted(long rgb, double t)
{
    long o = 0;
    for (int i = 16; i >= 0; i -= 8) {
        double c = (double)(rgb >> i & 255);
        c = t < 0 ? c * (1 + t) : c + (255 - c) * t;
        o |= (long)(c < 0 ? 0 : c > 255 ? 255 : c + 0.5) << i;
    }
    return o;
}

static long color(const struct xread *x, const OfNode *c)
{
    static const long indexed[64] = {
        0x000000, 0xFFFFFF, 0xFF0000, 0x00FF00, 0x0000FF, 0xFFFF00, 0xFF00FF, 0x00FFFF, 0x000000, 0xFFFFFF, 0xFF0000, 0x00FF00, 0x0000FF, 0xFFFF00, 0xFF00FF, 0x00FFFF,
        0x800000, 0x008000, 0x000080, 0x808000, 0x800080, 0x008080, 0xC0C0C0, 0x808080, 0x9999FF, 0x993366, 0xFFFFCC, 0xCCFFFF, 0x660066, 0xFF8080, 0x0066CC, 0xCCCCFF,
        0x000080, 0xFF00FF, 0xFFFF00, 0x00FFFF, 0x800080, 0x800000, 0x008080, 0x0000FF, 0x00CCFF, 0xCCFFFF, 0xCCFFCC, 0xFFFF99, 0x99CCFF, 0xFF99CC, 0xCC99FF, 0xFFCC99,
        0x3366FF, 0x33CCCC, 0x99CC00, 0xFFCC00, 0xFF9900, 0xFF6600, 0x666699, 0x969696, 0x003366, 0x339966, 0x003300, 0x333300, 0x993300, 0x993366, 0x333399, 0x333333,
    };
    const char *v;
    long rgb = -1;
    if (!c)
        return -1;
    if ((v = of_attr(c, "rgb")) != NULL)
        rgb = strtol(strlen(v) == 8 ? v + 2 : v, NULL, 16) & 0xFFFFFF;
    else if ((v = of_attr(c, "theme")) != NULL)
        rgb = x->theme[among(num(v, 0), 0, 11)];
    else if ((v = of_attr(c, "indexed")) != NULL && num(v, 64) < 64 && num(v, 64) >= 0)
        rgb = indexed[num(v, 0)];
    if (rgb >= 0 && (v = of_attr(c, "tint")) != NULL)
        rgb = tinted(rgb, real(v, 0));
    return rgb;
}

static const char *builtin(long id, const struct lang *l)
{
    switch (id) {
    case 1: return "0";
    case 2: return "0.00";
    case 3: return "#,##0";
    case 4: return "#,##0.00";
    case 9: return "0%";
    case 10: return "0.00%";
    case 11: return "0.00E+00";
    case 12: return "# ?/?";
    case 13: return "# ?\?/?\?";
    case 14: return l->date;
    case 15: return "d-mmm-yy";
    case 16: return "d-mmm";
    case 17: return "mmm-yy";
    case 18: return "h:mm AM/PM";
    case 19: return "h:mm:ss AM/PM";
    case 20: return "h:mm";
    case 21: return "h:mm:ss";
    case 22: return "yyyy-mm-dd h:mm";
    case 37: case 38: return "#,##0;(#,##0)";
    case 39: case 40: return "#,##0.00;(#,##0.00)";
    case 41: return "#,##0;-#,##0;\"-\"";
    case 43: return "#,##0.00;-#,##0.00;\"-\"";
    case 45: return "mm:ss";
    case 46: return "[h]:mm:ss";
    case 47: return "mm:ss.0";
    case 48: return "##0.0E+0";
    case 49: return "@";
    }
    return "";
}

static const OfNode *nth(const OfNode *list, const char *name, long i)
{
    const OfNode *n = of_child(list, name);
    while (n && i-- > 0)
        n = of_next(n, name);
    return n;
}

static void read_styles(struct xread *x, const char *part)
{
    static const char *const lines[] = { "none", "thin", "medium", "thick", "dashed", "dotted", "double" };
    static const char *const sides[] = { "x:left", "x:right", "x:top", "x:bottom" };
    ShBook *b = x->b;
    OfNode *t = part ? of_xml_read(x->z, part) : NULL;
    const OfNode *s = of_child(t, "x:styleSheet"), *fonts = of_child(s, "x:fonts"), *fills = of_child(s, "x:fills"), *borders = of_child(s, "x:borders"),
                 *formats = of_child(s, "x:numFmts");
    const OfNode *base = of_child(fonts, "x:font");
    sh_set_book_font(b, base && of_child(base, "x:name") ? of_attr(of_child(base, "x:name"), "val") : "Calibri",
                     real(of_attr(of_child(base, "x:sz"), "val"), 11));
    int cap = 0;
    for (const OfNode *xf = of_child(of_child(s, "x:cellXfs"), "x:xf"); xf; xf = of_next(xf, "x:xf")) {
        ShStyle st;
        const char *v;
        sh_style_init(&st);
        const OfNode *f = nth(fonts, "x:font", num(of_attr(xf, "fontId"), 0));
        if (f) {
            if ((v = of_attr(of_child(f, "x:name"), "val")) != NULL && strcmp(v, b->font))
                snprintf(st.font, sizeof st.font, "%s", v);
            double size = real(of_attr(of_child(f, "x:sz"), "val"), b->size);
            if (size != b->size && size >= 1 && size <= 409)
                st.size = (float)size;
            const OfNode *e;
            st.bold = (e = of_child(f, "x:b")) && yes(of_attr(e, "val"), 1);
            st.italic = (e = of_child(f, "x:i")) && yes(of_attr(e, "val"), 1);
            st.strike = (e = of_child(f, "x:strike")) && yes(of_attr(e, "val"), 1);
            st.underline = (e = of_child(f, "x:u")) && !(of_attr(e, "val") && !strcmp(of_attr(e, "val"), "none"));
            e = of_child(f, "x:color");
            if (e && num(of_attr(e, "theme"), -1) != 1)         /* (1: text's own colour) */
                st.color = color(x, e);
            if (st.color == 0)
                st.color = -1;
        }
        const OfNode *p = of_child(nth(fills, "x:fill", num(of_attr(xf, "fillId"), 0)), "x:patternFill");
        if (p && (v = of_attr(p, "patternType")) && strcmp(v, "none")) {
            st.fill = color(x, of_child(p, !strcmp(v, "solid") || !of_child(p, "x:bgColor") ? "x:fgColor" : "x:bgColor"));
            if (!strncmp(v, "gray", 4) && st.fill < 0)
                st.fill = 0xD9D9D9;
        }
        const OfNode *d = nth(borders, "x:border", num(of_attr(xf, "borderId"), 0));
        for (int i = 0; d && i < 4; i++) {
            const OfNode *e = of_child(d, sides[i]);
            if (!e || !(v = of_attr(e, "style")) || !strcmp(v, "none"))
                continue;
            st.border[i].line = SH_LINE_THIN;
            for (int j = 1; j < 7; j++)
                if (!strcmp(v, lines[j]))
                    st.border[i].line = (uint8_t)j;
            if (!strncmp(v, "medium", 6)) st.border[i].line = SH_LINE_MEDIUM;
            if (strstr(v, "ash") && strncmp(v, "medium", 6)) st.border[i].line = SH_LINE_DASHED;
            long c = color(x, of_child(e, "x:color"));
            st.border[i].color = c < 0 ? 0 : (uint32_t)c;
        }
        const OfNode *a = of_child(xf, "x:alignment");
        if (a) {
            v = of_attr(a, "horizontal");
            st.align = !v ? SH_ALIGN_AUTO : !strcmp(v, "left") ? SH_ALIGN_LEFT : !strncmp(v, "center", 6) ? SH_ALIGN_CENTER : !strcmp(v, "right") ? SH_ALIGN_RIGHT :
                       !strcmp(v, "justify") || !strcmp(v, "distributed") ? SH_ALIGN_JUSTIFY : SH_ALIGN_AUTO;
            v = of_attr(a, "vertical");
            st.valign = v && !strcmp(v, "top") ? SH_VALIGN_TOP : v && !strcmp(v, "center") ? SH_VALIGN_MIDDLE : SH_VALIGN_BOTTOM;
            st.wrap = (uint8_t)yes(of_attr(a, "wrapText"), 0);
            st.indent = (uint8_t)among(num(of_attr(a, "indent"), 0), 0, 50);
        }
        st.unlocked = (uint8_t)!yes(of_attr(of_child(xf, "x:protection"), "locked"), 1);
        long id = num(of_attr(xf, "numFmtId"), 0);
        const char *code = builtin(id, b->lang);
        for (const OfNode *e = of_child(formats, "x:numFmt"); e; e = of_next(e, "x:numFmt"))
            if (num(of_attr(e, "numFmtId"), -1) == id && of_attr(e, "formatCode"))
                code = of_attr(e, "formatCode");
        snprintf(st.format, sizeof st.format, "%s", strcasecmp(code, "General") ? code : "");
        if (x->nxf == cap) {
            cap = cap ? cap * 2 : 64;
            x->xf = need(realloc(x->xf, (size_t)cap * sizeof *x->xf));
        }
        x->xf[x->nxf++] = style_id(b, &st);
    }
    of_xml_free(t);
}

static int style_at(const struct xread *x, const char *s)
{
    long i = num(s, 0);
    return i >= 0 && i < x->nxf ? x->xf[i] : 0;
}

/* ---- Charts */

static char *title_text(const OfNode *n)                /* c:title: all a:t in it */
{
    const OfNode *tx = of_child(n, "c:tx");
    char *t = tx && of_child(tx, "c:rich") ? of_text(of_child(tx, "c:rich")) : of_text(of_find(tx, "c:strRef/c:strCache/c:pt/c:v"));
    for (char *p = t; p && *p; p++)
        if (*p == '\n')
            *p = ' ';
    return t;
}
static void copy_title(char *to, size_t n, const OfNode *title)
{
    char *t = title_text(title);
    const char *p = t ? t + strspn(t, " \r\t") : "";
    snprintf(to, n, "%s", p);
    size_t l = strlen(to);
    while (l && strchr(" \r\t", to[l - 1]))
        to[--l] = '\0';
    free(t);
}

/* A range of the file, as the book's language writes it. */
static void copy_range(const struct xread *x, char *to, size_t n, const OfNode *f)
{
    char *t = of_text(f);
    *to = '\0';
    if (t && *t) {
        const char *p = t + strspn(t, " \n");
        struct expr *e = expr_parse(x->b, p, D_XLSX, NULL, 0);
        if (e && e->root->op == X_REF) {
            struct out o = { 0 };
            expr_print(&o, x->b, e, D_USER);
            if (o.n < n)
                snprintf(to, n, "%.*s", (int)o.n, o.p ? o.p : "");
            free(o.p);
        }
        expr_free(e);
    }
    free(t);
}

static int read_chart(struct xread *x, const char *part, ShChart *c)
{
    static const struct { const char *name; int type; } kinds[] = {
        { "c:barChart", SH_COLUMNS_CHART }, { "c:bar3DChart", SH_COLUMNS_CHART }, { "c:lineChart", SH_LINE_CHART }, { "c:line3DChart", SH_LINE_CHART },
        { "c:areaChart", SH_AREA_CHART }, { "c:area3DChart", SH_AREA_CHART }, { "c:pieChart", SH_PIE_CHART }, { "c:pie3DChart", SH_PIE_CHART },
        { "c:doughnutChart", SH_PIE_CHART }, { "c:scatterChart", SH_SCATTER_CHART },
    };
    OfNode *t = of_xml_read(x->z, part);
    const OfNode *ch = of_find(t, "c:chartSpace/c:chart"), *area = of_child(ch, "c:plotArea");
    int found = 0;
    for (const OfNode *g = area ? area->child : NULL; g; g = g->next)
        for (size_t i = 0; i < sizeof kinds / sizeof *kinds; i++) {
            if (!of_is(g, kinds[i].name))
                continue;
            if (!found++) {
                const char *dir = of_attr(of_child(g, "c:barDir"), "val"), *group = of_attr(of_child(g, "c:grouping"), "val");
                c->type = kinds[i].type == SH_COLUMNS_CHART && dir && !strcmp(dir, "bar") ? SH_BARS_CHART : kinds[i].type;
                c->stacked = group && !strcmp(group, "stacked") ? SH_STACKED : group && !strcmp(group, "percentStacked") ? SH_PERCENT : SH_NOT_STACKED;
            }
            for (const OfNode *s = of_child(g, "c:ser"); s && c->n < SH_SERIES; s = of_next(s, "c:ser")) {
                int k = c->n;
                const OfNode *v = of_child(s, c->type == SH_SCATTER_CHART ? "c:yVal" : "c:val"), *l = of_child(s, c->type == SH_SCATTER_CHART ? "c:xVal" : "c:cat");
                const OfNode *r = of_child(v, "c:numRef");
                copy_range(x, c->series[k].values, sizeof c->series[k].values, of_child(r, "c:f"));
                if (!*c->series[k].values)
                    continue;
                r = of_child(l, "c:strRef");
                if (!r) r = of_child(l, "c:numRef");
                if (!r) r = of_child(l, "c:multiLvlStrRef");
                copy_range(x, c->series[k].labels, sizeof c->series[k].labels, of_child(r, "c:f"));
                const OfNode *tx = of_child(s, "c:tx");
                copy_range(x, c->series[k].name, sizeof c->series[k].name, of_find(tx, "c:strRef/c:f"));
                if (!*c->series[k].name && of_child(tx, "c:v")) {
                    char *w = of_text(of_child(tx, "c:v"));
                    if (w && *w && strlen(w) < 100 && !strchr(w, '"'))
                        snprintf(c->series[k].name, sizeof c->series[k].name, "\"%s\"", w);
                    free(w);
                }
                const OfNode *look = of_child(s, "c:spPr"), *fill = of_child(look, "a:solidFill");
                if (!fill)
                    fill = of_find(look, "a:ln/a:solidFill");
                if (!fill)
                    fill = of_find(s, "c:marker/c:spPr/a:solidFill");
                const char *rgb = of_attr(of_child(fill, "a:srgbClr"), "val"), *own = of_attr(of_child(fill, "a:schemeClr"), "val");
                c->series[k].color = rgb ? strtol(rgb, NULL, 16) & 0xFFFFFF : own && !strncmp(own, "accent", 6) && own[6] >= '1' && own[6] <= '6' ? x->theme[own[6] - '1' + 4] : -1;
                c->n++;
            }
        }
    if (found) {
        copy_title(c->title, sizeof c->title, of_child(ch, "c:title"));
        const OfNode *cat = of_child(area, "c:catAx");
        if (!cat) cat = of_child(area, "c:dateAx");
        const OfNode *val = of_child(area, "c:valAx");
        if (!cat) {                     /* scatter: two of them, x first */
            cat = val;
            val = of_next(val, "c:valAx");
        }
        copy_title(c->xtitle, sizeof c->xtitle, of_child(cat, "c:title"));
        copy_title(c->ytitle, sizeof c->ytitle, of_child(val, "c:title"));
        c->legend = of_child(ch, "c:legend") != NULL;
    }
    of_xml_free(t);
    return found && c->n ? 0 : -1;
}

static double col_points(const ShSheet *s, int c) { double w = sh_col_width(s, c); return w < 0 ? 0 : w > 0 ? w : s->p->width; }
static double row_points(const ShSheet *s, int r) { double h = sh_row_height(s, r); return h < 0 ? 0 : h > 0 ? h : s->p->height; }

static double emu(const OfNode *n, const char *name)
{
    char *t = of_text(of_child(n, name));
    double v = real(t, 0) / EMU;
    free(t);
    return v;
}
static int whole(const OfNode *n, const char *name, int most)
{
    char *t = of_text(of_child(n, name));
    int v = among(num(t, 0), 0, most);
    free(t);
    return v;
}

static void read_drawing(struct xread *x, ShSheet *s, const char *part)
{
    OfNode *t = of_xml_read(x->z, part);
    struct rels rels = read_rels(x, part);
    const OfNode *root = of_child(t, "xdr:wsDr");
    for (const OfNode *a = root ? root->child : NULL; a; a = a->next) {
        const OfNode *g = of_child(a, "xdr:graphicFrame"), *from = of_child(a, "xdr:from"), *to = of_child(a, "xdr:to"), *ext = of_child(a, "xdr:ext");
        const char *id = of_attr(of_find(g, "a:graphic/a:graphicData/c:chart"), "r:id"), *target = rel_id(&rels, id);
        if (!a->name)
            continue;
        if (!g || !target) {
            x->b->lost |= g ? SH_LOST_CHARTS : SH_LOST_PICTURES;
            continue;
        }
        ShChart c;
        memset(&c, 0, sizeof c);
        c.col = whole(from, "xdr:col", SH_COLS - 1);
        c.row = whole(from, "xdr:row", SH_ROWS - 1);
        c.dx = emu(from, "xdr:colOff");
        c.dy = emu(from, "xdr:rowOff");
        if (to) {
            int col = whole(to, "xdr:col", SH_COLS - 1), row = whole(to, "xdr:row", SH_ROWS - 1);
            c.width = emu(to, "xdr:colOff") - c.dx;
            c.height = emu(to, "xdr:rowOff") - c.dy;
            for (int i = c.col; i < col && i < c.col + 500; i++) c.width += col_points(s, i);
            for (int i = c.row; i < row && i < c.row + 5000; i++) c.height += row_points(s, i);
        } else if (ext) {
            c.width = real(of_attr(ext, "cx"), 0) / EMU;
            c.height = real(of_attr(ext, "cy"), 0) / EMU;
        }
        if (c.width < 20) c.width = 360;
        if (c.height < 20) c.height = 216;
        if (read_chart(x, target, &c) != 0 || sh_set_chart(s, sh_charts(s), &c) != 0)
            x->b->lost |= SH_LOST_CHARTS;
    }
    rels_free(&rels);
    of_xml_free(t);
}

/* ---- Sheets */

static int cell_place(const char *t, int *row, int *col)
{
    ShRange r;
    if (!t || sh_parse_range(t, &r) != 0)
        return -1;
    *row = r.r0;
    *col = r.c0;
    return 0;
}

struct shared { struct expr *e; int row, col; };

static void read_cell(struct xread *x, ShSheet *s, const OfNode *c, int row, int col, struct shared **shared, int *nshared)
{
    const char *type = of_attr(c, "t");
    const OfNode *f = of_child(c, "x:f"), *v = of_child(c, "x:v");
    const char *raw = v && v->child && v->child->text ? v->child->text : "";
    ShValue got = { 0 };
    char *made = NULL;
    if (!type || !strcmp(type, "n")) {
        if (*raw) {
            got.type = SH_NUMBER;
            got.number = strtod(raw, NULL);
        }
    } else if (!strcmp(type, "s")) {
        long i = num(raw, -1);
        got.type = SH_TEXT;
        got.text = i >= 0 && i < x->nstr ? x->str[i] : "";
    } else if (!strcmp(type, "b")) {
        got.type = SH_BOOL;
        got.number = yes(raw, 0);
    } else if (!strcmp(type, "e")) {
        got.type = SH_ERROR;
        got.error = SH_ERR_VALUE;
        for (int i = 1; i <= SH_ERR_NA; i++)
            if (!strcmp(raw, sh_error_name(i)))
                got.error = i;
    } else if (!strcmp(type, "inlineStr")) {
        got.type = SH_TEXT;
        got.text = made = of_child(c, "x:is") ? item_text(x, of_child(c, "x:is")) : need(strdup(""));
    } else if (!strcmp(type, "d")) {    /* a date as ISO 8601 */
        char form[96], iso[64];
        snprintf(iso, sizeof iso, "%s", raw);
        size_t l = strlen(iso);
        if (l && iso[l - 1] == 'Z')
            iso[l - 1] = '\0';
        got.type = parse_number(x->b->lang, x->b->epoch, iso, &got.number, form) ? SH_NUMBER : SH_TEXT;
        got.text = raw;
    } else {                            /* "str": a formula's text */
        got.type = SH_TEXT;
        got.text = made = unescape(v ? of_text(v) : need(strdup("")));
    }
    if (f) {
        const char *kind = of_attr(f, "t"), *si = of_attr(f, "si");
        char *text = of_text(f);
        struct expr *e = NULL;
        if (kind && !strcmp(kind, "dataTable")) {
            e = NULL;
        } else if (text && *text) {
            const char *p = text + strspn(text, " \n");
            e = expr_parse(x->b, p, D_XLSX, NULL, 0);
            if (!e)
                e = need(expr_raw(p));
        }
        if (kind && !strcmp(kind, "shared") && si) {
            long i = num(si, -1);
            if (i >= 0 && i < 1000000) {
                if (i >= *nshared) {
                    *shared = need(realloc(*shared, (size_t)(i + 1) * sizeof **shared));
                    memset(*shared + *nshared, 0, (size_t)(i + 1 - *nshared) * sizeof **shared);
                    *nshared = (int)i + 1;
                }
                struct shared *h = &(*shared)[i];
                if (e && !h->e) {
                    h->e = need(expr_copy(e));
                    h->row = row;
                    h->col = col;
                } else if (!e && h->e) {
                    e = need(expr_copy(h->e));
                    expr_shift(e, row - h->row, col - h->col);
                }
            }
        }
        if (e) {
            /* One that spills into its neighbours is one cell's here. */
            e->array = kind && !strcmp(kind, "array");
            put_content(s, row, col, (struct content){ .kind = K_FORMULA, .expr = e });
            if (got.type != SH_EMPTY)
                set_result(cell_at(s, row, col), &got);
            free(text);
            free(made);
            return;
        }
        free(text);
    }
    if (got.type != SH_EMPTY)
        put_content(s, row, col, (struct content){ .kind = (uint8_t)got.type, .error = (uint8_t)got.error, .number = got.number,
                                                    .text = got.type == SH_TEXT ? need(strdup(got.text)) : NULL });
    free(made);
}

static double char_points(double w) { return floor(w * 7 + 0.5) * 0.75; }

static void read_sheet(struct xread *x, ShSheet *s, const char *part)
{
    ShBook *b = x->b;
    int grouped = 0;
    OfNode *t = of_xml_read(x->z, part);
    const OfNode *w = of_child(t, "x:worksheet"), *e;
    struct rels rels = read_rels(x, part);
    struct props *p = props_copy(s->p);
    const char *v;

    const OfNode *view = of_find(w, "x:sheetViews/x:sheetView"), *pane = of_child(view, "x:pane");
    p->nogrid = !yes(of_attr(view, "showGridLines"), 1);
    if ((e = of_child(w, "x:sheetFormatPr")) != NULL) {
        double h = real(of_attr(e, "defaultRowHeight"), 0), c = real(of_attr(e, "defaultColWidth"), 0);
        if (h > 0) p->height = h;
        p->width = c > 0 ? char_points(c) : char_points(real(of_attr(e, "baseColWidth"), 8) + 5.0 / 7 + 0.43);
    } else {
        p->width = 48;
        p->height = 15;
    }
    ShPage *g = &p->page;
    if ((e = of_child(w, "x:pageMargins")) != NULL) {
        g->left = real(of_attr(e, "left"), 0.7) * 72;
        g->right = real(of_attr(e, "right"), 0.7) * 72;
        g->top = real(of_attr(e, "top"), 0.75) * 72;
        g->bottom = real(of_attr(e, "bottom"), 0.75) * 72;
    }
    if ((e = of_child(w, "x:pageSetup")) != NULL) {
        static const struct { long id; double w, h; } papers[] = { { 1, 612, 792 }, { 5, 612, 1008 }, { 8, 841.9, 1190.6 }, { 9, 595.3, 841.9 }, { 11, 419.5, 595.3 } };
        long id = num(of_attr(e, "paperSize"), 9);
        for (size_t i = 0; i < sizeof papers / sizeof *papers; i++)
            if (papers[i].id == id) {
                g->width = papers[i].w;
                g->height = papers[i].h;
            }
        g->landscape = (v = of_attr(e, "orientation")) && !strcmp(v, "landscape");
        g->scale = among(num(of_attr(e, "scale"), 100), 10, 400) / 100.0;
        if (yes(of_attr(of_find(w, "x:sheetPr/x:pageSetUpPr"), "fitToPage"), 0)) {
            g->fit_width = among(num(of_attr(e, "fitToWidth"), 1), 0, 1000);
            g->fit_height = among(num(of_attr(e, "fitToHeight"), 1), 0, 10000);
        }
    }
    if ((e = of_child(w, "x:printOptions")) != NULL) {
        g->gridlines = yes(of_attr(e, "gridLines"), 0);
        g->headings = yes(of_attr(e, "headings"), 0);
        g->center = yes(of_attr(e, "horizontalCentered"), 0);
    }
    if ((e = of_child(w, "x:headerFooter")) != NULL) {
        char *a = of_text(of_child(e, "x:oddHeader")), *z = of_text(of_child(e, "x:oddFooter"));
        snprintf(g->header, sizeof g->header, "%s", a ? a : "");
        snprintf(g->footer, sizeof g->footer, "%s", z ? z : "");
        free(a);
        free(z);
    }
    if ((v = of_attr(of_child(w, "x:autoFilter"), "ref")) != NULL)
        p->filter = sh_parse_range(v, &p->fr) == 0;
    props_free(s->p);
    s->p = p;
    if (pane && (v = of_attr(pane, "state")) && !strncmp(v, "frozen", 6)) {
        s->frows = among(num(of_attr(pane, "ySplit"), 0), 0, 1000);
        s->fcols = among(num(of_attr(pane, "xSplit"), 0), 0, 200);
    }

    for (const OfNode *c = of_child(of_child(w, "x:cols"), "x:col"); c; c = of_next(c, "x:col")) {
        int from = among(num(of_attr(c, "min"), 1), 1, SH_COLS) - 1, to = among(num(of_attr(c, "max"), 1), 1, SH_COLS) - 1;
        double width = yes(of_attr(c, "hidden"), 0) ? -1 : of_attr(c, "width") ? char_points(real(of_attr(c, "width"), 0)) : 0;
        int style = style_at(x, of_attr(c, "style"));
        grouped |= num(of_attr(c, "outlineLevel"), 0) > 0;
        if (width == p->width)
            width = 0;
        for (int i = from; i <= to; i++)
            put_colprop(s, i, (float)width, style);
    }

    struct shared *shared = NULL;
    int nshared = 0, row = -1;
    for (const OfNode *r = of_child(of_child(w, "x:sheetData"), "x:row"); r; r = of_next(r, "x:row")) {
        long at = num(of_attr(r, "r"), row + 2) - 1;
        if (at < 0 || at >= SH_ROWS)
            continue;
        row = (int)at;
        double h = yes(of_attr(r, "hidden"), 0) ? -1 : yes(of_attr(r, "customHeight"), 0) ? real(of_attr(r, "ht"), 0) : 0;
        int style = yes(of_attr(r, "customFormat"), 0) ? style_at(x, of_attr(r, "s")) : 0;
        grouped |= num(of_attr(r, "outlineLevel"), 0) > 0;
        if (h != 0 || style)
            put_rowprop(s, row, (float)h, style);
        int col = -1;
        for (const OfNode *c = of_child(r, "x:c"); c; c = of_next(c, "x:c")) {
            int y = row, z = col + 1;
            if (of_attr(c, "r"))
                cell_place(of_attr(c, "r"), &y, &z);
            if (z >= SH_COLS)
                break;
            col = z;
            read_cell(x, s, c, row, col, &shared, &nshared);
            int st = style_at(x, of_attr(c, "s"));
            if (st != style_of(s, row, col))
                put_style(s, row, col, st);
        }
    }
    for (int i = 0; i < nshared; i++)
        expr_free(shared[i].e);
    free(shared);

    const OfNode *m = of_child(w, "x:mergeCells");
    int n = 0, cap = 0;
    ShRange *merge = NULL;
    for (m = of_child(m, "x:mergeCell"); m; m = of_next(m, "x:mergeCell")) {
        if (n == cap) {
            cap = cap ? cap * 2 : 16;
            merge = need(realloc(merge, (size_t)cap * sizeof *merge));
        }
        n += of_attr(m, "ref") && sh_parse_range(of_attr(m, "ref"), &merge[n]) == 0;
    }
    if (n)
        put_merges(s, merge, n);
    free(merge);

    if (of_child(w, "x:conditionalFormatting")) b->lost |= SH_LOST_CONDITIONAL;
    if (of_child(w, "x:dataValidations")) b->lost |= SH_LOST_VALIDATION;
    if (of_child(w, "x:hyperlinks")) b->lost |= SH_LOST_LINKS;
    if (grouped || of_child(w, "x:sheetProtection") || of_child(w, "x:protectedRanges") || of_child(w, "x:extLst") || of_child(w, "x:rowBreaks") || of_child(w, "x:colBreaks"))
        b->lost |= SH_LOST_OTHER;
    for (int i = 0; i < rels.n; i++) {
        if (!strcmp(rels.v[i].type, "comments") || !strcmp(rels.v[i].type, "threadedComment")) b->lost |= SH_LOST_COMMENTS;
        if (!strcmp(rels.v[i].type, "pivotTable")) b->lost |= SH_LOST_PIVOT;
        if (!strcmp(rels.v[i].type, "table")) b->lost |= SH_LOST_TABLES;
    }
    if ((v = rel_id(&rels, of_attr(of_child(w, "x:drawing"), "r:id"))) != NULL)
        read_drawing(x, s, v);
    rels_free(&rels);
    of_xml_free(t);
}

int xlsx_read(ShBook *b, const char *path, char *why, size_t n)
{
    struct xread x = { .b = b, .z = of_zip_open(path) };
    if (!x.z)
        return -1;
    int good = 0;
    struct rels top = read_rels(&x, ""), rels = { 0 };
    const char *part = rel_type(&top, "officeDocument");
    OfNode *t = part ? of_xml_read(x.z, part) : NULL;
    const OfNode *w = of_child(t, "x:workbook"), *sheets = of_child(w, "x:sheets");
    if (!w || !of_child(sheets, "x:sheet")) {
        if (n)
            snprintf(why, n, "%s", part && t ? "not a spreadsheet" : "the file is damaged");
        goto out;
    }
    rels = read_rels(&x, part);
    if (yes(of_attr(of_child(w, "x:workbookPr"), "date1904"), 0))
        b->epoch = 1462;
    if (rel_type(&rels, "vbaProject"))
        b->lost |= SH_LOST_MACROS;
    read_theme(&x, rel_type(&rels, "theme"));
    read_strings(&x, rel_type(&rels, "sharedStrings"));
    read_styles(&x, rel_type(&rels, "styles"));

    /* All sheets first: formulas name them. */
    int count = 0;
    for (const OfNode *e = of_child(sheets, "x:sheet"); e && count < 1000; e = of_next(e, "x:sheet"), count++) {
        const char *name = of_attr(e, "name"), *state = of_attr(e, "state");
        ShSheet *s;
        if (!count) {
            s = b->sheet[0];
            if (name)
                sh_sheet_rename(s, name);
        } else if (!(s = sh_sheet_add(b, -1, name)) && !(s = sh_sheet_add(b, -1, NULL))) {
            break;
        }
        s->p->hidden = state && strcmp(state, "visible");
    }
    for (const OfNode *d = of_child(of_child(w, "x:definedNames"), "x:definedName"); d; d = of_next(d, "x:definedName")) {
        const char *name = of_attr(d, "name"), *own = of_attr(d, "localSheetId");
        ShSheet *s = own ? sh_sheet(b, (int)num(own, -1)) : NULL;
        char *text = of_text(d);
        if (name && text && !strcmp(name, "_xlnm.Print_Area"))
            b->lost |= SH_LOST_OTHER;
        if (name && text && !strncmp(name, "_xlnm.", 6)) {
            struct ref r;               /* "Sheet1!$A:$B,Sheet1!$1:$2" */
            const char *p = text;
            for (int i = 0; s && !strcmp(name + 6, "Print_Titles") && i < 2; i++) {
                size_t l = ref_parse(b, p, D_XLSX, &r);
                if (l && r.flags & R_ROWS) {
                    s->p->page.title0 = r.r0;
                    s->p->page.title1 = r.r1;
                }
                p += l;
                p += *p == ',';
            }
        } else if (name && text && *text) {
            struct expr *e = expr_parse(b, text, D_XLSX, NULL, 0);
            if (e) {
                b->name = need(realloc(b->name, (size_t)(b->nname + 1) * sizeof *b->name));
                b->name[b->nname++] = (struct named){ need(strdup(name)), s, e };
            }
        }
        free(text);
    }
    int i = 0;
    for (const OfNode *e = of_child(sheets, "x:sheet"); e && i < b->nsheet; e = of_next(e, "x:sheet"), i++) {
        const char *target = rel_id(&rels, of_attr(e, "r:id"));
        if (target)
            read_sheet(&x, b->sheet[i], target);
    }
    for (i = 0; i < b->nsheet && b->sheet[i]->p->hidden; i++)
        ;
    if (i == b->nsheet)
        b->sheet[0]->p->hidden = 0;
    good = 1;
out:
    of_xml_free(t);
    rels_free(&top);
    rels_free(&rels);
    for (int k = 0; k < x.nstr; k++)
        free(x.str[k]);
    free(x.str);
    free(x.xf);
    of_zip_close(x.z);
    return good ? 0 : -1;
}

/* ---- Writing ------------------------------------------------------------------------ */

#define HEAD "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
#define MAIN "http://schemas.openxmlformats.org/spreadsheetml/2006/main"
#define DOC  "http://schemas.openxmlformats.org/officeDocument/2006/relationships"

struct strings { const char **v; int n, cap; int *hash, size; long uses; };

static int string_id(struct strings *t, const char *s)
{
    if (t->n * 2 >= t->size) {
        t->size = t->size ? t->size * 2 : 1024;
        free(t->hash);
        t->hash = need(malloc((size_t)t->size * sizeof *t->hash));
        for (int i = 0; i < t->size; i++)
            t->hash[i] = -1;
        for (int i = 0; i < t->n; i++) {
            unsigned h = 5381;
            for (const char *p = t->v[i]; *p; p++)
                h = h * 33 + (unsigned char)*p;
            while (t->hash[h % (unsigned)t->size] >= 0)
                h++;
            t->hash[h % (unsigned)t->size] = i;
        }
    }
    unsigned h = 5381;
    for (const char *p = s; *p; p++)
        h = h * 33 + (unsigned char)*p;
    t->uses++;
    for (; t->hash[h % (unsigned)t->size] >= 0; h++)
        if (!strcmp(t->v[t->hash[h % (unsigned)t->size]], s))
            return t->hash[h % (unsigned)t->size];
    if (t->n == t->cap) {
        t->cap = t->cap ? t->cap * 2 : 256;
        t->v = need(realloc(t->v, (size_t)t->cap * sizeof *t->v));
    }
    t->v[t->n] = s;
    t->hash[h % (unsigned)t->size] = t->n;
    return t->n++;
}

static int add(OfZipOut *z, const char *name, OfOut *o)
{
    int bad = o->failed || of_zip_add(z, name, o->p, o->n, 1) != 0;
    free(o->p);
    memset(o, 0, sizeof *o);
    return bad ? -1 : 0;
}

static void put_expr(OfOut *o, const ShBook *b, const struct expr *e)
{
    struct out t = { 0 };
    expr_print(&t, b, e, D_XLSX);
    out_bytes(&t, "", 1);
    of_put_text(o, t.p ? t.p : "");
    free(t.p);
}
static void put_num(OfOut *o, double v)
{
    char t[64];
    num_text(v, t, sizeof t, '.');
    of_put(o, t);
}

/* Fonts, fills and borders are written once each and named by number. */
struct pieces { char **v; int n; };
static int piece_id(struct pieces *p, OfOut *o)
{
    of_put(o, "");
    for (int i = 0; i < p->n; i++)
        if (!strcmp(p->v[i], o->p)) {
            free(o->p);
            memset(o, 0, sizeof *o);
            return i;
        }
    p->v = need(realloc(p->v, (size_t)(p->n + 1) * sizeof *p->v));
    p->v[p->n] = need(o->p);
    memset(o, 0, sizeof *o);
    return p->n++;
}
static void put_pieces(OfOut *o, const char *name, struct pieces *p)
{
    of_putf(o, "<%s count=\"%d\">", name, p->n);
    for (int i = 0; i < p->n; i++) {
        of_put(o, p->v[i]);
        free(p->v[i]);
    }
    of_putf(o, "</%s>", name);
    free(p->v);
}

static void write_styles(const ShBook *b, OfOut *o)
{
    static const char *const lines[] = { "none", "thin", "medium", "thick", "dashed", "dotted", "double" };
    static const char *const sides[] = { "left", "right", "top", "bottom" };
    static const char *const aligns[] = { NULL, "left", "center", "right", "justify" };
    struct pieces font = { 0 }, fill = { 0 }, border = { 0 }, format = { 0 };
    OfOut x = { 0 }, t = { 0 };
    of_put(&t, "<fill><patternFill patternType=\"none\"/></fill>");
    piece_id(&fill, &t);
    of_put(&t, "<fill><patternFill patternType=\"gray125\"/></fill>");
    piece_id(&fill, &t);
    for (int i = 0; i < b->nstyle; i++) {
        const ShStyle *s = &b->style[i];
        of_putf(&t, "<font>%s%s%s%s<sz val=\"%g\"/>", s->bold ? "<b/>" : "", s->italic ? "<i/>" : "", s->strike ? "<strike/>" : "",
                s->underline ? "<u/>" : "", s->size > 0 ? s->size : b->size);
        if (s->color >= 0)
            of_putf(&t, "<color rgb=\"FF%06lX\"/>", s->color & 0xFFFFFF);
        of_put(&t, "<name val=\"");
        of_put_text(&t, *s->font ? s->font : b->font);
        of_put(&t, "\"/></font>");
        int f = piece_id(&font, &t), l = 0;
        if (s->fill >= 0) {
            of_putf(&t, "<fill><patternFill patternType=\"solid\"><fgColor rgb=\"FF%06lX\"/><bgColor indexed=\"64\"/></patternFill></fill>", s->fill & 0xFFFFFF);
            l = piece_id(&fill, &t);
        }
        of_put(&t, "<border>");
        for (int k = 0; k < 4; k++) {
            if (s->border[k].line)
                of_putf(&t, "<%s style=\"%s\"><color rgb=\"FF%06X\"/></%s>", sides[k], lines[s->border[k].line % 7], (unsigned)s->border[k].color & 0xFFFFFF, sides[k]);
            else
                of_putf(&t, "<%s/>", sides[k]);
        }
        of_put(&t, "<diagonal/></border>");
        int d = piece_id(&border, &t), id = 0;
        if (*s->format) {
            of_put_text(&t, s->format);
            id = 164 + piece_id(&format, &t);
            if (!strcmp(s->format, "@"))
                id = 49;
        }
        of_putf(&x, "<xf numFmtId=\"%d\" fontId=\"%d\" fillId=\"%d\" borderId=\"%d\" xfId=\"0\"%s%s%s%s", id, f, l, d, id ? " applyNumberFormat=\"1\"" : "",
                f ? " applyFont=\"1\"" : "", l ? " applyFill=\"1\"" : "", d ? " applyBorder=\"1\"" : "");
        if (s->align || s->valign || s->wrap || s->indent || s->unlocked) {
            of_put(&x, " applyAlignment=\"1\"><alignment");
            if (aligns[s->align % 5]) of_putf(&x, " horizontal=\"%s\"", aligns[s->align % 5]);
            if (s->valign) of_putf(&x, " vertical=\"%s\"", s->valign == SH_VALIGN_TOP ? "top" : "center");
            if (s->wrap) of_put(&x, " wrapText=\"1\"");
            if (s->indent) of_putf(&x, " indent=\"%d\"", s->indent);
            of_putf(&x, "/>%s</xf>", s->unlocked ? "<protection locked=\"0\"/>" : "");
        } else {
            of_put(&x, "/>");
        }
    }
    of_put(&x, "");
    of_put(o, HEAD "<styleSheet xmlns=\"" MAIN "\">");
    if (format.n) {
        of_putf(o, "<numFmts count=\"%d\">", format.n);
        for (int i = 0; i < format.n; i++) {
            of_putf(o, "<numFmt numFmtId=\"%d\" formatCode=\"", 164 + i);
            of_put(o, format.v[i]);
            of_put(o, "\"/>");
            free(format.v[i]);
        }
        of_put(o, "</numFmts>");
    }
    free(format.v);
    put_pieces(o, "fonts", &font);
    put_pieces(o, "fills", &fill);
    put_pieces(o, "borders", &border);
    of_putf(o, "<cellStyleXfs count=\"1\"><xf numFmtId=\"0\" fontId=\"0\" fillId=\"0\" borderId=\"0\"/></cellStyleXfs><cellXfs count=\"%d\">", b->nstyle);
    of_put(o, x.p);
    of_put(o, "</cellXfs><cellStyles count=\"1\"><cellStyle name=\"Normal\" xfId=\"0\" builtinId=\"0\"/></cellStyles></styleSheet>");
    o->failed |= x.failed;
    free(x.p);
}

static double chars(double points) { return floor(points / 0.75 / 7 * 256 + 0.5) / 256; }

static void write_cell(const ShBook *b, OfOut *o, const struct cell *c, struct strings *strings)
{
    char name[24];
    sh_cell_name(c->row, c->col, 0, name);
    of_putf(o, "<c r=\"%s\"", name);
    if (c->style)
        of_putf(o, " s=\"%d\"", c->style);
    ShValue v = sh_value(c->sheet, c->row, c->col);
    if (c->k.kind == K_FORMULA) {
        int bad = v.type == SH_ERROR;
        of_put(o, bad ? " t=\"e\"" : v.type == SH_TEXT ? " t=\"str\"" : v.type == SH_BOOL ? " t=\"b\"" : "");
        if (c->k.expr->array)
            of_putf(o, "><f t=\"array\" ref=\"%s\">", name);
        else
            of_put(o, "><f>");
        put_expr(o, b, c->k.expr);
        of_put(o, "</f>");
        if (v.type != SH_EMPTY) {
            of_put(o, "<v>");
            if (bad) of_put(o, sh_error_name(v.error == SH_ERR_CIRC ? SH_ERR_REF : v.error));
            else if (v.type == SH_TEXT) of_put_text(o, v.text);
            else put_num(o, v.number);
            of_put(o, "</v>");
        }
        of_put(o, "</c>");
        return;
    }
    switch (v.type) {
    case SH_NUMBER:
        of_put(o, "><v>");
        put_num(o, v.number);
        break;
    case SH_TEXT: of_putf(o, " t=\"s\"><v>%d", string_id(strings, v.text)); break;
    case SH_BOOL: of_putf(o, " t=\"b\"><v>%d", v.number != 0); break;
    case SH_ERROR: of_putf(o, " t=\"e\"><v>%s", sh_error_name(v.error)); break;
    default: of_put(o, "/>"); return;
    }
    of_put(o, "</v></c>");
}

static void write_sheet(ShSheet *s, OfOut *o, struct strings *strings, int selected)
{
    const ShBook *b = s->book;
    const struct props *p = s->p;
    const ShPage *g = &p->page;
    char name[24], other[24];
    of_put(o, HEAD "<worksheet xmlns=\"" MAIN "\" xmlns:r=\"" DOC "\">");
    if (g->fit_width || g->fit_height)
        of_put(o, "<sheetPr><pageSetUpPr fitToPage=\"1\"/></sheetPr>");
    of_putf(o, "<sheetViews><sheetView%s%s workbookViewId=\"0\"", p->nogrid ? " showGridLines=\"0\"" : "", selected ? " tabSelected=\"1\"" : "");
    if (s->frows || s->fcols) {
        const char *pane = s->frows && s->fcols ? "bottomRight" : s->frows ? "bottomLeft" : "topRight";
        sh_cell_name(s->frows, s->fcols, 0, name);
        of_put(o, "><pane");
        if (s->fcols) of_putf(o, " xSplit=\"%d\"", s->fcols);
        if (s->frows) of_putf(o, " ySplit=\"%d\"", s->frows);
        of_putf(o, " topLeftCell=\"%s\" activePane=\"%s\" state=\"frozen\"/><selection pane=\"%s\"/></sheetView></sheetViews>", name, pane, pane);
    } else {
        of_put(o, "/></sheetViews>");
    }
    of_putf(o, "<sheetFormatPr defaultColWidth=\"%.8g\" defaultRowHeight=\"%g\"/>", chars(p->width), p->height);
    int open = 0;
    for (int i = 0, j; i < s->ncol; i = j) {
        const struct colprop *c = &s->col[i];
        for (j = i + 1; j < s->ncol && s->col[j].width == c->width && s->col[j].style == c->style; j++)
            ;
        if (c->width == 0 && !c->style)
            continue;
        of_putf(o, "%s<col min=\"%d\" max=\"%d\" width=\"%.8g\"", open++ ? "" : "<cols>", i + 1, j, chars(c->width > 0 ? c->width : p->width));
        if (c->style) of_putf(o, " style=\"%d\"", c->style);
        of_put(o, c->width < 0 ? " hidden=\"1\"/>" : c->width > 0 ? " customWidth=\"1\"/>" : "/>");
    }
    of_put(o, open ? "</cols><sheetData>" : "<sheetData>");
    for (int i = 0; i < s->nrow; i++) {
        const struct row *r = s->row[i];
        if (!r || (!r->n && r->height == 0 && !r->style))
            continue;
        of_putf(o, "<row r=\"%d\"", i + 1);
        if (r->style) of_putf(o, " s=\"%d\" customFormat=\"1\"", r->style);
        if (r->height < 0) of_put(o, " hidden=\"1\"");
        else if (r->height > 0) of_putf(o, " ht=\"%g\" customHeight=\"1\"", r->height);
        of_put(o, ">");
        for (int j = 0; j < r->n; j++)
            write_cell(b, o, r->cell[j], strings);
        of_put(o, "</row>");
    }
    of_put(o, "</sheetData>");
    if (p->filter) {
        of_putf(o, "<autoFilter ref=\"%s:", sh_cell_name(p->fr.r0, p->fr.c0, 0, name));
        of_putf(o, "%s\"/>", sh_cell_name(p->fr.r1, p->fr.c1, 0, name));
    }
    if (s->nmerge) {
        of_putf(o, "<mergeCells count=\"%d\">", s->nmerge);
        for (int i = 0; i < s->nmerge; i++)
            of_putf(o, "<mergeCell ref=\"%s:%s\"/>", sh_cell_name(s->merge[i].r0, s->merge[i].c0, 0, name), sh_cell_name(s->merge[i].r1, s->merge[i].c1, 0, other));
        of_put(o, "</mergeCells>");
    }
    if (g->gridlines || g->headings || g->center)
        of_putf(o, "<printOptions%s%s%s/>", g->center ? " horizontalCentered=\"1\"" : "", g->headings ? " headings=\"1\"" : "", g->gridlines ? " gridLines=\"1\"" : "");
    of_putf(o, "<pageMargins left=\"%.6g\" right=\"%.6g\" top=\"%.6g\" bottom=\"%.6g\" header=\"0.3\" footer=\"0.3\"/>", g->left / 72, g->right / 72, g->top / 72, g->bottom / 72);
    int paper = g->width > 800 ? 8 : fabs(g->width - 612) < 3 ? g->height > 900 ? 5 : 1 : g->width < 500 ? 11 : 9;
    of_putf(o, "<pageSetup paperSize=\"%d\"", paper);
    if (g->scale != 1) of_putf(o, " scale=\"%d\"", among((long)(g->scale * 100 + 0.5), 10, 400));
    if (g->fit_width || g->fit_height) of_putf(o, " fitToWidth=\"%d\" fitToHeight=\"%d\"", g->fit_width, g->fit_height);
    of_putf(o, " orientation=\"%s\"/>", g->landscape ? "landscape" : "portrait");
    if (*g->header || *g->footer) {
        of_put(o, "<headerFooter><oddHeader>");
        of_put_text(o, g->header);
        of_put(o, "</oddHeader><oddFooter>");
        of_put_text(o, g->footer);
        of_put(o, "</oddFooter></headerFooter>");
    }
    if (p->nchart)
        of_put(o, "<drawing r:id=\"rId1\"/>");
    of_put(o, "</worksheet>");
}

/* ---- Charts */

#define CHART "http://schemas.openxmlformats.org/drawingml/2006/chart"
#define DRAW  "http://schemas.openxmlformats.org/drawingml/2006/main"

/* A range and the values it has now, so that a reader need not calculate. */
static void put_range(OfOut *o, const ShSheet *own, const struct expr *e, int text)
{
    const ShBook *b = own->book;
    const struct ref *r = &e->root->ref;
    const ShSheet *s = r->sheet ? r->sheet : own;
    if (e->root->op != X_REF || r->flags & R_BAD)
        return;
    struct ref full = *r;
    full.sheet = (ShSheet *)(uintptr_t)s;
    full.flags |= R_ABS_R0 | R_ABS_C0 | R_ABS_R1 | R_ABS_C1;
    struct out t = { 0 };
    ref_print(&t, &full, D_XLSX);
    out_bytes(&t, "", 1);
    of_putf(o, "<c:%s><c:f>", text ? "strRef" : "numRef");
    of_put_text(o, t.p ? t.p : "");
    free(t.p);
    (void)b;
    int rows, cols, n = 0;
    sh_used(s, &rows, &cols);
    int r1 = r->r1 < rows ? r->r1 : rows - 1, c1 = r->c1 < cols ? r->c1 : cols - 1;
    long count = r1 >= r->r0 && c1 >= r->c0 ? (long)(r1 - r->r0 + 1) * (c1 - r->c0 + 1) : 0;
    of_putf(o, "</c:f><c:%s>%s<c:ptCount val=\"%ld\"/>", text ? "strCache" : "numCache", text ? "" : "<c:formatCode>General</c:formatCode>", count > 32000 ? 32000 : count);
    for (int i = r->r0; i <= r1 && n < 32000; i++)
        for (int j = r->c0; j <= c1 && n < 32000; j++, n++) {
            ShValue v = sh_value(s, i, j);
            if (text ? v.type == SH_EMPTY : v.type != SH_NUMBER)
                continue;
            of_putf(o, "<c:pt idx=\"%d\"><c:v>", n);
            if (text) {
                char shown[SH_SHOWN];
                sh_shown(s, i, j, shown, sizeof shown, NULL);
                of_put_text(o, shown);
            } else {
                put_num(o, v.number);
            }
            of_put(o, "</c:v></c:pt>");
        }
    of_putf(o, "</c:%s></c:%s>", text ? "strCache" : "numCache", text ? "strRef" : "numRef");
}

static void put_title(OfOut *o, const char *t)
{
    if (!*t)
        return;
    of_put(o, "<c:title><c:tx><c:rich><a:bodyPr/><a:p><a:r><a:t>");
    of_put_text(o, t);
    of_put(o, "</a:t></a:r></a:p></c:rich></c:tx><c:overlay val=\"0\"/></c:title>");
}

static void write_chart(const ShSheet *s, const struct chart *c, OfOut *o)
{
    static const char *const kinds[] = { "barChart", "barChart", "lineChart", "areaChart", "pieChart", "scatterChart" };
    int type = c->c.type, scatter = type == SH_SCATTER_CHART, pie = type == SH_PIE_CHART, bar = type == SH_BARS_CHART || type == SH_COLUMNS_CHART;
    of_put(o, HEAD "<c:chartSpace xmlns:c=\"" CHART "\" xmlns:a=\"" DRAW "\" xmlns:r=\"" DOC "\"><c:roundedCorners val=\"0\"/><c:chart>");
    put_title(o, c->c.title);
    of_putf(o, "<c:autoTitleDeleted val=\"%d\"/><c:plotArea><c:layout/><c:%s>", !*c->c.title, kinds[type]);
    if (bar)
        of_putf(o, "<c:barDir val=\"%s\"/>", type == SH_BARS_CHART ? "bar" : "col");
    if (scatter)
        of_put(o, "<c:scatterStyle val=\"lineMarker\"/>");
    else if (!pie)
        of_putf(o, "<c:grouping val=\"%s\"/>", c->c.stacked == SH_STACKED ? "stacked" : c->c.stacked == SH_PERCENT ? "percentStacked" : bar ? "clustered" : "standard");
    of_putf(o, "<c:varyColors val=\"%d\"/>", pie);
    for (int k = 0; k < c->c.n; k++) {
        const struct expr *name = c->e[k][0], *values = c->e[k][1], *labels = c->e[k][2];
        of_putf(o, "<c:ser><c:idx val=\"%d\"/><c:order val=\"%d\"/>", k, k);
        if (name && name->root->op == X_REF) {
            of_put(o, "<c:tx>");
            put_range(o, s, name, 1);
            of_put(o, "</c:tx>");
        } else if (name && name->root->op == X_STR) {
            of_put(o, "<c:tx><c:v>");
            of_put_text(o, name->root->str);
            of_put(o, "</c:v></c:tx>");
        }
        long rgb = c->c.series[k].color >= 0 ? c->c.series[k].color : sh_chart_color(k);
        if (scatter)
            of_putf(o, "<c:spPr><a:ln w=\"19050\"><a:noFill/></a:ln></c:spPr><c:marker><c:symbol val=\"circle\"/><c:size val=\"6\"/><c:spPr><a:solidFill><a:srgbClr val=\"%06lX\"/></a:solidFill></c:spPr></c:marker>", rgb);
        else if (type == SH_LINE_CHART)
            of_putf(o, "<c:spPr><a:ln w=\"28575\"><a:solidFill><a:srgbClr val=\"%06lX\"/></a:solidFill></a:ln></c:spPr>", rgb);
        else if (!pie)
            of_putf(o, "<c:spPr><a:solidFill><a:srgbClr val=\"%06lX\"/></a:solidFill></c:spPr>", rgb);
        if (bar)
            of_put(o, "<c:invertIfNegative val=\"0\"/>");
        if (type == SH_LINE_CHART)
            of_put(o, "<c:marker><c:symbol val=\"none\"/></c:marker>");
        if (labels) {
            int text = 1;
            if (scatter)
                text = 0;
            of_put(o, scatter ? "<c:xVal>" : "<c:cat>");
            put_range(o, s, labels, text);
            of_put(o, scatter ? "</c:xVal>" : "</c:cat>");
        }
        if (values) {
            of_put(o, scatter ? "<c:yVal>" : "<c:val>");
            put_range(o, s, values, 0);
            of_put(o, scatter ? "</c:yVal>" : "</c:val>");
        }
        if (scatter || type == SH_LINE_CHART)
            of_put(o, "<c:smooth val=\"0\"/>");
        of_put(o, "</c:ser>");
    }
    if (bar)
        of_putf(o, "<c:gapWidth val=\"60\"/>%s", c->c.stacked ? "<c:overlap val=\"100\"/>" : "");
    if (type == SH_LINE_CHART)
        of_put(o, "<c:marker val=\"1\"/>");
    if (pie) {
        of_put(o, "<c:firstSliceAng val=\"0\"/></c:pieChart>");
    } else {
        of_putf(o, "<c:axId val=\"1001\"/><c:axId val=\"1002\"/></c:%s>", kinds[type]);
        for (int i = 0; i < 2; i++) {
            const char *ax = scatter || i ? "valAx" : "catAx";
            int left = (type == SH_BARS_CHART) != i;
            of_putf(o, "<c:%s><c:axId val=\"%d\"/><c:scaling><c:orientation val=\"minMax\"/></c:scaling><c:delete val=\"0\"/><c:axPos val=\"%s\"/>", ax, 1001 + i, left ? "l" : "b");
            if (i)
                of_put(o, "<c:majorGridlines><c:spPr><a:ln w=\"6350\"><a:solidFill><a:srgbClr val=\"D9D9D9\"/></a:solidFill></a:ln></c:spPr></c:majorGridlines>");
            put_title(o, i ? c->c.ytitle : c->c.xtitle);
            of_putf(o, "<c:numFmt formatCode=\"General\" sourceLinked=\"1\"/><c:majorTickMark val=\"out\"/><c:minorTickMark val=\"none\"/><c:tickLblPos val=\"nextTo\"/><c:crossAx val=\"%d\"/><c:crosses val=\"autoZero\"/></c:%s>", 1002 - i, ax);
        }
    }
    of_put(o, "</c:plotArea>");
    if (c->c.legend)
        of_put(o, "<c:legend><c:legendPos val=\"r\"/><c:overlay val=\"0\"/></c:legend>");
    of_put(o, "<c:plotVisOnly val=\"1\"/><c:dispBlanksAs val=\"gap\"/></c:chart></c:chartSpace>");
}

static void write_drawing(const struct props *p, OfOut *o)
{
    of_put(o, HEAD "<xdr:wsDr xmlns:xdr=\"http://schemas.openxmlformats.org/drawingml/2006/spreadsheetDrawing\" xmlns:a=\"" DRAW "\">");
    for (int i = 0; i < p->nchart; i++) {
        const ShChart *c = &p->chart[i].c;
        of_putf(o, "<xdr:oneCellAnchor><xdr:from><xdr:col>%d</xdr:col><xdr:colOff>%.0f</xdr:colOff><xdr:row>%d</xdr:row><xdr:rowOff>%.0f</xdr:rowOff></xdr:from>"
                   "<xdr:ext cx=\"%.0f\" cy=\"%.0f\"/><xdr:graphicFrame macro=\"\"><xdr:nvGraphicFramePr><xdr:cNvPr id=\"%d\" name=\"Chart %d\"/><xdr:cNvGraphicFramePr/></xdr:nvGraphicFramePr>"
                   "<xdr:xfrm><a:off x=\"0\" y=\"0\"/><a:ext cx=\"0\" cy=\"0\"/></xdr:xfrm><a:graphic><a:graphicData uri=\"" CHART "\">"
                   "<c:chart xmlns:c=\"" CHART "\" xmlns:r=\"" DOC "\" r:id=\"rId%d\"/></a:graphicData></a:graphic></xdr:graphicFrame><xdr:clientData/></xdr:oneCellAnchor>",
                c->col, c->dx * EMU, c->row, c->dy * EMU, c->width * EMU, c->height * EMU, i + 2, i + 1, i + 1);
    }
    of_put(o, "</xdr:wsDr>");
}

#define RELS "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
#define PART "<Override PartName=\"/xl/%s\" ContentType=\"application/vnd.openxmlformats-officedocument.%s+xml\"/>"

int xlsx_write(ShBook *b, const char *path)
{
    OfZipOut *z = of_zip_create(path);
    OfOut o = { 0 }, types = { 0 }, rels = { 0 };
    struct strings strings = { 0 };
    char name[80];
    int bad = 0, chart = 0;
    if (!z)
        return -1;
    of_put(&types, HEAD "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\"><Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
                        "<Default Extension=\"xml\" ContentType=\"application/xml\"/>");
    of_putf(&types, PART, "workbook.xml", "spreadsheetml.sheet.main");
    of_putf(&types, PART, "styles.xml", "spreadsheetml.styles");
    of_putf(&types, PART, "sharedStrings.xml", "spreadsheetml.sharedStrings");
    of_put(&o, HEAD RELS "<Relationship Id=\"rId1\" Type=\"" DOC "/officeDocument\" Target=\"xl/workbook.xml\"/></Relationships>");
    bad |= add(z, "_rels/.rels", &o);

    int selected = 0;
    while (selected < b->nsheet - 1 && b->sheet[selected]->p->hidden)
        selected++;
    of_put(&rels, HEAD RELS);
    for (int i = 0; i < b->nsheet; i++) {
        ShSheet *s = b->sheet[i];
        snprintf(name, sizeof name, "worksheets/sheet%d.xml", i + 1);
        of_putf(&types, PART, name, "spreadsheetml.worksheet");
        of_putf(&rels, "<Relationship Id=\"rId%d\" Type=\"" DOC "/worksheet\" Target=\"%s\"/>", i + 1, name);
        write_sheet(s, &o, &strings, i == selected);
        snprintf(name, sizeof name, "xl/worksheets/sheet%d.xml", i + 1);
        bad |= add(z, name, &o);
        if (!s->p->nchart)
            continue;
        snprintf(name, sizeof name, "drawings/drawing%d.xml", i + 1);
        of_putf(&types, PART, name, "drawing");
        of_putf(&o, HEAD RELS "<Relationship Id=\"rId1\" Type=\"" DOC "/drawing\" Target=\"../%s\"/></Relationships>", name);
        snprintf(name, sizeof name, "xl/worksheets/_rels/sheet%d.xml.rels", i + 1);
        bad |= add(z, name, &o);
        write_drawing(s->p, &o);
        snprintf(name, sizeof name, "xl/drawings/drawing%d.xml", i + 1);
        bad |= add(z, name, &o);
        OfOut r = { 0 };
        of_put(&r, HEAD RELS);
        for (int k = 0; k < s->p->nchart; k++) {
            snprintf(name, sizeof name, "charts/chart%d.xml", ++chart);
            of_putf(&types, PART, name, "drawingml.chart");
            of_putf(&r, "<Relationship Id=\"rId%d\" Type=\"" DOC "/chart\" Target=\"../%s\"/>", k + 1, name);
            write_chart(s, &s->p->chart[k], &o);
            snprintf(name, sizeof name, "xl/charts/chart%d.xml", chart);
            bad |= add(z, name, &o);
        }
        of_put(&r, "</Relationships>");
        snprintf(name, sizeof name, "xl/drawings/_rels/drawing%d.xml.rels", i + 1);
        bad |= add(z, name, &r);
    }
    of_putf(&rels, "<Relationship Id=\"rId%d\" Type=\"" DOC "/styles\" Target=\"styles.xml\"/><Relationship Id=\"rId%d\" Type=\"" DOC "/sharedStrings\" Target=\"sharedStrings.xml\"/></Relationships>",
            b->nsheet + 1, b->nsheet + 2);
    bad |= add(z, "xl/_rels/workbook.xml.rels", &rels);

    of_putf(&o, HEAD "<workbook xmlns=\"" MAIN "\" xmlns:r=\"" DOC "\"><workbookPr%s/><bookViews><workbookView activeTab=\"%d\"/></bookViews><sheets>",
            b->epoch != 0 ? " date1904=\"1\"" : "", selected);
    for (int i = 0; i < b->nsheet; i++) {
        of_put(&o, "<sheet name=\"");
        of_put_text(&o, b->sheet[i]->name);
        of_putf(&o, "\" sheetId=\"%d\"%s r:id=\"rId%d\"/>", i + 1, b->sheet[i]->p->hidden ? " state=\"hidden\"" : "", i + 1);
    }
    of_put(&o, "</sheets>");
    int any = 0;
    for (int i = 0; i < b->nname; i++) {
        int own = b->name[i].sheet ? sh_sheet_index(b->name[i].sheet) : -1;
        if (b->name[i].sheet && own < 0)
            continue;
        of_put(&o, any++ ? "<definedName name=\"" : "<definedNames><definedName name=\"");
        of_put_text(&o, b->name[i].name);
        if (own >= 0)
            of_putf(&o, "\" localSheetId=\"%d", own);
        of_put(&o, "\">");
        put_expr(&o, b, b->name[i].expr);
        of_put(&o, "</definedName>");
    }
    for (int i = 0; i < b->nsheet; i++) {
        const ShPage *g = &b->sheet[i]->p->page;
        if (g->title0 < 0)
            continue;
        struct ref r = { b->sheet[i], g->title0, 0, g->title1, SH_COLS - 1, R_AREA | R_ROWS | R_ABS_R0 | R_ABS_R1 };
        struct out t = { 0 };
        ref_print(&t, &r, D_XLSX);
        out_bytes(&t, "", 1);
        of_putf(&o, "%s<definedName name=\"_xlnm.Print_Titles\" localSheetId=\"%d\">", any++ ? "" : "<definedNames>", i);
        of_put_text(&o, t.p ? t.p : "");
        free(t.p);
        of_put(&o, "</definedName>");
    }
    of_putf(&o, "%s<calcPr fullCalcOnLoad=\"1\"/></workbook>", any ? "</definedNames>" : "");
    bad |= add(z, "xl/workbook.xml", &o);
    write_styles(b, &o);
    bad |= add(z, "xl/styles.xml", &o);
    of_putf(&o, HEAD "<sst xmlns=\"" MAIN "\" count=\"%ld\" uniqueCount=\"%d\">", strings.uses, strings.n);
    for (int i = 0; i < strings.n; i++) {
        of_put(&o, "<si><t xml:space=\"preserve\">");
        of_put_text(&o, strings.v[i]);
        of_put(&o, "</t></si>");
    }
    of_put(&o, "</sst>");
    bad |= add(z, "xl/sharedStrings.xml", &o);
    of_put(&types, "</Types>");
    bad |= add(z, "[Content_Types].xml", &types);
    free(strings.v);
    free(strings.hash);
    if (of_zip_finish(z) != 0 || bad) {
        remove(path);
        return -1;
    }
    return 0;
}
