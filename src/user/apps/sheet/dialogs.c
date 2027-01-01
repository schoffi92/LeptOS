/*
 * dialogs.c - the dialogs: looks, sorting, paper, charts, functions, names.
 */
#include <ctype.h>
#include <math.h>

#include "app.h"

static MgfWidget *combo_of(MgfWidget *parent, const char *const *names, int n, int now)
{
    MgfWidget *c = mgf_combobox(parent);
    for (int i = 0; i < n; i++)
        mgf_combo_add(c, _(names[i]));
    mgf_combo_set_current(c, now < 0 || now >= n ? 0 : now);
    return c;
}
#define COUNT(a) ((int)(sizeof (a) / sizeof *(a)))

static MgfWidget *part(MgfWidget *box)  /* a row in a column */
{
    MgfWidget *r = mgf_hbox(box);
    mgf_set_margins(r, 0);
    return r;
}

/* A button that shows a colour, and opens the colour dialog. */
struct ink { long rgb; MgfWidget *button; const char *none; };
static void ink_show(struct ink *k)
{
    char t[40];
    snprintf(t, sizeof t, "#%06lX", k->rgb);
    mgf_set_text(k->button, k->rgb < 0 ? k->none : t);
}
static void ink_pick(MgfWidget *w, void *data)
{
    struct ink *k = data;
    uint32_t rgb;
    if (mgf_pick_color(mgf_window_of(w), k->rgb < 0 ? 0 : (uint32_t)k->rgb, &rgb) == 0)
        k->rgb = rgb;
    ink_show(k);
}
static void ink_none(MgfWidget *w, void *data)
{
    struct ink *k = data;
    (void)w;
    k->rgb = -1;
    ink_show(k);
}
static MgfWidget *ink_row(MgfWidget *parent, struct ink *k, long rgb, const char *none)
{
    MgfWidget *r = mgf_hbox(parent);
    mgf_set_margins(r, 0);
    k->rgb = rgb;
    k->none = none;
    k->button = mgf_button(r, "");
    mgf_set_stretch(k->button, 1);
    mgf_on(k->button, MGF_CLICKED, ink_pick, k);
    mgf_on(mgf_button(r, none), MGF_CLICKED, ink_none, k);
    ink_show(k);
    return r;
}

/* ---- How cells look ---------------------------------------------------------------------- */

struct change { ShStyle was, now; };
static void change_look(void *data, ShStyle *st)        /* only what was changed in the dialog */
{
    const struct change *c = data;
#define TAKE(f) if (memcmp(&c->was.f, &c->now.f, sizeof c->was.f)) memcpy(&st->f, &c->now.f, sizeof st->f)
    TAKE(font); TAKE(size); TAKE(bold); TAKE(italic); TAKE(underline); TAKE(strike); TAKE(color); TAKE(fill);
    TAKE(align); TAKE(valign); TAKE(wrap); TAKE(indent); TAKE(format); TAKE(unlocked);
#undef TAKE
}

/* Ready formats. */
static const char *const codes[] = {
    "", "0", "0.00", "#,##0", "#,##0.00", "#,##0;[Red]-#,##0", "#,##0.00;[Red]-#,##0.00", "0%", "0.00%", "0.00E+00", "# ?/?", "# ?\?/?\?",
    "[$\xE2\x82\xAC]#,##0.00", "#,##0.00 [$\xE2\x82\xAC]", "#,##0 [$Ft]", "[$$]#,##0.00", "[$\xC2\xA3]#,##0.00",
    "yyyy-mm-dd", "m/d/yyyy", "d/m/yyyy", "dd.mm.yyyy", "yyyy.mm.dd.", "d mmmm yyyy", "yyyy. mmmm d.", "d mmm", "dddd", "h:mm", "h:mm:ss", "h:mm AM/PM", "[h]:mm:ss", "yyyy-mm-dd h:mm", "@",
};

static struct { MgfWidget *list, *code, *sample; double v; int text; } nf;
static void nf_sample(MgfWidget *w, void *data)
{
    char t[SH_SHOWN + 40], s[SH_SHOWN];
    (void)w;
    (void)data;
    sh_format(book, nf.v, mgf_text(nf.code), s, sizeof s, NULL);
    snprintf(t, sizeof t, _("Example: %s"), s);
    mgf_set_text(nf.sample, t);
}
static void nf_pick(MgfWidget *w, void *data)
{
    int row = mgf_list_current(w), i = row < 0 ? -1 : (int)(intptr_t)mgf_list_data(w, row);
    (void)data;
    if (i >= 0 && i < COUNT(codes)) {
        mgf_set_text(nf.code, codes[i]);
        nf_sample(NULL, NULL);
    }
}

