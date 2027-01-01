/*
 * filter.c - hiding the rows that do not fit. The range is the sheet's
 * (sh_set_filter) and is saved; what is wanted of each column is known
 * only here, and what it hides are hidden rows in the file.
 */
#include "app.h"

static struct want *wants;
static int nwants;

struct want *want_of(ShSheet *s, int col, int make)
{
    for (int i = 0; i < nwants; i++)
        if (wants[i].s == s && wants[i].col == col)
            return &wants[i];
    if (!make)
        return NULL;
    struct want *w = realloc(wants, (size_t)(nwants + 1) * sizeof *w);
    if (!w)
        return NULL;
    wants = w;
    wants[nwants] = (struct want){ .s = s, .col = col };
    return &wants[nwants++];
}

static void empty(struct want *w)
{
    for (int i = 0; i < w->n; i++)
        free(w->no[i]);
    free(w->no);
    w->no = NULL;
    w->n = 0;
    *w->part = '\0';
}

void filter_forget(ShSheet *s)
{
    for (int i = nwants - 1; i >= 0; i--)
        if (!s || wants[i].s == s) {
            empty(&wants[i]);
            wants[i] = wants[--nwants];
        }
}

int filter_on(ShSheet *s, int col)
{
    const struct want *w = want_of(s, col, 0);
    return w && (w->n || *w->part);
}

static int text_order(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }
static int people_order(const void *a, const void *b) { return mgf_compare_natural(*(char *const *)a, *(char *const *)b); }

static int holds(const char *s, const char *part)
{
    size_t n = strlen(part);
    for (; *s; s++)
        if (!strncasecmp(s, part, n))
            return 1;
    return !n;
}

void filter_apply(void)
{
    ShRange r;
    int rows, shown = 0, all = 0;
    char t[SH_SHOWN], *key = t;
    if (!sh_filter(sheet, &r))
        return;
    sh_used(sheet, &rows, NULL);
    sh_begin(book);
    for (int i = r.r0 + 1; i <= r.r1 && i < rows; i++) {
        int fits = 1;
        for (int k = 0; k < nwants && fits; k++) {
            if (wants[k].s != sheet || (!wants[k].n && !*wants[k].part))
                continue;
            sh_shown(sheet, i, wants[k].col, t, sizeof t, NULL);
            if ((wants[k].n && bsearch(&key, wants[k].no, (size_t)wants[k].n, sizeof key, text_order)) || !holds(t, wants[k].part))
                fits = 0;
        }
        int hidden = sh_row_height(sheet, i) < 0;
        if (fits == hidden)
            sh_set_row_height(sheet, i, i, fits ? 0 : -1);
        shown += fits;
        all++;
    }
    sh_end(book);
    cells_changed();
    say(_("%d of %d rows are shown"), shown, all);
}

void filter_columns(ShSheet *s, int at, int n)
{
    for (int i = nwants - 1; i >= 0; i--) {
        if (wants[i].s != s || wants[i].col < at)
            continue;
        if (n < 0 && wants[i].col < at - n) {
            empty(&wants[i]);
            wants[i] = wants[--nwants];
        } else {
            wants[i].col += n;
        }
    }
}

static int hidden_by(ShSheet *s, const ShRange *f, int row) { return row > f->r0 && row <= f->r1 && sh_row_height(s, row) < 0; }

int shown_part(ShSheet *s, ShRange r, int *at, ShRange *out)
{
    ShRange f;
    int i = *at;
    if (i > r.r1)
        return 0;
    *out = r;
    out->r0 = i;
    *at = r.r1 + 1;
    if (!sh_filter(s, &f))
        return 1;
    int rows;
    sh_extent(s, &rows, NULL);          /* none after these is hidden */
    if (f.r1 >= rows) f.r1 = rows - 1;
    while (i <= r.r1 && hidden_by(s, &f, i))
        i++;
    if (i > r.r1)
        return 0;
    out->r0 = i;
    for (i = imax(i, f.r0); i < r.r1 && i < f.r1; i++)
        if (hidden_by(s, &f, i + 1)) {
            out->r1 = i;
            *at = i + 1;
            break;
        }
    return 1;
}

int hides_some(ShSheet *s, ShRange r)
{
    ShRange f;
    int rows;
    if (!sh_filter(s, &f))
        return 0;
    sh_extent(s, &rows, NULL);
    for (int i = imax(r.r0, f.r0 + 1); i <= r.r1 && i <= f.r1 && i < rows; i++)
        if (hidden_by(s, &f, i))
            return 1;
    return 0;
}

