/*
 * printset - Settings, Printers (docs/printing.md): the user's printers,
 * the usual one first, and the jobs. New ones are found on the network, or
 * their address is typed.
 *
 *   printset          the window
 *   printset --test   no window on the screen: the checks of the boot test
 */
#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "libintl.h"
#include "mgf.h"
#include "print.h"

#define _(s) gettext(s)

static MgfWidget *win, *list, *jobs, *status, *b_default, *b_rename, *b_remove, *b_test, *b_cancel;
static PrintPrinter *printers;
static int nprinters, testing;
static PrintStatus *queue;
static int nqueue;

static void complain(const char *text)
{
    if (testing) printf("    %s\n", text);
    else mgf_message(win, "warning", "ok", text);
}

/* ---- The lists ------------------------------------------------------------------ */

static void buttons(void)
{
    int i = mgf_list_current(list), k = mgf_list_current(jobs);
    int have = i >= 0 && i < nprinters;
    mgf_set_enabled(b_default, have && i > 0);
    mgf_set_enabled(b_rename, have);
    mgf_set_enabled(b_remove, have);
    mgf_set_enabled(b_test, have);
    mgf_set_enabled(b_cancel, k >= 0 && k < nqueue);
    mgf_set_text(b_cancel, k >= 0 && k < nqueue && queue[k].state >= PRINT_DONE ? _("Take O&ff the List") : _("&Cancel the Job"));
}

static void show_printers(int at)
{
    mgf_list_clear(list);
    for (int i = 0; i < nprinters; i++) {
        char t[200];
        snprintf(t, sizeof t, i ? "%s" : _("%s (the usual one)"), printers[i].name);
        mgf_list_add(list, t);
        mgf_list_set_cell(list, i, 1, printers[i].model);
        mgf_list_set_cell(list, i, 2, printers[i].uri);
    }
    if (nprinters) mgf_list_set_current(list, at < nprinters ? at : nprinters - 1);
    mgf_statusbar_message(status, nprinters ? "" : _("No printer yet. Add... looks for those on your network."));
    buttons();
}

static void save(int at)
{
    if (print_printers_save(printers, nprinters) != 0) complain(strerror(errno));
    show_printers(at);
}

static const char *state_text(const PrintStatus *q)
{
    switch (q->state) {
    case PRINT_SENDING:   return _("Sending");
    case PRINT_PRINTING:  return _("Printing");
    case PRINT_DONE:      return _("Done");
    case PRINT_FAILED:    return _("Failed");
    case PRINT_CANCELLED: return _("Cancelled");
    default:              return _("Waiting");
    }
}

static void show_jobs(void *unused)
{
    PrintStatus *q;
    int n = print_queue(&q);
    (void)unused;
    if (n == nqueue && (n == 0 || !memcmp(q, queue, (size_t)n * sizeof *q))) {
        free(q);
        return;
    }
    int at = mgf_list_current(jobs);
    char id[32] = "";
    if (at >= 0 && at < nqueue) memcpy(id, queue[at].id, sizeof id);
    free(queue);
    queue = q;
    nqueue = n;
    mgf_list_clear(jobs);
    for (int i = 0; i < n; i++) {
        char t[260];
        struct intl_time it;
        time_t when = (time_t)q[i].time;
        struct tm *tm = localtime(&when);
        mgf_list_add(jobs, q[i].title);
        mgf_list_set_cell(jobs, i, 1, q[i].printer);
        snprintf(t, sizeof t, "%s%s%s", state_text(&q[i]), *q[i].what ? ": " : "", q[i].what);
        mgf_list_set_cell(jobs, i, 2, t);
        *t = 0;
        if (tm) {
            memset(&it, 0, sizeof it);
            it.year = tm->tm_year + 1900;
            it.month = tm->tm_mon + 1;
            it.day = tm->tm_mday;
            it.hour = tm->tm_hour;
            it.minute = tm->tm_min;
            intl_date(t, sizeof t - 40, &it);
            strcat(t, " ");
            intl_time_str(t + strlen(t), 38, &it, 0);
        }
        mgf_list_set_cell(jobs, i, 3, t);
        if (!strcmp(id, q[i].id)) mgf_list_set_current(jobs, i);
    }
    buttons();
}

/* ---- Adding one ------------------------------------------------------------------- */

/* Finding and asking wait for the net: in a thread, whose block is its own
   until done; it frees it itself if nobody waits any more. */