static int by_text(const void *a, const void *b) { return strcasecmp(*(const char *const *)a, *(const char *const *)b); }
int font_names(const char ***out)
{
    static const char *names[300];
    static int n;
    if (!n) {
        for (int i = 0; i < tl_fonts_count(fonts) && n < COUNT(names); i++) {
            const char *f = tl_fonts_family(fonts, i);
            int k = 0;
            while (k < n && strcmp(names[k], f))
                k++;
            if (k == n)
                names[n++] = f;
        }
        qsort(names, (size_t)n, sizeof *names, by_text);
    }
    *out = names;
    return n;
}

static const char *const lines[] = { N_("Thin"), N_("Medium"), N_("Thick"), N_("Dashed"), N_("Dotted"), N_("Double") };
static const char *const frames_[] = { N_("Leave as they are"), N_("None"), N_("Around every cell"), N_("Around the selection"), N_("Below"), N_("Above and below"), N_("Left and right") };

static void border_cell(void *data, ShStyle *st)
{
    ShBorder *b = data;                 /* four of them; line 255: leave */
    for (int i = 0; i < 4; i++)
        if (b[i].line != 255)
            st->border[i] = b[i];
}
/* kind: as in frames_. Edges are done for themselves, so that a whole
   column stays one style. */
void put_borders(ShRange r, int kind, int line, long color)
{
    ShBorder on = { (uint8_t)line, (uint32_t)(color < 0 ? 0 : color) }, off = { 0, 0 }, no = { 255, 0 };
    if (kind <= 0 || too_many(r))
        return;
    sh_begin(book);
#define PUT(range, l, r_, t, b) do { ShBorder q_[4] = { l, r_, t, b }; restyle_shown(range, border_cell, q_); } while (0)
    if (kind == 1) PUT(r, off, off, off, off);
    if (kind == 2) PUT(r, on, on, on, on);
    if (kind == 3 || kind == 5) PUT(((ShRange){ r.r0, r.c0, r.r0, r.c1 }), no, no, on, no);
    if (kind == 3 || kind == 4 || kind == 5) PUT(((ShRange){ r.r1, r.c0, r.r1, r.c1 }), no, no, no, on);
    if (kind == 3 || kind == 6) {
        PUT(((ShRange){ r.r0, r.c0, r.r1, r.c0 }), on, no, no, no);
        PUT(((ShRange){ r.r0, r.c1, r.r1, r.c1 }), no, on, no, no);
    }
#undef PUT
    /* The neighbours' lines at the same places would show through. */
    if (kind == 1) {
        ShBorder q[4] = { no, no, no, no };
        if (r.r0 > 0) { q[SH_BOTTOM] = off; sh_restyle(sheet, (ShRange){ r.r0 - 1, r.c0, r.r0 - 1, r.c1 }, border_cell, q); q[SH_BOTTOM] = no; }
        if (r.c0 > 0) { q[SH_RIGHT] = off; sh_restyle(sheet, (ShRange){ r.r0, r.c0 - 1, r.r1, r.c0 - 1 }, border_cell, q); q[SH_RIGHT] = no; }
        if (r.r1 < SH_ROWS - 1) { q[SH_TOP] = off; sh_restyle(sheet, (ShRange){ r.r1 + 1, r.c0, r.r1 + 1, r.c1 }, border_cell, q); q[SH_TOP] = no; }
        if (r.c1 < SH_COLS - 1) { q[SH_LEFT] = off; sh_restyle(sheet, (ShRange){ r.r0, r.c1 + 1, r.r1, r.c1 + 1 }, border_cell, q); }
    }
    sh_end(book);
    cells_changed();
}

