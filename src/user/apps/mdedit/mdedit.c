/*
 * mdedit - a Markdown editor (packaged as the "markdown" .lapp), on MGF.
 *
 * A menu bar over a splitter: the Markdown text on the left (MGF's text
 * editor), its rendered preview on the right (a widget of this file's own,
 * class "mdpreview"). Either side hides from the View menu; the preview
 * refreshes on demand (F5 / View > Refresh), or on every edit with
 * Settings > Live preview.
 *
 * The preview: the document is parsed into styled, word-wrapped render-rows
 * (headings H1-H6, paragraphs, bullet/numbered lists, blockquotes, fenced
 * code, tables, rules) with inline **bold**, *italic* and `code`, links and
 * image placeholders, drawn virtualised by a pixel scroll. It draws with
 * libgfx inside its paint (mgf_paint_gfx_begin): each section may have a
 * TrueType or bitmap font of its own, chosen in Settings (the shared
 * font-style dialog) and kept in ~/.config/mdedit with the Live preview
 * toggle.
 *
 * MGF W8 port: the window, menus, splitter, editor and dialogs are MGF's
 * (the editor was this file's own: 600 lines fewer).
 */

#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pwd.h>
#include <sys/stat.h>

#include "gfx.h"
#include "ttf.h"
#include "appearance.h"
#include "libintl.h"
#include "mgf.h"

/* Its words in the user's language: the pack's catalogs, domain "mdedit".
   N_ marks a string for make pot only. */
#define _(s)  gettext(s)
#define N_(s) (s)

#define W0      820
#define H0      560
#define SBAR_W  12                  /* the preview's scrollbar, on the right */

/* The window the preview draws in: during its paint, the part being painted
   (mgf_paint_gfx_begin), so libgfx's calls below work as they did. */
static struct gfx_window win;
static struct gfx_font   uifont;
static struct gfx_font  *uiptr;     /* &uifont, or NULL for the built-in font */

static MgfWidget *mainwin, *editor, *preview, *status;
static MgfMenuItem *item_editor, *item_preview, *item_live;
static int live_preview = 0;        /* Settings toggle: re-render on every edit */
static char filename[256] = "";     /* "" = an untitled document */
static int dirty_doc;               /* edited since load/save */
static int loading;                 /* setting the editor's text: not an edit */

/* ------------------------------------------------------------------------ */
/* The document, as the preview reads it: an array of lines, refilled from */
/* the editor's text when the preview is rebuilt                            */
/* ------------------------------------------------------------------------ */
struct doc {
    char **line;        /* each NUL-terminated */
    int   *len;         /* bytes in each (excluding the NUL) */
    int   *cap;         /* bytes allocated for each */
    int    n;           /* number of lines (>= 1) */
    int    capn;        /* allocated line slots */
};
static struct doc D;

/* --- low-level line storage --- */
static void doc_reserve_lines(int need)
{
    if (need <= D.capn) return;
    int c = D.capn ? D.capn * 2 : 64;
    while (c < need) c *= 2;
    D.line = realloc(D.line, c * sizeof(*D.line));
    D.len  = realloc(D.len,  c * sizeof(*D.len));
    D.cap  = realloc(D.cap,  c * sizeof(*D.cap));
    D.capn = c;
}

static void line_ensure(int i, int need)        /* ensure cap[i] >= need+1 */
{
    if (D.cap[i] >= need + 1) return;
    int c = D.cap[i] ? D.cap[i] : 16;
    while (c < need + 1) c *= 2;
    D.line[i] = realloc(D.line[i], c);
    D.cap[i] = c;
}

static void line_set(int i, const char *s, int n)
{
    line_ensure(i, n);
    memcpy(D.line[i], s, n);
    D.line[i][n] = '\0';
    D.len[i] = n;
}

static void doc_from_text(const char *s)
{
    for (int i = 0; i < D.n; i++) free(D.line[i]);
    D.n = 0;
    for (;;) {
        const char *e = strchr(s, '\n');
        int n = e ? (int)(e - s) : (int)strlen(s);
        int m = n > 0 && s[n - 1] == '\r' ? n - 1 : n;   /* CRLF */
        doc_reserve_lines(D.n + 1);
        D.line[D.n] = NULL; D.len[D.n] = 0; D.cap[D.n] = 0;
        line_set(D.n, s, m);
        D.n++;
        if (!e) break;
        s = e + 1;
    }
}


/* ------------------------------------------------------------------------ */
/* Preview: parse the document into styled, wrapped render-rows, drawn        */
/* virtualised (only the rows on screen) with a pixel scroll.  Rebuilt on     */
/* demand (F5 / View > Refresh) and when the pane width changes.              */
/* ------------------------------------------------------------------------ */
#define PVPAD 10
enum { PV_P = 0, PV_H1, PV_H2, PV_H3, PV_H4, PV_H5, PV_H6,
       PV_LI, PV_NUM, PV_QUOTE, PV_CODE, PV_TABLE, PV_HR, PV_BLANK };

struct prow {
    int   style;
    char *text;         /* the raw text of one visual line (markers kept) */
    int   indent;       /* left indent in px (lists, quotes) */
    int   marker;       /* ordered-list number; bullets use first+style */
    int   first;        /* 1 on the first visual line of a block */
    int   h;            /* row height in px */
    int   top;          /* cumulative y of the row within the document */
};
static struct prow *PV;
static int pv_n, pv_cap, pv_total_h;
static int pv_scroll, pv_dirty = 1, pv_width = -1;
static int g_pvx0, g_pvx1;          /* preview text clip, for the italic shear */

