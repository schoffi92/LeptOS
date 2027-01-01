/*
 * sheet - Spreadsheet: XLSX, ODS and CSV files (docs/spreadsheet.md), on
 * MGF. libsheet has the cells, the formulas and the files; app.h says what
 * is where in here. This file: the window, its commands, files, --test.
 *
 *   sheet [FILE]
 *   sheet --pdf FILE OUT.pdf           no window: its pages as a PDF
 *   sheet --convert FILE OUT           into another format, by OUT's name
 *   sheet --test                       checks, on a window never shown
 */
#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <pwd.h>
#include <stdarg.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "app.h"
#include "clip.h"

const size_t posix_stack_size = 4u << 20;       /* formulas in formulas */

#define RECENT 8
#define COUNT(a) ((int)(sizeof (a) / sizeof *(a)))

MgfWidget *win, *grid, *bar, *namebox;
ShBook *book;
ShSheet *sheet;
TlFonts *fonts;
double zoom = 1;
char path[512];

static MgfWidget *status, *sums, *zoomed, *tabs, *findbar, *findtext, *withtext, *findcase, *b_bold, *b_italic, *b_under, *c_font, *c_size;
static MgfMenu *menu_cells, *menu_rows, *menu_cols, *menu_chart, *menu_tab;
static MgfMenuItem *i_filter, *i_grid, *i_freeze;
static char lang[16] = "en";
static unsigned long saved;             /* sh_serial then */
static int asked_lost, filling;
static ShSheet *asked_csv;              /* the sheet that may go into the CSV file */
int quiet;                              /* --test: no boxes */
static char recent[RECENT][512];
static int nrecent;
static const char *const sizes[] = { "8", "9", "10", "11", "12", "14", "16", "18", "20", "24", "28", "36", "48", "72" };
static const char **families;
static int nfamilies;

/* ---- Telling --------------------------------------------------------------------------- */

static char said[600];
void say(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(said, sizeof said, fmt, ap);
    va_end(ap);
    mgf_statusbar_message(status, said);
}

void complain(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(said, sizeof said, fmt, ap);
    va_end(ap);
    if (!quiet)
        mgf_message(win, "warning", "ok", said);
}

static int sure(const char *text) { return quiet || mgf_message(win, "warning", "okcancel", text) == 0; }

/* libsheet's reasons are in English; these are translated. */
const char *reason(const char *why)
{
    static const char *const known[] = {
        N_("no such file"),
        N_("you may not read it"),
        N_("it cannot be read"),
        N_("the file is damaged"),
        N_("not a spreadsheet"),
        N_("not a text file"),
        N_("too big"),
        N_("out of memory"),
        N_("it has a password"),
        N_("an old Excel file (.xls) or one with a password: save it as .xlsx or .ods"),
        N_("unknown kind of file: use .xlsx, .ods or .csv"),
        N_("you may not write there"),
        N_("the disk is full"),
        N_("it cannot be written"),
        N_("a \" is missing"),
        N_("a ) is missing"),
        N_("a ) too many"),
        N_("a } is missing"),
        N_("not a value in { }"),
        N_("only values may be in { }"),
        N_("too many values in { }"),
        N_("rows of different lengths in { }"),
        N_("something is missing between two arguments"),
        N_("something is missing, or too much"),
        N_("too many arguments"),
        N_("too many brackets inside each other"),
        N_("too many functions inside each other"),
        N_("too many signs"),
        N_("# begins no formula"),
        N_("not a number"),
        N_("not a cell on a sheet"),
        N_("the formula is not finished"),
        N_("the formula is too long"),
    };
    for (int i = 0; i < COUNT(known); i++)
        if (!strcmp(why, known[i]))
            return _(known[i]);
    return why;
}

static const char *base(const char *p) { return strrchr(p, '/') ? strrchr(p, '/') + 1 : p; }

static void title(void)
{
    static char was[600];
    char t[600];
    snprintf(t, sizeof t, "%s%s", sh_serial(book) != saved ? "* " : "", *path ? base(path) : _("New workbook"));
    if (strcmp(t, was)) {
        strcpy(was, t);
        mgf_set_text(win, t);
    }
}

/* Sum, average, count of what is selected. */
static void show_sums(void)
{
    ShRange r = selection_used();
    double sum = 0;
    long numbers = 0, all = 0;
    char t[300] = "", a[80], b[80];
    for (int i = r.r0 - 1; (i = sh_next_row(sheet, i)) >= 0 && i <= r.r1;)
        for (int k = r.c0 - 1; (k = sh_next_col(sheet, i, k)) >= 0 && k <= r.c1;) {
            ShValue v = sh_value(sheet, i, k);
            all += v.type != SH_EMPTY;
            if (v.type == SH_NUMBER) {
                sum += v.number;
                numbers++;
            }
        }
    if (numbers > 1) {
        sh_format(book, sum, "", a, sizeof a, NULL);
        sh_format(book, sum / (double)numbers, "", b, sizeof b, NULL);
        snprintf(t, sizeof t, _("Sum: %s   Average: %s   Count: %ld"), a, b, all);
    } else if (all > 1) {
        snprintf(t, sizeof t, _("Count: %ld"), all);
    }
    mgf_set_text(sums, t);
}

void state_changed(void)
{
    struct view *v = cur();
    char t[60], a[24], b[24];
    ShRange r = selection(), one = { v->row, v->col, v->row, v->col };
    const ShStyle *st = sh_style(sheet, v->row, v->col);
    sh_merged(sheet, v->row, v->col, &one);
    if (editing() || !memcmp(&r, &one, sizeof r))
        snprintf(t, sizeof t, "%s", sh_cell_name(v->row, v->col, 0, a));
    else if (r.r1 == SH_ROWS - 1 && r.r0 == 0)
        snprintf(t, sizeof t, "%s:%s", sh_cell_name(-1, r.c0, 0, a), sh_cell_name(-1, r.c1, 0, b));
    else if (r.c1 == SH_COLS - 1 && r.c0 == 0)
        snprintf(t, sizeof t, "%d:%d", r.r0 + 1, r.r1 + 1);
    else
        snprintf(t, sizeof t, "%s:%s", sh_cell_name(r.r0, r.c0, 0, a), sh_cell_name(r.r1, r.c1, 0, b));
    if (strcmp(mgf_text(namebox), t))
        mgf_set_text(namebox, t);
    filling = 1;
    mgf_set_text(b_bold, st->bold ? "[B]" : " B ");
    mgf_set_text(b_italic, st->italic ? "[I]" : " I ");
    mgf_set_text(b_under, st->underline ? "[U]" : " U ");
    const char *family;
    double size;
    sh_book_font(book, &family, &size);
    if (*st->font) family = st->font;
    if (st->size > 0) size = st->size;
    int at = -1;
    for (int i = 0; i < nfamilies && at < 0; i++)
        if (!strcmp(families[i], family)) at = i;
    if (at < 0) {                       /* the file's, and not here: its name all the same, at the end */
        static char other[64];
        if (strcmp(other, family)) {
            snprintf(other, sizeof other, "%s", family);
            if (mgf_combo_count(c_font) > nfamilies) {
                mgf_combo_clear(c_font);
                for (int i = 0; i < nfamilies; i++)
                    mgf_combo_add(c_font, families[i]);
            }
            mgf_combo_add(c_font, other);
        }
        at = nfamilies;
    }
    if (mgf_combo_current(c_font) != at) mgf_combo_set_current(c_font, at);
    at = -1;
    for (int i = 0; i < COUNT(sizes); i++)
        if (atoi(sizes[i]) == (int)(size + 0.5)) at = i;
    if (mgf_combo_current(c_size) != at) mgf_combo_set_current(c_size, at);
    filling = 0;
    snprintf(t, sizeof t, "%d%%", (int)(zoom * 100 + 0.5));
    if (strcmp(mgf_text(zoomed), t)) mgf_set_text(zoomed, t);
    int fr, fc;
    sh_frozen(sheet, &fr, &fc);
    mgf_menu_item_set_checked(i_freeze, fr || fc);
    mgf_menu_item_set_checked(i_filter, sh_filter(sheet, &r));
    mgf_menu_item_set_checked(i_grid, sh_gridlines(sheet));
    show_sums();
    title();
    mgf_update(bar);
}

/* ---- The sheets' tabs ---------------------------------------------------------------------- */

static int tab_first, tab_down = -1;

static int tab_width(int i) { return mgf_text_width(sh_sheet_name(sh_sheet(book, i))) + 24; }

static void tabs_paint(MgfWidget *w, MgfPainter *p)
{
    int W = mgf_paint_width(p), H = mgf_paint_height(p), x = 0, h = mgf_text_height(), n = sh_sheets(book);
    uint32_t bg = mgf_color(MGF_COLOR_BG), ink = mgf_color(MGF_COLOR_TEXT), dim = 0;
    (void)w;
    for (int s = 0; s < 24; s += 8)
        dim |= (((bg >> s & 255) * 4 + (ink >> s & 255)) / 5) << s;
    mgf_paint_fill(p, 0, 0, W, H, bg);
    mgf_paint_fill(p, 0, 0, W, 1, dim);
    mgf_paint_text(p, 8, (H - h) / 2, "+", ink);
    x = 28;
    for (int i = tab_first; i < n && x < W; i++) {
        ShSheet *s = sh_sheet(book, i);
        if (sh_hidden(s))
            continue;
        int tw = tab_width(i);
        if (s == sheet) {
            mgf_paint_fill(p, x, 0, tw, H, 0xFFFFFF);
            mgf_paint_fill(p, x, H - 3, tw, 3, mgf_color(MGF_COLOR_SEL));
        }
        mgf_paint_text(p, x + 12, (H - h) / 2, sh_sheet_name(s), s == sheet ? 0x202020 : ink);
        mgf_paint_fill(p, x + tw - 1, 3, 1, H - 6, dim);
        x += tw;
    }
}