void dlg_format(int page)
{
    static const char *const across[] = { N_("Automatic"), N_("Left"), N_("Center"), N_("Right"), N_("Justified") };
    static const char *const up[] = { N_("Bottom"), N_("Middle"), N_("Top") };
    static const int ups[] = { SH_VALIGN_BOTTOM, SH_VALIGN_MIDDLE, SH_VALIGN_TOP };
    struct view *v = cur();
    struct change c;
    const char *family;
    double size;
    char s[SH_SHOWN];
    c.was = *sh_style(sheet, v->row, v->col);
    sh_book_font(book, &family, &size);
    ShValue now = sh_value(sheet, v->row, v->col);
    MgfWidget *d = mgf_dialog(win, _("Format Cells"), 460, 430), *box = mgf_vbox(d), *tabs = mgf_tabs(box), *p, *f;
    mgf_set_stretch(tabs, 1);

    p = mgf_tabs_add(tabs, _("&Number"));
    nf.v = now.type == SH_NUMBER ? now.number : 1234.5;
    nf.list = mgf_listview(p);
    mgf_list_add_column(nf.list, _("Shown as"), 190);
    mgf_list_add_column(nf.list, _("Code"), -1);
    mgf_set_stretch(nf.list, 1);
    for (int i = 0; i < COUNT(codes); i++) {
        sh_format(book, sh_format_dates(codes[i]) && fabs(nf.v) < 3000 ? 46391.5625 : nf.v, codes[i], s, sizeof s, NULL);
        int row = mgf_list_add(nf.list, s);
        mgf_list_set_cell(nf.list, row, 1, *codes[i] ? codes[i] : _("(none)"));
        mgf_list_set_data(nf.list, row, (void *)(intptr_t)i);   /* the list can be sorted */
    }
    f = part(p);
    mgf_label(f, _("&Code:"));
    nf.code = mgf_lineedit(f, c.was.format);
    mgf_set_stretch(nf.code, 1);
    nf.sample = mgf_label(p, "");
    nf_sample(NULL, NULL);
    mgf_on(nf.code, MGF_CHANGED, nf_sample, NULL);
    mgf_on(nf.list, MGF_CHANGED, nf_pick, NULL);

    p = mgf_tabs_add(tabs, _("&Font"));
    f = mgf_form(p);
    const char **names;
    int n = font_names(&names), own = -1;
    MgfWidget *font = mgf_combobox(f);
    for (int i = 0; i < n; i++) {
        mgf_combo_add(font, names[i]);
        if (!strcmp(names[i], *c.was.font ? c.was.font : family)) own = i;
    }
    if (own < 0) {                      /* one the file names and we have not */
        own = n;
        mgf_combo_add(font, *c.was.font ? c.was.font : family);
    }
    mgf_combo_set_current(font, own);
    mgf_form_row(f, _("Font:"), font);
    double was_size = c.was.size > 0 ? c.was.size : size;
    MgfWidget *points = mgf_spinbox(f, 4, 200, (int)(was_size + 0.5));
    mgf_form_row(f, _("Size:"), points);
    struct ink ink, paper;
    mgf_form_row(f, _("Colour:"), ink_row(f, &ink, c.was.color, _("Automatic")));
    mgf_form_row(f, _("Background:"), ink_row(f, &paper, c.was.fill, _("None")));
    MgfWidget *bold = mgf_checkbox(p, _("&Bold"), c.was.bold), *italic = mgf_checkbox(p, _("&Italic"), c.was.italic),
              *under = mgf_checkbox(p, _("&Underlined"), c.was.underline), *strike = mgf_checkbox(p, _("&Struck through"), c.was.strike);

    p = mgf_tabs_add(tabs, _("&Alignment"));
    f = mgf_form(p);
    MgfWidget *ha = combo_of(f, across, COUNT(across), c.was.align);
    mgf_form_row(f, _("Horizontal:"), ha);
    MgfWidget *va = combo_of(f, up, COUNT(up), c.was.valign == SH_VALIGN_TOP ? 2 : c.was.valign == SH_VALIGN_MIDDLE);
    mgf_form_row(f, _("Vertical:"), va);
    MgfWidget *indent = mgf_spinbox(f, 0, 50, c.was.indent);
    mgf_form_row(f, _("Indent:"), indent);
    MgfWidget *wrap = mgf_checkbox(p, _("&Wrap text into lines"), c.was.wrap);

    p = mgf_tabs_add(tabs, _("B&orders"));
    f = mgf_form(p);
    struct ink line_ink;
    MgfWidget *kind = combo_of(f, frames_, COUNT(frames_), 0);
    mgf_form_row(f, _("Lines:"), kind);
    MgfWidget *line = combo_of(f, lines, COUNT(lines), 0);
    mgf_form_row(f, _("Kind:"), line);
    mgf_form_row(f, _("Colour:"), ink_row(f, &line_ink, -1, _("Black")));

    mgf_dialog_buttons(d, box, MGF_OK | MGF_CANCEL);
    mgf_tabs_set_current(tabs, page);
    if (mgf_dialog_run(d) == 1) {
        c.now = c.was;
        memset(c.now.format, 0, sizeof c.now.format);
        snprintf(c.now.format, sizeof c.now.format, "%s", mgf_text(nf.code));
        if (!strcmp(c.now.format, c.was.format)) memcpy(c.now.format, c.was.format, sizeof c.now.format);
        if (mgf_combo_current(font) != own) {
            memset(c.now.font, 0, sizeof c.now.font);
            snprintf(c.now.font, sizeof c.now.font, "%s", mgf_text(font));
        }
        if (mgf_value(points) != (int)(was_size + 0.5)) c.now.size = (float)mgf_value(points);
        c.now.color = ink.rgb;
        c.now.fill = paper.rgb;
        c.now.bold = (uint8_t)mgf_checked(bold);
        c.now.italic = (uint8_t)mgf_checked(italic);
        c.now.underline = (uint8_t)mgf_checked(under);
        c.now.strike = (uint8_t)mgf_checked(strike);
        c.now.align = (uint8_t)mgf_combo_current(ha);
        c.now.valign = (uint8_t)ups[mgf_combo_current(va)];
        c.now.indent = (uint8_t)mgf_value(indent);
        c.now.wrap = (uint8_t)mgf_checked(wrap);
        int k = mgf_combo_current(kind), l = mgf_combo_current(line) + 1;
        long rgb = line_ink.rgb;
        mgf_close(d);
        sh_begin(book);
        restyle(change_look, &c);
        put_borders(selection(), k, l, rgb);
        sh_end(book);
        cells_changed();
        return;
    }
    mgf_close(d);
}