static int font_h(struct gfx_font *f) { return f ? f->height : 8; }

/* The built-in look of each section, before any Settings customisation. */
static void style_default(int st, struct gfx_font **f, int *sc, int *bold, uint32_t *col)
{
    int base = uiptr ? 1 : 2;       /* built-in is half-height, so double it */
    *f = uiptr; *bold = 0; *col = 0x101418;
    switch (st) {
    case PV_H1: *sc = base * 3; *bold = 1; break;
    case PV_H2: *sc = base * 2; *bold = 1; break;
    case PV_H3: *sc = base * 2; break;
    case PV_H4: case PV_H5: case PV_H6: *sc = base; *bold = 1; *col = 0x33404A; break;
    case PV_QUOTE: *sc = base; *col = 0x5A6673; break;
    case PV_CODE: case PV_TABLE: *f = NULL; *sc = 2; *col = 0x5A3A10; break;
    default: *sc = base; break;      /* P, LI, NUM */
    }
}

/* Per-section styles set from Settings. H4-H6 share a slot, tables share code. */
struct secstyle {
    int set;                        /* customised by the user */
    struct gfx_font_style s;        /* colour_on, colour, family[], size, bold, italic */
    struct gfx_font *font;          /* lazily loaded when a family is chosen */
    int  font_ok;
    char lf[160]; int lsz;          /* the (family, size) `font` was loaded for */
};
static struct secstyle sty[PV_CODE + 1];

static int slot_of(int st)
{
    if (st == PV_H5 || st == PV_H6) return PV_H4;
    if (st == PV_TABLE) return PV_CODE;
    return st;
}

static int has_suffix(const char *s, const char *suf)
{
    size_t ls = strlen(s), lf = strlen(suf);
    return ls >= lf && strcmp(s + ls - lf, suf) == 0;
}

/* Make sure sty[slot].font holds the chosen family at the chosen size. */
static void ensure_font(int slot)
{
    struct secstyle *e = &sty[slot];
    if (!e->s.family[0]) { e->font_ok = 0; return; }
    if (e->font_ok && e->lsz == e->s.size && strcmp(e->lf, e->s.family) == 0) return;
    if (!e->font) e->font = malloc(sizeof(struct gfx_font));
    int ok;
    if (has_suffix(e->s.family, ".ttf"))
        ok = e->font && ttf_load(e->s.family, e->s.size, 0, e->font) == 0;
    else
        ok = e->font && gfx_load_font(e->s.family, e->font) == 0;
    e->font_ok = ok;
    if (ok) { snprintf(e->lf, sizeof e->lf, "%s", e->s.family); e->lsz = e->s.size; }
}

/* The effective render parameters for a section: defaults, or the user's style. */
static void style_get(int st, struct gfx_font **f, int *sc, int *bold,
                      int *ital, uint32_t *col)
{
    struct gfx_font *df; int dsc, db; uint32_t dc;
    style_default(st, &df, &dsc, &db, &dc);

    int slot = slot_of(st);
    struct secstyle *e = &sty[slot];
    if (!e->set) { *f = df; *sc = dsc; *bold = db; *ital = 0; *col = dc; return; }

    *bold = e->s.bold;
    *ital = e->s.italic;
    *col  = e->s.color_on ? e->s.color : dc;

    if (e->s.family[0]) {
        ensure_font(slot);
        *f = e->font_ok ? e->font : df;
    } else {
        *f = df;                    /* empty family = the editor's default font */
    }
    int fh = font_h(*f);
    int s = fh ? e->s.size / fh : 1;    /* TTF loads at `size` => scale ~1 */
    *sc = s < 1 ? 1 : s;
}

static int style_rowh(int st)
{
    struct gfx_font *f; int sc, b, it; uint32_t c;
    style_get(st, &f, &sc, &b, &it, &c);
    int pad = (st >= PV_H1 && st <= PV_H6) ? 6 : 3;
    return font_h(f) * sc + pad;
}

static int is_hr(const char *s, int len)
{
    int t = 0; while (t < len && s[t] == ' ') t++;
    if (t >= len) return 0;
    char c = s[t];
    if (c != '-' && c != '*' && c != '_') return 0;
    int cnt = 0;
    for (int k = t; k < len; k++) {
        if (s[k] == c) cnt++;
        else if (s[k] != ' ') return 0;
    }
    return cnt >= 3;
}

static int is_table_sep(const char *s, int len)
{
    int dash = 0;
    for (int k = 0; k < len; k++) {
        char c = s[k];
        if (c == '-') dash++;
        else if (c != '|' && c != ':' && c != ' ') return 0;
    }
    return dash > 0;
}

static void pv_free(void)
{
    for (int i = 0; i < pv_n; i++) free(PV[i].text);
    pv_n = 0; pv_total_h = 0;
}

static void pv_add(int st, const char *s, int len, int indent, int marker, int first)
{
    if (pv_n >= pv_cap) {
        pv_cap = pv_cap ? pv_cap * 2 : 256;
        PV = realloc(PV, pv_cap * sizeof(*PV));
    }
    struct prow *r = &PV[pv_n++];
    r->style = st; r->indent = indent; r->marker = marker; r->first = first;
    if (len < 0) len = 0;
    r->text = malloc(len + 1);
    memcpy(r->text, s, len); r->text[len] = '\0';
    r->h = (st == PV_BLANK) ? 8 : (st == PV_HR) ? 14 : style_rowh(st);
    r->top = pv_total_h; pv_total_h += r->h;
}

