/* pimui.c - see pimui.h. */
#define _GNU_SOURCE
#include <ctype.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

#include "pimui.h"

struct book *books;
int nbooks, testing;
static int the_kind;

uint32_t color_of(const char *s)
{
    unsigned v = 0x3F6FB0;
    if (*s == '#') sscanf(s + 1, "%6x", &v);
    return v;
}

int sure(MgfWidget *w, const char *question) { return testing || mgf_message(w, "warning", "yesno", question) == 0; }

/* ---- Days typed ---------------------------------------------------------------------- */

void short_day(int64_t day, char *out, size_t n)
{
    struct intl_time t = { 0 };
    pim_date(day, &t.year, &t.month, &t.day);
    intl_date(out, n, &t);
}

/* A day as the language writes it (its order of year, month and day), or
   2026-12-30; without a year: this one. */
int parse_day(const char *s, int64_t *day)
{
    int v[3], n = 0, len[3];
    while (*s) {
        if (!isdigit((unsigned char)*s)) {
            s++;
            continue;
        }
        if (n == 3)
            return -1;
        const char *b = s;
        for (v[n] = 0; isdigit((unsigned char)*s) && s - b < 6; s++) v[n] = v[n] * 10 + *s - '0';
        len[n++] = (int)(s - b);
    }
    if (n < 2)
        return -1;
    char order[4] = "ymd", t[60];
    const struct intl_time probe = { .year = 2033, .month = 11, .day = 22 };
    if (!(n == 3 && len[0] == 4)) {             /* which comes first here? */
        intl_date(t, sizeof t, &probe);
        const char *y = strstr(t, "33"), *m = strstr(t, "11"), *d = strstr(t, "22");
        if (y && m && d) {
            int k = 0;
            for (const char *p = t; *p && k < 3; p++) {
                if (p == y) order[k++] = 'y';
                if (p == m) order[k++] = 'm';
                if (p == d) order[k++] = 'd';
            }
        }
    }
    int y, m = 0, d = 0, i = 0, y2, m2, d2;
    pim_date(pim_clock(time(NULL), NULL), &y, NULL, NULL);
    for (int k = 0; k < 3; k++) {
        if (order[k] == 'y' && n == 2) continue;
        if (order[k] == 'y') y = v[i] + (len[i] <= 2 ? 2000 : 0);
        else if (order[k] == 'm') m = v[i];
        else d = v[i];
        i++;
    }
    if (y < 1900 || y > 2200 || m < 1 || m > 12 || d < 1 || d > 31)
        return -1;
    int64_t c = pim_day(y, m, d);
    pim_date(c, &y2, &m2, &d2);
    if (m2 != m || d2 != d)
        return -1;                              /* the 31st of April */
    *day = c;
    return 0;
}

/* ---- The stores ---------------------------------------------------------------- */

void books_free(void)
{
    for (int i = 0; i < nbooks; i++) {
        pim_store_close(books[i].s);
        free(books[i].dir);
    }
    free(books);
    books = NULL;
    nbooks = 0;
}

static int by_title(const void *a, const void *b)
{
    const struct book *x = a, *y = b;
    int here = !!*x->s->url - !!*y->s->url;     /* those only here first */
    return here ? here : mgf_compare_natural(x->s->name, y->s->name);
}

void books_load(int kind)
{
    char **dirs;
    the_kind = kind;
    books_free();
    int n = pim_store_dirs(kind, &dirs);
    if (n == 0) {
        char *d = pim_new_store_dir(kind);
        PimStore *s = d ? pim_store_open(d, kind, 1) : NULL;
        if (s) {
            snprintf(s->name, sizeof s->name, "%s", kind == PIM_CALENDAR ? _("Calendar") : _("Contacts"));
            pim_store_save(s);
            pim_store_close(s);
        }
        free(d);
        free(dirs);
        n = pim_store_dirs(kind, &dirs);
    }
    books = calloc((size_t)(n > 0 ? n : 0) + 1, sizeof *books);
    for (int i = 0; books && i < n; i++) {
        PimStore *s = pim_store_open(dirs[i], kind, 0);
        if (s) books[nbooks++] = (struct book){ s, strdup(dirs[i]) };
    }
    free(dirs);
    if (nbooks) qsort(books, (size_t)nbooks, sizeof *books, by_title);
}