static int tab_at(int px)
{
    int x = 28;
    if (px < x)
        return -1;
    for (int i = tab_first; i < sh_sheets(book); i++) {
        if (sh_hidden(sh_sheet(book, i)))
            continue;
        x += tab_width(i);
        if (px < x)
            return i;
    }
    return -2;
}

static void go_sheet(ShSheet *s)
{
    if (!s || s == sheet)
        return;
    if (editing() && !edit_wants_cell() && edit_commit() != 0)
        return;
    show_sheet(s);
    tabs_changed();
}

static int tabs_event(MgfWidget *w, const MgfEvent *ev)
{
    static struct timespec last;
    struct timespec t;
    (void)w;
    if (ev->type == MGF_EV_WHEEL) {
        tab_first = imax(0, imin(sh_sheets(book) - 1, tab_first + ev->wheel));
        mgf_update(tabs);
        return 1;
    }
    if (ev->type == MGF_EV_RELEASE) {
        int to = tab_at(ev->x);
        if (tab_down >= 0 && to >= 0 && to != tab_down) {       /* dragged to another place */
            sh_sheet_move(sh_sheet(book, tab_down), to);
            tabs_changed();
            title();
        }
        tab_down = -1;
        return 1;
    }
    if (ev->type != MGF_EV_PRESS)
        return 0;
    int i = tab_at(ev->x);
    if (i == -1) {
        act(A_SHEET_ADD);
        return 1;
    }
    if (i < 0)
        return ev->button == 1;
    int same = sh_sheet(book, i) == sheet;
    go_sheet(sh_sheet(book, i));
    if (ev->button != 1)
        return 0;
    clock_gettime(CLOCK_MONOTONIC, &t);
    if (same && (t.tv_sec - last.tv_sec) * 1000 + (t.tv_nsec - last.tv_nsec) / 1000000 < 400) {
        act(A_SHEET_RENAME);
        return 1;
    }
    last = t;
    tab_down = i;
    return 1;
}

static void tabs_hint(MgfWidget *w, int *width, int *height)
{
    (void)w;
    *width = 100;
    *height = mgf_text_height() + 9;
}

void tabs_changed(void)
{
    int at = sh_sheet_index(sheet), x = 28;
    if (tab_first > at)
        tab_first = at;
    for (int i = tab_first; i <= at; i++)
        x += tab_width(i);
    if (x > mgf_geometry(tabs).w && tab_first < at)
        tab_first = at;
    mgf_update(tabs);
}

/* ---- Files -------------------------------------------------------------------------------------- */

static void config_file(char *out, size_t n, int make)
{
    struct passwd *pw = getpwuid(getuid());
    const char *home = pw && pw->pw_dir ? pw->pw_dir : "/";
    snprintf(out, n, "%s/.config", home);
    if (make)
        mkdir(out, 0755);
    snprintf(out, n, "%s/.config/sheet", home);
}

static void load_recent(void)
{
    char s[600];
    config_file(s, sizeof s, 0);
    FILE *f = fopen(s, "r");
    while (f && nrecent < RECENT && fgets(s, sizeof s, f)) {
        s[strcspn(s, "\n")] = '\0';
        if (*s == '/' && strlen(s) < sizeof recent[0])
            strcpy(recent[nrecent++], s);
    }
    if (f)
        fclose(f);
}

static void add_recent(const char *p)
{
    int at = 0;
    char s[600];
    if (quiet)
        return;
    while (at < nrecent && strcmp(recent[at], p))
        at++;
    if (at == nrecent)
        at = nrecent < RECENT ? nrecent++ : RECENT - 1;
    memmove(recent[1], recent[0], (size_t)at * sizeof recent[0]);
    snprintf(recent[0], sizeof recent[0], "%s", p);
    config_file(s, sizeof s, 1);
    FILE *f = fopen(s, "w");
    for (int i = 0; f && i < nrecent; i++)
        fprintf(f, "%s\n", recent[i]);
    if (f)
        fclose(f);
}

static ShClip *clip;                    /* what was copied here */
static char *clip_text;                 /* and as it went to the clipboard */
static struct { ShSheet *s; ShRange r; int cut; } from;

static void clip_drop(void)
{
    sh_clip_free(clip);
    free(clip_text);
    clip = NULL;
    clip_text = NULL;
    ants(NULL, NULL);
}

static void take_book(ShBook *b, const char *p)
{
    ShBook *old = book;
    clip_drop();
    filter_forget(NULL);
    book = b;
    sheet = NULL;
    for (int i = 0; i < sh_sheets(b) && !sheet; i++)
        if (!sh_hidden(sh_sheet(b, i)))
            sheet = sh_sheet(b, i);
    if (!sheet)
        sheet = sh_sheet(b, 0);
    views_forget();
    snprintf(path, sizeof path, "%s", p);
    saved = sh_serial(book);
    asked_lost = 0;
    asked_csv = NULL;
    tab_first = 0;
    sh_free(old);
    show_sheet(sheet);
    tabs_changed();
}

static int store(const char *p);
static int leave(void)                  /* 0: what is here may go */
{
    if (editing() && edit_commit() != 0)
        return -1;
    if (sh_serial(book) == saved || quiet)
        return 0;
    int a = ask_save();
    if (a == 1)
        act(A_SAVE);
    return a == 0 || (a == 1 && sh_serial(book) == saved) ? 0 : -1;
}

static int open_book(const char *p)
{
    char why[200], full[512];
    if (*p != '/' && getcwd(full, sizeof full - 1) && strlen(full) + strlen(p) + 2 < sizeof full) {
        strcat(full, "/");
        strcat(full, p);
        p = full;
    }
    say(_("Opening %.200s..."), base(p));
    mgf_repaint(win);
    ShBook *b = sh_open(p, lang, why, sizeof why);
    if (!b) {
        say("%s", "");
        complain(_("%.200s cannot be opened: %s"), base(p), reason(why));
        return -1;
    }
    take_book(b, p);
    add_recent(path);
    say("%s", "");
    return 0;
}

static int ends(const char *p, const char *e)
{
    size_t n = strlen(p), k = strlen(e);
    return n > k && !strcasecmp(p + n - k, e);
}

/* What saving over the file it came from would lose. */
static int lost_ok(void)
{
    static const char *const what[] = {
        N_("pictures"), N_("comments"), N_("conditional formats"), N_("allowed values"), N_("pivot tables"), N_("macros"),
        N_("some charts"), N_("links"), N_("parts of a cell with looks of their own"),
        N_("tables"), N_("print areas, protection, groups of rows or additions of other programs"),
    };
    unsigned l = sh_lost(book);
    char t[900];
    if (!l || asked_lost)
        return 1;
    size_t n = (size_t)snprintf(t, sizeof t, "%s\n\n", _("The file has things this program does not know, and saving would lose them:"));
    for (int i = 0; i < COUNT(what); i++)
        if (l & 1u << i)
            n += (size_t)snprintf(t + n, n < sizeof t ? sizeof t - n : 0, "- %s\n", _(what[i]));
    snprintf(t + n, n < sizeof t ? sizeof t - n : 0, "\n%s", _("Save anyway? (Save As keeps the old file.)"));
    asked_lost = sure(t);
    return asked_lost;
}

static int store(const char *p)
{
    char why[200] = "";
    int bad;
    if (ends(p, ".csv")) {
        if (asked_csv != sheet && !sure(_("A CSV file has only the values of this one sheet: no formulas, no looks, no other sheets. Save it so?")))
            return -1;
        asked_csv = sheet;
        errno = 0;
        bad = sh_write_csv(sheet, p, 0);
        if (bad) snprintf(why, sizeof why, "%s", errno == EACCES || errno == EPERM || errno == EROFS ? "you may not write there" : errno == ENOSPC ? "the disk is full" : "it cannot be written");
    } else {
        bad = sh_save(book, p, why, sizeof why);
    }
    if (bad) {
        complain(_("%.300s could not be written. %s"), base(p), reason(why));
        return -1;
    }
    if (p != path)
        snprintf(path, sizeof path, "%s", p);
    saved = sh_serial(book);
    add_recent(path);
    title();
    say(_("Saved: %.300s"), base(path));
    return 0;
}

static int known(const char *p) { return ends(p, ".xlsx") || ends(p, ".ods") || ends(p, ".csv"); }

/* The name to offer when saving: the file's own, or one in the user's home. */
static void name_to_offer(char *s, size_t size)
{
    const char *home = getenv("HOME");
    if (*path) snprintf(s, size, "%s", path);
    else snprintf(s, size, "%s/%s", home ? home : "", _("Workbook"));
}

/* The name that was chosen, with the ending it needs. The file dialog has
   asked about replacing the name without it: ask about this one. 0: no. */
static int with_ending(char *p, size_t size, const char *end)
{
    char t[700];
    if (strlen(p) + strlen(end) >= size)
        return 0;
    strcat(p, end);
    if (access(p, F_OK) != 0)
        return 1;
    snprintf(t, sizeof t, _("%.300s is there already. Replace it?"), base(p));
    return sure(t);
}

static void save_as(void)
{
    char p[512], s[600];
    name_to_offer(s, sizeof s - 6);
    if (!known(s)) {
        char *dot = strrchr(s, '.');
        strcpy(dot && dot > base(s) ? dot : s + strlen(s), ".xlsx");
    }
    if (mgf_save_file(win, ".xlsx,.ods,.csv", s, p, sizeof p) != 0)
        return;
    if (!known(p) && !with_ending(p, sizeof p, ".xlsx"))
        return;
    if (strcmp(p, path) || lost_ok())
        store(p);
}