struct job { int find; PrintPrinter p, *found; int n, done; char why[300]; };
static void *work(void *data)
{
    struct job *j = data;
    if (j->find) j->n = print_find(&j->found, 3000);
    else j->n = print_ask(&j->p, j->why, sizeof j->why);
    if (__atomic_exchange_n(&j->done, 1, __ATOMIC_ACQ_REL)) {
        free(j->found);
        free(j);
    }
    return NULL;
}

static struct job *begin(int find, const PrintPrinter *p)
{
    struct job *j = calloc(1, sizeof *j);
    pthread_t id;
    pthread_attr_t attr;
    if (!j) return NULL;
    j->find = find;
    if (p) j->p = *p;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 1u << 20);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    int r = pthread_create(&id, &attr, work, j);
    pthread_attr_destroy(&attr);
    if (r == 0) return j;
    free(j);
    return NULL;
}
static int ready(struct job *j) { return __atomic_load_n(&j->done, __ATOMIC_ACQUIRE); }
static void leave(struct job *j)
{
    if (j && __atomic_exchange_n(&j->done, 1, __ATOMIC_ACQ_REL)) {
        free(j->found);
        free(j);
    }
}

struct add { MgfWidget *d, *list, *address, *state, *ok, *again; struct job *finds, *asks; PrintPrinter *found; int n; };

static void look(struct add *g)
{
    if (g->finds) return;
    g->finds = begin(1, NULL);
    mgf_set_enabled(g->again, 0);
    mgf_set_text(g->state, _("Looking for printers..."));
}

static void on_again(MgfWidget *w, void *data)
{
    (void)w;
    look(data);
}

static void on_pick(MgfWidget *w, void *data)
{
    struct add *g = data;
    int i = mgf_list_current(g->list);
    (void)w;
    if (i >= 0 && i < g->n) mgf_set_text(g->address, g->found[i].uri);
}

static void on_add(MgfWidget *w, void *data)
{
    struct add *g = data;
    PrintPrinter p = { .media_default = -1 };
    (void)w;
    if (g->asks) return;
    if (print_address(mgf_text(g->address), p.uri) != 0) {
        mgf_set_text(g->state, _("Choose a printer, or type its address: 192.168.1.20 or ipp://name/ipp/print."));
        return;
    }
    for (int i = 0; i < g->n; i++)
        if (!strcmp(g->found[i].uri, p.uri)) p = g->found[i];
    g->asks = begin(0, &p);
    if (!g->asks) return;
    mgf_set_enabled(g->ok, 0);
    mgf_set_text(g->state, _("Asking the printer..."));
}

static void add_tick(void *data)
{
    struct add *g = data;
    if (g->finds && ready(g->finds)) {
        free(g->found);
        g->n = g->finds->n > 0 ? g->finds->n : 0;
        g->found = g->finds->found;
        free(g->finds);
        g->finds = NULL;
        mgf_list_clear(g->list);
        for (int i = 0; i < g->n; i++) {
            char t[300];
            snprintf(t, sizeof t, "%s%s%s%s", g->found[i].name, *g->found[i].place ? " (" : "", g->found[i].place, *g->found[i].place ? ")" : "");
            mgf_list_add(g->list, t);
        }
        mgf_set_enabled(g->again, 1);
        if (!g->asks) mgf_set_text(g->state, g->n ? "" : _("No printer answered. Is it on, and in the same network? Its address can be typed."));
        if (g->n) mgf_list_set_current(g->list, 0), on_pick(NULL, g);
    }
    if (g->asks && ready(g->asks)) {
        if (g->asks->n == 0) mgf_dialog_done(g->d, 1);
        else {
            mgf_set_text(g->state, g->asks->why);
            free(g->asks);
            g->asks = NULL;
            mgf_set_enabled(g->ok, 1);
        }
    }
}

/* A name no other printer here has. */
static void own_name(PrintPrinter *p)
{
    char was[128];
    snprintf(was, sizeof was, "%.115s", *p->name ? p->name : *p->model ? p->model : _("Printer"));
    snprintf(p->name, sizeof p->name, "%s", was);
    for (int k = 2, again = 1; again; k++) {
        again = 0;
        for (int i = 0; i < nprinters; i++) again |= !strcmp(printers[i].name, p->name);
        if (again) snprintf(p->name, sizeof p->name, "%.110s (%d)", was, k);
    }
}