/* Cached per-(font,scale) ASCII advance table. Bitmap fonts have no kerning,
   so a string's width is the sum of its glyph advances -- which lets word-wrap
   run in O(n) instead of re-measuring growing substrings, fast enough to
   re-render the whole document live on every keystroke. A handful of styles
   means a handful of tables; the cache is cleared at the start of each build. */
struct advtab { struct gfx_font *f; int sc; int w[128]; };
static struct advtab adv_cache[8];
static int adv_n;
static void adv_reset(void) { adv_n = 0; }

static const int *adv_for(struct gfx_font *f, int sc)
{
    for (int i = 0; i < adv_n; i++)
        if (adv_cache[i].f == f && adv_cache[i].sc == sc) return adv_cache[i].w;
    struct advtab *e = &adv_cache[adv_n < 8 ? adv_n++ : 7];
    e->f = f; e->sc = sc;
    gfx_set_font(&win, f);
    char t[2] = { 0, 0 };
    int sp = gfx_text_width(&win, " ", sc);
    for (int c = 0; c < 128; c++) {
        if (c == '\t') { e->w[c] = sp * 4; continue; }
        if (c < 32)    { e->w[c] = 0; continue; }
        t[0] = (char)c; e->w[c] = gfx_text_width(&win, t, sc);
    }
    return e->w;
}

/* Greedy word-wrap of `text` into render-rows of width <= avail (O(n)). */
static void emit_wrapped(int style, const char *text, int indent, int marker,
                         struct gfx_font *f, int sc, int avail)
{
    int n = (int)strlen(text);
    if (avail < 16) avail = 16;
    if (n == 0) { pv_add(style, "", 0, indent, marker, 1); return; }
    const int *adv = adv_for(f, sc);
    int qw = adv['?'];
#define CW(ch) (((unsigned char)(ch) < 128) ? adv[(unsigned char)(ch)] : qw)
    int start = 0, first = 1;
    while (start < n) {
        int width = 0, e = start, lastsp = -1;
        while (e < n) {
            int cw = CW(text[e]);
            if (width + cw > avail && e > start) break;
            width += cw;
            if (text[e] == ' ') lastsp = e;
            e++;
        }
        int brk = (e < n && lastsp > start) ? lastsp : e;
        int emit = brk - start;
        while (emit > 0 && text[start + emit - 1] == ' ') emit--;
        pv_add(style, text + start, emit, indent, marker, first);
        start = brk; while (start < n && text[start] == ' ') start++;
        first = 0; marker = 0;
    }
#undef CW
}

/* Paragraph accumulator: consecutive prose lines join into one block. */
static char *pbuf; static int pblen, pbcap;
static void par_append(const char *s, int len)
{
    if (len <= 0) return;
    if (pblen + len + 2 > pbcap) {
        while (pblen + len + 2 > pbcap) pbcap = pbcap ? pbcap * 2 : 256;
        pbuf = realloc(pbuf, pbcap);
    }
    if (pblen && pbuf[pblen - 1] != ' ') pbuf[pblen++] = ' ';
    memcpy(pbuf + pblen, s, len); pblen += len;
}
static void par_flush(int avail)
{
    if (pblen == 0) return;
    pbuf[pblen] = '\0';
    struct gfx_font *f; int sc, b, it; uint32_t c;
    style_get(PV_P, &f, &sc, &b, &it, &c);
    emit_wrapped(PV_P, pbuf, 0, 0, f, sc, avail);
    pblen = 0;
}

static void pv_build(int avail)
{
    pv_free();
    adv_reset();
    pblen = 0;
    int fence = 0;
    struct gfx_font *f; int sc, b, it; uint32_t c;
    for (int i = 0; i < D.n; i++) {
        const char *s = D.line[i];
        int len = D.len[i];
        int t = 0; while (t < len && s[t] == ' ') t++;
        if (len - t >= 3 && s[t] == '`' && s[t+1] == '`' && s[t+2] == '`') {
            par_flush(avail); fence = !fence; continue;      /* ``` fence */
        }
        if (fence) { pv_add(PV_CODE, s, len, 0, 0, 1); continue; }

        int blank = 1;
        for (int k = 0; k < len; k++) if (s[k] != ' ' && s[k] != '\t') { blank = 0; break; }
        if (blank) { par_flush(avail); pv_add(PV_BLANK, "", 0, 0, 0, 1); continue; }

        int h = 0; while (h < len && s[h] == '#') h++;
        if (h >= 1 && h <= 6 && h < len && s[h] == ' ') {
            par_flush(avail);
            int st = PV_H1 + (h - 1);
            style_get(st, &f, &sc, &b, &it, &c);
            emit_wrapped(st, s + h + 1, 0, 0, f, sc, avail);
            continue;
        }
        if (is_hr(s, len)) { par_flush(avail); pv_add(PV_HR, "", 0, 0, 0, 1); continue; }

        if (s[0] == '>') {
            par_flush(avail);
            int off = 1; if (off < len && s[off] == ' ') off++;
            style_get(PV_QUOTE, &f, &sc, &b, &it, &c);
            emit_wrapped(PV_QUOTE, s + off, 14, 0, f, sc, avail - 14);
            continue;
        }
        if ((s[0] == '-' || s[0] == '*' || s[0] == '+') && len >= 2 && s[1] == ' ') {
            par_flush(avail);
            style_get(PV_LI, &f, &sc, &b, &it, &c);
            emit_wrapped(PV_LI, s + 2, 24, 1, f, sc, avail - 24);
            continue;
        }
        {
            int d = 0; while (d < len && s[d] >= '0' && s[d] <= '9') d++;
            if (d > 0 && d < len && s[d] == '.' && d + 1 < len && s[d+1] == ' ') {
                par_flush(avail);
                style_get(PV_NUM, &f, &sc, &b, &it, &c);
                emit_wrapped(PV_NUM, s + d + 2, 30, atoi(s), f, sc, avail - 30);
                continue;
            }
        }
        if (s[0] == '|') {
            par_flush(avail);
            if (!is_table_sep(s, len)) pv_add(PV_TABLE, s, len, 0, 0, 1);
            continue;
        }
        par_append(s, len);
    }
    par_flush(avail);
}

