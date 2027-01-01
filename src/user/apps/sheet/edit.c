/*
 * edit.c - typing into a cell. One text, shown twice: over the cell and in
 * the formula bar; either may have the mouse.
 *
 * Started by typing, the arrows end it and go to the next cell; started
 * with F2, a double click or in the bar, they move in the text. In a
 * formula, where an operand is wanted, arrows and clicks put in the cells
 * they point at.
 */
#include <ctype.h>
#include <math.h>

#include "app.h"
#include "clip.h"

#define REFS 32
#define HINTS 8

static const uint32_t colors[] = { 0xFF1F6FD0, 0xFFD0461F, 0xFF7A3FC0, 0xFF1C8A3C, 0xFFB0307A, 0xFF9A6A00 };

static struct {
    int on, inside;                     /* inside: arrows move in the text */
    ShSheet *s;
    int row, col;
    char *t;
    size_t n, cap, caret, mark;
    int pointed;                        /* the reference at ref_a..ref_b came from pointing: the next replaces it */
    size_t ref_a, ref_b;
    ShSheet *ps;                        /* where the arrows point */
    int prow, pcol, prow2, pcol2;
    struct { ShSheet *s; ShRange r; size_t a, b; uint32_t color; } ref[REFS];
    int nref;
    int hint[HINTS], nhint, picked;     /* functions that begin so */
    size_t word;
    int bx, by, bw, bh;                 /* the box over the cell, as painted */
} ed;
static int bar_scroll, bar_down;

int editing(void) { return ed.on; }
ShSheet *edit_sheet(void) { return ed.s; }

static int formula(void) { return ed.n > 0 && (ed.t[0] == '=' || (ed.t[0] == '{' && ed.t[1] == '=')); }

/* ---- What is in a formula ------------------------------------------------------------- */

static int word_char(char c) { return isalnum((unsigned char)c) || c == '_' || c == '.' || c == '$' || c & 0x80; }

/* The references, and the function name being typed. */
static void look(void)
{
    ed.nref = ed.nhint = 0;
    if (!formula())
        return;
    for (size_t i = 1; i < ed.n;) {
        if (ed.t[i] == '"') {
            for (i++; i < ed.n && ed.t[i] != '"'; i++)
                ;
            i++;
            continue;
        }
        if (!word_char(ed.t[i]) && ed.t[i] != '\'') {
            i++;
            continue;
        }
        size_t a = i;
        for (;;) {                      /* 'My sheet'!$A$1:B2 */
            if (ed.t[i] == '\'') {
                for (i++; i < ed.n && (ed.t[i] != '\'' || ed.t[i + 1] == '\''); i++)
                    i += ed.t[i] == '\'';
                i += i < ed.n;
            }
            while (i < ed.n && word_char(ed.t[i]))
                i++;
            if (i < ed.n && (ed.t[i] == '!' || ed.t[i] == ':') && i > a && (word_char(ed.t[i + 1]) || ed.t[i + 1] == '\'')) {
                i++;
                continue;
            }
            break;
        }
        char word[300];
        size_t n = i - a;
        ShSheet *s;
        ShRange r;
        if (n < sizeof word && ed.t[i] != '(' && ed.nref < REFS) {
            memcpy(word, ed.t + a, n);
            word[n] = '\0';
            if (sh_parse_area(ed.s, word, &s, &r) == 0) {
                int k = 0;
                while (k < ed.nref && (ed.ref[k].s != s || memcmp(&ed.ref[k].r, &r, sizeof r)))
                    k++;
                ed.ref[ed.nref].s = s;
                ed.ref[ed.nref].r = r;
                ed.ref[ed.nref].a = a;
                ed.ref[ed.nref].b = i;
                ed.ref[ed.nref].color = k < ed.nref ? ed.ref[k].color : colors[(size_t)ed.nref % (sizeof colors / sizeof *colors)];
                ed.nref++;
                continue;
            }
        }
        if (i == ed.caret && n < 30 && isalpha((unsigned char)ed.t[a]) && ed.mark == ed.caret && !ed.pointed) {
            const char *name;
            ed.word = a;
            for (int k = 0; (name = sh_function(k, NULL, NULL)) != NULL; k++) {
                if (strncasecmp(name, ed.t + a, n))
                    continue;
                int at = ed.nhint;      /* the first ones by name */
                while (at > 0 && strcmp(sh_function(ed.hint[at - 1], NULL, NULL), name) > 0)
                    at--;
                if (at == HINTS)
                    continue;
                ed.nhint = imin(ed.nhint + 1, HINTS);
                memmove(ed.hint + at + 1, ed.hint + at, (size_t)(ed.nhint - 1 - at) * sizeof *ed.hint);
                ed.hint[at] = k;
            }
        }
        if (i == a)
            i++;
    }
    if (ed.picked >= ed.nhint)
        ed.picked = 0;
}