static int take(PrintPrinter *p)
{
    for (int i = 0; i < nprinters; i++)
        if (!strcmp(printers[i].uri, p->uri)) return i;
    PrintPrinter *q = realloc(printers, (size_t)(nprinters + 1) * sizeof *q);
    if (!q) return -1;
    printers = q;
    own_name(p);
    q[nprinters++] = *p;
    save(nprinters - 1);
    return nprinters - 1;
}

static void on_new(MgfWidget *w, void *data)
{
    struct add g = { 0 };
    (void)w;
    (void)data;
    g.d = mgf_dialog(win, _("Add a Printer"), 500, 340);
    if (!g.d) return;
    MgfWidget *col = mgf_vbox(g.d);
    MgfWidget *label = mgf_label(col, _("&Printers on this network:"));
    g.list = mgf_listbox(col);
    mgf_label_set_buddy(label, g.list);
    mgf_set_stretch(g.list, 1);
    mgf_on(g.list, MGF_CHANGED, on_pick, &g);
    mgf_on(g.list, MGF_ACTIVATED, on_add, &g);
    MgfWidget *form = mgf_form(col);
    g.address = mgf_lineedit(form, "");
    mgf_lineedit_set_placeholder(g.address, "ipp://");
    mgf_form_row(form, _("&Address:"), g.address);
    g.state = mgf_label(col, "");
    mgf_label_set_wrap(g.state, 2);
    MgfWidget *row = mgf_hbox(col);
    g.again = mgf_button(row, _("&Look Again"));
    mgf_on(g.again, MGF_CLICKED, on_again, &g);
    mgf_set_stretch(mgf_spacer(row), 1);
    g.ok = mgf_button(row, _("Add"));
    mgf_button_set_default(g.ok, 1);
    mgf_on(g.ok, MGF_CLICKED, on_add, &g);
    mgf_dialog_buttons(g.d, row, MGF_CANCEL);
    look(&g);
    int timer = mgf_timer(100, 1, add_tick, &g);
    mgf_set_focus(g.address);
    int r = mgf_dialog_run(g.d);
    mgf_timer_stop(timer);
    mgf_close(g.d);
    if (r == 1 && g.asks) take(&g.asks->p);
    leave(g.finds);
    leave(g.asks);
    free(g.found);
}

/* ---- The other buttons ---------------------------------------------------------------- */

static void on_default(MgfWidget *w, void *data)
{
    int i = mgf_list_current(list);
    (void)w;
    (void)data;
    if (i <= 0 || i >= nprinters) return;
    PrintPrinter p = printers[i];
    memmove(&printers[1], &printers[0], (size_t)i * sizeof p);
    printers[0] = p;
    save(0);
}

static void on_rename(MgfWidget *w, void *data)
{
    int i = mgf_list_current(list);
    char t[128];
    (void)w;
    (void)data;
    if (i < 0 || i >= nprinters || mgf_input(win, _("The printer's name:"), printers[i].name, t, sizeof t) != 0 || !*t) return;
    for (char *s = t; *s; s++)
        if ((unsigned char)*s < 32) *s = ' ';
    for (int k = 0; k < nprinters; k++)
        if (k != i && !strcmp(printers[k].name, t)) {
            complain(_("Another printer has this name."));
            return;
        }
    snprintf(printers[i].name, sizeof printers[i].name, "%s", t);
    save(i);
}

static void on_remove(MgfWidget *w, void *data)
{
    int i = mgf_list_current(list);
    char t[300];
    (void)w;
    (void)data;
    if (i < 0 || i >= nprinters) return;
    snprintf(t, sizeof t, _("Remove \"%s\" from the list?"), printers[i].name);
    if (!testing && mgf_message(win, "warning", "yesno", t) != 0) return;
    memmove(&printers[i], &printers[i + 1], (size_t)(nprinters - i - 1) * sizeof *printers);
    nprinters--;
    save(i);
}

