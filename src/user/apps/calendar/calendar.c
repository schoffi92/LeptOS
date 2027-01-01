/*
 * calendar - Calendar (docs/pim.md): a month, a week, a day or a list of
 * what comes; events that repeat, reminders (shown by pimd), calendars here
 * and on CalDAV servers.
 *
 *   calendar               the window
 *   calendar FILE.ics      the same, and offers to add what the file has
 *   calendar --test        checks, on a window never shown
 */
#define _GNU_SOURCE
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "app.h"

const size_t posix_stack_size = 4u << 20;

struct happening *haps;
int nhaps, chosen = -1, view = V_MONTH;
int64_t cursor;
MgfWidget *win;

static MgfWidget *title, *status, *pages[3], *list, *search, *small_, *booklist;
static MgfMenuItem *view_items[4];
static int unsent;                      /* seconds until our changes are sent */

/* ---- Days --------------------------------------------------------------------------- */

int64_t now_clock(void) { return pim_clock(time(NULL), NULL); }
int64_t today(void) { int64_t c = now_clock(); return c - c % DAY; }
int64_t week_start(int64_t day)
{
    int w = pim_weekday(day);
    return day - (intl_first_weekday() == 1 ? w : (w + 1) % 7) * DAY;
}
int64_t month_start(int64_t day)
{
    int y, m;
    pim_date(day, &y, &m, NULL);
    return pim_day(y, m, 1);
}

static int searching(void) { return view == V_AGENDA && search && *mgf_text(search); }

void shown_range(int64_t *from, int64_t *to)
{
    if (view == V_MONTH) {
        *from = week_start(month_start(cursor));
        *to = *from + 42 * DAY;
    } else if (view == V_WEEK) {
        *from = week_start(cursor);
        *to = *from + 7 * DAY;
    } else {
        *from = searching() ? cursor - 366 * DAY : cursor;
        *to = view == V_DAY ? cursor + DAY : searching() ? cursor + 731 * DAY : cursor + 92 * DAY;
    }
}

void say(const char *text) { if (status) mgf_statusbar_message(status, text); }

/* ---- What happens ------------------------------------------------------------------------- */

static int64_t have_from, have_to;
static int have_search, room;

static void haps_free(void)
{
    for (int i = 0; i < nhaps; i++) {
        free(haps[i].uid);
        free(haps[i].title);
        free(haps[i].place);
    }
    nhaps = 0;
}

static int found(const char *s, const char *what) { return s && strcasestr(s, what) != NULL; }

static int take_one(void *data, const PimOccur *o)
{
    struct book *b = data;
    if (nhaps == room) {
        struct happening *p = realloc(haps, (size_t)(room ? room * 2 : 64) * sizeof *p);
        if (!p) return 1;
        haps = p;
        room = room ? room * 2 : 64;
    }
    char *t = pim_text_of(o->event, "SUMMARY"), *pl = pim_text_of(o->event, "LOCATION"), *u = strdup(pim_value(o->event, "UID"));
    if (searching()) {
        char *n = pim_text_of(o->event, "DESCRIPTION");
        const char *what = mgf_text(search);
        int is = found(t, what) || found(pl, what) || found(n, what);
        free(n);
        if (!is) {
            free(t);
            free(pl);
            free(u);
            return 0;
        }
    }
    if (t && !*t) {
        free(t);
        t = strdup(_("(no title)"));
    }
    if (!t || !pl || !u || !strcasecmp(pim_value(o->event, "STATUS"), "CANCELLED")) {
        free(t);
        free(pl);
        free(u);
        return 0;
    }
    haps[nhaps++] = (struct happening){ .start = pim_clock(o->start, NULL), .end = pim_clock(o->end, NULL), .o = *o, .b = b, .uid = u, .title = t, .place = pl, .color = color_of(b->s->color) };
    return 0;
}

static int by_start(const void *a, const void *b)
{
    const struct happening *x = a, *y = b;
    if (x->start != y->start) return x->start < y->start ? -1 : 1;
    if (x->end != y->end) return x->end > y->end ? -1 : 1;
    return strcmp(x->title, y->title);
}