static void export(ShSheet *only)
{
    char p[512], s[700];
    name_to_offer(s, sizeof s - 5);
    char *dot = strrchr(s, '.');
    strcpy(dot && dot > base(s) ? dot : s + strlen(s), ".pdf");
    if (mgf_save_file(win, ".pdf", s, p, sizeof p) != 0)
        return;
    if (!ends(p, ".pdf") && !with_ending(p, sizeof p, ".pdf"))
        return;
    int n = export_pdf(book, only, p, *path ? base(path) : _("Workbook"));
    if (n < 0) complain(_("%.300s could not be written. %s"), base(p), "");
    else if (!n) complain("%s", _("There is nothing to print."));
    else say(_("Saved: %.300s"), base(p));
}

struct to_print { ShSheet *only; const char *title; };
static int draw_pages(void *data, PrintJob *j)
{
    const struct to_print *p = data;
    return draw_sheets(j, book, p->only, p->title) < 0 ? -1 : 0;
}

static void print_it(void)
{
    struct to_print p = { NULL, *path ? base(path) : _("Workbook") };
    int n = count_pages(book, NULL);
    if (n <= 0) {
        complain("%s", _("There is nothing to print."));
        return;
    }
    PrintDocument d = { .title = p.title, .program = "LeptOS " APP, .pages = n, .draw = draw_pages, .data = &p };
    if (print_document(win, &d) == 1) say("%s", _("On its way to the printer"));
}

/* ---- The clipboard ------------------------------------------------------------------------------------- */

#define MOST_CELLS 500000               /* made at once: each takes some hundred bytes, and undoing it again */
int too_many(ShRange r)
{
    if ((r.r0 == 0 && r.r1 == SH_ROWS - 1) || (r.c0 == 0 && r.c1 == SH_COLS - 1))
        return 0;                       /* whole rows and columns are one thing each */
    if ((double)(r.r1 - r.r0 + 1) * (r.c1 - r.c0 + 1) <= MOST_CELLS)
        return 0;
    complain(_("That would be more than %d cells at once. Select fewer, or whole columns."), MOST_CELLS);
    return 1;
}

int in_the_way(ShSheet *s, ShRange r)
{
    if (!hides_some(s, r))
        return 0;
    complain("%s", _("The filter hides some rows in between: they would be moved or lost unseen. Switch the filter off first, or copy instead."));
    return 1;
}

void copied_moved(void)
{
    if (clip && from.cut) clip_drop();
    else ants(NULL, NULL);
}

/* What is seen of r, with a filter on: the clip and its text. */
static void copy_shown(ShRange r)
{
    ShClip *all = sh_copy(sheet, r);
    int *row = malloc((size_t)(r.r1 - r.r0 + 1) * sizeof *row), n = 0, at = r.r0;
    ShRange part;
    char *text = NULL;
    size_t len = 0;
    while (row && shown_part(sheet, r, &at, &part)) {
        for (int i = part.r0; i <= part.r1; i++)
            row[n++] = i - r.r0;
        char *t = sh_copy_text(sheet, part), *more = t ? realloc(text, len + strlen(t) + 2) : NULL;
        if (more) {
            text = more;
            if (len && text[len - 1] != '\n') text[len++] = '\n';
            strcpy(text + len, t);
            len += strlen(t);
        }
        free(t);
    }
    if (n) {
        clip = sh_clip_rows(all, row, n);
        clip_text = text;
    } else {
        free(text);
    }
    sh_clip_free(all);
    free(row);
}

static void copy(int cut)
{
    ShRange r = selection_used();
    if (cut && in_the_way(sheet, r))
        return;
    clip_drop();
    if (hides_some(sheet, r)) {
        copy_shown(r);
    } else {
        clip = sh_copy(sheet, r);
        clip_text = sh_copy_text(sheet, r);
    }
    from.s = sheet;
    from.r = r;
    from.cut = cut;
    if (!clip || !clip_text)
        return;
    size_t n = strlen(clip_text);
    ants(&r, sheet);
    if (n > CLIP_TEXT_MAX) {            /* other programs get the rows that fit */
        n = CLIP_TEXT_MAX;
        while (n > 0 && clip_text[n - 1] != '\n')
            n--;
        clip_text[n] = '\0';
        say("%s", n ? _("Too much for other programs: they get only the first rows") : _("Too much for other programs; it can be pasted here"));
    }
    clip_set_text(clip_text, n);
}

/* c at s's corner, over all of s if that is bigger; rows the filter hides
   are passed over. The rows and columns it took; 0 rows: no room. */
static ShRange put_shown(ShRange s, const ShClip *c, int values, int what)
{
    ShRange done = s, part;
    int rows, cols, used_r, used_c;
    sh_clip_size(c, &rows, &cols);
    /* Whole columns and rows: as far as there is anything. */
    sh_used(sheet, &used_r, &used_c);
    if (s.r1 == SH_ROWS - 1) s.r1 = imin(s.r1, imax(s.r0 + rows, used_r) - 1);
    if (s.c1 == SH_COLS - 1) s.c1 = imin(s.c1, imax(s.c0 + cols, used_c) - 1);
    done.c1 = imin(SH_COLS - 1, imax(s.c1, s.c0 + cols - 1));
    if (too_many((ShRange){ s.r0, s.c0, imin(SH_ROWS - 1, imax(s.r1, s.r0 + rows - 1)), done.c1 }))
        return (ShRange){ 0, 0, -1, 0 };
    if (!hides_some(sheet, (ShRange){ s.r0, s.c0, SH_ROWS - 1, s.c0 })) {
        done.r1 = imin(SH_ROWS - 1, imax(s.r1, s.r0 + rows - 1));
        sh_paste(sheet, s.r0, s.c0, &done, c, values, what);
        return done;
    }
    int at = s.r0, want = 0, i = 0;
    while (shown_part(sheet, s, &at, &part))
        want += part.r1 - part.r0 + 1;
    want = imax(want, rows);
    int *row = malloc((size_t)rows * sizeof *row);
    if (!row)
        return (ShRange){ 0, 0, -1, 0 };
    at = s.r0;
    while (want > 0 && shown_part(sheet, (ShRange){ s.r0, s.c0, SH_ROWS - 1, done.c1 }, &at, &part))
        for (int y = part.r0; y <= part.r1 && want > 0;) {
            int n = imin(imin(part.r1 - y + 1, want), rows - i);
            for (int k = 0; k < n; k++)
                row[k] = i + k;
            ShClip *some = n == rows ? NULL : sh_clip_rows(c, row, n);
            sh_paste(sheet, y, s.c0, &(ShRange){ y, s.c0, y + n - 1, done.c1 }, some ? some : c, values, what);
            sh_clip_free(some);
            y += n;
            want -= n;
            i = (i + n) % rows;
            done.r1 = y - 1;
        }
    free(row);
    return done;
}

/* The first row (column) over the others: copied, not counted on. */
static int fill_first(ShRange r, int down)
{
    ShRange part;
    int at = r.r0;
    if (too_many(r))
        return -1;
    sh_begin(book);
    if (down && shown_part(sheet, r, &at, &part)) {
        ShClip *c = sh_copy(sheet, (ShRange){ part.r0, r.c0, part.r0, r.c1 });
        ShRange rest = { part.r0 + 1, r.c0, r.r1, r.c1 };
        for (at = rest.r0; shown_part(sheet, rest, &at, &part);)
            sh_paste(sheet, part.r0, part.c0, &part, c, 0, SH_ALL);
        sh_clip_free(c);
    }
    while (!down && shown_part(sheet, r, &at, &part)) {
        ShClip *c = sh_copy(sheet, (ShRange){ part.r0, r.c0, part.r1, r.c0 });
        sh_paste(sheet, part.r0, r.c0 + 1, &(ShRange){ part.r0, r.c0 + 1, part.r1, r.c1 }, c, 0, SH_ALL);
        sh_clip_free(c);
    }
    sh_end(book);
    return 0;
}

/* Over rows the filter hides no series goes on: the same again, in what is seen. */
void fill_to(ShRange s, ShRange to)
{
    if (!hides_some(sheet, to)) {
        sh_fill(sheet, s, to);
        return;
    }
    if (to.r0 < s.r0) {
        in_the_way(sheet, to);
        return;
    }
    sh_begin(book);
    ShClip *was = clip;
    char *text = clip_text;
    clip = NULL, clip_text = NULL;
    copy_shown(s);
    if (clip)
        put_shown(to, clip, 0, SH_ALL);
    sh_clip_free(clip);
    free(clip_text);
    clip = was, clip_text = text;
    sh_end(book);
}

/* Rows of text from another program into the rows that are seen. */
static ShRange text_shown(ShRange s, const char *t)
{
    ShRange r = { 0, 0, -1, 0 };
    ShBook *b = sh_new();
    if (!b)
        return r;
    sh_set_locale(b, lang);
    if (sh_paste_text(sh_sheet(b, 0), 0, 0, t, &r) == 0) {
        ShClip *c = sh_copy(sh_sheet(b, 0), r);
        r = put_shown((ShRange){ s.r0, s.c0, s.r0, s.c0 }, c, 0, SH_CONTENTS);
        sh_clip_free(c);
    }
    sh_free(b);
    return r;
}