int edit_ref(int i, ShSheet **s, ShRange *r, uint32_t *color)
{
    if (!ed.on || i < 0 || i >= ed.nref)
        return -1;
    *s = ed.ref[i].s;
    *r = ed.ref[i].r;
    *color = ed.ref[i].color;
    return 0;
}

static void changed(void)
{
    look();
    state_changed();
    mgf_update(grid);
    mgf_update(bar);
}

static void set_text(const char *s, size_t n)
{
    if (n + 1 > ed.cap) {
        char *t = realloc(ed.t, n + 1000);
        if (!t)
            abort();
        ed.t = t;
        ed.cap = n + 1000;
    }
    memmove(ed.t, s, n);
    ed.t[ed.n = n] = '\0';
}

/* s in place of a..b; the caret after it. */
static void put(size_t a, size_t b, const char *s, size_t n)
{
    if (ed.n - (b - a) + n > 32767)     /* as much as a cell holds */
        return;
    if (ed.n + n + 1 > ed.cap) {
        char *t = realloc(ed.t, ed.n + n + 1000);
        if (!t)
            abort();
        ed.t = t;
        ed.cap = ed.n + n + 1000;
    }
    memmove(ed.t + a + n, ed.t + b, ed.n - b + 1);
    memcpy(ed.t + a, s, n);
    ed.n += n - (b - a);
    ed.caret = ed.mark = a + n;
}

void edit_insert(const char *s)
{
    if (!ed.on)
        edit_start("", 0);
    ed.pointed = 0;
    put(ed.caret < ed.mark ? ed.caret : ed.mark, ed.caret < ed.mark ? ed.mark : ed.caret, s, strlen(s));
    changed();
}

/* ---- Beginning and end ---------------------------------------------------------------------- */

void edit_start(const char *text, int inside)
{
    struct view *v = cur();
    if (ed.on)
        return;
    ed.on = 1;
    ed.inside = inside;
    ed.s = sheet;
    ed.row = v->row;
    ed.col = v->col;
    ed.pointed = 0;
    ed.picked = 0;
    ed.bw = 0;
    ants(NULL, NULL);
    if (text) {
        set_text(text, strlen(text));
    } else {
        size_t n = sh_input(sheet, v->row, v->col, NULL, 0);
        char *t = malloc(n + 1);
        if (!t)
            abort();
        sh_input(sheet, v->row, v->col, t, n + 1);
        set_text(t, n);
        free(t);
    }
    ed.caret = ed.mark = ed.n;
    show_cell(ed.row, ed.col);
    changed();
}

static void over(void)
{
    ShSheet *s = ed.s;
    ed.on = 0;
    ed.nref = 0;
    bar_scroll = 0;
    if (sheet != s) {
        show_sheet(s);
        tabs_changed();
    }
    mgf_set_focus(grid);
    mgf_update(bar);
    cells_changed();
}

void edit_cancel(void)
{
    if (ed.on)
        over();
}