static int draw_test(void *data, PrintJob *j)
{
    const PrintPrinter *p = data;
    static const uint32_t colors[] = { 0xFF000000, 0xFF00AEEF, 0xFFEC008C, 0xFFFFF200, 0xFFED1C24, 0xFF00A651, 0xFF2E3192 };
    double w, h;
    print_paper(j, &w, &h);
    L2dCanvas *c = print_page(j, w, h);
    L2dFont *f = l2d_font_open("/usr/share/font/DejaVuSans.ttf", 0);
    if (!c || !f) {
        l2d_font_free(f);
        return -1;
    }
    for (int i = 0; i < 4; i++) {               /* where the edge of what it prints is: lines 3, 6, 9, 12 mm from the paper's */
        double d = (i + 1) * 72 / 25.4 * 3;
        l2d_line(c, d, d, w - d, d, 0.5, 0xFF808080);
        l2d_line(c, w - d, d, w - d, h - d, 0.5, 0xFF808080);
        l2d_line(c, w - d, h - d, d, h - d, 0.5, 0xFF808080);
        l2d_line(c, d, h - d, d, d, 0.5, 0xFF808080);
    }
    l2d_text(c, f, 24, 60, 90, "LeptOS", 0xFF000000);
    l2d_text(c, f, 12, 60, 112, p->name, 0xFF000000);
    l2d_text(c, f, 9, 60, 128, p->model, 0xFF404040);
    double x = 60, step = (w - 120) / 7;
    for (int i = 0; i < 7; i++) l2d_fill_rect(c, x + i * step, 150, step - 4, 40, colors[i]);
    for (int i = 0; i < 16; i++) l2d_fill_rect(c, x + i * (w - 120) / 16, 200, (w - 120) / 16, 30, 0xFF000000u | (uint32_t)(i * 17) * 0x010101u);
    double y = 260;
    for (int s = 5; s <= 14; s++) {
        l2d_text(c, f, s, 60, y, _("The quick brown fox jumps over the lazy dog."), 0xFF000000);
        y += s * 1.5;
    }
    for (int i = 0; i < 12; i++) l2d_line(c, 60 + i * 12, y, 60 + i * 12, y + 40, 0.1 + i * 0.1, 0xFF000000);
    l2d_font_free(f);
    return 0;
}

static void on_test(MgfWidget *w, void *data)
{
    static int busy;
    int i = mgf_list_current(list);
    (void)w;
    (void)data;
    if (busy || i < 0 || i >= nprinters) return;
    struct job *j = begin(0, &printers[i]);
    if (!j) return;
    busy = 1;
    mgf_set_enabled(b_test, 0);
    mgf_statusbar_message(status, _("Asking the printer..."));
    while (!ready(j))
        if (mgf_process(50)) {                  /* the window was closed */
            leave(j);
            busy = 0;
            mgf_quit(0);
            return;
        }
    busy = 0;
    mgf_statusbar_message(status, "");
    buttons();
    if (j->n != 0) complain(j->why);
    else {
        PrintJob *p = print_begin(&j->p, NULL, _("Test page"), NULL);
        int bad = !p;
        if (p && draw_test(&j->p, p) != 0) {
            print_cancel(p);
            bad = 1;
        } else if (p) bad = print_end(p) != 0;
        if (bad) complain(strerror(errno));
        else mgf_statusbar_message(status, _("The test page is on its way."));
    }
    leave(j);
    show_jobs(NULL);
}

static void on_cancel(MgfWidget *w, void *data)
{
    int i = mgf_list_current(jobs);
    (void)w;
    (void)data;
    if (i < 0 || i >= nqueue) return;
    if (print_queue_cancel(queue[i].id) != 0) complain(strerror(errno));
    show_jobs(NULL);
}

static void on_select(MgfWidget *w, void *data)
{
    (void)w;
    (void)data;
    buttons();
}

static void on_close(MgfWidget *w, void *data)
{
    (void)w;
    (void)data;
    mgf_quit(0);
}

static MgfWidget *button(MgfWidget *row, const char *text, MgfHandler fn)
{
    MgfWidget *b = mgf_button(row, text);
    mgf_on(b, MGF_CLICKED, fn, NULL);
    return b;
}