static void paste(int what, int values)
{
    static char t[CLIP_TEXT_MAX + 1];
    ShRange s = selection(), where;
    int64_t got = clip_get_text(t, sizeof t);
    /* Somebody else copied since: that is what is meant. */
    if (clip && clip_text && (got < 0 || !strcmp(t, clip_text))) {
        int rows, cols;
        sh_clip_size(clip, &rows, &cols);
        where = (ShRange){ s.r0, s.c0, imin(SH_ROWS, s.r0 + rows) - 1, imin(SH_COLS, s.c0 + cols) - 1 };
        if (from.cut) {
            if (in_the_way(from.s, from.r) || in_the_way(sheet, where))
                return;
            if (sh_move(from.s, from.r, sheet, s.r0, s.c0) != 0) {
                complain("%s", _("There is no room for it here."));
                return;
            }
            clip_drop();
        } else {
            sh_begin(book);
            where = put_shown(s, clip, values, what);
            sh_end(book);
            if (where.r1 < where.r0)
                return;
        }
        select_range(where, 0);
    } else if (got > 0) {
        if (hides_some(sheet, (ShRange){ s.r0, s.c0, SH_ROWS - 1, s.c0 })) {
            sh_begin(book);
            where = text_shown(s, t);
            sh_end(book);
        } else if (sh_paste_text(sheet, s.r0, s.c0, t, &where) != 0) {
            where.r1 = -1;
        }
        if (where.r1 < 0) {
            complain("%s", _("There is no room for it here."));
            return;
        }
        select_range(where, 0);
    }
    cells_changed();
}

/* ---- Looks ------------------------------------------------------------------------------------------------- */

void restyle_shown(ShRange r, void (*fn)(void *data, ShStyle *st), void *data)
{
    int at = r.r0;
    ShRange part;
    if (r.r0 == 0 && r.r1 == SH_ROWS - 1) {     /* a column's look is one thing */
        sh_restyle(sheet, r, fn, data);
        return;
    }
    sh_begin(book);
    while (shown_part(sheet, r, &at, &part))
        sh_restyle(sheet, part, fn, data);
    sh_end(book);
}

void restyle(void (*fn)(void *data, ShStyle *st), void *data)
{
    if (too_many(selection()))
        return;
    restyle_shown(selection(), fn, data);
    cells_changed();
}

static void clear_shown(ShRange r, int what)
{
    int at = r.r0;
    ShRange part;
    sh_begin(book);
    if (what & SH_FORMATS && r.r0 == 0 && r.r1 == SH_ROWS - 1) {
        sh_clear(sheet, r, SH_FORMATS);
        what &= ~SH_FORMATS;
    }
    while (what && shown_part(sheet, r, &at, &part))
        sh_clear(sheet, part, what);
    sh_end(book);
}

static void delete_rows(ShRange r)
{
    ShRange *part = NULL, one;
    int n = 0, at = r.r0;
    while (shown_part(sheet, r, &at, &one)) {
        ShRange *p = realloc(part, (size_t)(n + 1) * sizeof *p);
        if (!p)
            break;
        part = p;
        part[n++] = one;
    }
    sh_begin(book);
    while (n-- > 0)
        sh_delete_rows(sheet, part[n].r0, part[n].r1 - part[n].r0 + 1);
    sh_end(book);
    free(part);
}

static void set_bold(void *d, ShStyle *st) { st->bold = *(int *)d != 0; }
static void set_italic(void *d, ShStyle *st) { st->italic = *(int *)d != 0; }
static void set_under(void *d, ShStyle *st) { st->underline = *(int *)d != 0; }
static void set_align(void *d, ShStyle *st) { st->align = (uint8_t)*(int *)d; }
static void set_wrap(void *d, ShStyle *st) { st->wrap = *(int *)d != 0; }
static void set_color(void *d, ShStyle *st) { st->color = *(long *)d; }
static void set_fill(void *d, ShStyle *st) { st->fill = *(long *)d; }
static void set_size(void *d, ShStyle *st) { st->size = (float)*(int *)d; }
static void set_font(void *d, ShStyle *st) { memset(st->font, 0, sizeof st->font); snprintf(st->font, sizeof st->font, "%s", (char *)d); }
static void set_format(void *d, ShStyle *st) { memset(st->format, 0, sizeof st->format); snprintf(st->format, sizeof st->format, "%s", (char *)d); }

/* One decimal more or less, in every section of the format. */
static void digits(void *d, ShStyle *st)
{
    int more = *(int *)d > 0;
    char o[sizeof st->format + 40];
    const char *f = *st->format ? st->format : "0";
    size_t n = 0, max = sizeof st->format - 1;
    if (sh_format_dates(f) || (strchr(f, '@') && !strpbrk(f, "0#")))
        return;
    for (int in = 0; *f && n < max; in = 0) {   /* a section */
        size_t last = 0;                /* after its last digit */
        int point = 0, after = 0;
        for (; *f && (*f != ';' || in) && n < sizeof o - 4; f++) {
            if (*f == '"') in = !in;
            else if (!in && *f == '[') {
                while (*f && *f != ']' && n < sizeof o - 4) o[n++] = *f++;
                if (!*f) break;
            } else if (!in && *f == '\\' && f[1]) {
                o[n++] = *f++;
            } else if (!in && *f == '.' && last) {
                point = 1;
            } else if (!in && strchr("0#?", *f)) {
                after += point;
                last = n + 1;
            }
            o[n++] = *f;
        }
        if (last && more && after < 15) {
            const char *add = point ? "0" : ".0";
            size_t k = strlen(add);
            memmove(o + last + k, o + last, n - last);
            memcpy(o + last, add, k);
            n += k;
        } else if (last && !more && after) {
            size_t k = after == 1 ? 2 : 1;
            memmove(o + last - k, o + last, n - last);
            n -= k;
        }
        if (*f == ';') o[n++] = *f++;
    }
    if (n <= max) {
        memset(st->format, 0, sizeof st->format);
        memcpy(st->format, o, n);
    }
}

static const char *currency(void)
{
    if (!strcmp(lang, "hu")) return "#,##0 [$Ft]";
    if (!strcmp(lang, "de") || !strcmp(lang, "fr")) return "#,##0.00 [$\xE2\x82\xAC]";
    return "[$$]#,##0.00";
}

static void on_font(MgfWidget *w, void *data)
{
    int i = mgf_combo_current(w), size;
    if (filling || i < 0 || (!data && i >= nfamilies))
        return;
    if (data) {
        size = atoi(sizes[i]);
        restyle(set_size, &size);
    } else {
        restyle(set_font, (void *)(uintptr_t)families[i]);
    }
    mgf_set_focus(grid);
}

/* ---- Finding ------------------------------------------------------------------------------------------------------ */

static int find(int back)
{
    const char *what = mgf_text(findtext);
    int row = cur()->row, col = cur()->col, flags = (mgf_checked(findcase) ? SH_FIND_CASE : 0) | (back ? SH_FIND_BACK : 0);
    ShSheet *s = sheet;
    if (!*what)
        return -1;
    /* This sheet from here on, then the others, then this one's rest. */
    if (sh_find(s, what, flags, &row, &col) == 0 && (back ? row < cur()->row || (row == cur()->row && col < cur()->col) : row > cur()->row || (row == cur()->row && col > cur()->col))) {
        go_to_cell(row, col, 0);
        return 0;
    }
    int n = sh_sheets(book), at = sh_sheet_index(sheet);
    for (int k = 1; k <= n; k++) {
        s = sh_sheet(book, ((back ? at - k : at + k) % n + n) % n);
        if (sh_hidden(s))
            continue;
        row = back ? 0 : SH_ROWS - 1;
        col = back ? 0 : SH_COLS - 1;
        if (sh_find(s, what, flags, &row, &col) == 0) {
            go_sheet(s);
            go_to_cell(row, col, 0);
            say("%s", k == n ? _("From the other end again") : "");
            return 0;
        }
    }
    say(_("Not found: %.200s"), what);
    return -1;
}
static void on_find(MgfWidget *w, void *data) { (void)w; find(data != NULL); }

static void on_replace(MgfWidget *w, void *data)
{
    const char *what = mgf_text(findtext), *with = mgf_text(withtext);
    int flags = mgf_checked(findcase) ? SH_FIND_CASE : 0, n = 0;
    (void)w;
    if (!*what)
        return;
    if (!data) {
        n = sh_replace(sheet, cur()->row, cur()->col, what, with, flags);
        cells_changed();
        find(0);
        return;
    }
    sh_begin(book);
    for (int i = -1; (i = sh_next_row(sheet, i)) >= 0;)
        for (int k = -1; (k = sh_next_col(sheet, i, k)) >= 0;)
            n += sh_replace(sheet, i, k, what, with, flags);
    sh_end(book);
    cells_changed();
    say(ngettext("%d replaced on this sheet", "%d replaced on this sheet", (unsigned long)n), n);
}

static void on_find_close(MgfWidget *w, void *data)
{
    (void)w;
    (void)data;
    mgf_set_visible(findbar, 0);
    mgf_layout(win);
    mgf_set_focus(grid);
}

/* ---- The name box --------------------------------------------------------------------------------------------------------- */

static void on_name(MgfWidget *w, void *data)
{
    char t[200], *p = t;
    ShSheet *s;
    ShRange r;
    (void)data;
    snprintf(t, sizeof t, "%s", mgf_text(w));
    while (*p == ' ') p++;
    /* A cell, or a name that means some. */
    char means[500];
    const char *name;
    ShSheet *of;
    int found = sh_parse_area(sheet, p, &s, &r) == 0;
    for (int i = 0; !found && sh_name_get(book, i, &name, &of, means, sizeof means) == 0; i++)
        if (!strcasecmp(name, p))
            found = sh_parse_area(sheet, means, &s, &r) == 0;
    if (found) {
        go_sheet(s);
        select_range(r, 1);
    } else if (*p) {                    /* a new one, for what is selected */
        char q[300], a[24], b[24];
        size_t k = 0;
        r = selection();
        q[k++] = '=';
        q[k++] = '\'';
        for (const char *n = sh_sheet_name(sheet); *n && k < 200; n++) {
            if (*n == '\'') q[k++] = '\'';
            q[k++] = *n;
        }
        snprintf(q + k, sizeof q - k, "'!%s:%s", sh_cell_name(r.r0, r.c0, 1, a), sh_cell_name(r.r1, r.c1, 1, b));
        if (sh_name_set(book, NULL, p, q) == 0) say(_("%.60s now means these cells"), p);
        else complain(_("%.60s is no cell, and cannot be a name for some."), p);
        cells_changed();
    }
    mgf_set_focus(grid);
}

