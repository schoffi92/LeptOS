/* dialog.c - see print.h: the print dialog. */
#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include "mgf.h"
#include "print_in.h"

/* Printers are asked in a thread of their own: one that is off lets us wait
   for ten seconds. The thread's block is its own until `done`; when the
   dialog is over before that, the thread frees it (whoever is second). */
struct asking { PrintPrinter p; char why[300]; int bad, serial; int done, left; };

struct dlg {
    MgfWidget *d, *printer, *state, *all, *current, *range, *pages, *copies, *paper, *sides, *gray, *ok;
    PrintPrinter *p;
    int np;
    struct asking *a;
    int busy, want;                     /* a printer to ask as soon as the thread is free; -1 */
    const PrintDocument *doc;
    PrintOptions o;
    char path[500];                     /* a PDF file was chosen */
};

static void *ask(void *data)
{
    struct asking *a = data;
    a->bad = print_ask(&a->p, a->why, sizeof a->why) != 0;
    if (__atomic_exchange_n(&a->done, 1, __ATOMIC_ACQ_REL)) free(a);    /* nobody waits any more */
    return NULL;
}

static int is_pdf(const struct dlg *g) { return mgf_combo_current(g->printer) >= g->np; }

/* The choices the printer has. */
static void offer(struct dlg *g)
{
    int i = mgf_combo_current(g->printer), pdf = is_pdf(g);
    const PrintPrinter *p = pdf || i < 0 ? NULL : &g->p[i];
    int ready = pdf || (p && p->asked == 1);
    char was[64], t[100];
    snprintf(was, sizeof was, "%.63s", mgf_text(g->paper));
    mgf_combo_clear(g->paper);
    mgf_combo_add(g->paper, _("As the document"));
    for (int m = 0; p && ready && m < p->nmedia; m++) {
        print_media_name(p->media[m], t, sizeof t);
        mgf_combo_add(g->paper, t);
        if (*was && !strcmp(t, was)) mgf_combo_set_current(g->paper, m + 1);
    }
    if (mgf_combo_current(g->paper) < 0) mgf_combo_set_current(g->paper, 0);
    mgf_set_enabled(g->paper, !pdf && ready);
    mgf_set_enabled(g->copies, !pdf);
    mgf_set_enabled(g->sides, p && ready && p->duplex);
    if (!(p && ready && p->duplex)) mgf_combo_set_current(g->sides, 0);
    mgf_set_enabled(g->gray, p && ready && p->color);
    mgf_set_enabled(g->ok, ready);
    mgf_set_text(g->ok, pdf ? _("Save...") : _("Print"));
    mgf_button_set_default(g->ok, 1);
    if (pdf) snprintf(t, sizeof t, "%s", _("The pages go to a file."));
    else if (p && p->asked == 1 && p->state == 5) snprintf(t, sizeof t, "%s", _("The printer is stopped."));
    else if (p && p->asked == 1) snprintf(t, sizeof t, "%.90s", p->model);
    else return;
    mgf_set_text(g->state, t);
}

static void begin(struct dlg *g, int i)
{
    pthread_t id;
    pthread_attr_t attr;
    if (g->busy) {
        g->want = i;
        return;
    }
    if (!(g->a = calloc(1, sizeof *g->a)))
        return;
    g->a->p = g->p[i];
    g->a->serial = i;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 1u << 20);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&id, &attr, ask, g->a) == 0) {
        g->busy = 1;
        mgf_set_text(g->state, _("Asking the printer..."));
    } else {
        free(g->a);
        g->a = NULL;
    }
    pthread_attr_destroy(&attr);
}

static void on_printer(MgfWidget *w, void *data)
{
    struct dlg *g = data;
    int i = mgf_combo_current(g->printer);
    (void)w;
    if (i >= 0 && i < g->np && g->p[i].asked != 1) begin(g, i);
    offer(g);
}

static void look(void *data)
{
    struct dlg *g = data;
    if (!g->busy || !__atomic_load_n(&g->a->done, __ATOMIC_ACQUIRE)) return;
    struct asking *a = g->a;
    int i = a->serial, now = mgf_combo_current(g->printer);
    g->busy = 0;
    g->a = NULL;
    if (!a->bad) g->p[i] = a->p;
    if (i == now) {
        if (a->bad) mgf_set_text(g->state, a->why);
        offer(g);
    }
    free(a);
    if (g->want >= 0) {
        i = g->want;
        g->want = -1;
        if (i == now && g->p[i].asked != 1) begin(g, i);
    }
}