int edit_commit(void)
{
    char why[200] = "", was[2];
    if (!ed.on)
        return 0;
    /* Unchanged: a formula would only be calculated again. */
    size_t n = sh_input(ed.s, ed.row, ed.col, was, sizeof was);
    if (n == ed.n) {
        char *t = malloc(n + 1);
        int same = t != NULL;
        if (t) {
            sh_input(ed.s, ed.row, ed.col, t, n + 1);
            same = !strcmp(t, ed.t);
        }
        free(t);
        if (same) {
            over();
            return 0;
        }
    }
    /* "50" typed into a cell of percents means 50%. */
    double v;
    char form[96] = "";
    if (*ed.t && strchr(sh_style(ed.s, ed.row, ed.col)->format, '%') && !strchr(ed.t, '%') && sh_parse_number(book, ed.t, &v, form) && !sh_format_dates(form)) {
        put(ed.n, ed.n, "%", 1);
        if (!sh_parse_number(book, ed.t, &v, form))
            put(ed.n - 1, ed.n, "", 0);
    }
    sh_begin(book);
    int bad = sh_enter_why(ed.s, ed.row, ed.col, ed.t, why, sizeof why);
    if (bad && formula()) {             /* a missing bracket or two at the end */
        int open = 0, quoted = 0;
        for (size_t i = 0; i < ed.n; i++) {
            if (ed.t[i] == '"') quoted = !quoted;
            else if (!quoted) open += (ed.t[i] == '(') - (ed.t[i] == ')');
        }
        if (open > 0 && open < 20 && !quoted && ed.t[0] == '=') {
            char *t = malloc(ed.n + (size_t)open + 1);
            if (t) {
                memcpy(t, ed.t, ed.n);
                memset(t + ed.n, ')', (size_t)open);
                t[ed.n + (size_t)open] = '\0';
                bad = sh_enter(ed.s, ed.row, ed.col, t);
                free(t);
            }
        }
    }
    if (!bad && !formula() && strchr(ed.t, '\n') && !sh_style(ed.s, ed.row, ed.col)->wrap) {
        sh_restyle(ed.s, (ShRange){ ed.row, ed.col, ed.row, ed.col }, wrap_on, NULL);
    }
    sh_end(book);
    if (bad) {
        complain(_("This formula cannot be understood: %s"), reason(why));
        mgf_set_focus(grid);
        return -1;
    }
    over();
    return 0;
}
void wrap_on(void *data, ShStyle *st) { (void)data; st->wrap = 1; }

/* ---- Pointing ----------------------------------------------------------------------------------- */

int edit_wants_cell(void)
{
    if (!ed.on || !formula())
        return 0;
    if (ed.pointed && ed.caret == ed.ref_b)
        return 1;
    size_t i = ed.caret;
    while (i > 0 && ed.t[i - 1] == ' ')
        i--;
    if (i == 0 || (ed.caret < ed.n && word_char(ed.t[ed.caret])))
        return 0;
    /* Not inside "a text". */
    int quoted = 0;
    for (size_t k = 0; k < i; k++)
        quoted ^= ed.t[k] == '"';
    return !quoted && strchr("=(,;+-*/^&<>:{", ed.t[i - 1]) != NULL;
}

void edit_reference(ShSheet *s, ShRange r)
{
    char name[24], t[400] = "";
    ShRange m;
    if (r.r0 == r.r1 && r.c0 == r.c1 && sh_merged(s, r.r0, r.c0, &m))
        r.r1 = r.r0 = m.r0, r.c1 = r.c0 = m.c0;
    if (s != ed.s) {                    /* 'It''s'! */
        const char *n = sh_sheet_name(s);
        size_t k = 0;
        int plain = !isdigit((unsigned char)*n);
        for (const char *p = n; *p; p++)
            plain &= isalnum((unsigned char)*p) || *p == '_' || *p & 0x80;
        if (sh_parse_range(n, &m) == 0)
            plain = 0;
        if (!plain) t[k++] = '\'';
        for (; *n && k < sizeof t - 60; n++) {
            if (*n == '\'') t[k++] = '\'';
            t[k++] = *n;
        }
        if (!plain) t[k++] = '\'';
        t[k++] = '!';
        t[k] = '\0';
    }
    if (r.r0 == 0 && r.r1 == SH_ROWS - 1) {
        strcat(t, sh_cell_name(-1, r.c0, 0, name));
        strcat(t, ":");
        strcat(t, sh_cell_name(-1, r.c1, 0, name));
    } else {
        strcat(t, sh_cell_name(r.r0, r.c0, 0, name));
        if (r.r0 != r.r1 || r.c0 != r.c1) {
            strcat(t, ":");
            strcat(t, sh_cell_name(r.r1, r.c1, 0, name));
        }
    }
    size_t a = ed.pointed ? ed.ref_a : ed.caret < ed.mark ? ed.caret : ed.mark, b = ed.pointed ? ed.ref_b : ed.caret < ed.mark ? ed.mark : ed.caret;
    put(a, b, t, strlen(t));
    ed.pointed = 1;
    ed.ref_a = a;
    ed.ref_b = ed.caret;
    ed.ps = s;
    ed.prow = r.r0, ed.pcol = r.c0, ed.prow2 = r.r1, ed.pcol2 = r.c1;
    changed();
}