/* ---- Sorting --------------------------------------------------------------------------------- */

void dlg_sort(void)
{
    static const char *const ways[] = { N_("Ascending"), N_("Descending") };
    ShRange r;
    int at_col = cur()->col;
    if (sort_block(&r) != 0)
        return;
    char t[SH_SHOWN], name[24];
    MgfWidget *col[3], *way[3];
    int n = r.c1 - r.c0 + 1, header = 1;
    if (r.r1 <= r.r0) {
        complain("%s", _("Select the rows to sort."));
        return;
    }
    if (n > 200) n = 200;
    select_range(r, 0);                 /* so it is seen what will be sorted */
    /* A first row of texts over other things is a header. */
    for (int j = 0; j < n; j++)
        if (sh_value(sheet, r.r0, r.c0 + j).type == SH_NUMBER) header = 0;
    MgfWidget *d = mgf_dialog(win, _("Sort"), 420, 260), *box = mgf_vbox(d), *f = mgf_form(box);
    static const char *const says[] = { N_("Sort by:"), N_("then by:"), N_("then by:") };
    for (int i = 0; i < 3; i++) {
        MgfWidget *row = mgf_hbox(f);
        mgf_set_margins(row, 0);
        col[i] = mgf_combobox(row);
        mgf_set_stretch(col[i], 1);
        if (i) mgf_combo_add(col[i], "-");
        for (int j = 0; j < n; j++) {
            char show[60];
            sh_shown(sheet, r.r0, r.c0 + j, t, sizeof t, NULL);
            sh_cell_name(-1, r.c0 + j, 0, name);
            snprintf(show, sizeof show, header && *t ? "%s: %.40s" : "%s", name, t);
            mgf_combo_add(col[i], show);
        }
        int at = at_col - r.c0;
        mgf_combo_set_current(col[i], i ? 0 : at >= 0 && at < n ? at : 0);
        way[i] = combo_of(row, ways, 2, 0);
        mgf_form_row(f, _(says[i]), row);
    }
    MgfWidget *head = mgf_checkbox(box, _("The first &row is a header and stays"), header);
    mgf_spacer(box);
    mgf_dialog_buttons(d, box, MGF_OK | MGF_CANCEL);
    if (mgf_dialog_run(d) == 1) {
        int cols[3], down[3], k = 0;
        for (int i = 0; i < 3; i++) {
            int at = mgf_combo_current(col[i]) - (i > 0);
            if (at < 0)
                continue;
            cols[k] = r.c0 + at;
            down[k++] = mgf_combo_current(way[i]);
        }
        sort_rows(r, cols, down, k, mgf_checked(head));
    }
    mgf_close(d);
}

/* ---- Paper --------------------------------------------------------------------------------------- */

static const struct { const char *name; double w, h; } papers[] = {
    { "A4", 595.3, 841.9 }, { "A3", 841.9, 1190.6 }, { "A5", 419.5, 595.3 }, { "Letter", 612, 792 }, { "Legal", 612, 1008 }
};