/* ---- What the menus do ------------------------------------------------------------------------------------------------------- */

static void sum(void)
{
    ShRange s = selection_used();
    char t[80], a[24], b[24];
    struct view *v = cur();
#define NUMBER(r, c) ((r) >= 0 && (c) >= 0 && sh_value(sheet, r, c).type == SH_NUMBER)
    if (s.r1 > s.r0) {                  /* under each column of what is selected */
        int last = s.r1, empty = 1;
        for (int c = s.c0; c <= s.c1; c++)
            empty &= sh_value(sheet, last, c).type == SH_EMPTY;
        if (empty) last--;
        if (last + 1 >= SH_ROWS)
            return;
        sh_begin(book);
        for (int c = s.c0; c <= s.c1; c++) {
            int any = 0;
            for (int r = s.r0; r <= last && !any; r++) any = NUMBER(r, c);
            if (!any)
                continue;
            snprintf(t, sizeof t, "=SUM(%s:%s)", sh_cell_name(s.r0, c, 0, a), sh_cell_name(last, c, 0, b));
            sh_enter(sheet, last + 1, c, t);
        }
        sh_end(book);
        cells_changed();
        return;
    }
    int r = v->row, c = v->col, up = r, left = c;
    while (NUMBER(up - 1, c)) up--;
    while (up == r && NUMBER(r, left - 1)) left--;
#undef NUMBER
    if (up < r) snprintf(t, sizeof t, "=SUM(%s:%s)", sh_cell_name(up, c, 0, a), sh_cell_name(r - 1, c, 0, b));
    else if (left < c) snprintf(t, sizeof t, "=SUM(%s:%s)", sh_cell_name(r, left, 0, a), sh_cell_name(r, c - 1, 0, b));
    else snprintf(t, sizeof t, "=SUM(");
    edit_start(t, 0);
}

static int ask_number(const char *what, double now, double *out)
{
    char s[40], t[40];
    snprintf(t, sizeof t, "%g", now);
    if (mgf_input(win, what, t, s, sizeof s) != 0)
        return -1;
    for (char *p = s; *p; p++)
        if (*p == ',') *p = '.';
    *out = atof(s);
    return *out >= 0 && *out <= 1000 ? 0 : -1;
}

/* Sheets may have come and gone (undo): show one that is there. */
static void sheet_there(void)
{
    ShSheet *s = NULL;
    for (int i = 0; i < sh_sheets(book); i++)
        if (sh_sheet(book, i) == sheet && !sh_hidden(sheet))
            s = sheet;
    for (int i = 0; i < sh_sheets(book) && !s; i++)
        if (!sh_hidden(sh_sheet(book, i)))
            s = sh_sheet(book, i);
    if (s && s != sheet)
        show_sheet(s);
    tabs_changed();
}

static void sheet_act(int what)
{
    char name[200];
    int at = sh_sheet_index(sheet), seen = 0;
    for (int i = 0; i < sh_sheets(book); i++)
        seen += !sh_hidden(sh_sheet(book, i));
    switch (what) {
    case A_SHEET_ADD: {
        ShSheet *s = sh_sheet_add(book, at + 1, NULL);
        if (s) show_sheet(s);
        break;
    }
    case A_SHEET_REMOVE:
        if (seen < 2) {
            complain("%s", _("The last sheet has to stay."));
            return;
        }
        filter_forget(sheet);
        clip_drop();
        if (asked_csv == sheet) asked_csv = NULL;
        sh_sheet_remove(sheet);
        sheet = NULL;
        for (int k = imax(0, at - 1); k < sh_sheets(book) && !sheet; k++)
            if (!sh_hidden(sh_sheet(book, k))) sheet = sh_sheet(book, k);
        for (int k = 0; k < sh_sheets(book) && !sheet; k++)
            if (!sh_hidden(sh_sheet(book, k))) sheet = sh_sheet(book, k);
        show_sheet(sheet);
        break;
    case A_SHEET_RENAME:
        if (mgf_input(win, _("The sheet's name:"), sh_sheet_name(sheet), name, sizeof name) != 0)
            return;
        if (strcmp(name, sh_sheet_name(sheet)) && sh_sheet_rename(sheet, name) != 0)
            complain("%s", _("Another sheet has this name, or it has one of these in it: [ ] * ? : / \\"));
        break;
    case A_SHEET_LEFT: if (at > 0) sh_sheet_move(sheet, at - 1); break;
    case A_SHEET_RIGHT: if (at + 1 < sh_sheets(book)) sh_sheet_move(sheet, at + 1); break;
    case A_SHEET_HIDE:
        if (seen < 2) {
            complain("%s", _("The last sheet has to stay."));
            return;
        }
        sh_set_hidden(sheet, 1);
        break;
    case A_SHEET_SHOW:
        for (int i = 0; i < sh_sheets(book); i++)
            if (sh_hidden(sh_sheet(book, i))) sh_set_hidden(sh_sheet(book, i), 0);
        break;
    case A_NEXT_SHEET:
    case A_PREV_SHEET:
        for (int i = at, by = what == A_NEXT_SHEET ? 1 : -1; (i += by) >= 0 && i < sh_sheets(book);)
            if (!sh_hidden(sh_sheet(book, i))) {
                go_sheet(sh_sheet(book, i));
                return;
            }
        return;
    }
    sheet_there();
    cells_changed();
}

static void set_zoom(double z)
{
    zoom = z < 0.25 ? 0.25 : z > 4 ? 4 : z;
    show_cell(cur()->row, cur()->col);
    state_changed();
}

static const double zooms[] = { 0.25, 0.5, 0.67, 0.75, 0.9, 1, 1.1, 1.25, 1.5, 1.75, 2, 2.5, 3, 4 };