/* F4: A1, $A$1, A$1, $A1. */
static void turn_dollars(void)
{
    for (int i = 0; i < ed.nref; i++) {
        if (ed.caret < ed.ref[i].a || ed.caret > ed.ref[i].b)
            continue;
        size_t a = ed.ref[i].a, b = ed.ref[i].b;
        for (size_t k = a; k < b; k++)
            if (ed.t[k] == '!')
                a = k + 1;
        char o[80];
        size_t n = 0;
        int state = -1;
        for (size_t k = a; k < b && n < sizeof o - 6;) {
            int col = ed.t[k] == '$', row = 0;
            k += (size_t)col;
            size_t l = k;
            while (l < b && isalpha((unsigned char)ed.t[l])) l++;
            if (l == k) row = col, col = 0;
            else row = ed.t[l] == '$';
            size_t d = l + (l > k && row);
            size_t e = d;
            while (e < b && isdigit((unsigned char)ed.t[e])) e++;
            if (state < 0) state = (col ? 2 : 0) | (row ? 1 : 0), state = state == 0 ? 3 : state == 3 ? 1 : state == 1 ? 2 : 0;
            if (l > k && state & 2) o[n++] = '$';
            while (k < l && n < sizeof o - 6) o[n++] = ed.t[k++];
            if (e > d && state & 1) o[n++] = '$';
            while (d < e && n < sizeof o - 6) o[n++] = ed.t[d++];
            k = e;
            if (k < b) o[n++] = ed.t[k++];
        }
        put(a, b, o, n);
        ed.pointed = 0;
        changed();
        return;
    }
}

/* ---- Keys ----------------------------------------------------------------------------------------- */

static size_t before(size_t i)
{
    while (i > 0 && ((unsigned char)ed.t[--i] & 0xC0) == 0x80)
        ;
    return i;
}
static size_t after(size_t i)
{
    if (i < ed.n) i++;
    while (i < ed.n && ((unsigned char)ed.t[i] & 0xC0) == 0x80)
        i++;
    return i;
}

static void copy(int cut)
{
    size_t a = ed.caret < ed.mark ? ed.caret : ed.mark, b = ed.caret < ed.mark ? ed.mark : ed.caret;
    if (a == b)
        return;
    if (clip_set_text(ed.t + a, b - a) != 0) {
        say(_("Too long for the clipboard"));
        return;
    }
    if (cut) {
        put(a, b, "", 0);
        changed();
    }
}

static void paste(void)
{
    char t[CLIP_TEXT_MAX + 1];
    if (clip_get_text(t, sizeof t) > 0) {
        size_t n = strlen(t);
        while (n && (t[n - 1] == '\n' || t[n - 1] == '\r'))     /* a copied cell has one at its end */
            t[--n] = '\0';
        for (char *p = t; *p; p++)
            if (*p == '\t' || *p == '\r') *p = ' ';
        edit_insert(t);
    }
}

static void take_hint(void)
{
    char t[64];
    snprintf(t, sizeof t, "%s(", sh_function(ed.hint[ed.picked], NULL, NULL));
    size_t n = strlen(t), b = ed.caret;
    if (ed.t[b] == '(')
        n--;
    put(ed.word, b, t, n);
    if (ed.t[ed.caret] == '(')
        ed.caret = ed.mark = ed.caret + 1;
    ed.picked = 0;
    changed();
}

static void leave(int dr, int dc)
{
    MgfEvent k = { .type = MGF_EV_KEY, .pressed = 1, .scancode = dc ? 0x0F : 0x1C, .mods = dr < 0 || dc < 0 ? MGF_MOD_SHIFT : 0 };
    if (edit_commit() == 0)
        mgf_class(grid)->event(grid, &k);
}