void dlg_page(void)
{
    static const char *const ways[] = { N_("Upright"), N_("Sideways") };
    static const char *const sides[] = { N_("Left"), N_("Right"), N_("Top"), N_("Bottom") };
    ShPage p;
    char t[80];
    ShRange r;
    sh_page(sheet, &p);
    double *margin[4] = { &p.left, &p.right, &p.top, &p.bottom };
    MgfWidget *d = mgf_dialog(win, _("Page Setup"), 500, 500), *box = mgf_vbox(d), *f = mgf_form(box), *m[4], *row;
    MgfWidget *paper = mgf_combobox(f);
    int now = 0;
    for (int i = 0; i < COUNT(papers); i++) {
        mgf_combo_add(paper, papers[i].name);
        if (fabs(papers[i].w - p.width) < 3 && fabs(papers[i].h - p.height) < 3) now = i;
    }
    mgf_combo_set_current(paper, now);
    mgf_form_row(f, _("Paper:"), paper);
    MgfWidget *way = combo_of(f, ways, 2, p.landscape);
    mgf_form_row(f, _("Orientation:"), way);
    row = mgf_hbox(f);
    mgf_set_margins(row, 0);
    for (int i = 0; i < 4; i++) {
        MgfWidget *c = mgf_vbox(row);
        mgf_set_margins(c, 0);
        mgf_label(c, _(sides[i]));
        m[i] = mgf_spinbox(c, 0, 100, (int)(*margin[i] * 25.4 / 72 + 0.5));
    }
    mgf_form_row(f, _("Margins (mm):"), row);
    MgfWidget *scale = mgf_spinbox(f, 10, 400, (int)(p.scale * 100 + 0.5));
    mgf_form_row(f, _("Size (%):"), scale);
    row = mgf_hbox(f);
    mgf_set_margins(row, 0);
    MgfWidget *fw = mgf_spinbox(row, 0, 99, p.fit_width), *fh = mgf_spinbox(row, 0, 999, p.fit_height);
    mgf_label(row, _("wide, high (0: any)"));
    mgf_form_row(f, _("Or fit on pages:"), row);
    *t = '\0';
    if (p.title0 >= 0) snprintf(t, sizeof t, "%d:%d", p.title0 + 1, p.title1 + 1);
    MgfWidget *titles = mgf_lineedit(f, t);
    mgf_lineedit_set_placeholder(titles, "1:1");
    mgf_form_row(f, _("Rows on every page:"), titles);
    MgfWidget *head = mgf_lineedit(f, p.header), *foot = mgf_lineedit(f, p.footer);
    mgf_lineedit_set_max(head, 120);
    mgf_lineedit_set_max(foot, 120);
    mgf_form_row(f, _("Header:"), head);
    mgf_form_row(f, _("Footer:"), foot);
    mgf_label_set_wrap(mgf_label(box, _("&L, &C, &R: left, in the middle, right. &P the page, &N how many, &D the date, &T the time, &F the file, &A the sheet.")), 3);
    MgfWidget *grid_ = mgf_checkbox(box, _("Print the &grid"), p.gridlines), *names = mgf_checkbox(box, _("Print row and column &names"), p.headings),
              *center = mgf_checkbox(box, _("&Center on the page"), p.center);
    mgf_spacer(box);
    mgf_dialog_buttons(d, box, MGF_OK | MGF_CANCEL);
    if (mgf_dialog_run(d) == 1) {
        now = mgf_combo_current(paper);
        p.width = papers[now].w;
        p.height = papers[now].h;
        p.landscape = mgf_combo_current(way);
        for (int i = 0; i < 4; i++)
            if (mgf_value(m[i]) != (int)(*margin[i] * 25.4 / 72 + 0.5)) *margin[i] = mgf_value(m[i]) * 72 / 25.4;
        p.fit_width = mgf_value(fw);
        p.fit_height = mgf_value(fh);
        p.scale = mgf_value(scale) / 100.0;
        p.title0 = p.title1 = -1;
        if (sh_parse_range(mgf_text(titles), &r) == 0) {
            p.title0 = r.r0;
            p.title1 = r.r1 == SH_ROWS - 1 ? r.r0 : r.r1;
        }
        snprintf(p.header, sizeof p.header, "%s", mgf_text(head));
        snprintf(p.footer, sizeof p.footer, "%s", mgf_text(foot));
        p.gridlines = mgf_checked(grid_);
        p.headings = mgf_checked(names);
        p.center = mgf_checked(center);
        sh_set_page(sheet, &p);
        cells_changed();
    }
    mgf_close(d);
}

/* ---- Charts ------------------------------------------------------------------------------------------ */

static void area_text(char *out, size_t n, int r0, int c0, int r1, int c1)
{
    char a[24], b[24];
    sh_cell_name(r0, c0, 1, a);
    sh_cell_name(r1, c1, 1, b);
    snprintf(out, n, r0 == r1 && c0 == c1 ? "%s" : "%s:%s", a, b);
}