/* Shear a rectangle of the (white) preview to the right, more toward the top:
   the synthetic italic.  Clamped to the preview text columns. */
static void shear_rect(int x0, int y0, int w, int h)
{
    for (int y = y0; y < y0 + h; y++) {
        if (y < 0 || y >= win.height) continue;
        int sh = (y0 + h - 1 - y) / 3;
        if (sh <= 0) continue;
        uint32_t *row = win.pixels + (size_t)y * win.width;
        int lo = x0 < g_pvx0 ? g_pvx0 : x0;
        int hi = x0 + w > g_pvx1 ? g_pvx1 : x0 + w;
        for (int x = hi - 1; x >= lo + sh; x--) row[x] = row[x - sh];
        for (int x = lo; x < lo + sh && x < hi; x++) row[x] = 0xFFFFFF;
    }
}

/* Render one line of inline Markdown: **bold**, *italic*, `code`, [links],
   ![images].  Runs of one style are drawn together; italic runs are sheared. */
static void draw_inline(int x, int y, const char *s, struct gfx_font *bf,
                        int bsc, uint32_t bcol, int bbold, int bital)
{
    char run[1024]; int rl = 0;
    int bold = bbold, ital = bital, code = 0;
    int i = 0, n = (int)strlen(s);
#define FLUSH() do { if (rl) { run[rl] = '\0'; \
        struct gfx_font *f = code ? NULL : bf; int sc = code ? 2 : bsc; \
        uint32_t col = code ? 0x5A3A10 : bcol; \
        gfx_set_font(&win, f); int w = gfx_text_width(&win, run, sc); \
        int fh = font_h(f) * sc; \
        if (code) gfx_fill(&win, x - 1, y - 1, w + 2, fh + 2, 0xEDE7DD); \
        gfx_text(&win, x, y, run, col, sc); \
        if (bold) gfx_text(&win, x + 1, y, run, col, sc); \
        if (ital) shear_rect(x - 1, y - 1, w + fh / 3 + 3, fh + 3); \
        x += w + (ital ? fh / 8 : 0); rl = 0; } } while (0)
    while (i < n) {
        char ch = s[i];
        if (ch == '`') { FLUSH(); code = !code; i++; continue; }
        if (!code && (ch == '*' || ch == '_')) {
            if (i + 1 < n && s[i+1] == ch) { FLUSH(); bold = !bold; i += 2; continue; }
            FLUSH(); ital = !ital; i++; continue;
        }
        if (!code && ch == '\\' && i + 1 < n) { if (rl < 1023) run[rl++] = s[i+1]; i += 2; continue; }
        if (!code && ch == '!' && i + 1 < n && s[i+1] == '[') {
            int j = i + 2; const char *alt = s + j;
            while (j < n && s[j] != ']') j++;
            int al2 = j - (i + 2);
            for (const char *p = "[img: "; *p; p++) if (rl < 1023) run[rl++] = *p;
            for (int k = 0; k < al2 && rl < 1023; k++) run[rl++] = alt[k];
            if (rl < 1023) run[rl++] = ']';
            if (j < n && s[j] == ']') { j++; if (j < n && s[j] == '(') { while (j < n && s[j] != ')') j++; if (j < n) j++; } }
            i = j; continue;
        }
        if (!code && ch == '[') {
            int j = i + 1;
            while (j < n && s[j] != ']') j++;
            for (int k = i + 1; k < j && rl < 1023; k++) run[rl++] = s[k];
            if (j < n && s[j] == ']') { j++; if (j < n && s[j] == '(') { while (j < n && s[j] != ')') j++; if (j < n) j++; } }
            i = j; continue;
        }
        if (rl < 1023) run[rl++] = ch;
        i++;
        if (rl >= 1000) FLUSH();
    }
    FLUSH();
#undef FLUSH
}