int books_reload(void)
{
    int any = 0;
    for (int i = 0; i < nbooks; i++) any |= pim_store_reload(books[i].s);
    return any;
}

struct book *book_of(const char *dir)
{
    for (int i = 0; i < nbooks; i++)
        if (!strcmp(books[i].dir, dir)) return &books[i];
    return NULL;
}

struct book *book_to_write(void)
{
    for (int i = 0; i < nbooks; i++)
        if (!books[i].s->readonly) return &books[i];
    return NULL;
}

static void remove_store(const char *dir)
{
    static const char *const names[] = { "data", "data.new", "lock", "sync" };
    char p[440];
    for (int i = 0; i < 4; i++) {
        snprintf(p, sizeof p, "%s/%s", dir, names[i]);
        unlink(p);
    }
    rmdir(dir);
}

/* ---- One's name and colour --------------------------------------------------------- */

struct bookbox { MgfWidget *d, *name, *color; uint32_t rgb; };

static void show_color(struct bookbox *g)
{
    char t[16];
    snprintf(t, sizeof t, "#%06X", (unsigned)g->rgb);
    mgf_set_text(g->color, t);
}

static void on_color(MgfWidget *w, void *data)
{
    struct bookbox *g = data;
    (void)w;
    if (mgf_pick_color(g->d, g->rgb, &g->rgb) == 0) show_color(g);
}

static void on_delete(MgfWidget *w, void *data)
{
    struct bookbox *g = data;
    (void)w;
    mgf_dialog_done(g->d, 2);
}

int book_dialog(MgfWidget *owner, struct book *b)
{
    struct bookbox g = { .rgb = b ? color_of(b->s->color) : 0x2E8B57 };
    int cal = the_kind == PIM_CALENDAR;
    g.d = mgf_dialog(owner, cal ? _("Calendar") : _("Address Book"), 420, cal ? 170 : 140);
    if (!g.d)
        return 0;
    MgfWidget *col = mgf_vbox(g.d), *form = mgf_form(col);
    g.name = mgf_lineedit(form, b ? b->s->name : "");
    mgf_lineedit_set_max(g.name, 60);
    mgf_form_row(form, _("&Name:"), g.name);
    g.color = mgf_button(form, "");
    mgf_on(g.color, MGF_CLICKED, on_color, &g);
    MgfWidget *label = mgf_form_row(form, _("&Colour:"), g.color);
    mgf_set_visible(g.color, cal);
    mgf_set_visible(label, cal);
    show_color(&g);
    mgf_set_stretch(mgf_spacer(col), 1);
    MgfWidget *row = mgf_dialog_buttons(g.d, col, MGF_OK | MGF_CANCEL);
    if (b) {
        MgfWidget *del = mgf_button(col, _("&Delete..."));
        mgf_set_align(del, MGF_ALIGN_START);
        mgf_on(del, MGF_CLICKED, on_delete, &g);
        mgf_set_size_hint(g.d, 420, 210);
        mgf_window_resize(g.d, 420, cal ? 210 : 180);
    }
    (void)row;
    mgf_set_focus(g.name);
    int r = mgf_dialog_run(g.d), changed = 0;
    if (r == 1 && *mgf_text(g.name)) {
        char *dir = b ? NULL : pim_new_store_dir(the_kind);
        PimStore *s = b ? b->s : dir ? pim_store_open(dir, the_kind, 1) : NULL;
        if (s) {
            snprintf(s->name, sizeof s->name, "%s", mgf_text(g.name));
            snprintf(s->color, sizeof s->color, "#%06X", (unsigned)(g.rgb & 0xFFFFFF));
            if (pim_store_save(s) != 0) mgf_message(g.d, "error", "ok", strerror(errno));
            if (!b) pim_store_close(s);
            changed = 1;
        }
        free(dir);
    }
    if (r == 2) {
        char q[400];
        snprintf(q, sizeof q, *b->s->url ? _("Delete \"%s\" from this computer? It stays on the server.") : _("Delete \"%s\" with everything in it?"), b->s->name);
        if (sure(g.d, q)) {
            remove_store(b->dir);
            changed = 1;
        }
    }
    mgf_close(g.d);
    if (changed) books_load(the_kind);
    return changed;
}