/* The series of a range: its columns, or its rows. */
void chart_series(ShChart *c, ShRange r, int in_rows, int names, int labels)
{
    int first_r = r.r0 + (in_rows ? labels : names), first_c = r.c0 + (in_rows ? names : labels);
    c->n = 0;
    for (int i = in_rows ? first_r : first_c; i <= (in_rows ? r.r1 : r.c1) && c->n < SH_SERIES; i++) {
        int k = c->n++;
        memset(&c->series[k], 0, sizeof c->series[k]);
        c->series[k].color = -1;
        if (in_rows) {
            area_text(c->series[k].values, sizeof c->series[k].values, i, first_c, i, r.c1);
            if (names) area_text(c->series[k].name, sizeof c->series[k].name, i, r.c0, i, r.c0);
            if (labels) area_text(c->series[k].labels, sizeof c->series[k].labels, r.r0, first_c, r.r0, r.c1);
        } else {
            area_text(c->series[k].values, sizeof c->series[k].values, first_r, i, r.r1, i);
            if (names) area_text(c->series[k].name, sizeof c->series[k].name, r.r0, i, r.r0, i);
            if (labels) area_text(c->series[k].labels, sizeof c->series[k].labels, first_r, r.c0, r.r1, r.c0);
        }
    }
}

/* What a range looks like: are there names above, labels on the left? */
void chart_guess(ShRange r, int type, int *names, int *labels, int *in_rows)
{
    *names = *labels = 0;
    for (int j = r.c0 + (r.c1 > r.c0); j <= r.c1 && r.r1 > r.r0; j++)
        *names |= sh_value(sheet, r.r0, j).type == SH_TEXT;
    ShValue v = sh_value(sheet, r.r0 + *names, r.c0);
    if (r.c1 > r.c0)
        *labels = v.type == SH_TEXT || type == SH_SCATTER_CHART || (v.type == SH_NUMBER && (sh_format_dates(sh_style(sheet, r.r0 + *names, r.c0)->format) & SH_DAYS)) ||
                  (*names && sh_value(sheet, r.r0, r.c0).type == SH_EMPTY);
    *in_rows = r.c1 - r.c0 > (r.r1 - r.r0) * 2 && type != SH_SCATTER_CHART;
}

void dlg_chart(int i)
{
    static const char *const types[] = { N_("Columns"), N_("Bars"), N_("Lines"), N_("Areas"), N_("Pie"), N_("Dots (x, y)") };
    static const char *const stacks[] = { N_("Side by side"), N_("On top of each other"), N_("Parts of 100%") };
    static const char *const ins[] = { N_("Columns"), N_("Rows") };
    ShChart c;
    ShRange r = selection_block();
    int names, labels, in_rows, fresh = i < 0;
    char t[64] = "";
    if (fresh) {
        memset(&c, 0, sizeof c);
        c.width = 380;
        c.height = 230;
        c.legend = 1;
        if (r.r0 == r.r1 && r.c0 == r.c1) {
            complain("%s", _("Select the numbers for the chart, with their names."));
            return;
        }
        area_text(t, sizeof t, r.r0, r.c0, r.r1, r.c1);
    } else if (sh_chart(sheet, i, &c) != 0) {
        return;
    }
    chart_guess(r, c.type, &names, &labels, &in_rows);
    MgfWidget *d = mgf_dialog(win, _("Chart"), 440, 400), *box = mgf_vbox(d), *f = mgf_form(box);
    MgfWidget *type = combo_of(f, types, COUNT(types), c.type);
    mgf_form_row(f, _("Kind:"), type);
    MgfWidget *stack = combo_of(f, stacks, COUNT(stacks), c.stacked);
    mgf_form_row(f, _("Several series:"), stack);
    MgfWidget *title = mgf_lineedit(f, c.title);
    mgf_form_row(f, _("Title:"), title);
    MgfWidget *xt = mgf_lineedit(f, c.xtitle), *yt = mgf_lineedit(f, c.ytitle);
    mgf_form_row(f, _("Under the names:"), xt);
    mgf_form_row(f, _("Beside the values:"), yt);
    MgfWidget *data = mgf_lineedit(f, t);
    if (!fresh) mgf_lineedit_set_placeholder(data, _("as it is"));
    mgf_form_row(f, _("Cells:"), data);
    MgfWidget *in = combo_of(f, ins, 2, in_rows);
    mgf_form_row(f, _("Series are in:"), in);
    MgfWidget *top = mgf_checkbox(box, _("The first &row has names"), names), *left = mgf_checkbox(box, _("The first &column has names"), labels),
              *legend = mgf_checkbox(box, _("Show the &legend"), c.legend);
    mgf_spacer(box);
    mgf_dialog_buttons(d, box, MGF_OK | MGF_CANCEL);
    while (mgf_dialog_run(d) == 1) {
        ShSheet *of;
        c.type = mgf_combo_current(type);
        c.stacked = mgf_combo_current(stack);
        c.legend = mgf_checked(legend);
        snprintf(c.title, sizeof c.title, "%s", mgf_text(title));
        snprintf(c.xtitle, sizeof c.xtitle, "%s", mgf_text(xt));
        snprintf(c.ytitle, sizeof c.ytitle, "%s", mgf_text(yt));
        if (*mgf_text(data)) {
            if (sh_parse_area(sheet, mgf_text(data), &of, &r) != 0 || of != sheet) {
                mgf_message(d, "warning", "ok", _("The cells are written like A1:C9, on this sheet."));
                continue;
            }
            int rows, cols, by_rows = mgf_combo_current(in);
            sh_used(sheet, &rows, &cols);
            if (r.r1 >= rows) r.r1 = imax(r.r0, rows - 1);
            if (r.c1 >= cols) r.c1 = imax(r.c0, cols - 1);
            chart_series(&c, r, by_rows, by_rows ? mgf_checked(left) : mgf_checked(top), by_rows ? mgf_checked(top) : mgf_checked(left));
        }
        if (!c.n) {
            mgf_message(d, "warning", "ok", _("There are no numbers in these cells."));
            continue;
        }
        if (fresh) {                    /* beside the numbers */
            c.row = r.r0;
            c.col = imin(r.c1 + 1, SH_COLS - 1);
            c.dx = c.dy = 8;
            i = sh_charts(sheet);
        }
        if (sh_set_chart(sheet, i, &c) == 0)
            select_chart(i);
        cells_changed();
        break;
    }
    mgf_close(d);
}