static void collect(void)
{
    char *uid = chosen >= 0 && chosen < nhaps ? strdup(haps[chosen].uid) : NULL;
    int64_t start = uid ? haps[chosen].start : 0;
    chosen = -1;
    haps_free();
    shown_range(&have_from, &have_to);
    have_search = searching();
    for (int i = 0; i < nbooks; i++) {
        PimStore *s = books[i].s;
        for (int k = 0; !s->hidden && k < s->nitems; k++)
            if (s->items[k].node && !(s->items[k].flags & PIM_DELETED))
                pim_occurrences(s->items[k].node, pim_from_clock(have_from, NULL), pim_from_clock(have_to, NULL), take_one, &books[i]);
    }
    qsort(haps, (size_t)nhaps, sizeof *haps, by_start);
    for (int i = 0; uid && i < nhaps; i++)
        if (haps[i].start == start && !strcmp(haps[i].uid, uid)) chosen = i;
    free(uid);
}

/* ---- What is shown -------------------------------------------------------------------------------- */

static const char *agenda_cell(MgfWidget *l, int row, int col, void *data)
{
    static char t[400];
    (void)l;
    (void)data;
    if (row >= nhaps) return "";
    const struct happening *h = &haps[row];
    char a[60], b[60];
    *t = 0;
    switch (col) {
    case 0:
        if (row == 0 || haps[row - 1].start / DAY != h->start / DAY) day_text(h->start, t, sizeof t);
        break;
    case 1:
        if (h->o.all_day) {
            int days = (int)((h->end - h->start) / DAY);
            if (days > 1) snprintf(t, sizeof t, ngettext("%d day", "%d days", (unsigned)days), days);
            else snprintf(t, sizeof t, "%s", _("all day"));
        } else {
            hour_text(h->start, a, sizeof a);
            hour_text(h->end, b, sizeof b);
            if (h->end - h->start >= DAY) snprintf(t, sizeof t, "%s -", a);
            else snprintf(t, sizeof t, "%s - %s", a, b);
        }
        break;
    case 2: return h->title;
    case 3: return h->place;
    case 4: return h->b->s->name;
    }
    return t;
}

static const uint8_t *agenda_icon(MgfWidget *l, int row, int *w, int *h, void *data)
{
    static uint8_t px[12 * 12 * 4];
    (void)l;
    (void)data;
    uint32_t c = row < nhaps ? haps[row].color : 0;
    for (int i = 0; i < 144; i++) {
        px[i * 4] = (uint8_t)(c >> 16);
        px[i * 4 + 1] = (uint8_t)(c >> 8);
        px[i * 4 + 2] = (uint8_t)c;
        px[i * 4 + 3] = 255;
    }
    *w = *h = 12;
    return px;
}

static int filling;
static void show_title(void)
{
    char t[200], a[80], b[80];
    struct intl_time it = { 0 };
    int64_t from, to;
    shown_range(&from, &to);
    pim_date(cursor, &it.year, &it.month, &it.day);
    if (view == V_MONTH) intl_strftime(t, sizeof t, "%B %Y", &it);
    else if (view == V_DAY) day_text(cursor, t, sizeof t);
    else if (view == V_WEEK) {
        day_text(from, a, sizeof a);
        day_text(to - DAY, b, sizeof b);
        snprintf(t, sizeof t, "%s - %s", a, b);
    } else {
        day_text(cursor, a, sizeof a);
        if (searching()) snprintf(t, sizeof t, ngettext("%d event found", "%d events found", (unsigned)nhaps), nhaps);
        else snprintf(t, sizeof t, _("From %s"), a);
    }
    mgf_set_text(title, t);
}

static void refresh(void)
{
    collect();
    filling = 1;
    mgf_list_set_virtual(list, view == V_AGENDA ? nhaps : 0, agenda_cell, NULL);
    if (view == V_AGENDA && nhaps) {
        if (chosen < 0 && !searching()) chosen = 0;
        if (chosen >= 0) mgf_list_set_current(list, chosen);
    }
    filling = 0;
    show_title();
    views_changed();
    mgf_update(booklist);
    mgf_update(list);
}

void look_again(void)
{
    refresh();
    if (view == V_WEEK || view == V_DAY) mgf_layout(win);       /* (the long ones need their lines) */
}

void changed(void)
{
    look_again();
    unsent = 3;
}