static void draw_prow(struct prow *r, int px0, int y, int availw)
{
    struct gfx_font *f; int sc, bold, ital; uint32_t col;
    style_get(r->style, &f, &sc, &bold, &ital, &col);
    if (r->style == PV_BLANK) return;
    if (r->style == PV_HR) { gfx_fill(&win, px0, y + r->h / 2, availw, 2, 0xC2C9D0); return; }

    int tx = px0 + r->indent, ty = y + 2;
    if (r->style == PV_QUOTE) gfx_fill(&win, px0 + 2, y, 3, r->h, 0xB0BAC4);
    if (r->style == PV_LI && r->first)
        gfx_fill(&win, px0 + 10, y + r->h / 2 - 2, 4, 4, 0x404A54);
    if (r->style == PV_NUM && r->first) {
        char nb[16]; snprintf(nb, sizeof nb, "%d.", r->marker);
        gfx_set_font(&win, f); gfx_text(&win, px0 + 4, ty, nb, col, sc);
    }
    if (r->style == PV_CODE || r->style == PV_TABLE) {
        gfx_fill(&win, px0, y, availw, r->h, 0xF0ECE4);
        gfx_set_font(&win, f);                        /* raw, no inline parsing */
        gfx_text(&win, px0 + 4, ty, r->text, col, sc);
        if (bold) gfx_text(&win, px0 + 5, ty, r->text, col, sc);
    } else {
        draw_inline(tx, ty, r->text, f, sc, col, bold, ital);
    }
}


/* ------------------------------------------------------------------------ */
/* Per-section styles: the Settings menu, editing, persistence               */
/* ------------------------------------------------------------------------ */
/* Settings menu items: one per editable section (H4-H6 and tables share),
   plus a reset. `slot` is the style slot, or -1 for "reset". */
static const struct { const char *label; int slot; } secitems[] = {
    { N_("Heading 1..."),   PV_H1 },
    { N_("Heading 2..."),   PV_H2 },
    { N_("Heading 3..."),   PV_H3 },
    { N_("Heading 4-6..."), PV_H4 },
    { N_("Paragraph..."),   PV_P },
    { N_("List item..."),   PV_LI },
    { N_("Numbered..."),    PV_NUM },
    { N_("Quote..."),       PV_QUOTE },
    { N_("Code / table..."), PV_CODE },
    { N_("Reset to defaults"), -1 },
};
#define NSEC ((int)(sizeof(secitems) / sizeof(secitems[0])))

/* slot <-> config-file key */
static const struct { int slot; const char *key; } skeys[] = {
    { PV_H1, "h1" }, { PV_H2, "h2" }, { PV_H3, "h3" }, { PV_H4, "h456" },
    { PV_P, "p" }, { PV_LI, "li" }, { PV_NUM, "num" }, { PV_QUOTE, "quote" },
    { PV_CODE, "code" },
};
#define NSKEYS ((int)(sizeof(skeys) / sizeof(skeys[0])))

static void config_path(char *out, size_t n)
{
    struct passwd *pw = getpwuid(getuid());
    const char *home = pw && pw->pw_dir ? pw->pw_dir : "/home";
    snprintf(out, n, "%s/.config/mdedit", home);
}

static void save_styles(void)
{
    struct passwd *pw = getpwuid(getuid());
    const char *home = pw && pw->pw_dir ? pw->pw_dir : "/home";
    char dir[256]; snprintf(dir, sizeof dir, "%s/.config", home);
    mkdir(dir, 0755);                                 /* ignore "already exists" */

    char path[256]; config_path(path, sizeof path);
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "live %d\n", live_preview ? 1 : 0);
    for (int i = 0; i < NSKEYS; i++) {
        struct secstyle *e = &sty[skeys[i].slot];
        if (!e->set) continue;
        fprintf(f, "%s %d %06x %d %d %d %s\n", skeys[i].key,
                e->s.color_on ? 1 : 0, e->s.color & 0xFFFFFF, e->s.size,
                e->s.bold ? 1 : 0, e->s.italic ? 1 : 0,
                e->s.family[0] ? e->s.family : "-");
    }
    fclose(f);
}

static void load_styles(void)
{
    char path[256]; config_path(path, sizeof path);
    FILE *f = fopen(path, "rb");
    if (!f) return;
    char line[256];
    while (fgets(line, sizeof line, f)) {
        int lv;
        if (sscanf(line, "live %d", &lv) == 1) { live_preview = lv ? 1 : 0; continue; }
        char key[32], fam[160]; int on, sz, bo, it; unsigned col;
        if (sscanf(line, "%31s %d %x %d %d %d %159s",
                   key, &on, &col, &sz, &bo, &it, fam) != 7) continue;
        for (int i = 0; i < NSKEYS; i++) {
            if (strcmp(key, skeys[i].key) != 0) continue;
            struct secstyle *e = &sty[skeys[i].slot];
            e->set = 1; e->font_ok = 0;
            e->s.color_on = on; e->s.color = col & 0xFFFFFF; e->s.size = sz;
            e->s.bold = bo; e->s.italic = it;
            e->s.family[0] = '\0';
            if (strcmp(fam, "-") != 0) snprintf(e->s.family, sizeof e->s.family, "%s", fam);
            break;
        }
    }
    fclose(f);
}

static void reset_styles(void)
{
    char path[256]; config_path(path, sizeof path);
    remove(path);
    for (int i = 0; i <= PV_CODE; i++) { sty[i].set = 0; sty[i].font_ok = 0; }
}

/* Open the font-style dialog for one section, seeded with its current look. */
static void edit_section(int slot)
{
    struct gfx_font_style cur;
    if (sty[slot].set) {
        cur = sty[slot].s;
    } else {
        struct gfx_font *df; int dsc, db; uint32_t dc;
        style_default(slot, &df, &dsc, &db, &dc);
        cur.color_on = 0; cur.color = dc; cur.family[0] = '\0';
        cur.size = font_h(df) * dsc; cur.bold = db; cur.italic = 0;
    }
    if (gfx_pick_font_style(&cur) != 0) return;         /* cancelled */
    sty[slot].s = cur; sty[slot].set = 1; sty[slot].font_ok = 0;
    save_styles();
    pv_dirty = 1;
}