void act(int what)
{
    ShRange r = selection(), u = selection_used();
    struct view *v = cur();
    const ShStyle *st = sh_style(sheet, v->row, v->col);
    int on, rows = r.r1 - r.r0 + 1, cols = r.c1 - r.c0 + 1;
    long rgb = -1;
    uint32_t picked;
    double d;
    char t[512];

    /* What leaves the text being typed alone. */
    switch (what) {
    case A_ZOOM_IN:
        for (int i = 0; i < COUNT(zooms); i++) if (zooms[i] > zoom + 0.01) { set_zoom(zooms[i]); break; }
        return;
    case A_ZOOM_OUT:
        for (int i = COUNT(zooms) - 1; i >= 0; i--) if (zooms[i] < zoom - 0.01) { set_zoom(zooms[i]); break; }
        return;
    case A_ZOOM_1: set_zoom(1); return;
    case A_NEXT_SHEET:
    case A_PREV_SHEET: sheet_act(what); return;
    case A_FUNCTION: dlg_function(); return;
    }
    if (editing()) {
        MgfEvent k = { .type = MGF_EV_KEY, .pressed = 1, .mods = MGF_MOD_CTRL };
        k.scancode = what == A_COPY ? 0x2E : what == A_CUT ? 0x2D : what == A_PASTE ? 0x2F : what == A_ALL ? 0x1E : 0;
        if (k.scancode) {
            edit_key(&k);
            return;
        }
        if (what == A_UNDO) {
            edit_cancel();
            return;
        }
        if (edit_commit() != 0)
            return;
    }
    switch (what) {
    case A_NEW:
        if (leave() == 0) {
            ShBook *b = sh_new();
            if (b) {
                sh_set_locale(b, lang);
                take_book(b, "");
            }
        }
        return;
    case A_OPEN: {
        char dir[512];
        snprintf(dir, sizeof dir, "%s", path);
        char *slash = strrchr(dir, '/');
        if (slash) slash[slash == dir] = '\0';
        if (leave() == 0 && mgf_open_file(win, ".xlsx,.ods,.csv,.tsv", *dir ? dir : NULL, t, sizeof t) == 0) open_book(t);
        return;
    }
    case A_SAVE:
        if (!*path || !known(path)) save_as();
        else if (lost_ok()) store(path);
        return;
    case A_SAVE_AS: save_as(); return;
    case A_PDF: export(NULL); return;
    case A_PDF_SHEET: export(sheet); return;
    case A_PRINT: print_it(); return;
    case A_PAGE: dlg_page(); return;
    case A_QUIT: if (leave() == 0) mgf_quit(0); return;
    case A_UNDO:
    case A_REDO: {
        ShRange f = { 0, 0, 0, 0 }, g = f;
        ShSheet *s = sheet;
        copied_moved();
        sh_filter(s, &f);
        if ((what == A_UNDO ? sh_undo(book) : sh_redo(book)) != 0) say("%s", what == A_UNDO ? _("Nothing to undo") : _("Nothing to redo"));
        sh_filter(s, &g);
        if (f.c0 != g.c0 || f.c1 != g.c1)       /* the conditions were for other columns */
            filter_forget(s);
        sheet_there();
        break;
    }
    case A_COPY: copy(0); return;
    case A_CUT: copy(1); return;
    case A_PASTE: paste(SH_ALL, 0); return;
    case A_PASTE_VALUES: paste(SH_CONTENTS, 1); return;
    case A_PASTE_FORMATS: paste(SH_FORMATS, 0); return;
    case A_DELETE: clear_shown(r, SH_CONTENTS); break;
    case A_CLEAR_FORMATS: clear_shown(r, SH_FORMATS); break;
    case A_CLEAR_ALL: clear_shown(r, SH_ALL); break;
    case A_ALL: select_range((ShRange){ 0, 0, SH_ROWS - 1, SH_COLS - 1 }, 0); return;
    case A_FILL_DOWN:
    case A_FILL_RIGHT: {                /* whole columns: as far as there is anything */
        int down = what == A_FILL_DOWN;
        ShRange a = down ? (ShRange){ r.r0, u.c0, r.r1 == SH_ROWS - 1 ? u.r1 : r.r1, u.c1 } : (ShRange){ u.r0, r.c0, u.r1, r.c1 == SH_COLS - 1 ? u.c1 : r.c1 };
        if (down ? a.r1 <= a.r0 : a.c1 <= a.c0) { say("%s", _("Select the cells to fill, with what to fill them first")); return; }
        if (fill_first(a, down) != 0) return;
        break;
    }
    case A_SUM: sum(); return;
    case A_TODAY:
    case A_NOW: {
        time_t now = time(NULL);
        struct tm *m = localtime(&now);
        const char *f = what == A_NOW ? "hh:mm" : !strcmp(lang, "hu") ? "yyyy.mm.dd." : !strcmp(lang, "de") ? "dd.mm.yyyy" : !strcmp(lang, "fr") ? "dd/mm/yyyy" : "yyyy-mm-dd";
        sh_begin(book);
        sh_set_number(sheet, v->row, v->col, what == A_NOW ? (m->tm_hour * 60 + m->tm_min) / 1440.0 : sh_date(m->tm_year + 1900, m->tm_mon + 1, m->tm_mday));
        if (!*st->format) sh_restyle(sheet, (ShRange){ v->row, v->col, v->row, v->col }, set_format, (void *)(uintptr_t)f);
        sh_end(book);
        break;
    }
    case A_BOLD: on = !st->bold; restyle(set_bold, &on); return;
    case A_ITALIC: on = !st->italic; restyle(set_italic, &on); return;
    case A_UNDERLINE: on = !st->underline; restyle(set_under, &on); return;
    case A_LEFT: on = st->align == SH_ALIGN_LEFT ? SH_ALIGN_AUTO : SH_ALIGN_LEFT; restyle(set_align, &on); return;
    case A_CENTER: on = st->align == SH_ALIGN_CENTER ? SH_ALIGN_AUTO : SH_ALIGN_CENTER; restyle(set_align, &on); return;
    case A_RIGHT: on = st->align == SH_ALIGN_RIGHT ? SH_ALIGN_AUTO : SH_ALIGN_RIGHT; restyle(set_align, &on); return;
    case A_WRAP: on = !st->wrap; restyle(set_wrap, &on); return;
    case A_COLOR:
    case A_FILL:
        rgb = what == A_COLOR ? st->color : st->fill;
        if (mgf_pick_color(win, rgb < 0 ? 0 : (uint32_t)rgb, &picked) != 0) return;
        rgb = picked & 0xFFFFFF;
        restyle(what == A_COLOR ? set_color : set_fill, &rgb);
        return;
    case A_PERCENT: restyle(set_format, "0%"); return;
    case A_THOUSANDS: restyle(set_format, "#,##0.00"); return;
    case A_CURRENCY: restyle(set_format, (void *)(uintptr_t)currency()); return;
    case A_PLAIN: restyle(set_format, ""); return;
    case A_MORE_DIGITS: on = 1; restyle(digits, &on); return;
    case A_LESS_DIGITS: on = -1; restyle(digits, &on); return;
    case A_BORDER_NONE: put_borders(r, 1, 0, -1); return;
    case A_BORDER_ALL: put_borders(r, 2, 1, -1); return;
    case A_BORDER_AROUND: put_borders(r, 3, 1, -1); return;
    case A_BORDER_BELOW: put_borders(r, 4, 1, -1); return;
    case A_FORMAT: dlg_format(0); return;
    case A_MERGE: {
        ShRange m;
        int full = 0;
        if (sh_merged(sheet, v->row, v->col, &m)) {
            sh_unmerge(sheet, r);
            break;
        }
        if (rows * (double)cols < 2) { say("%s", _("Select the cells to join")); return; }
        for (int i = u.r0 - 1; (i = sh_next_row(sheet, i)) >= 0 && i <= u.r1;)
            for (int k = u.c0 - 1; (k = sh_next_col(sheet, i, k)) >= 0 && k <= u.c1;)
                full += (i != r.r0 || k != r.c0) && sh_value(sheet, i, k).type != SH_EMPTY;
        if (full && !sure(_("Only the first cell's contents stay. Join the cells?"))) return;
        sh_begin(book);
        if (full) {                     /* all but the first */
            if (cols > 1) sh_clear(sheet, (ShRange){ r.r0, r.c0 + 1, r.r0, r.c1 }, SH_CONTENTS);
            if (rows > 1) sh_clear(sheet, (ShRange){ r.r0 + 1, r.c0, r.r1, r.c1 }, SH_CONTENTS);
        }
        sh_merge(sheet, r);
        on = SH_ALIGN_CENTER;
        sh_restyle(sheet, (ShRange){ r.r0, r.c0, r.r0, r.c0 }, set_align, &on);
        sh_end(book);
        go_to_cell(r.r0, r.c0, 0);
        break;
    }
    case A_INSERT_ROWS:
    case A_INSERT_COLS:
        copied_moved();
        if ((what == A_INSERT_ROWS ? sh_insert_rows(sheet, r.r0, rows) : sh_insert_cols(sheet, r.c0, cols)) != 0)
            complain("%s", _("There is no room: something would go over the edge."));
        else if (what == A_INSERT_COLS)
            filter_columns(sheet, r.c0, cols);
        break;
    case A_DELETE_ROWS:
        copied_moved();
        delete_rows(r);
        break;
    case A_DELETE_COLS:
        copied_moved();
        sh_delete_cols(sheet, r.c0, cols);
        filter_columns(sheet, r.c0, -cols);
        break;
    case A_HIDE_ROWS: if (rows < SH_ROWS) sh_set_row_height(sheet, r.r0, r.r1, -1); break;
    case A_SHOW_ROWS:                   /* hidden ones just beside count too */
        sh_begin(book);
        for (int i = imax(0, r.r0 - 1); i <= imin(SH_ROWS - 1, r.r1 + 1) && i <= imax(u.r1 + 1, r.r0 + 1); i++)
            if (sh_row_height(sheet, i) < 0) sh_set_row_height(sheet, i, i, 0);
        sh_end(book);
        break;
    case A_HIDE_COLS: if (cols < SH_COLS) sh_set_col_width(sheet, r.c0, r.c1, -1); break;
    case A_SHOW_COLS:
        sh_begin(book);
        for (int i = imax(0, r.c0 - 1); i <= imin(SH_COLS - 1, r.c1 + 1); i++)
            if (sh_col_width(sheet, i) < 0) sh_set_col_width(sheet, i, i, 0);
        sh_end(book);
        break;
    case A_FIT_ROWS:                    /* (those after the last one have no height of their own) */
        sh_extent(sheet, &on, NULL);
        sh_set_row_height(sheet, r.r0, imin(r.r1, on - 1), 0);
        break;
    case A_FIT_COLS:
        sh_begin(book);
        for (int i = u.c0; i <= u.c1; i++) {
            d = needed_width(sheet, i);
            sh_set_col_width(sheet, i, i, d > 0 ? (d < 12 ? 12 : d > 500 ? 500 : d) : 0);
        }
        sh_end(book);
        break;
    case A_ROW_HEIGHT:
        if (too_many((ShRange){ r.r0, 1, r.r1, 1 })) return;
        d = sh_row_height(sheet, r.r0);
        if (ask_number(_("Row height in points (0: as high as needed):"), d > 0 ? d : 0, &d) != 0) return;
        sh_set_row_height(sheet, r.r0, r.r1, d > 409 ? 409 : d);
        break;
    case A_COL_WIDTH:
        d = sh_col_width(sheet, r.c0);
        if (ask_number(_("Column width in points (0: the usual):"), d > 0 ? d : 0, &d) != 0) return;
        sh_set_col_width(sheet, r.c0, r.c1, d);
        break;
    case A_FIND:
        mgf_set_visible(findbar, 1);
        mgf_layout(win);
        mgf_set_focus(findtext);
        return;
    case A_FIND_NEXT: find(0); return;
    case A_FIND_BACK: find(1); return;
    case A_GO: mgf_set_focus(namebox); return;
    case A_NAMES: dlg_names(); return;
    case A_SORT: dlg_sort(); return;
    case A_SORT_UP:
    case A_SORT_DOWN: {                 /* by the current cell's column */
        int col = v->col, down = what == A_SORT_DOWN;
        if (sort_block(&u) != 0) return;
        if (u.r1 <= u.r0) { say("%s", _("Select the rows to sort.")); return; }
        sort_rows(u, &col, &down, 1, block_header(u));
        return;
    }
    case A_FILTER: filter_toggle(); return;
    case A_CHART: dlg_chart(-1); return;
    case A_CHART_EDIT: if (chart_selected() >= 0) dlg_chart(chart_selected()); return;
    case A_FREEZE: {
        int fr, fc;
        sh_frozen(sheet, &fr, &fc);
        if (fr || fc) sh_freeze(sheet, 0, 0);
        else if (!v->row && !v->col) sh_freeze(sheet, 1, 0);
        else sh_freeze(sheet, v->row, v->col);
        break;
    }
    case A_GRIDLINES: sh_set_gridlines(sheet, !sh_gridlines(sheet)); break;
    default: sheet_act(what); return;
    }
    cells_changed();
}

/* ---- The window ------------------------------------------------------------------------------------------------------------------- */