static void on_pages(MgfWidget *w, void *data)
{
    struct dlg *g = data;
    (void)w;
    if (*mgf_text(g->pages)) mgf_set_checked(g->range, 1);
}

/* "3", "3-7", "3-", "-7". */
static int parse_range(const char *s, int *from, int *to)
{
    char *e;
    while (*s == ' ') s++;
    *from = *to = 0;
    if (*s != '-') {
        *from = (int)strtol(s, &e, 10);
        if (e == s || *from < 1) return -1;
        s = e;
    }
    while (*s == ' ') s++;
    if (!*s) {
        *to = *from;
        return *from ? 0 : -1;
    }
    if (*s++ != '-') return -1;
    while (*s == ' ') s++;
    if (!*s) return *from ? 0 : -1;
    *to = (int)strtol(s, &e, 10);
    while (*e == ' ') e++;
    return e == s || *e || *to < 1 || (*from && *to < *from) ? -1 : 0;
}

static void on_ok(MgfWidget *w, void *data)
{
    struct dlg *g = data;
    int i = mgf_combo_current(g->printer), m = mgf_combo_current(g->paper);
    (void)w;
    memset(&g->o, 0, sizeof g->o);
    if (mgf_checked(g->current)) g->o.from = g->o.to = g->doc->current;
    if (mgf_checked(g->range) && (parse_range(mgf_text(g->pages), &g->o.from, &g->o.to) != 0 || (g->doc->pages && g->o.from > g->doc->pages))) {
        mgf_message(g->d, "warning", "ok", _("Which pages? One, as 3, or from-to, as 2-5."));
        mgf_set_focus(g->pages);
        return;
    }
    if (i < g->np) {
        if (i < 0 || g->p[i].asked != 1) return;
        *g->path = 0;                           /* (a file asked for before, and not replaced) */
        g->o.copies = mgf_value(g->copies);
        g->o.sides = mgf_combo_current(g->sides);
        g->o.gray = mgf_checked(g->gray);
        if (m > 0 && m <= g->p[i].nmedia) snprintf(g->o.media, sizeof g->o.media, "%s", g->p[i].media[m - 1]);
    } else {
        const char *h = getenv("HOME"), *t = g->doc->title && *g->doc->title ? g->doc->title : "document";
        char name[600];                         /* ~/<title>.pdf, for "report.odt" report.pdf */
        int from = snprintf(name, sizeof name, "%s/", h ? h : "");
        snprintf(name + from, sizeof name - (size_t)from - 4, "%.200s", t);
        for (char *c = name + from; *c; c++)
            if (*c == '/') *c = '-';
        char *dot = strrchr(name + from, '.');
        strcpy(dot && dot > name + from && strlen(dot) <= 5 ? dot : name + strlen(name), ".pdf");
        if (mgf_save_file(g->d, ".pdf", name, g->path, sizeof g->path) != 0) return;
        size_t n = strlen(g->path);
        if ((n < 4 || strcasecmp(g->path + n - 4, ".pdf")) && n + 5 < sizeof g->path) {
            strcat(g->path, ".pdf");
            char q[600];
            snprintf(q, sizeof q, _("%s is there already. Replace it?"), g->path);
            if (access(g->path, F_OK) == 0 && mgf_message(g->d, "warning", "yesno", q) != 0) {
                *g->path = 0;
                return;
            }
        }
    }
    mgf_dialog_done(g->d, 1);
}