/* ------------------------------------------------------------------------ */
/* The preview widget                                                       */
/* ------------------------------------------------------------------------ */
static int pv_drag;                 /* dragging the scrollbar's thumb */

static void pv_mark_dirty(void)
{
    pv_dirty = 1;
    if (preview) mgf_update(preview);
}

static void draw_preview(int px, int cy, int pw, int ch)
{
    int availw = pw - SBAR_W - 2 * PVPAD; if (availw < 16) availw = 16;
    if (pv_dirty || pv_width != availw) {
        doc_from_text(mgf_text(editor));
        pv_build(availw); pv_width = availw; pv_dirty = 0;
    }

    gfx_fill(&win, px, cy, pw - SBAR_W, ch, 0xFFFFFF);
    int maxs = pv_total_h - ch; if (maxs < 0) maxs = 0;
    if (pv_scroll > maxs) pv_scroll = maxs;
    if (pv_scroll < 0) pv_scroll = 0;
    g_pvx0 = px + PVPAD; g_pvx1 = px + pw - SBAR_W - PVPAD;
    if (g_pvx0 < 0) g_pvx0 = 0;
    if (g_pvx1 > win.width) g_pvx1 = win.width;

    int fst = pv_n;
    for (int i = 0; i < pv_n; i++)
        if (PV[i].top + PV[i].h > pv_scroll) { fst = i; break; }
    for (int i = fst; i < pv_n; i++) {
        int ry = PV[i].top - pv_scroll;
        if (ry >= ch) break;
        draw_prow(&PV[i], px + PVPAD, cy + ry, availw);
    }

    int bx = px + pw - SBAR_W;
    gfx_fill(&win, bx, cy, SBAR_W, ch, 0xCED4DA);
    int th = pv_total_h > ch ? ch * ch / pv_total_h : ch; if (th < 16) th = 16;
    int ty = pv_total_h > ch ? cy + (ch - th) * pv_scroll / (pv_total_h - ch) : cy;
    gfx_fill(&win, bx + 2, ty, SBAR_W - 4, th, pv_total_h > ch ? 0x8A96A4 : 0xBFC6CE);
}

static void preview_paint(MgfWidget *w, MgfPainter *p)
{
    (void)w;
    struct gfx_window sw;
    int dx, dy;
    struct gfx_window *g = mgf_paint_gfx_begin(p, &sw, &dx, &dy);
    if (!g) return;
    win = *g;                       /* the code above draws in `win` */
    gfx_set_font(&win, uiptr);
    draw_preview(dx, dy, mgf_paint_width(p), mgf_paint_height(p));
    mgf_paint_gfx_end(p);
}

static void pv_scroll_to(MgfWidget *w, int y)
{
    int maxs = pv_total_h - mgf_geometry(w).h; if (maxs < 0) maxs = 0;
    pv_scroll = y < 0 ? 0 : y > maxs ? maxs : y;
    mgf_update(w);
}

/* The thumb follows the pointer: y in the widget, over its height. */
static void pv_thumb_at(MgfWidget *w, int y)
{
    int ch = mgf_geometry(w).h, maxs = pv_total_h - ch; if (maxs < 0) maxs = 0;
    pv_scroll_to(w, y * maxs / (ch > 0 ? ch : 1));
}

static int preview_event(MgfWidget *w, const MgfEvent *ev)
{
    int ch = mgf_geometry(w).h, step = ch / 12 + 8;
    switch (ev->type) {
    case MGF_EV_WHEEL:
        pv_scroll_to(w, pv_scroll + ev->wheel * 48);
        return 1;
    case MGF_EV_PRESS:
        if (ev->x >= mgf_geometry(w).w - SBAR_W) { pv_drag = 1; pv_thumb_at(w, ev->y); return 1; }
        return 0;
    case MGF_EV_MOVE:
        if (!pv_drag) return 0;
        pv_thumb_at(w, ev->y);
        return 1;
    case MGF_EV_RELEASE:
        if (!pv_drag) return 0;
        pv_drag = 0;
        return 1;
    case MGF_EV_KEY:
        if (!ev->pressed || !ev->extended) return 0;
        switch (ev->scancode) {
        case 0x48: pv_scroll_to(w, pv_scroll - step); return 1;          /* Up */
        case 0x50: pv_scroll_to(w, pv_scroll + step); return 1;          /* Down */
        case 0x49: pv_scroll_to(w, pv_scroll - (ch - step)); return 1;   /* Page Up */
        case 0x51: pv_scroll_to(w, pv_scroll + (ch - step)); return 1;   /* Page Down */
        case 0x47: pv_scroll_to(w, 0); return 1;                         /* Home */
        case 0x4F: pv_scroll_to(w, pv_total_h); return 1;                /* End */
        }
        return 0;
    }
    return 0;
}

static void preview_hint(MgfWidget *w, int *width, int *height)
{
    (void)w;
    *width = 200;
    *height = 120;
}

static const MgfClass preview_class = { "mdpreview", 0, NULL, NULL, preview_paint, preview_event,
                                        preview_hint, NULL, NULL };

/* ------------------------------------------------------------------------ */
/* Files                                                                    */
/* ------------------------------------------------------------------------ */
static const char *base_name(const char *p)
{
    const char *b = p;
    for (const char *q = p; *q; q++) if (*q == '/') b = q + 1;
    return b;
}