/* What is selected; if that is one cell, all that hangs together with it. */
ShRange selection_block(void)
{
    ShRange r = selection_used();
    if (r.r0 == r.r1 && r.c0 == r.c1) {
        int rows, cols;
        sh_used(sheet, &rows, &cols);
#define FULL(i, j) (sh_value(sheet, i, j).type != SH_EMPTY)
        for (int more = 1; more;) {
            more = 0;
            int up = 0, down = 0, left = 0, right = 0;
            for (int j = r.c0; j <= r.c1; j++) {
                up |= r.r0 > 0 && FULL(r.r0 - 1, j);
                down |= r.r1 + 1 < rows && FULL(r.r1 + 1, j);
            }
            for (int i = r.r0; i <= r.r1 && i < r.r0 + 1000; i++) {
                left |= r.c0 > 0 && FULL(i, r.c0 - 1);
                right |= r.c1 + 1 < cols && FULL(i, r.c1 + 1);
            }
            r.r0 -= up, r.r1 += down, r.c0 -= left, r.c1 += right;
            more = up | down | left | right;
        }
#undef FULL
    }
    return r;
}

/* Of a table only some columns are selected: sorted alone they would no
   longer belong to the others. */
int sort_block(ShRange *out)
{
    ShRange r = selection_block(), s = selection_used();
    if (s.r0 != s.r1 || s.c0 != s.c1) {
        ShRange w = r;
        int rows, cols;
        sh_used(sheet, &rows, &cols);
        for (int more = 1; more;) {
            int left = 0, right = 0;
            for (int i = r.r0; i <= r.r1 && !(left && right); i++) {
                left |= w.c0 > 0 && sh_value(sheet, i, w.c0 - 1).type != SH_EMPTY;
                right |= w.c1 + 1 < cols && sh_value(sheet, i, w.c1 + 1).type != SH_EMPTY;
            }
            w.c0 -= left, w.c1 += right;
            more = left | right;
        }
        if ((w.c0 != r.c0 || w.c1 != r.c1) && r.r1 > r.r0) {
            int a = ask_table();
            if (a < 0)
                return -1;
            if (a)
                r = w;
        }
    }
    *out = r;
    return 0;
}

/* A header: the filter's, or words over numbers, or bold over plain. */
int block_header(ShRange r)
{
    ShRange f;
    int says = 0;
    if (sh_filter(sheet, &f) && f.r0 == r.r0)
        return 1;
    for (int j = r.c0; j <= r.c1; j++) {
        ShValue a = sh_value(sheet, r.r0, j);
        if (a.type == SH_NUMBER || a.type == SH_BOOL)
            return 0;
        if (a.type != SH_TEXT)
            continue;
        int i = r.r0 + 1;
        while (i < r.r1 && i < r.r0 + 100 && sh_value(sheet, i, j).type == SH_EMPTY)
            i++;
        ShValue b = sh_value(sheet, i, j);
        says |= b.type == SH_NUMBER || b.type == SH_BOOL || (sh_style(sheet, r.r0, j)->bold && !sh_style(sheet, i, j)->bold && b.type != SH_EMPTY);
    }
    return says;
}

void sort_rows(ShRange r, const int *cols, const int *down, int n, int header)
{
    ShRange f;
    copied_moved();
    sh_begin(book);
    sh_sort(sheet, r, cols, down, n, header);
    if (sh_filter(sheet, &f) && f.r0 <= r.r1 && f.r1 >= r.r0) {
        sh_recalc(book);                /* what is shown decides what is hidden */
        filter_apply();
    }
    sh_end(book);
    cells_changed();
}

void filter_toggle(void)
{
    ShRange r;
    if (sh_filter(sheet, &r)) {
        filter_forget(sheet);
        sh_begin(book);
        for (int i = r.r0 + 1, rows = (sh_used(sheet, &rows, NULL), rows); i <= r.r1 && i < rows; i++)
            if (sh_row_height(sheet, i) < 0)
                sh_set_row_height(sheet, i, i, 0);
        sh_set_filter(sheet, NULL);
        sh_end(book);
        cells_changed();
        return;
    }
    r = selection_block();
    if (r.r1 == r.r0) {
        complain("%s", _("Select the rows to filter, with their header first."));
        return;
    }
    sh_set_filter(sheet, &r);
    cells_changed();
}