static void make(void)
{
    MgfWidget *col = mgf_vbox(win);
    list = mgf_listview(col);
    mgf_list_add_column(list, _("Printer"), 250);
    mgf_list_add_column(list, _("Model"), 180);
    mgf_list_add_column(list, _("Address"), 250);
    mgf_set_stretch(list, 2);
    mgf_on(list, MGF_CHANGED, on_select, NULL);
    mgf_on(list, MGF_ACTIVATED, on_rename, NULL);
    MgfWidget *row = mgf_hbox(col);
    button(row, _("&Add..."), on_new);
    b_default = button(row, _("Make It the &Usual One"), on_default);
    b_rename = button(row, _("&Rename..."), on_rename);
    b_remove = button(row, _("Re&move"), on_remove);
    b_test = button(row, _("&Test Page"), on_test);
    MgfWidget *label = mgf_label(col, _("&Jobs:"));
    jobs = mgf_listview(col);
    mgf_label_set_buddy(label, jobs);
    mgf_list_add_column(jobs, _("Document"), 200);
    mgf_list_add_column(jobs, _("Printer"), 140);
    mgf_list_add_column(jobs, _("State"), 180);
    mgf_list_add_column(jobs, _("Time"), 160);
    mgf_set_stretch(jobs, 2);
    mgf_on(jobs, MGF_CHANGED, on_select, NULL);
    row = mgf_hbox(col);
    b_cancel = button(row, _("&Cancel the Job"), on_cancel);
    mgf_set_stretch(mgf_spacer(row), 1);
    button(row, _("Close"), on_close);
    status = mgf_statusbar(win);
    nprinters = print_printers(&printers);
    if (nprinters < 0) nprinters = 0;
    show_printers(0);
    show_jobs(NULL);
}

/* ---- Checks ------------------------------------------------------------------------------ */

static int bad;
static void check(int ok, const char *what)
{
    printf("printset: %s %s\n", ok ? "PASS" : "FAIL", what);
    bad += !ok;
}

static int test(void)
{
    char home[60], t[200];
    testing = 1;
    snprintf(home, sizeof home, "/tmp/printset-%d", (int)getpid());
    snprintf(t, sizeof t, "mkdir -p %s", home);
    if (system(t) != 0) return 1;
    setenv("HOME", home, 1);
    win = mgf_window_offscreen(700, 460);
    if (!win) return 1;
    make();
    check(nprinters == 0 && mgf_list_count(list) == 0 && !mgf_enabled(b_test), "nothing at first");
    PrintPrinter a = { .uri = "ipp://10.0.0.1/ipp/print", .model = "Model A" }, b = { .name = "Model A", .uri = "ipp://10.0.0.2/ipp/print" }, c = { .name = "C", .uri = "ipp://10.0.0.3/ipp/print" };
    take(&a);
    take(&b);
    take(&c);
    check(nprinters == 3 && !strcmp(printers[1].name, "Model A (2)"), "each has a name of its own");
    check(take(&a) == 0 && nprinters == 3, "the same one is not added twice");
    mgf_list_set_current(list, 2);
    on_default(NULL, NULL);
    check(!strcmp(printers[0].name, "C") && !strcmp(printers[1].name, "Model A"), "the usual one comes first");
    mgf_list_set_current(list, 1);
    on_remove(NULL, NULL);
    PrintPrinter *p;
    int n = print_printers(&p);
    check(n == 2 && !strcmp(p[0].name, "C") && !strcmp(p[1].uri, "ipp://10.0.0.2/ipp/print"), "and it is kept");
    free(p);
    PrintPrinter q = { .name = "C", .uri = "ipp://10.0.0.3/ipp/print", .formats = PRINT_PDF, .media_default = -1 };
    PrintJob *j = print_begin(&q, NULL, "Test", NULL);
    check(j && draw_test(&q, j) == 0 && print_end(j) == 0, "a test page");
    show_jobs(NULL);
    check(nqueue == 1 && mgf_list_count(jobs) == 1 && !strcmp(mgf_list_cell(jobs, 0, 1), "C"), "is in the list of jobs");
    mgf_repaint(win);
    mgf_list_set_current(jobs, 0);
    on_cancel(NULL, NULL);
    snprintf(t, sizeof t, "ls %s/.local/share/print/*.cancel > /dev/null", home);
    check(system(t) == 0, "and can be cancelled");
    mgf_close(win);
    snprintf(t, sizeof t, "rm -r %s", home);
    if (system(t) != 0) bad++;
    if (bad) printf("printset: %d FAILED\n", bad);
    else printf("printset: all passed\n");
    return bad != 0;
}

int main(int argc, char **argv)
{
    textdomain("printset");
    mgf_init(argc, argv);
    if (argc > 1 && !strcmp(argv[1], "--test")) return test();
    win = mgf_window(_("Printers"), 720, 460, MGF_RESIZABLE);
    if (!win) return 1;
    make();
    mgf_timer(1000, 1, show_jobs, NULL);
    return mgf_run();
}