int print_document(MgfWidget *window, const PrintDocument *doc)
{
    struct dlg g = { .doc = doc, .want = -1 };
    char t[300];
    if (window) window = mgf_window_of(window);
    g.np = print_printers(&g.p);
    if (g.np < 0) g.np = 0;
    g.d = mgf_dialog(window, _("Print"), 480, 400);
    if (!g.d) {
        free(g.p);
        return -1;
    }
    MgfWidget *col = mgf_vbox(g.d), *form = mgf_form(col);
    g.printer = mgf_combobox(form);
    for (int i = 0; i < g.np; i++) mgf_combo_add(g.printer, g.p[i].name);
    mgf_combo_add(g.printer, _("PDF file"));
    mgf_form_row(form, _("&Printer:"), g.printer);
    g.state = mgf_label(form, "");
    mgf_label_set_wrap(g.state, 2);
    mgf_form_row(form, "", g.state);
    MgfWidget *box = mgf_groupbox(col, _("Pages")), *rows = mgf_grid(box);    /* one parent: one of the three is on */
    if (doc->pages) snprintf(t, sizeof t, dngettext("libprint", "&All (%d page)", "&All (%d pages)", (unsigned)doc->pages), doc->pages);
    else snprintf(t, sizeof t, "%s", _("&All"));
    g.all = mgf_radio(rows, t);
    mgf_grid_cell(g.all, 0, 0, 1, 2);
    snprintf(t, sizeof t, _("Th&is one (%d)"), doc->current);
    g.current = mgf_radio(rows, t);
    mgf_grid_cell(g.current, 1, 0, 1, 2);
    mgf_set_visible(g.current, doc->current > 0);
    g.range = mgf_radio(rows, _("&From-to:"));
    mgf_grid_cell(g.range, 2, 0, 1, 1);
    g.pages = mgf_lineedit(rows, "");
    mgf_grid_cell(g.pages, 2, 1, 1, 1);
    mgf_lineedit_set_placeholder(g.pages, "2-5");
    mgf_grid_col_stretch(rows, 1, 1);
    mgf_set_checked(g.all, 1);
    form = mgf_form(col);
    g.copies = mgf_spinbox(form, 1, 99, 1);
    mgf_form_row(form, _("&Copies:"), g.copies);
    g.paper = mgf_combobox(form);
    mgf_form_row(form, _("Pap&er:"), g.paper);
    g.sides = mgf_combobox(form);
    mgf_combo_add(g.sides, _("One side"));
    mgf_combo_add(g.sides, _("Both sides, turned like a book"));
    mgf_combo_add(g.sides, _("Both sides, turned like a calendar"));
    mgf_form_row(form, _("&Sides:"), g.sides);
    mgf_combo_set_current(g.sides, 0);
    g.gray = mgf_checkbox(form, _("&Without colour"), 0);
    mgf_form_row(form, "", g.gray);
    mgf_set_stretch(mgf_spacer(col), 1);
    MgfWidget *row = mgf_hbox(col);
    if (!g.np) {
        MgfWidget *hint = mgf_label(row, _("Printers are added in Settings, Printers."));
        mgf_set_stretch(hint, 1);
    } else mgf_set_stretch(mgf_spacer(row), 1);
    g.ok = mgf_button(row, _("Print"));
    mgf_on(g.ok, MGF_CLICKED, on_ok, &g);
    mgf_dialog_buttons(g.d, row, MGF_CANCEL);
    mgf_on(g.pages, MGF_CHANGED, on_pages, &g);
    mgf_on(g.printer, MGF_CHANGED, on_printer, &g);
    mgf_combo_set_current(g.printer, 0);
    on_printer(NULL, &g);
    int timer = mgf_timer(100, 1, look, &g);
    mgf_set_focus(g.printer);
    int r = mgf_dialog_run(g.d) == 1, i = mgf_combo_current(g.printer);
    mgf_timer_stop(timer);
    if (g.busy && __atomic_exchange_n(&g.a->done, 1, __ATOMIC_ACQ_REL)) free(g.a);     /* it was just done */
    mgf_close(g.d);
    if (r) {
        PrintJob *j = prt_begin(*g.path ? NULL : &g.p[i], &g.o, doc->title, doc->program, *g.path ? g.path : NULL);
        if (j && doc->draw(doc->data, j) != 0) {
            int e = errno;
            print_cancel(j);
            j = NULL;
            errno = e;
        } else if (j && print_end(j) != 0) j = NULL;
        if (!j) {
            snprintf(t, sizeof t, _("It could not be printed: %s."), errno == EINVAL ? _("there are no pages") : strerror(errno));
            mgf_message(window, "error", "ok", t);
            r = -1;
        }
    }
    free(g.p);
    return r;
}