/* The status bar: the document's name, with a * while it is not saved. */
static void show_name(void)
{
    char label[300];
    snprintf(label, sizeof label, "%s%s", dirty_doc ? "*" : "",
             filename[0] ? base_name(filename) : _("untitled"));
    mgf_statusbar_message(status, label);
}

static void set_doc(const char *text)
{
    loading = 1;
    mgf_set_text(editor, text);
    loading = 0;
    dirty_doc = 0;
    pv_scroll = 0;
    pv_mark_dirty();
    show_name();
}

/* Load `path` into the editor: 0, or -1 if it cannot be read or is no text
   (a 0 byte would end it, and saving would lose the rest). */
static int doc_load(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    size_t got = 0, cap = 4096, n;
    char *buf = malloc(cap);
    while (buf && (n = fread(buf + got, 1, cap - got - 1, f)) > 0) {
        got += n;
        if (got == cap - 1) {
            char *more = realloc(buf, cap *= 2);
            if (!more) free(buf);
            buf = more;
        }
    }
    int bad = ferror(f);
    fclose(f);
    if (!buf) return -1;
    if (bad || memchr(buf, '\0', got)) { free(buf); return -1; }
    buf[got] = '\0';
    set_doc(buf);
    free(buf);
    return 0;
}

static int write_file(const char *path)
{
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    const char *t = mgf_text(editor);
    size_t n = strlen(t);
    int ok = fwrite(t, 1, n, f) == n;
    if (fclose(f) != 0) ok = 0;
    return ok ? 0 : -1;
}

/* Written beside it first, then put in its place: a full disk or a power cut
   leaves the old text. In place only where no file can be made. */
static int doc_save(const char *path)
{
    char real[PATH_MAX], tmp[PATH_MAX + 8];
    struct stat st;
    int there = stat(path, &st) == 0;
    if (!realpath(path, real))          /* (a link stays one) */
        snprintf(real, sizeof real, "%s", path);
    snprintf(tmp, sizeof tmp, "%s.new", real);
    if (there && access(real, W_OK) != 0) return -1;
    if (access(tmp, F_OK) == 0 || (there && !S_ISREG(st.st_mode))) {
        if (write_file(real) != 0) return -1;
    } else if (write_file(tmp) != 0) {
        int made = access(tmp, F_OK) == 0;
        unlink(tmp);
        if (made || write_file(real) != 0) return -1;
    } else {
        if (there) {
            if (chown(tmp, st.st_uid, st.st_gid) != 0 && st.st_uid != getuid()) {
                unlink(tmp);            /* somebody else's file: it stays theirs */
                tmp[0] = '\0';
            } else {
                chmod(tmp, st.st_mode & 07777);
            }
        }
        if (!tmp[0] ? write_file(real) != 0 : rename(tmp, real) != 0) {
            if (tmp[0]) unlink(tmp);
            return -1;
        }
    }
    dirty_doc = 0;
    show_name();
    return 0;
}

static int may_close(void);

static void act_new(MgfMenuItem *it, void *d)
{
    (void)it; (void)d;
    if (!may_close()) return;
    filename[0] = '\0';
    set_doc("");
}

static void act_open(MgfMenuItem *it, void *d)
{
    (void)it; (void)d;
    char path[256];
    if (!may_close()) return;
    if (mgf_open_file(mainwin, ".md,.markdown,.txt,*", NULL, path, sizeof path) != 0) return;
    if (doc_load(path) != 0) { mgf_message(mainwin, "error", "ok", _("Could not open that file.")); return; }
    snprintf(filename, sizeof filename, "%s", path);
    show_name();
}

static void act_save_as(MgfMenuItem *it, void *d)
{
    (void)it; (void)d;
    char path[256], offer[320];
    const char *home = getenv("HOME");
    if (filename[0]) snprintf(offer, sizeof offer, "%s", filename);
    else snprintf(offer, sizeof offer, "%s/%s.md", home ? home : "", _("untitled"));
    if (mgf_save_file(mainwin, ".md,.markdown,.txt,*", offer, path, sizeof path) != 0) return;
    if (doc_save(path) != 0) { mgf_message(mainwin, "error", "ok", _("Could not save to that location.")); return; }
    snprintf(filename, sizeof filename, "%s", path);
    show_name();
}

static void act_save(MgfMenuItem *it, void *d)
{
    if (!filename[0]) { act_save_as(it, d); return; }
    if (doc_save(filename) != 0)
        mgf_message(mainwin, "error", "ok", _("Could not save. Try Save As."));
}

/* The close box asks through on_close; mgf_close does not, so Quit asks. */
static int may_close(void)
{
    return !dirty_doc || mgf_message(mainwin, "warning", "yesno",
                                     _("The document has unsaved changes. Close it anyway?")) == 0;
}

static void act_quit(MgfMenuItem *it, void *d)
{
    (void)it; (void)d;
    if (may_close()) mgf_close(mainwin);
}

/* ------------------------------------------------------------------------ */
/* View and Settings                                                        */
/* ------------------------------------------------------------------------ */
/* One of the two panes always shows: turning the last one off is refused. */
static void act_view(MgfMenuItem *it, void *d)
{
    MgfWidget *pane = d, *other = pane == editor ? preview : editor;
    int on = mgf_menu_item_checked(it);
    if (!on && !mgf_visible(other)) { mgf_menu_item_set_checked(it, 1); return; }
    mgf_set_visible(pane, on);
    if (pane == preview && on) pv_mark_dirty();
}