static void menu_act(MgfMenuItem *item, void *data) { (void)item; act((int)(intptr_t)data); }
static void on_act(MgfWidget *w, void *data) { (void)w; act((int)(intptr_t)data); }

struct entry { const char *text, *keys; int what; };    /* text NULL: a line between */
static MgfMenu *menu_of(const struct entry *e)
{
    MgfMenu *m = mgf_menu_new();
    for (; e->text || e->what; e++) {
        if (!e->text) {
            mgf_menu_add_separator(m);
            continue;
        }
        MgfMenuItem *i = mgf_menu_add(m, _(e->text), e->keys, menu_act, (void *)(intptr_t)e->what);
        MgfMenuItem **keep = e->what == A_FILTER ? &i_filter : e->what == A_GRIDLINES ? &i_grid : e->what == A_FREEZE ? &i_freeze : NULL;
        if (keep) {
            mgf_menu_item_set_checkable(i, 1);
            *keep = i;
        }
    }
    return m;
}
#define LINE { NULL, NULL, 1 }
#define END  { NULL, NULL, 0 }

static const struct entry m_file1[] = {
    { N_("&New"), "Ctrl+N", A_NEW }, { N_("&Open..."), "Ctrl+O", A_OPEN }, END
}, m_edit[] = {
    { N_("&Undo"), "Ctrl+Z", A_UNDO }, { N_("&Redo"), "Ctrl+Y", A_REDO }, LINE, { N_("Cu&t"), "Ctrl+X", A_CUT }, { N_("&Copy"), "Ctrl+C", A_COPY },
    { N_("&Paste"), "Ctrl+V", A_PASTE }, { N_("Paste &Values"), "Ctrl+Shift+V", A_PASTE_VALUES }, { N_("Paste &Looks"), NULL, A_PASTE_FORMATS }, LINE,
    { N_("Fill &Down"), "Ctrl+D", A_FILL_DOWN }, { N_("Fill R&ight"), "Ctrl+R", A_FILL_RIGHT }, { N_("Clear Contents"), "Del", A_DELETE },
    { N_("Clear Loo&ks"), NULL, A_CLEAR_FORMATS }, LINE, { N_("&Find and Replace..."), "Ctrl+F", A_FIND }, { N_("Find &Next"), "F3", A_FIND_NEXT },
    { N_("Find Previou&s"), "Shift+F3", A_FIND_BACK }, { N_("&Go to..."), "Ctrl+G", A_GO }, { N_("Select &All"), "Ctrl+A", A_ALL }, END
}, m_insert[] = {
    { N_("&Rows"), NULL, A_INSERT_ROWS }, { N_("&Columns"), NULL, A_INSERT_COLS }, { N_("&Sheet"), "Shift+F11", A_SHEET_ADD }, LINE, { N_("C&hart..."), NULL, A_CHART },
    { N_("&Function..."), "Shift+F5", A_FUNCTION }, { N_("S&um"), NULL, A_SUM }, { N_("&Names..."), "Ctrl+F3", A_NAMES }, LINE,
    { N_("&Date"), NULL, A_TODAY }, { N_("&Time"), NULL, A_NOW }, END
}, m_format[] = {
    { N_("&Cells..."), "Ctrl+1", A_FORMAT }, LINE, { N_("&Bold"), "Ctrl+B", A_BOLD }, { N_("&Italic"), "Ctrl+I", A_ITALIC }, { N_("&Underlined"), "Ctrl+U", A_UNDERLINE },
    { N_("&Text Colour..."), NULL, A_COLOR }, { N_("Bac&kground..."), NULL, A_FILL }, LINE, { N_("&Wrap Text"), NULL, A_WRAP }, { N_("&Join or Split Cells"), NULL, A_MERGE }, LINE,
    { N_("Row &Height..."), NULL, A_ROW_HEIGHT }, { N_("Column Wi&dth..."), NULL, A_COL_WIDTH }, { N_("&Fit Columns"), NULL, A_FIT_COLS }, { N_("Fit &Rows"), NULL, A_FIT_ROWS }, END
}, m_borders[] = {
    { N_("&None"), NULL, A_BORDER_NONE }, { N_("Around &Every Cell"), NULL, A_BORDER_ALL }, { N_("&Around"), NULL, A_BORDER_AROUND }, { N_("&Below"), NULL, A_BORDER_BELOW }, END
}, m_data[] = {
    { N_("&Sort..."), NULL, A_SORT }, { N_("Sort &Ascending"), NULL, A_SORT_UP }, { N_("Sort &Descending"), NULL, A_SORT_DOWN }, LINE, { N_("&Filter"), "Ctrl+Shift+L", A_FILTER }, END
}, m_sheet[] = {
    { N_("&New"), NULL, A_SHEET_ADD }, { N_("&Rename..."), NULL, A_SHEET_RENAME }, { N_("Re&move"), NULL, A_SHEET_REMOVE }, LINE, { N_("Move &Left"), NULL, A_SHEET_LEFT },
    { N_("Move Ri&ght"), NULL, A_SHEET_RIGHT }, LINE, { N_("&Hide"), NULL, A_SHEET_HIDE }, { N_("&Show Hidden Ones"), NULL, A_SHEET_SHOW }, LINE,
    { N_("Ne&xt"), "Ctrl+PgDn", A_NEXT_SHEET }, { N_("&Previous"), "Ctrl+PgUp", A_PREV_SHEET }, END
}, m_view[] = {
    { N_("Zoom &In"), NULL, A_ZOOM_IN }, { N_("Zoom &Out"), NULL, A_ZOOM_OUT }, { N_("&Actual Size"), "Ctrl+0", A_ZOOM_1 }, LINE,
    { N_("&Freeze Above and Left of the Cell"), NULL, A_FREEZE }, { N_("&Grid Lines"), NULL, A_GRIDLINES }, END
}, x_cells[] = {
    { N_("Cu&t"), NULL, A_CUT }, { N_("&Copy"), NULL, A_COPY }, { N_("&Paste"), NULL, A_PASTE }, { N_("Paste &Values"), NULL, A_PASTE_VALUES }, LINE,
    { N_("Insert &Rows"), NULL, A_INSERT_ROWS }, { N_("Insert C&olumns"), NULL, A_INSERT_COLS }, { N_("&Delete Rows"), NULL, A_DELETE_ROWS }, { N_("D&elete Columns"), NULL, A_DELETE_COLS },
    { N_("Clear Contents"), NULL, A_DELETE }, LINE, { N_("Sort &Ascending"), NULL, A_SORT_UP }, { N_("&Sort..."), NULL, A_SORT }, { N_("C&hart..."), NULL, A_CHART }, LINE,
    { N_("&Format..."), NULL, A_FORMAT }, END
}, x_rows[] = {
    { N_("Cu&t"), NULL, A_CUT }, { N_("&Copy"), NULL, A_COPY }, { N_("&Paste"), NULL, A_PASTE }, LINE, { N_("&Insert Rows"), NULL, A_INSERT_ROWS }, { N_("&Delete Rows"), NULL, A_DELETE_ROWS }, LINE,
    { N_("Row H&eight..."), NULL, A_ROW_HEIGHT }, { N_("As High as &Needed"), NULL, A_FIT_ROWS }, { N_("&Hide"), NULL, A_HIDE_ROWS }, { N_("&Show Hidden Ones"), NULL, A_SHOW_ROWS }, LINE,
    { N_("&Format..."), NULL, A_FORMAT }, END
}, x_cols[] = {
    { N_("Cu&t"), NULL, A_CUT }, { N_("&Copy"), NULL, A_COPY }, { N_("&Paste"), NULL, A_PASTE }, LINE, { N_("&Insert Columns"), NULL, A_INSERT_COLS }, { N_("&Delete Columns"), NULL, A_DELETE_COLS }, LINE,
    { N_("Column &Width..."), NULL, A_COL_WIDTH }, { N_("As Wide as &Needed"), NULL, A_FIT_COLS }, { N_("&Hide"), NULL, A_HIDE_COLS }, { N_("&Show Hidden Ones"), NULL, A_SHOW_COLS }, LINE,
    { N_("&Format..."), NULL, A_FORMAT }, END
}, x_tab[] = {
    { N_("&Rename..."), NULL, A_SHEET_RENAME }, { N_("Re&move"), NULL, A_SHEET_REMOVE }, { N_("Move &Left"), NULL, A_SHEET_LEFT }, { N_("Move Ri&ght"), NULL, A_SHEET_RIGHT },
    { N_("&Hide"), NULL, A_SHEET_HIDE }, { N_("&Show Hidden Ones"), NULL, A_SHEET_SHOW }, END
};

static void chart_remove(MgfMenuItem *item, void *data)
{
    (void)item;
    (void)data;
    if (chart_selected() >= 0) {
        sh_set_chart(sheet, chart_selected(), NULL);
        select_chart(-1);
        cells_changed();
    }
}

static void on_context(MgfWidget *w, void *data)
{
    int x, y;
    ShRange r = selection();
    (void)data;
    mgf_context_pos(w, &x, &y);
    if (editing())
        return;
    mgf_menu_popup(w == tabs ? menu_tab : chart_selected() >= 0 ? menu_chart : r.r1 == SH_ROWS - 1 && r.c1 < SH_COLS - 1 ? menu_cols : r.c1 == SH_COLS - 1 && r.r1 < SH_ROWS - 1 ? menu_rows : menu_cells, w, x, y);
}

static void open_recent(MgfMenuItem *item, void *data)
{
    char p[512];
    (void)item;
    snprintf(p, sizeof p, "%s", (const char *)data);
    if (leave() == 0)
        open_book(p);
}

static void on_close(MgfWidget *w, void *data)
{
    (void)data;
    if (leave() != 0)
        mgf_cancel(w);
}