int edit_key(const MgfEvent *ev)
{
    int shift = ev->mods & MGF_MOD_SHIFT, ctrl = ev->mods & MGF_MOD_CTRL, alt = ev->mods & MGF_MOD_ALT;
    if (!ev->pressed)
        return 0;
    if (ctrl && !alt && !ev->extended) {
        switch (ev->ch ? tolower((int)(ev->ch < 128 ? ev->ch : 0)) : 0) {
        case 'c': copy(0); return 1;
        case 'x': copy(1); return 1;
        case 'v': paste(); return 1;
        case 'a': ed.mark = 0; ed.caret = ed.n; changed(); return 1;
        }
        switch (ev->scancode) {         /* (some layouts give no letter with Ctrl) */
        case 0x2E: copy(0); return 1;
        case 0x2D: copy(1); return 1;
        case 0x2F: paste(); return 1;
        case 0x1E: ed.mark = 0; ed.caret = ed.n; changed(); return 1;
        }
    }
    switch (ev->scancode) {
    case 0x1C:
        if (alt || ctrl) {
            edit_insert("\n");
            return 1;
        }
        leave(shift ? -1 : 1, 0);
        return 1;
    case 0x0F:
        if (ed.nhint && !shift) take_hint();
        else leave(0, shift ? -1 : 1);
        return 1;
    case 0x01:
        if (ed.nhint) {
            ed.nhint = 0;
            mgf_update(grid);
        }
        edit_cancel();
        return 1;
    case 0x3C: ed.inside = !ed.inside; ed.pointed = 0; state_changed(); return 1;
    case 0x3E: if (!ctrl && !alt) { turn_dollars(); return 1; } break;
    case 0x0E:
    case 0x53:
        if (ev->scancode == 0x53 && !ev->extended)
            break;
        ed.pointed = 0;
        if (ed.caret != ed.mark) put(ed.caret < ed.mark ? ed.caret : ed.mark, ed.caret < ed.mark ? ed.mark : ed.caret, "", 0);
        else if (ev->scancode == 0x0E) put(before(ed.caret), ed.caret, "", 0);
        else put(ed.caret, after(ed.caret), "", 0);
        changed();
        return 1;
    }
    if (ev->extended) {
        int dr = ev->scancode == 0x48 ? -1 : ev->scancode == 0x50 ? 1 : 0, dc = ev->scancode == 0x4B ? -1 : ev->scancode == 0x4D ? 1 : 0;
        if (dr && ed.nhint && !ctrl) {
            ed.picked = (ed.picked + dr + ed.nhint) % ed.nhint;
            mgf_update(grid);
            return 1;
        }
        if ((dr || dc) && (!ed.inside || ed.pointed) && edit_wants_cell()) {
            if (!ed.pointed) {
                ed.ps = sheet;
                ed.prow = ed.prow2 = sheet == ed.s ? ed.row : cur()->row;
                ed.pcol = ed.pcol2 = sheet == ed.s ? ed.col : cur()->col;
            }
            if (shift && ed.pointed) {
                ed.prow2 = imax(0, imin(SH_ROWS - 1, ed.prow2 + dr));
                ed.pcol2 = imax(0, imin(SH_COLS - 1, ed.pcol2 + dc));
            } else {
                ed.prow = ed.prow2 = imax(0, imin(SH_ROWS - 1, ed.prow + dr));
                ed.pcol = ed.pcol2 = imax(0, imin(SH_COLS - 1, ed.pcol + dc));
            }
            int r = ed.prow, c = ed.pcol, r2 = ed.prow2, c2 = ed.pcol2;
            edit_reference(ed.ps, (ShRange){ imin(r, r2), imin(c, c2), imax(r, r2), imax(c, c2) });
            ed.prow = r, ed.pcol = c, ed.prow2 = r2, ed.pcol2 = c2;
            show_cell(r2, c2);
            return 1;
        }
        if ((dr || dc) && !ed.inside) {
            if (edit_commit() == 0)
                mgf_class(grid)->event(grid, ev);
            return 1;
        }
        size_t to = ed.caret;
        switch (ev->scancode) {
        case 0x4B:
            to = before(to);
            while (ctrl && to > 0 && word_char(ed.t[to]) && word_char(ed.t[to - 1])) to = before(to);
            break;
        case 0x4D:
            to = after(to);
            while (ctrl && to < ed.n && word_char(ed.t[to])) to = after(to);
            break;
        case 0x47: to = 0; break;
        case 0x4F: to = ed.n; break;
        case 0x48:
            while (to > 0 && ed.t[to - 1] != '\n') to--;
            if (to > 0) to--;
            break;
        case 0x50:
            while (to < ed.n && ed.t[to] != '\n') to++;
            if (to < ed.n) to++;
            break;
        default: return 0;
        }
        ed.pointed = 0;
        ed.caret = to;
        if (!shift)
            ed.mark = to;
        changed();
        return 1;
    }
    if (*ev->text && ((unsigned char)*ev->text >= 32) && *ev->text != 127 && !(ctrl && !alt)) {
        edit_insert(ev->text);
        return 1;
    }
    return !ctrl && !alt;
}