/* ---- Synchronising -------------------------------------------------------------------- */

static struct { pthread_t id; volatile int runs, done; int joined, bad; char why[400]; } sync_ = { .joined = 1 };

static void *sync_all(void *unused)
{
    PimAccount *a;
    int n = pim_accounts(&a);
    (void)unused;
    for (int kind = PIM_CALENDAR; kind <= PIM_CONTACTS; kind++) {
        char **dirs;
        int m = pim_store_dirs(kind, &dirs);
        for (int i = 0; i < m; i++) {
            PimStore *s = pim_store_open(dirs[i], kind, 0);
            char id[32] = "", name[128] = "", why[300];
            if (s && *s->url) {
                snprintf(id, sizeof id, "%s", s->account);
                snprintf(name, sizeof name, "%s", s->name);
            }
            pim_store_close(s);
            for (int k = 0; *id && k < n; k++)
                if (!strcmp(a[k].id, id) && pim_sync(dirs[i], kind, &a[k], why, sizeof why) == -1) {
                    snprintf(sync_.why, sizeof sync_.why, "%.80s: %.300s", name, why);
                    sync_.bad = 1;
                }
        }
        free(dirs);
    }
    for (int k = 0; k < n; k++) memset(a[k].password, 0, sizeof a[k].password);
    free(a);
    sync_.done = 1;
    return NULL;
}

int sync_start(void)
{
    PimAccount *a;
    int n = pim_accounts(&a);
    free(a);
    if (n <= 0 || sync_.runs || testing)
        return 0;
    sync_.done = sync_.bad = 0;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 1u << 20);
    int r = pthread_create(&sync_.id, &attr, sync_all, NULL);
    pthread_attr_destroy(&attr);
    sync_.runs = r == 0;
    return r == 0;
}

int sync_look(char *why, size_t n)
{
    if (!sync_.runs) return SYNC_IDLE;
    if (!sync_.done) return SYNC_RUNS;
    pthread_join(sync_.id, NULL);
    sync_.runs = 0;
    if (sync_.bad) snprintf(why, n, "%s", sync_.why);
    return sync_.bad ? SYNC_BAD : SYNC_DONE;
}

/* ---- One account --------------------------------------------------------------------------- */

static const struct { const char *name, *url, *contacts, *note; } providers[] = {
    { N_("Another one"), "", "", N_("The address is in your provider's help: often it is enough to give its first part, https://cloud.example.org.") },
    { "Fastmail", "https://caldav.fastmail.com/", "https://carddav.fastmail.com/", N_("Make an app password on Fastmail's pages (Settings, Privacy & Security).") },
    { "iCloud", "https://caldav.icloud.com/", "https://contacts.icloud.com/", N_("Make an app-specific password at account.apple.com.") },
    { "mailbox.org", "https://dav.mailbox.org/", "", N_("The name and password are those of the mailbox.") },
    { "Posteo", "https://posteo.de:8443/", "https://posteo.de:8843/", N_("The name and password are those of the mailbox.") },
    { "Google", "", "", N_("Google lets only programs in that sign in on its own pages, which LeptOS cannot do.") },
};