static void tool(MgfWidget *tb, const char *text, int what)
{
    mgf_on(mgf_toolbar_add(tb, text, NULL, 0, 0), MGF_CLICKED, on_act, (void *)(intptr_t)what);
}

static void build(void)
{
    static const MgfClass tabs_class = { "sheets", 0, NULL, NULL, tabs_paint, tabs_event, tabs_hint, NULL, NULL };
    static const struct { const char *keys; int what; } more[] = {
        { "Ctrl+Shift+Z", A_REDO }, { "Ctrl+H", A_FIND }, { "F5", A_GO }, { "Ctrl+Shift+S", A_SAVE_AS },
    };
    MgfWidget *menus = mgf_menubar(win), *t1 = mgf_toolbar(win), *t2 = mgf_toolbar(win), *w;
    MgfMenu *m = menu_of(m_file1);
    if (nrecent) {
        MgfMenu *r = mgf_menu_new();
        static char was[RECENT][512];
        for (int i = 0; i < nrecent; i++) {
            strcpy(was[i], recent[i]);
            mgf_menu_add(r, base(was[i]), NULL, open_recent, was[i]);
        }
        mgf_menu_add_submenu(m, _("R&ecent"), r);
    }
    static const struct entry rest[] = {
        { N_("&Save"), "Ctrl+S", A_SAVE }, { N_("Save &As..."), NULL, A_SAVE_AS }, { N_("Export as &PDF..."), "Ctrl+E", A_PDF },
        { N_("Export This Sheet as P&DF..."), NULL, A_PDF_SHEET }, { N_("Pa&ge Setup..."), NULL, A_PAGE }, { N_("Prin&t..."), "Ctrl+P", A_PRINT },
    };
    for (int i = 0; i < COUNT(rest); i++)
        mgf_menu_add(m, _(rest[i].text), rest[i].keys, menu_act, (void *)(intptr_t)rest[i].what);
    mgf_menu_add_separator(m);
    mgf_menu_add(m, _("&Quit"), "Ctrl+Q", menu_act, (void *)(intptr_t)A_QUIT);
    mgf_menubar_add(menus, _("&File"), m);
    mgf_menubar_add(menus, _("&Edit"), menu_of(m_edit));
    mgf_menubar_add(menus, _("&Insert"), menu_of(m_insert));
    m = menu_of(m_format);
    mgf_menu_add_submenu(m, _("B&orders"), menu_of(m_borders));
    mgf_menubar_add(menus, _("F&ormat"), m);
    mgf_menubar_add(menus, _("&Data"), menu_of(m_data));
    mgf_menubar_add(menus, _("&Sheet"), menu_of(m_sheet));
    mgf_menubar_add(menus, _("&View"), menu_of(m_view));
    for (int i = 0; i < COUNT(more); i++)
        mgf_shortcut(win, more[i].keys, on_act, (void *)(intptr_t)more[i].what);
    menu_cells = menu_of(x_cells);
    menu_rows = menu_of(x_rows);
    menu_cols = menu_of(x_cols);
    menu_tab = menu_of(x_tab);
    menu_chart = mgf_menu_new();
    mgf_menu_add(menu_chart, _("&Change..."), NULL, menu_act, (void *)(intptr_t)A_CHART_EDIT);
    mgf_menu_add(menu_chart, _("&Remove"), NULL, chart_remove, NULL);

    tool(t1, _("Open"), A_OPEN);
    tool(t1, _("Save"), A_SAVE);
    mgf_toolbar_add_separator(t1);
    tool(t1, _("Undo"), A_UNDO);
    tool(t1, _("Redo"), A_REDO);
    mgf_toolbar_add_separator(t1);
    tool(t1, _("Sum"), A_SUM);
    tool(t1, "f(x)", A_FUNCTION);
    tool(t1, _("Sort"), A_SORT);
    tool(t1, _("Filter"), A_FILTER);
    tool(t1, _("Chart"), A_CHART);
    mgf_toolbar_add_separator(t1);
    tool(t1, _("Find"), A_FIND);
    tool(t1, "PDF", A_PDF);

    nfamilies = font_names(&families);
    c_font = mgf_combobox(t2);
    for (int i = 0; i < nfamilies; i++)
        mgf_combo_add(c_font, families[i]);
    mgf_set_size_hint(c_font, 170, -1);
    mgf_on(c_font, MGF_CHANGED, on_font, NULL);
    c_size = mgf_combobox(t2);
    for (int i = 0; i < COUNT(sizes); i++)
        mgf_combo_add(c_size, sizes[i]);
    mgf_set_size_hint(c_size, 60, -1);
    mgf_on(c_size, MGF_CHANGED, on_font, (void *)1);
    mgf_on(b_bold = mgf_toolbar_add(t2, " B ", NULL, 0, 0), MGF_CLICKED, on_act, (void *)(intptr_t)A_BOLD);
    mgf_on(b_italic = mgf_toolbar_add(t2, " I ", NULL, 0, 0), MGF_CLICKED, on_act, (void *)(intptr_t)A_ITALIC);
    mgf_on(b_under = mgf_toolbar_add(t2, " U ", NULL, 0, 0), MGF_CLICKED, on_act, (void *)(intptr_t)A_UNDERLINE);
    tool(t2, _("Colour"), A_COLOR);
    tool(t2, _("Fill"), A_FILL);
    mgf_toolbar_add_separator(t2);
    tool(t2, "|<", A_LEFT);
    tool(t2, "><", A_CENTER);
    tool(t2, ">|", A_RIGHT);
    tool(t2, _("Join"), A_MERGE);
    mgf_toolbar_add_separator(t2);
    tool(t2, !strcmp(lang, "hu") ? "Ft" : !strcmp(lang, "de") || !strcmp(lang, "fr") ? "\xE2\x82\xAC" : "$", A_CURRENCY);
    tool(t2, "%", A_PERCENT);
    tool(t2, "0.00+", A_MORE_DIGITS);
    tool(t2, "0.0-", A_LESS_DIGITS);

    MgfWidget *col = mgf_vbox(win), *row = mgf_hbox(col);
    mgf_set_margins(col, 0);
    mgf_set_spacing(col, 0);
    mgf_set_margins(row, 3);
    namebox = mgf_lineedit(row, "");
    mgf_set_size_hint(namebox, 110, -1);
    mgf_on(namebox, MGF_ACTIVATED, on_name, NULL);
    bar_init(row);
    grid_init(col);
    mgf_on(grid, MGF_CONTEXT, on_context, NULL);
    tabs = mgf_widget_new(col, &tabs_class);
    mgf_on(tabs, MGF_CONTEXT, on_context, NULL);

    findbar = mgf_hbox(col);
    mgf_set_margins(findbar, 4);
    mgf_label(findbar, _("Find:"));
    findtext = mgf_lineedit(findbar, "");
    mgf_set_stretch(findtext, 1);
    mgf_on(findtext, MGF_ACTIVATED, on_find, NULL);
    mgf_on(mgf_button(findbar, _("Next")), MGF_CLICKED, on_find, NULL);
    mgf_label(findbar, _("Replace with:"));
    withtext = mgf_lineedit(findbar, "");
    mgf_set_stretch(withtext, 1);
    mgf_on(mgf_button(findbar, _("Replace")), MGF_CLICKED, on_replace, NULL);
    mgf_on(mgf_button(findbar, _("All")), MGF_CLICKED, on_replace, (void *)1);
    findcase = mgf_checkbox(findbar, _("Aa"), 0);
    w = mgf_button(findbar, _("Close"));
    mgf_on(w, MGF_CLICKED, on_find_close, NULL);
    mgf_button_set_cancel(w, 1);
    mgf_set_visible(findbar, 0);

    status = mgf_statusbar(win);
    sums = mgf_label(status, "");
    zoomed = mgf_label(status, "100%");
    mgf_on(win, MGF_CLOSE, on_close, NULL);
}

#include "test.h"

int main(int argc, char **argv)
{
    const char *l = getenv("LANG");
    char why[200];
    bindtextdomain("sheet", "/apps/sheet/locale");
    textdomain("sheet");
    if (l && isalpha((unsigned char)l[0]) && isalpha((unsigned char)l[1]))
        snprintf(lang, sizeof lang, "%.2s", l);
    fonts = tl_fonts_system();
    if (!fonts)
        return 1;
    if (argc >= 4 && (!strcmp(argv[1], "--pdf") || !strcmp(argv[1], "--convert"))) {
        ShBook *b = sh_open(argv[2], lang, why, sizeof why);
        if (!b) {
            fprintf(stderr, "sheet: %s: %s\n", argv[2], why);
            return 1;
        }
        int bad;
        if (argv[1][2] == 'p') {
            book = b;
            bad = export_pdf(b, NULL, argv[3], base(argv[2]));
            snprintf(why, sizeof why, "%s", bad ? "could not be written" : "there is nothing to print");
            bad = bad <= 0;
        } else {
            bad = sh_save(b, argv[3], why, sizeof why);
        }
        if (bad) fprintf(stderr, "sheet: %s: %s\n", argv[3], why);
        sh_free(b);
        return bad != 0;
    }
    mgf_init(argc, argv);
    if (!(book = sh_new()))
        return 1;
    sheet = sh_sheet(book, 0);
    if (argc >= 2 && !strcmp(argv[1], "--test"))
        return test();
    sh_set_locale(book, lang);
    saved = sh_serial(book);
    load_recent();
    win = mgf_window(_(APP), 1000, 700, MGF_RESIZABLE);
    if (!win) {
        fprintf(stderr, "sheet: cannot open a window\n");
        return 1;
    }
    build();
    state_changed();
    mgf_set_focus(grid);
    if (argc > 1)
        open_book(argv[1]);
    int code = mgf_run();
    sh_free(book);
    return code;
}