void go_to(int64_t day)
{
    int64_t from, to;
    if (day < pim_day(1902, 1, 1) || day > pim_day(2199, 12, 1)) return;
    cursor = day;
    shown_range(&from, &to);
    if (from != have_from || to != have_to) look_again();
    else {
        show_title();
        views_changed();
    }
}

static void show_view(int v)
{
    view = v;
    chosen = -1;
    mgf_set_visible(pages[0], v == V_MONTH);
    mgf_set_visible(pages[1], v == V_WEEK || v == V_DAY);
    mgf_set_visible(pages[2], v == V_AGENDA);
    for (int i = 0; i < 4; i++) mgf_menu_item_set_checked(view_items[i], i == v);
    look_again();
    if (v == V_WEEK || v == V_DAY) {
        int hour = 7;
        for (int i = 0; i < nhaps; i++)
            if (!haps[i].o.all_day && haps[i].end - haps[i].start < DAY) {
                int h = (int)(haps[i].start % DAY / 3600);
                if (h < hour) hour = h;
            }
        days_show_hour(hour);
    }
    if (v == V_AGENDA) mgf_set_focus(list);
}

/* ---- The calendars ------------------------------------------------------------------------------------- */

static int book_at_y(int y)
{
    int i = y / (mgf_text_height() + 6);
    return i < nbooks ? i : -1;
}
static int book_now;

static void books_paint(MgfWidget *w, MgfPainter *p)
{
    int W = mgf_paint_width(p), H = mgf_paint_height(p), lh = mgf_text_height() + 6;
    char t[200];
    mgf_paint_fill(p, 0, 0, W, H, mgf_color(MGF_COLOR_BG));
    for (int i = 0; i < nbooks; i++) {
        PimStore *s = books[i].s;
        int y = i * lh, side = lh - 8;
        uint32_t c = color_of(s->color);
        if (i == book_now && mgf_focused(w)) mgf_paint_frame(p, 0, y, W, lh, 1, mgf_color(MGF_COLOR_RULE));
        mgf_paint_frame(p, 4, y + 4, side, side, 2, c);
        if (!s->hidden) mgf_paint_fill(p, 7, y + 7, side - 6, side - 6, c);
        fit(s->name, W - side - 16, t, sizeof t);
        mgf_paint_text(p, side + 12, y + 3, t, mgf_color(s->hidden ? MGF_COLOR_DIM : MGF_COLOR_TEXT));
    }
}

static void change_book(int i)
{
    if (i < 0 || i >= nbooks)
        return;
    if (book_dialog(win, &books[i])) {
        mgf_layout(win);
        look_again();
    }
}

static void flip(int i)
{
    if (i < 0 || i >= nbooks)
        return;
    books[i].s->hidden = !books[i].s->hidden;
    pim_store_save(books[i].s);
    look_again();
}

static int books_event(MgfWidget *w, const MgfEvent *ev)
{
    if (ev->type == MGF_EV_PRESS) {
        int i = book_at_y(ev->y);
        if (i < 0) return 0;
        book_now = i;
        mgf_update(w);
        if (ev->button == 1) flip(i);
        else if (ev->button == 3) return 0;
        else change_book(i);
        return 1;
    }
    if (ev->type != MGF_EV_KEY || !ev->pressed)
        return 0;
    if (ev->extended && (ev->scancode == 0x48 || ev->scancode == 0x50)) {
        int to = book_now + (ev->scancode == 0x48 ? -1 : 1);
        if (to >= 0 && to < nbooks) book_now = to;
        mgf_update(w);
        return 1;
    }
    if (ev->scancode == 0x39) flip(book_now);
    else if (ev->scancode == 0x1C) change_book(book_now);
    else return 0;
    return 1;
}
static void books_init(MgfWidget *w) { mgf_set_flags(w, MGF_FOCUSABLE, 1); }
static void books_hint(MgfWidget *w, int *a, int *b) { (void)w; *a = 150; *b = (nbooks ? nbooks : 1) * (mgf_text_height() + 6); }

/* ---- What one can do -------------------------------------------------------------------------------------- */