struct trial { PimAccount a; PimCollection *found; int n; char why[300]; volatile int done; };
static void *try_it(void *data)
{
    struct trial *t = data;
    t->n = pim_discover(&t->a, &t->found, t->why, sizeof t->why);
    t->done = 1;
    return NULL;
}

struct accbox { MgfWidget *d, *provider, *note, *url, *user, *password, *state, *ok; int busy; struct trial *t; PimAccount *a; };

static void on_provider(MgfWidget *w, void *data)
{
    struct accbox *g = data;
    int i = mgf_combo_current(g->provider);
    (void)w;
    if (i < 0)
        return;
    mgf_set_text(g->note, _(providers[i].note));
    mgf_set_text(g->url, providers[i].url);
    mgf_set_enabled(g->url, i == 0);
    mgf_set_enabled(g->ok, strcmp(providers[i].name, "Google") != 0);
}

static void on_try(MgfWidget *w, void *data)
{
    struct accbox *g = data;
    pthread_t id;
    pthread_attr_t attr;
    (void)w;
    if (g->busy)
        return;
    int i = mgf_combo_current(g->provider);
    struct trial *t = g->t;
    memset(&t->a, 0, sizeof t->a);
    if (g->a) t->a = *g->a;
    const char *u = mgf_text(g->url);
    while (*u == ' ') u++;
    if (!*u || !*mgf_text(g->user)) {
        mgf_message(g->d, "warning", "ok", _("The address and the name are needed."));
        return;
    }
    snprintf(t->a.url, sizeof t->a.url, "%s%s", strstr(u, "://") ? "" : "https://", u);
    if (!strncasecmp(t->a.url, "http://", 7) && !strstr(t->a.url, "//localhost") && !strstr(t->a.url, "//127.")) {
        mgf_message(g->d, "warning", "ok", _("The address must begin with https://: over http:// everybody on the way could read the password."));
        return;
    }
    if (!g->a || i > 0) snprintf(t->a.contacts, sizeof t->a.contacts, "%s", i > 0 ? providers[i].contacts : "");
    snprintf(t->a.user, sizeof t->a.user, "%s", mgf_text(g->user));
    snprintf(t->a.password, sizeof t->a.password, "%s", mgf_text(g->password));
    snprintf(t->a.name, sizeof t->a.name, "%.127s", mgf_text(g->user));
    free(t->found);
    t->found = NULL;
    t->done = 0;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 1u << 20);
    int r = pthread_create(&id, &attr, try_it, t);
    pthread_attr_destroy(&attr);
    if (r != 0)
        return;
    g->busy = 1;
    mgf_set_enabled(g->ok, 0);
    mgf_set_text(g->state, _("Connecting..."));
    while (!t->done) mgf_process(50);
    pthread_join(id, NULL);
    g->busy = 0;
    mgf_set_enabled(g->ok, 1);
    mgf_set_text(g->state, "");
    if (t->n < 0) {
        char m[500];
        snprintf(m, sizeof m, _("Nothing was found there:\n%s"), t->why);
        mgf_message(g->d, "warning", "ok", m);
    } else mgf_dialog_done(g->d, 1);
}

static void on_close(MgfWidget *w, void *data)
{
    if (((struct accbox *)data)->busy) mgf_cancel(w);   /* its thread is still at it */
}
static void on_cancel(MgfWidget *w, void *data)
{
    struct accbox *g = data;
    (void)w;
    if (!g->busy) mgf_dialog_done(g->d, 0);
}