static struct { MgfWidget *dialog, *list, *part; } dlg;
static void on_sort(MgfWidget *w, void *data) { (void)w; mgf_dialog_done(dlg.dialog, (int)(intptr_t)data); }
static void on_all(MgfWidget *w, void *data)
{
    (void)w;
    for (MgfWidget *c = mgf_first_child(dlg.list); c; c = mgf_next_sibling(c))
        mgf_set_checked(c, data != NULL);
}

void filter_menu(int col)
{
    enum { MOST = 400 };
    ShRange r;
    int rows, n = 0, cap = 0;
    char t[SH_SHOWN], **all = NULL;
    if (!sh_filter(sheet, &r))
        return;
    sh_used(sheet, &rows, NULL);
    for (int i = r.r0 + 1; i <= r.r1 && i < rows; i++) {
        if (n == cap) {
            char **m = realloc(all, (size_t)(cap = cap ? cap * 2 : 256) * sizeof *all);
            if (!m)
                break;
            all = m;
        }
        sh_shown(sheet, i, col, t, sizeof t, NULL);
        if ((all[n] = strdup(t)) != NULL)
            n++;
    }
    int k = 0;
    if (n)
        qsort(all, (size_t)n, sizeof *all, text_order);
    for (int i = 0; i < n; i++) {
        if (k && !strcmp(all[k - 1], all[i])) free(all[i]);
        else all[k++] = all[i];
    }
    n = k;
    if (n)
        qsort(all, (size_t)n, sizeof *all, people_order);

    struct want *w = want_of(sheet, col, 1);
    if (!w)
        return;
    sh_shown(sheet, r.r0, col, t, sizeof t, NULL);
    dlg.dialog = mgf_dialog(win, *t ? t : _("Filter"), 340, 440);
    MgfWidget *box = mgf_vbox(dlg.dialog), *row = mgf_hbox(box);
    mgf_on(mgf_button(row, _("Sort &Ascending")), MGF_CLICKED, on_sort, (void *)2);
    mgf_on(mgf_button(row, _("Sort &Descending")), MGF_CLICKED, on_sort, (void *)3);
    row = mgf_hbox(box);
    mgf_label(row, _("&Contains:"));
    dlg.part = mgf_lineedit(row, w->part);
    mgf_set_stretch(dlg.part, 1);
    row = mgf_hbox(box);
    mgf_on(mgf_button(row, _("A&ll")), MGF_CLICKED, on_all, (void *)1);
    mgf_on(mgf_button(row, _("&None")), MGF_CLICKED, on_all, NULL);
    if (n > MOST) {
        snprintf(t, sizeof t, _("(the first %d of %d)"), MOST, n);
        mgf_label(row, t);
    }
    MgfWidget *area = mgf_scrollarea(box);
    mgf_set_stretch(area, 1);
    dlg.list = mgf_vbox(dlg.dialog);
    mgf_set_spacing(dlg.list, 2);
    for (int i = 0; i < n && i < MOST; i++) {
        char *key = all[i], name[200];
        size_t o = 0;                   /* an & is no shortcut here */
        for (const char *p = *key ? key : _("(empty)"); *p && o < sizeof name - 3; p++) {
            if (*p == '&') name[o++] = '&';
            name[o++] = *p == '\n' ? ' ' : *p;
        }
        name[o] = '\0';
        mgf_checkbox(dlg.list, name, !(w->n && bsearch(&key, w->no, (size_t)w->n, sizeof key, text_order)));
    }
    mgf_scrollarea_set_widget(area, dlg.list);
    mgf_dialog_buttons(dlg.dialog, box, MGF_OK | MGF_CANCEL);
    int what = mgf_dialog_run(dlg.dialog);
    if (what == 1) {
        empty(w);
        snprintf(w->part, sizeof w->part, "%s", mgf_text(dlg.part));
        w->no = calloc((size_t)n + 1, sizeof *w->no);
        int i = 0;
        for (MgfWidget *c = mgf_first_child(dlg.list); w->no && c && i < n; c = mgf_next_sibling(c), i++)
            if (!mgf_checked(c) && (w->no[w->n] = strdup(all[i])) != NULL)
                w->n++;
        if (w->n)
            qsort(w->no, (size_t)w->n, sizeof *w->no, text_order);
    }
    mgf_close(dlg.dialog);
    for (int i = 0; i < n; i++)
        free(all[i]);
    free(all);
    if (what == 1) {
        filter_apply();
    } else if (what > 1) {
        int down = what == 3;
        sort_rows(r, &col, &down, 1, 1);
    }
}