/* ---- Drawing it --------------------------------------------------------------------------------------- */

static TlText *laid(const TlStyle *base, double width)
{
    TlText *t = tl_new(fonts, base);
    size_t at = 0;
    if (!t)
        return NULL;
    for (int i = 0; i <= ed.nref; i++) {
        size_t a = i < ed.nref ? ed.ref[i].a : ed.n, b = i < ed.nref ? ed.ref[i].b : ed.n;
        if (a > at) {
            char *s = strndup(ed.t + at, a - at);
            tl_add(t, s ? s : "", NULL);
            free(s);
        }
        if (b > a) {
            TlStyle c = *base;
            char *s = strndup(ed.t + a, b - a);
            c.color = ed.ref[i].color;
            tl_add(t, s ? s : "", &c);
            free(s);
        }
        at = b;
    }
    tl_layout(t, NULL, width);
    return t;
}

struct boxes { L2dCanvas *c; double x, y; };
static void a_box(void *data, double x, double y, double w, double h)
{
    struct boxes *b = data;
    l2d_fill_rect(b->c, b->x + x, b->y + y, w, h, 0x60000000 | mgf_color(MGF_COLOR_SEL));
}

static void draw_text(L2dCanvas *c, TlText *t, double x, double y)
{
    double cx, cy, ch;
    if (ed.caret != ed.mark) {
        struct boxes b = { c, x, y };
        tl_boxes(t, ed.caret < ed.mark ? ed.caret : ed.mark, ed.caret < ed.mark ? ed.mark : ed.caret, a_box, &b);
    }
    tl_draw(t, c, x, y, 0, -1);
    tl_caret(t, ed.caret, &cx, &cy, &ch);
    l2d_fill_rect(c, x + floor(cx), y + cy, 1.5, ch, 0xFF000000);
}

static TlStyle cell_style(void)
{
    static char family[64];
    const ShStyle *st = sh_style(ed.s, ed.row, ed.col);
    const char *name;
    double size;
    sh_book_font(book, &name, &size);
    snprintf(family, sizeof family, "%s", *st->font ? st->font : name);
    return (TlStyle){ .family = family, .size = (st->size > 0 ? st->size : size) * zoom * 96 / 72, .bold = st->bold, .italic = st->italic, .color = 0xFF000000 };
}

/* The arguments of the function the caret is in. */
static int inside_of(void)
{
    int depth = 0;
    if (!formula())
        return -1;
    for (size_t i = ed.caret; i > 0; i--) {
        if (ed.t[i - 1] == ')') depth++;
        if (ed.t[i - 1] != '(' || depth-- > 0)
            continue;
        size_t b = i - 1, a = b;
        while (a > 0 && (isalnum((unsigned char)ed.t[a - 1]) || ed.t[a - 1] == '.' || ed.t[a - 1] == '_'))
            a--;
        const char *name;
        for (int k = 0; a < b && (name = sh_function(k, NULL, NULL)) != NULL; k++)
            if (strlen(name) == b - a && !strncasecmp(name, ed.t + a, b - a))
                return k;
        depth = 0;
    }
    return -1;
}