/* What the account has, that is not here yet. */
static int take_found(const struct trial *t)
{
    int n = 0;
    for (int i = 0; i < t->n; i++) {
        const PimCollection *c = &t->found[i];
        char **dirs;
        int m = pim_store_dirs(c->kind, &dirs), here = 0;
        for (int k = 0; k < m; k++) {
            PimStore *s = pim_store_open(dirs[k], c->kind, 0);
            here |= s && !strcmp(s->url, c->url) && !strcmp(s->account, t->a.id);
            pim_store_close(s);
        }
        free(dirs);
        char *dir = here ? NULL : pim_new_store_dir(c->kind);
        PimStore *s = dir ? pim_store_open(dir, c->kind, 1) : NULL;
        if (s) {
            snprintf(s->name, sizeof s->name, "%s", *c->name ? c->name : t->a.name);
            if (*c->color) snprintf(s->color, sizeof s->color, "%s", c->color);
            snprintf(s->url, sizeof s->url, "%s", c->url);
            snprintf(s->account, sizeof s->account, "%s", t->a.id);
            s->readonly = c->readonly;
            n += pim_store_save(s) == 0;
            pim_store_close(s);
        }
        free(dir);
    }
    return n;
}

/* 1: *a is as it was entered, and its calendars are here. */
static int account_dialog(MgfWidget *owner, PimAccount *a, int new)
{
    struct accbox g = { .a = new ? NULL : a, .t = calloc(1, sizeof *g.t) };
    g.d = g.t ? mgf_dialog(owner, new ? _("New Account") : _("Account"), 540, 300) : NULL;
    if (!g.d) {
        free(g.t);
        return 0;
    }
    MgfWidget *col = mgf_vbox(g.d), *form = mgf_form(col);
    g.provider = mgf_combobox(form);
    for (size_t i = 0; i < sizeof providers / sizeof *providers; i++) mgf_combo_add(g.provider, i ? providers[i].name : _(providers[i].name));
    mgf_form_row(form, _("&Provider:"), g.provider);
    g.url = mgf_lineedit(form, new ? "" : a->url);
    mgf_lineedit_set_placeholder(g.url, "https://");
    mgf_form_row(form, _("&Address:"), g.url);
    g.user = mgf_lineedit(form, new ? "" : a->user);
    mgf_form_row(form, _("&User name:"), g.user);
    g.password = mgf_lineedit(form, new ? "" : a->password);
    mgf_lineedit_set_password(g.password, 1);
    mgf_form_row(form, _("Pass&word:"), g.password);
    g.note = mgf_label(col, "");
    mgf_label_set_wrap(g.note, 3);
    mgf_set_stretch(mgf_spacer(col), 1);
    MgfWidget *row = mgf_hbox(col);
    g.state = mgf_label(row, "");
    mgf_set_stretch(g.state, 1);
    g.ok = mgf_button(row, _("OK"));
    mgf_button_set_default(g.ok, 1);
    mgf_on(g.ok, MGF_CLICKED, on_try, &g);
    MgfWidget *cancel = mgf_button(row, _("Cancel"));
    mgf_button_set_cancel(cancel, 1);
    mgf_on(cancel, MGF_CLICKED, on_cancel, &g);
    mgf_on(g.d, MGF_CLOSE, on_close, &g);
    mgf_combo_set_current(g.provider, 0);
    if (new) on_provider(NULL, &g);
    else mgf_set_text(g.note, _(providers[0].note));
    mgf_on(g.provider, MGF_CHANGED, on_provider, &g);
    mgf_set_focus(new ? g.provider : g.password);
    int ok = mgf_dialog_run(g.d) == 1;
    mgf_close(g.d);
    if (ok) {
        if (new) {
            char id[40];
            pim_new_uid(id);
            snprintf(g.t->a.id, sizeof g.t->a.id, "%.8s", id);
        }
        take_found(g.t);
        *a = g.t->a;
    }
    free(g.t->found);
    memset(g.t, 0, sizeof *g.t);
    free(g.t);
    return ok;
}

/* ---- All of them ------------------------------------------------------------------------------ */

struct accounts { MgfWidget *d, *list; PimAccount *a; int n; };