/* ---- Functions --------------------------------------------------------------------------------------------- */

static struct { MgfWidget *d, *find, *list, *args; } fn;
static void fn_fill(MgfWidget *w, void *data)
{
    const char *name, *args, *about, *part = mgf_text(fn.find);
    (void)w;
    (void)data;
    mgf_list_clear(fn.list);
    int n = 0;
    for (int i = 0; (name = sh_function(i, &args, &about)) != NULL && n < 400; i++) {
        int fits = !*part;
        for (const char *p = name; !fits && *p; p++) fits = !strncasecmp(p, part, strlen(part));
        for (const char *p = about; !fits && *p; p++) fits = !strncasecmp(p, part, strlen(part));
        if (!fits)
            continue;
        mgf_list_set_cell(fn.list, mgf_list_add(fn.list, name), 1, about);
        mgf_list_set_data(fn.list, n, (void *)(intptr_t)i);
        n++;
    }
    if (n) mgf_list_set_current(fn.list, 0);
}
static void fn_show(MgfWidget *w, void *data)
{
    int i = mgf_list_current(w);
    const char *args = "", *name = i < 0 ? "" : sh_function((int)(intptr_t)mgf_list_data(w, i), &args, NULL);
    char t[400];
    (void)data;
    snprintf(t, sizeof t, "%s(%s)", name, args);
    mgf_set_text(fn.args, t);
}
static void fn_take(MgfWidget *w, void *data) { (void)w; (void)data; mgf_dialog_done(fn.d, 1); }

void dlg_function(void)
{
    fn.d = mgf_dialog(win, _("Insert a Function"), 560, 460);
    MgfWidget *box = mgf_vbox(fn.d), *row = part(box);
    mgf_label(row, _("&Find:"));
    fn.find = mgf_lineedit(row, "");
    mgf_set_stretch(fn.find, 1);
    fn.list = mgf_listview(box);
    mgf_set_stretch(fn.list, 1);
    mgf_list_add_column(fn.list, _("Function"), 150);
    mgf_list_add_column(fn.list, _("What it does"), -1);
    fn.args = mgf_label(box, "");
    mgf_label_set_wrap(fn.args, 2);
    mgf_on(fn.find, MGF_CHANGED, fn_fill, NULL);
    mgf_on(fn.list, MGF_CHANGED, fn_show, NULL);
    mgf_on(fn.list, MGF_ACTIVATED, fn_take, NULL);
    fn_fill(NULL, NULL);
    mgf_dialog_buttons(fn.d, box, MGF_OK | MGF_CANCEL);
    int ok = mgf_dialog_run(fn.d), i = mgf_list_current(fn.list);
    char t[64] = "";
    if (ok == 1 && i >= 0)
        snprintf(t, sizeof t, "%s(", sh_function((int)(intptr_t)mgf_list_data(fn.list, i), NULL, NULL));
    mgf_close(fn.d);
    if (*t) {
        if (!editing()) edit_start("=", 0);
        edit_insert(t);
        mgf_set_focus(grid);
    }
}

/* ---- Names ------------------------------------------------------------------------------------------------------ */