static void step(int by)
{
    int y, m, d;
    chosen = -1;
    pim_date(cursor, &y, &m, &d);
    if (view == V_MONTH) go_to(pim_day(y, m + by, 1));
    else go_to(cursor + by * (view == V_WEEK ? 7 : view == V_DAY ? 1 : 30) * DAY);
}

static void do_new(void)
{
    int64_t hour = now_clock() / 3600 * 3600 + 3600;
    event_new(cursor + (cursor == today() && hour < today() + 23 * 3600 ? hour % DAY : 9 * 3600), 60);
}
static void do_open(void) { if (chosen >= 0 && chosen < nhaps) event_open(&haps[chosen]); }
static void do_delete(void) { if (chosen >= 0 && chosen < nhaps) event_delete(&haps[chosen]); }
static void do_today(void) { go_to(today()); }
static void do_prev(void) { step(-1); }
static void do_next(void) { step(1); }
static void do_month(void) { show_view(V_MONTH); }
static void do_week(void) { show_view(V_WEEK); }
static void do_day(void) { show_view(V_DAY); }
static void do_agenda(void) { show_view(V_AGENDA); }
static void do_search(void) { if (view != V_AGENDA) show_view(V_AGENDA); mgf_set_focus(search); }
static void do_quit(void) { mgf_quit(0); }
static void do_new_book(void)
{
    if (book_dialog(win, NULL)) {
        mgf_layout(win);
        look_again();
    }
}
static void do_change_book(void) { change_book(book_now < nbooks ? book_now : 0); }

static void do_sync(void)
{
    PimAccount *a;
    int n = pim_accounts(&a);
    free(a);
    if (n <= 0) say(_("There is no account yet: File, Accounts."));
    else {
        unsent = 0;
        if (sync_start()) say(_("Synchronising..."));
    }
}

static void do_accounts(void)
{
    accounts_dialog(win);
    mgf_layout(win);
    look_again();
    say(_("Synchronising..."));
}

static int open_ics(const char *path)
{
    const char *name = strrchr(path, '/') ? strrchr(path, '/') + 1 : path;
    FILE *f = fopen(path, "rb");
    char m[700];
    if (f) {
        fseek(f, 0, SEEK_END);
        long n = ftell(f);
        rewind(f);
        char *s = n >= 0 && n < (64L << 20) ? malloc((size_t)n + 1) : NULL;
        size_t k = s ? fread(s, 1, (size_t)n, f) : 0;
        int bad = !s || ferror(f);
        fclose(f);
        PimNode *file = bad ? NULL : pim_parse(s, k);
        free(s);
        if (file) {
            int r = import_node(win, file, name);
            pim_free(file);
            return r;
        }
    }
    snprintf(m, sizeof m, _("%.300s could not be read."), name);
    mgf_message(win, "error", "ok", m);
    return -1;
}

static void do_import(void)
{
    char path[512], t[100];
    if (mgf_open_file(win, ".ics;.ical;.vcs", NULL, path, sizeof path) != 0)
        return;
    int n = open_ics(path);
    if (n > 0) {
        snprintf(t, sizeof t, ngettext("%d event added", "%d events added", (unsigned)n), n);
        say(t);
    }
}

static void do_export(void)
{
    char offer[600], path[512];
    if (book_now >= nbooks) book_now = 0;
    if (!nbooks)
        return;
    const char *home = getenv("HOME");
    snprintf(offer, sizeof offer, "%s/%s.ics", home ? home : "", books[book_now].s->name);
    for (char *p = offer + (home ? strlen(home) + 1 : 1); *p; p++)
        if (*p == '/') *p = '-';
    if (mgf_save_file(win, ".ics", offer, path, sizeof path) != 0)
        return;
    size_t n;
    char *s = pim_export(books[book_now].s, &n);
    FILE *f = s ? fopen(path, "wb") : NULL;
    int bad = !f || fwrite(s, 1, n, f) != n;
    if (f && fclose(f) != 0) bad = 1;
    free(s);
    if (bad) mgf_message(win, "error", "ok", _("The file could not be written."));
    else say(_("Exported."));
}

/* ---- Now and then ------------------------------------------------------------------------------------------------ */