static void show_accounts(struct accounts *g)
{
    int at = mgf_list_current(g->list);
    mgf_list_clear(g->list);
    for (int i = 0; i < g->n; i++) {
        char t[400];
        snprintf(t, sizeof t, "%.120s (%.200s)", g->a[i].user, g->a[i].url);
        mgf_list_add(g->list, t);
    }
    if (g->n) mgf_list_set_current(g->list, at >= 0 && at < g->n ? at : 0);
}

static void save_accounts(struct accounts *g)
{
    if (pim_accounts_save(g->a, g->n) != 0) mgf_message(g->d, "error", "ok", strerror(errno));
    show_accounts(g);
}

static void on_add(MgfWidget *w, void *data)
{
    struct accounts *g = data;
    PimAccount a = { 0 };
    (void)w;
    if (!account_dialog(g->d, &a, 1))
        return;
    PimAccount *p = realloc(g->a, (size_t)(g->n + 1) * sizeof *p);
    if (!p)
        return;
    g->a = p;
    p[g->n++] = a;
    save_accounts(g);
}

static void on_change(MgfWidget *w, void *data)
{
    struct accounts *g = data;
    int i = mgf_list_current(g->list);
    (void)w;
    if (i >= 0 && i < g->n && account_dialog(g->d, &g->a[i], 0)) save_accounts(g);
}

static void on_remove(MgfWidget *w, void *data)
{
    struct accounts *g = data;
    int i = mgf_list_current(g->list);
    (void)w;
    if (i < 0 || i >= g->n || !sure(g->d, _("Remove this account? Its calendars and address books go from this computer and stay on the server; what was not sent yet is lost.")))
        return;
    for (int kind = PIM_CALENDAR; kind <= PIM_CONTACTS; kind++) {
        char **dirs;
        int n = pim_store_dirs(kind, &dirs);
        for (int k = 0; k < n; k++) {
            PimStore *s = pim_store_open(dirs[k], kind, 0);
            int its = s && !strcmp(s->account, g->a[i].id);
            pim_store_close(s);
            if (its) remove_store(dirs[k]);
        }
        free(dirs);
    }
    memmove(&g->a[i], &g->a[i + 1], (size_t)(g->n - i - 1) * sizeof *g->a);
    g->n--;
    save_accounts(g);
}

static void on_done(MgfWidget *w, void *data)
{
    (void)w;
    mgf_dialog_done(((struct accounts *)data)->d, 1);
}

void accounts_dialog(MgfWidget *owner)
{
    struct accounts g = { 0 };
    g.n = pim_accounts(&g.a);
    if (g.n < 0) g.n = 0;
    g.d = mgf_dialog(owner, _("Accounts"), 460, 300);
    if (!g.d)
        return;
    MgfWidget *col = mgf_vbox(g.d);
    MgfWidget *what = mgf_label(col, _("Calendars and address books on servers (CalDAV, CardDAV). An account is for Calendar and Contacts together."));
    mgf_label_set_wrap(what, 3);
    g.list = mgf_listbox(col);
    mgf_set_stretch(g.list, 1);
    mgf_on(g.list, MGF_ACTIVATED, on_change, &g);
    MgfWidget *row = mgf_hbox(col);
    mgf_on(mgf_button(row, _("&Add...")), MGF_CLICKED, on_add, &g);
    mgf_on(mgf_button(row, _("&Change...")), MGF_CLICKED, on_change, &g);
    mgf_on(mgf_button(row, _("&Remove")), MGF_CLICKED, on_remove, &g);
    mgf_spacer(row);
    MgfWidget *close = mgf_button(row, _("Close"));
    mgf_button_set_default(close, 1);
    mgf_button_set_cancel(close, 1);
    mgf_on(close, MGF_CLICKED, on_done, &g);
    show_accounts(&g);
    mgf_dialog_run(g.d);
    mgf_close(g.d);
    for (int i = 0; i < g.n; i++) memset(g.a[i].password, 0, sizeof g.a[i].password);
    free(g.a);
    books_load(the_kind);
    sync_start();
}