static struct { MgfWidget *d, *list, *name, *text; } nm;
static void nm_over(MgfWidget *w, void *data) { (void)w; (void)data; mgf_dialog_done(nm.d, 0); }
static void nm_fill(void)
{
    const char *name;
    ShSheet *of;
    char t[500];
    mgf_list_clear(nm.list);
    for (int i = 0; sh_name_get(book, i, &name, &of, t, sizeof t) == 0; i++)
        mgf_list_set_cell(nm.list, mgf_list_add(nm.list, name), 1, t);
}
static void nm_show(MgfWidget *w, void *data)
{
    int i = mgf_list_current(w);
    (void)data;
    if (i >= 0) {
        mgf_set_text(nm.name, mgf_list_cell(w, i, 0));
        mgf_set_text(nm.text, mgf_list_cell(w, i, 1));
    }
}
static void nm_do(MgfWidget *w, void *data)
{
    const char *name = mgf_text(nm.name), *text = mgf_text(nm.text);
    char t[600];
    (void)w;
    if (!*name)
        return;
    ShSheet *of = NULL;                 /* one sheet's own name stays that */
    const char *is;
    for (int i = 0; sh_name_get(book, i, &is, &of, t, sizeof t) == 0 && strcasecmp(is, name); i++)
        of = NULL;
    snprintf(t, sizeof t, "%s%s", *text == '=' ? "" : "=", text);
    if (sh_name_set(book, of, name, data ? t : NULL) != 0)
        mgf_message(nm.d, "warning", "ok", _("A name has letters and digits and is not like a cell's (A1); it means cells or a formula."));
    nm_fill();
    cells_changed();
}

void dlg_names(void)
{
    char t[300], a[60];
    ShRange r = selection();
    nm.d = mgf_dialog(win, _("Names"), 480, 380);
    MgfWidget *box = mgf_vbox(nm.d), *f;
    nm.list = mgf_listview(box);
    mgf_set_stretch(nm.list, 1);
    mgf_list_add_column(nm.list, _("Name"), 150);
    mgf_list_add_column(nm.list, _("Means"), -1);
    f = mgf_form(box);
    nm.name = mgf_lineedit(f, "");
    mgf_form_row(f, _("&Name:"), nm.name);
    area_text(a, sizeof a, r.r0, r.c0, r.r1, r.c1);
    char quoted[200];
    size_t k = 0;
    for (const char *p = sh_sheet_name(sheet); *p && k < sizeof quoted - 3; p++) {
        if (*p == '\'') quoted[k++] = '\'';
        quoted[k++] = *p;
    }
    quoted[k] = '\0';
    snprintf(t, sizeof t, "'%s'!%s", quoted, a);
    nm.text = mgf_lineedit(f, t);
    mgf_form_row(f, _("&Means:"), nm.text);
    MgfWidget *row = part(box);
    mgf_on(mgf_button(row, _("&Set")), MGF_CLICKED, nm_do, (void *)1);
    mgf_on(mgf_button(row, _("&Remove")), MGF_CLICKED, nm_do, NULL);
    mgf_spacer(row);
    MgfWidget *done = mgf_button(row, _("Close"));
    mgf_on(done, MGF_CLICKED, nm_over, NULL);
    mgf_button_set_cancel(done, 1);
    mgf_on(nm.list, MGF_CHANGED, nm_show, NULL);
    nm_fill();
    mgf_dialog_run(nm.d);
    mgf_close(nm.d);
}
/* ---- Before it is lost ----------------------------------------------------------------------------------------------- */

static MgfWidget *asking;
static void answer(MgfWidget *w, void *data) { (void)w; mgf_dialog_done(asking, (int)(intptr_t)data); }

/* Two ways to go on and none: 1, 0, -1. */
static int ask_three(const char *what, const char *yes, const char *no, int width, int lines)
{
    asking = mgf_dialog(win, _(APP), width, 90 + lines * 20);
    MgfWidget *box = mgf_vbox(asking);
    mgf_label_set_wrap(mgf_label(box, what), lines);
    mgf_spacer(box);
    MgfWidget *row = part(box), *b;
    mgf_spacer(row);
    b = mgf_button(row, yes);
    mgf_button_set_default(b, 1);
    mgf_on(b, MGF_CLICKED, answer, (void *)2);
    mgf_on(mgf_button(row, no), MGF_CLICKED, answer, (void *)1);
    b = mgf_button(row, _("Cancel"));
    mgf_button_set_cancel(b, 1);
    mgf_on(b, MGF_CLICKED, answer, (void *)0);
    int r = mgf_dialog_run(asking);
    mgf_close(asking);
    return r - 1;
}

int ask_save(void)
{
    return ask_three(_("The workbook has changes that are not saved. Save them?"), _("&Save"), _("&Do not save"), 400, 2);
}

int ask_table(void)
{
    return quiet ? 1 : ask_three(_("The columns beside the selected ones have something in them too. Sorted alone, the selected cells would no longer stand in the rows they belong to."),
                                 _("Sort &Whole Rows"), _("Only the &Selected"), 460, 3);
}