static void on_second(void *unused)
{
    static int64_t minute, day;
    char why[400];
    (void)unused;
    int64_t now = now_clock();
    if (now / 60 != minute) {
        minute = now / 60;
        views_changed();
    }
    if (now / DAY != day) {
        if (day && cursor == day * DAY) go_to(now / DAY * DAY);
        day = now / DAY;
    }
    if (books_reload()) look_again();
    switch (sync_look(why, sizeof why)) {
    case SYNC_DONE: say(_("Synchronised.")); break;
    case SYNC_BAD: say(why); break;
    }
    if (unsent && --unsent == 0) sync_start();
}

/* ---- The window ------------------------------------------------------------------------------------------------------ */

static void run_item(MgfMenuItem *item, void *data) { (void)item; ((void (*)(void))data)(); }
static void run_button(MgfWidget *w, void *data) { (void)w; ((void (*)(void))data)(); }
static void on_row(MgfWidget *w, void *data)
{
    (void)w;
    (void)data;
    if (filling) return;
    chosen = mgf_list_current(list);
    if (chosen >= nhaps) chosen = -1;
}
static void on_search(MgfWidget *w, void *data) { (void)w; (void)data; refresh(); }
static void picked_day(int64_t day) { chosen = -1; go_to(day); }

static void on_context(MgfWidget *w, void *data)
{
    static MgfMenu *menu;
    int x, y;
    mgf_context_pos(w, &x, &y);
    if (menu) mgf_menu_free(menu);
    menu = mgf_menu_new();
    (void)data;
    mgf_menu_item_set_enabled(mgf_menu_add(menu, _("&Open..."), NULL, run_item, (void *)do_open), chosen >= 0);
    mgf_menu_item_set_enabled(mgf_menu_add(menu, _("&Delete..."), NULL, run_item, (void *)do_delete), chosen >= 0);
    mgf_menu_add_separator(menu);
    mgf_menu_add(menu, _("&New Event..."), NULL, run_item, (void *)do_new);
    mgf_menu_popup(menu, w, x, y);
}