static void act_refresh(MgfMenuItem *it, void *d) { (void)it; (void)d; pv_mark_dirty(); }

static void act_live(MgfMenuItem *it, void *d)
{
    (void)d;
    live_preview = mgf_menu_item_checked(it);
    save_styles();
    pv_mark_dirty();
}

static void act_section(MgfMenuItem *it, void *d)
{
    (void)it;
    int slot = (int)(intptr_t)d;
    if (slot < 0) reset_styles();               /* "Reset to defaults" */
    else edit_section(slot);
    pv_mark_dirty();
}

static void on_edit(MgfWidget *w, void *d)
{
    (void)w; (void)d;
    if (loading) return;
    if (!dirty_doc) { dirty_doc = 1; show_name(); }
    if (live_preview) pv_mark_dirty();
}

/* Closing with unsaved changes asks first. */
static void on_close(MgfWidget *w, void *d)
{
    (void)d;
    if (!may_close()) mgf_cancel(w);
}

/* ------------------------------------------------------------------------ */
/* Default font                                                             */
/* ------------------------------------------------------------------------ */
static void load_default_font(void)
{
    struct passwd *pw = getpwuid(getuid());
    const char *home = pw && pw->pw_dir ? pw->pw_dir : "/home";
    char cfg[256];
    snprintf(cfg, sizeof(cfg), "%s/.config/appearance", home);
    struct appearance look;
    appearance_defaults(&look);
    if (appearance_load(cfg, &look) != 0 || look.font[0] == '\0') return;
    if (gfx_load_font(look.font, &uifont) != 0) return;
    uiptr = &uifont;
}

/* ------------------------------------------------------------------------ */
/* main                                                                     */
/* ------------------------------------------------------------------------ */
int main(int argc, char **argv)
{
    bindtextdomain("mdedit", "/apps/mdedit/locale");
    textdomain("mdedit");
    mgf_init(argc, argv);
    mainwin = mgf_window(_("Markdown Editor"), W0, H0, MGF_RESIZABLE);
    if (!mainwin) {
        fprintf(stderr, "mdedit: cannot open a window\n");
        return 1;
    }
    load_default_font();
    load_styles();

    MgfWidget *col = mgf_vbox(mainwin);
    mgf_set_margins(col, 0);
    mgf_set_spacing(col, 0);
    MgfWidget *bar = mgf_menubar(mainwin);
    MgfWidget *split = mgf_splitter(col, 0);
    mgf_set_stretch(split, 1);
    editor = mgf_textedit(split, "");
    preview = mgf_widget_new(split, &preview_class);
    mgf_set_flags(preview, MGF_FOCUSABLE, 1);
    status = mgf_statusbar(mainwin);

    MgfMenu *file = mgf_menu_new();
    mgf_menu_add(file, _("New"), "Ctrl+N", act_new, NULL);
    mgf_menu_add(file, _("Open..."), "Ctrl+O", act_open, NULL);
    mgf_menu_add(file, _("Save"), "Ctrl+S", act_save, NULL);
    mgf_menu_add(file, _("Save As..."), NULL, act_save_as, NULL);
    mgf_menu_add_separator(file);
    mgf_menu_add(file, _("Quit"), "Ctrl+Q", act_quit, NULL);
    mgf_menubar_add(bar, _("File"), file);

    MgfMenu *view = mgf_menu_new();
    item_editor = mgf_menu_add(view, _("Editor"), NULL, act_view, editor);
    item_preview = mgf_menu_add(view, _("Preview"), NULL, act_view, preview);
    mgf_menu_item_set_checkable(item_editor, 1);
    mgf_menu_item_set_checked(item_editor, 1);
    mgf_menu_item_set_checkable(item_preview, 1);
    mgf_menu_item_set_checked(item_preview, 1);
    mgf_menu_add_separator(view);
    mgf_menu_add(view, _("Refresh"), "F5", act_refresh, NULL);
    mgf_menubar_add(bar, _("View"), view);

    MgfMenu *set = mgf_menu_new();
    item_live = mgf_menu_add(set, _("Live preview"), NULL, act_live, NULL);
    mgf_menu_item_set_checkable(item_live, 1);
    mgf_menu_item_set_checked(item_live, live_preview);
    mgf_menu_add_separator(set);
    for (int i = 0; i < NSEC; i++) {
        if (secitems[i].slot < 0) mgf_menu_add_separator(set);
        mgf_menu_add(set, _(secitems[i].label), NULL, act_section, (void *)(intptr_t)secitems[i].slot);
    }
    mgf_menubar_add(bar, _("Settings"), set);

    mgf_on(editor, MGF_CHANGED, on_edit, NULL);
    mgf_on(mainwin, MGF_CLOSE, on_close, NULL);

    /* The last argument is the file to open: the user's, or, with none, the
       example doc (the manifest's default_args). A file under a pack mount
       (/apps/...) is read-only, so open it as an untitled template. */
    if (argc > 1) {
        const char *path = argv[argc - 1];
        if (doc_load(path) != 0) {
            if (access(path, F_OK) == 0)
                mgf_message(mainwin, "error", "ok", _("Could not open that file."));
        } else if (strncmp(path, "/apps/", 6) != 0) {
            snprintf(filename, sizeof(filename), "%s", path);
        }
    }
    show_name();
    mgf_set_focus(editor);
    return mgf_run();
}