void edit_paint(L2dCanvas *c, int W, int H)
{
    MgfRect r;
    double most, least;
    const double pad = 3;
    if (!cell_rect(ed.row, ed.col, &r))
        return;
    TlStyle st = cell_style();
    int room = imax(W - r.x, r.w);
    TlText *t = laid(&st, room - 2 * pad);
    if (!t)
        return;
    tl_natural_width(t, &most, &least);
    ed.bx = r.x - 1;
    ed.by = r.y - 1;
    ed.bw = imin(room, imax(r.w, (int)(most + 2 * pad + 4))) + 1;
    ed.bh = imax(r.h, (int)(tl_height(t) + 2)) + 1;
    if (ed.bh > H - ed.by && ed.by > ed.bh) ed.by = imax(0, H - ed.bh);
    uint32_t line = 0xFF000000 | mgf_color(MGF_COLOR_SEL);
    l2d_save(c);
    l2d_clip_rect(c, ed.bx - 1, ed.by - 1, ed.bw + 2, ed.bh + 2);
    l2d_fill_rect(c, ed.bx - 1, ed.by - 1, ed.bw + 2, ed.bh + 2, line);
    l2d_fill_rect(c, ed.bx + 1, ed.by + 1, ed.bw - 2, ed.bh - 2, 0xFFFFFFFF);
    draw_text(c, t, ed.bx + pad, ed.by + 1);
    tl_free(t);
    l2d_restore(c);

    /* Under it: functions that begin so, or what the arguments are. */
    double size = mgf_text_height() * 0.72, lh = size * 1.6, x = ed.bx, y = ed.by + ed.bh + 4;
    int in = ed.nhint ? -1 : inside_of();
    if (ed.nhint) {
        double w = 0;
        const char *args, *about;
        for (int i = 0; i < ed.nhint; i++) {
            const char *name = sh_function(ed.hint[i], &args, &about);
            double is = text_width(ui_font(1), size, name) + text_width(ui_font(0), size, about) + 30;
            if (is > w) w = is;
        }
        if (w > W - 10) w = W - 10;
        if (x + w > W) x = W - w;
        if (y + ed.nhint * lh + 4 > H) y = ed.by - ed.nhint * lh - 8;
        l2d_fill_rect(c, x - 1, y - 1, w + 2, ed.nhint * lh + 6, 0xFF909090);
        l2d_fill_rect(c, x, y, w, ed.nhint * lh + 4, 0xFFFFFFFF);
        l2d_save(c);
        l2d_clip_rect(c, x, y, w, ed.nhint * lh + 4);
        for (int i = 0; i < ed.nhint; i++) {
            const char *name = sh_function(ed.hint[i], &args, &about);
            double base = y + 2 + i * lh + size * 1.15;
            if (i == ed.picked)
                l2d_fill_rect(c, x, y + 2 + i * lh, w, lh, 0x30000000 | mgf_color(MGF_COLOR_SEL));
            draw_line(c, ui_font(1), 0, size, x + 6, base, -1, name, 0xFF202020);
            draw_line(c, ui_font(0), 0, size, x + 18 + text_width(ui_font(1), size, name), base, -1, about, 0xFF606060);
        }
        l2d_restore(c);
    } else if (in >= 0) {
        const char *args, *name = sh_function(in, &args, NULL);
        char s[400];
        snprintf(s, sizeof s, "%s(%s)", name, args);
        if (sh_separator(book) == ';')
            for (char *p = s; *p; p++)
                if (*p == ',') *p = ';';
        double w = text_width(ui_font(0), size, s) + 12;
        if (x + w > W) x = W - w > 0 ? W - w : 0;
        if (y + lh > H) y = ed.by - lh - 6;
        l2d_fill_rect(c, x - 1, y - 1, w + 2, lh + 4, 0xFF909090);
        l2d_fill_rect(c, x, y, w, lh + 2, 0xFFFFFFE8);
        draw_line(c, ui_font(0), 0, size, x + 6, y + size * 1.2, -1, s, 0xFF202020);
    }
}

static size_t clipped(size_t at) { return at > ed.n ? ed.n : at; }

int edit_press(int x, int y, int kind)
{
    if (!ed.bw || (kind == MGF_EV_PRESS && (x < ed.bx || y < ed.by || x >= ed.bx + ed.bw || y >= ed.by + ed.bh)))
        return 0;
    TlStyle st = cell_style();
    TlText *t = laid(&st, ed.bw);
    if (!t)
        return 0;
    ed.caret = clipped(tl_hit(t, x - ed.bx - 3, y - ed.by - 1));
    tl_free(t);
    if (kind == MGF_EV_PRESS)
        ed.mark = ed.caret;
    ed.inside = 1;
    ed.pointed = 0;
    changed();
    return 1;
}