static void build(void)
{
    static const MgfClass books_class = { .name = "calendars", .init = books_init, .paint = books_paint, .event = books_event, .size_hint = books_hint };
    MgfWidget *bar = mgf_menubar(win), *tb;
    MgfMenu *m = mgf_menu_new();
    mgf_menu_add(m, _("&New Event..."), "Ctrl+N", run_item, (void *)do_new);
    mgf_menu_add(m, _("&Open Event..."), "Ctrl+O", run_item, (void *)do_open);
    mgf_menu_add(m, _("&Delete Event..."), NULL, run_item, (void *)do_delete);
    mgf_menu_add_separator(m);
    mgf_menu_add(m, _("&Import..."), NULL, run_item, (void *)do_import);
    mgf_menu_add(m, _("&Export the Calendar..."), NULL, run_item, (void *)do_export);
    mgf_menu_add_separator(m);
    mgf_menu_add(m, _("&Accounts..."), NULL, run_item, (void *)do_accounts);
    mgf_menu_add(m, _("&Synchronise"), "F5", run_item, (void *)do_sync);
    mgf_menu_add_separator(m);
    mgf_menu_add(m, _("&Quit"), "Ctrl+Q", run_item, (void *)do_quit);
    mgf_menubar_add(bar, _("&File"), m);
    m = mgf_menu_new();
    static const struct { const char *name, *key; void (*fn)(void); } v[] = {
        { N_("&Month"), "Ctrl+1", do_month }, { N_("&Week"), "Ctrl+2", do_week }, { N_("&Day"), "Ctrl+3", do_day }, { N_("&Agenda"), "Ctrl+4", do_agenda } };
    for (int i = 0; i < 4; i++) {
        view_items[i] = mgf_menu_add(m, _(v[i].name), v[i].key, run_item, (void *)v[i].fn);
        mgf_menu_item_set_checkable(view_items[i], 1);
    }
    mgf_menu_add_separator(m);
    mgf_menu_add(m, _("&Today"), "Ctrl+T", run_item, (void *)do_today);
    mgf_menu_add(m, _("&Earlier"), "Ctrl+Left", run_item, (void *)do_prev);
    mgf_menu_add(m, _("&Later"), "Ctrl+Right", run_item, (void *)do_next);
    mgf_menu_add(m, _("&Find..."), "Ctrl+F", run_item, (void *)do_search);
    mgf_menu_add_separator(m);
    mgf_menu_add(m, _("&New Calendar..."), NULL, run_item, (void *)do_new_book);
    mgf_menu_add(m, _("&Change the Calendar..."), NULL, run_item, (void *)do_change_book);
    mgf_menubar_add(bar, _("&View"), m);

    tb = mgf_toolbar(win);
    static const struct { const char *name; void (*fn)(void); } t[] = {
        { N_("New Event"), do_new }, { NULL, NULL }, { N_("Today"), do_today }, { "<", do_prev }, { ">", do_next }, { NULL, NULL },
        { N_("Month"), do_month }, { N_("Week"), do_week }, { N_("Day"), do_day }, { N_("Agenda"), do_agenda }, { NULL, NULL }, { N_("Synchronise"), do_sync } };
    for (size_t i = 0; i < sizeof t / sizeof *t; i++) {
        if (!t[i].name) mgf_toolbar_add_separator(tb);
        else mgf_on(mgf_toolbar_add(tb, _(t[i].name), NULL, 0, 0), MGF_CLICKED, run_button, (void *)t[i].fn);
    }
    status = mgf_statusbar(win);
    MgfWidget *sides = mgf_hbox(win), *left = mgf_vbox(sides), *right = mgf_vbox(sides);
    mgf_set_margins(left, 0);
    mgf_set_margins(right, 0);
    mgf_set_stretch(right, 1);
    small_ = small_new(left, &cursor, picked_day);
    mgf_label(left, _("Calendars:"));
    booklist = mgf_widget_new(left, &books_class);
    mgf_set_stretch(mgf_spacer(left), 1);
    title = mgf_label(right, "");
    pages[0] = month_new(right);
    pages[1] = days_new(right);
    pages[2] = mgf_vbox(right);
    mgf_set_margins(pages[2], 0);
    for (int i = 0; i < 3; i++) mgf_set_stretch(pages[i], 1);
    search = mgf_lineedit(pages[2], "");
    mgf_lineedit_set_placeholder(search, _("Search a year back and two ahead"));
    mgf_on(search, MGF_CHANGED, on_search, NULL);
    list = mgf_listview(pages[2]);
    mgf_set_stretch(list, 1);
    mgf_list_add_column(list, _("Day"), 260);
    mgf_list_add_column(list, _("Time"), 165);
    mgf_list_add_column(list, _("What"), -1);
    mgf_list_add_column(list, _("Where"), 120);
    mgf_list_add_column(list, _("Calendar"), 90);
    mgf_list_set_icons(list, agenda_icon, NULL);
    mgf_on(list, MGF_CHANGED, on_row, NULL);
    mgf_on(list, MGF_ACTIVATED, run_button, (void *)do_open);
    mgf_shortcut(win, "Del", run_button, (void *)do_delete);
    for (int i = 0; i < 3; i++) mgf_on(i == 2 ? list : pages[i], MGF_CONTEXT, on_context, NULL);
}

#include "test.h"

static char *later_file;
static void open_later(void *unused) { (void)unused; open_ics(later_file); }

int main(int argc, char **argv)
{
    bindtextdomain("calendar", "/apps/calendar/locale");
    textdomain("calendar");
    umask(077);
    mgf_init(argc, argv);
    if (argc > 1 && !strcmp(argv[1], "--test")) return test();
    cursor = today();
    win = mgf_window(_("Calendar"), 960, 660, MGF_RESIZABLE);
    if (!win) {
        fprintf(stderr, "calendar: cannot open a window\n");
        return 1;
    }
    books_load(PIM_CALENDAR);
    build();
    show_view(V_MONTH);
    mgf_layout(win);
    if (mgf_first_child(pages[0]) == NULL) mgf_set_focus(pages[0]);
    mgf_timer(1000, 1, on_second, NULL);
    if (sync_start()) say(_("Synchronising..."));
    if (argc > 1) {
        later_file = argv[1];
        mgf_timer(100, 0, open_later, NULL);
    }
    int code = mgf_run();
    if (unsent) sync_start();
    char why[400];
    for (int i = 0; i < 100 && sync_look(why, sizeof why) == SYNC_RUNS; i++) usleep(50000);     /* (pimd sends what is left) */
    haps_free();
    return code;
}