/* ---- The formula bar --------------------------------------------------------------------------------------- */

static TlStyle bar_style(void) { return (TlStyle){ .family = "DejaVu Sans", .size = mgf_text_height() * 0.78, .color = 0xFF000000 }; }

static void bar_paint(MgfWidget *w, MgfPainter *p)
{
    int W = mgf_paint_width(p), H = mgf_paint_height(p), dx, dy;
    struct gfx_window scratch, *g;
    (void)w;
    L2dSurface *s = l2d_surface_new(W, H);
    L2dCanvas *c = s ? l2d_canvas_new(s) : NULL;
    if (!c) {
        l2d_surface_free(s);
        return;
    }
    l2d_surface_fill(s, ed.on ? 0xFF000000 | mgf_color(MGF_COLOR_SEL) : 0xFF909090);
    l2d_fill_rect(c, 1, 1, W - 2, H - 2, 0xFFFFFFFF);
    l2d_clip_rect(c, 2, 1, W - 4, H - 2);
    TlStyle st = bar_style();
    if (ed.on) {
        TlText *t = laid(&st, 1e6);
        if (t) {
            double x, y, h;
            tl_caret(t, ed.caret, &x, &y, &h);
            if (x - bar_scroll > W - 14) bar_scroll = (int)x - W + 14;
            if (x - bar_scroll < 0) bar_scroll = (int)x;
            draw_text(c, t, 5 - bar_scroll, (H - h) / 2 - y);
            tl_free(t);
        }
    } else {
        struct view *v = cur();
        char s1[2000], *nl;
        sh_input(sheet, v->row, v->col, s1, sizeof s1);
        while ((nl = strchr(s1, '\n')) != NULL)
            *nl = ' ';
        draw_line(c, ui_font(0), 0, st.size, 5, H * 0.5 + st.size * 0.36, -1, s1, 0xFF000000);
    }
    l2d_canvas_free(c);
    if ((g = mgf_paint_gfx_begin(p, &scratch, &dx, &dy)) != NULL) {
        for (int y = 0; y < H; y++) {
            int to = y + dy, x0 = dx < 0 ? -dx : 0, x1 = imin(W, (int)g->width - dx);
            if (to >= 0 && to < (int)g->height && x1 > x0)
                memcpy(g->pixels + (size_t)to * g->width + x0 + dx, s->pixels + (size_t)y * (size_t)s->stride + x0, (size_t)(x1 - x0) * 4);
        }
        mgf_paint_gfx_end(p);
    }
    l2d_surface_free(s);
}

static int bar_event(MgfWidget *w, const MgfEvent *ev)
{
    if (ev->type == MGF_EV_KEY)         /* the focus stays with the cells */
        return editing() ? edit_key(ev) : 0;
    if (ev->type == MGF_EV_RELEASE)
        bar_down = 0;
    if ((ev->type != MGF_EV_PRESS || ev->button != 1) && !(ev->type == MGF_EV_MOVE && bar_down))
        return 0;
    if (!ed.on)
        edit_start(NULL, 1);
    TlStyle st = bar_style();
    TlText *t = laid(&st, 1e6);
    if (t) {
        double x, y, h;
        tl_caret(t, ed.caret, &x, &y, &h);
        ed.caret = clipped(tl_hit(t, ev->x - 5 + bar_scroll, y + h / 2));
        tl_free(t);
    }
    if (ev->type == MGF_EV_PRESS)
        ed.mark = ed.caret;
    bar_down = 1;
    ed.inside = 1;
    ed.pointed = 0;
    mgf_set_focus(grid);
    changed();
    (void)w;
    return 1;
}

static void bar_hint(MgfWidget *w, int *width, int *height)
{
    (void)w;
    *width = 200;
    *height = mgf_text_height() + 8;
}

void bar_init(MgfWidget *parent)
{
    static const MgfClass bar_class = { "formula", 0, NULL, NULL, bar_paint, bar_event, bar_hint, NULL, NULL };
    bar = mgf_widget_new(parent, &bar_class);
    mgf_set_stretch(bar, 1);
}
