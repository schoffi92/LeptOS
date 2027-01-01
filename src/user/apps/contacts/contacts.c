/*
 * contacts - Contacts (docs/pim.md): people's addresses and numbers, in
 * address books here and on CardDAV servers.
 *
 *   contacts               the window
 *   contacts FILE.vcf      the same, and offers to add who is in the file
 *   contacts --test        checks, on a window never shown
 */
#define _GNU_SOURCE
#include <errno.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include "app.h"

const size_t posix_stack_size = 4u << 20;
extern char **environ;

static MgfWidget *win, *search, *which, *list, *name, *details, *status, *write_, *edit_, *delete_;
static struct person *all;              /* everyone, by name */
static int nall, room, *shown, nshown, unsent, filling;

static void say(const char *text) { if (status) mgf_statusbar_message(status, text); }

/* ---- Everyone ----------------------------------------------------------------------- */

static void all_free(void)
{
    for (int i = 0; i < nall; i++) {
        free(all[i].uid);
        free(all[i].name);
        free(all[i].sort);
        free(all[i].org);
        free(all[i].email);
        free(all[i].phone);
    }
    nall = 0;
}

static int by_name(const void *a, const void *b)
{
    const struct person *x = a, *y = b;
    int c = mgf_compare_natural(x->sort, y->sort);
    return c ? c : strcmp(x->uid, y->uid);
}

static void collect(void)
{
    all_free();
    for (int b = 0; b < nbooks; b++)
        for (int i = 0; i < books[b].s->nitems; i++) {
            const PimItem *it = &books[b].s->items[i];
            if (!it->node || (it->flags & PIM_DELETED) || !strcasecmp(pim_value(it->node, "KIND"), "group") || !strcasecmp(pim_value(it->node, "X-ADDRESSBOOKSERVER-KIND"), "group")) continue;
            if (nall == room) {
                struct person *p = realloc(all, (size_t)(room ? room * 2 : 64) * sizeof *p);
                if (!p) return;
                all = p;
                room = room ? room * 2 : 64;
            }
            struct person p = { .uid = strdup(pim_value(it->node, "UID")), .name = card_name(it->node), .org = pim_field(pim_prop(it->node, "ORG"), 0),
                                .email = pim_text_of(it->node, "EMAIL"), .phone = pim_text_of(it->node, "TEL"), .b = &books[b] };
            char *last = pim_field(pim_prop(it->node, "N"), 0), *first = pim_field(pim_prop(it->node, "N"), 1);
            if (asprintf(&p.sort, "%s %s", last && *last ? last : p.name ? p.name : "", last && *last && first ? first : "") < 0) p.sort = NULL;
            free(last);
            free(first);
            if (p.phone && !strncasecmp(p.phone, "tel:", 4)) memmove(p.phone, p.phone + 4, strlen(p.phone + 4) + 1);
            if (!p.uid || !p.name || !p.sort || !p.org || !p.email || !p.phone) {
                free(p.uid); free(p.name); free(p.sort); free(p.org); free(p.email); free(p.phone);
                return;
            }
            all[nall++] = p;
        }
    qsort(all, (size_t)nall, sizeof *all, by_name);
}

/* Everything the card says is searched; each word must be there. */
static int matches(const struct person *p, const char *what)
{
    char word[200];
    PimItem *it = NULL;
    while (*what) {
        what += strspn(what, " ");
        size_t n = strcspn(what, " ");
        if (!n) break;
        snprintf(word, sizeof word, "%.*s", (int)(n < 199 ? n : 199), what);
        what += n;
        if (strcasestr(p->name, word) || strcasestr(p->org, word) || strcasestr(p->email, word) || strcasestr(p->phone, word)) continue;
        if (!it) it = pim_store_find(p->b->s, p->uid);
        int is = 0;
        for (const PimProp *q = it && it->node ? it->node->props : NULL; q && !is; q = q->next) {
            if (!strcmp(q->name, "PHOTO") || !strcmp(q->name, "UID") || !strcmp(q->name, "KEY") || !strcmp(q->name, "LOGO")) continue;
            char *t = pim_text(q);
            is = t && strcasestr(t, word) != NULL;
            free(t);
        }
        if (!is) return 0;
    }
    return 1;
}

/* ---- What is shown -------------------------------------------------------------------------- */

static struct person *current(void)
{
    int i = mgf_list_current(list);
    return i >= 0 && i < nshown ? &all[shown[i]] : NULL;
}

static const char *cell(MgfWidget *l, int row, int col, void *data)
{
    (void)l;
    (void)data;
    if (row >= nshown) return "";
    const struct person *p = &all[shown[row]];
    return col == 0 ? p->name : col == 1 ? p->email : p->phone;
}

static void show_one(void)
{
    char t[6000];
    const struct person *p = current();
    PimItem *it = p ? pim_store_find(p->b->s, p->uid) : NULL;
    mgf_set_text(name, p ? p->name : "");
    if (it && it->node) card_details(it->node, t, sizeof t);
    else snprintf(t, sizeof t, "%s", nall ? "" : _("There is nobody here yet: New makes a contact, File, Import reads a .vcf file, File, Accounts fetches those of a server."));
    mgf_set_text(details, t);
    mgf_set_enabled(write_, p && *p->email);
    mgf_set_enabled(edit_, p != NULL);
    mgf_set_enabled(delete_, p && !p->b->s->readonly);
}

static void show_all(const char *uid)           /* uid: who is to be the current one; NULL: the same as now */
{
    const struct person *was = current();
    char *keep = uid ? strdup(uid) : was ? strdup(was->uid) : NULL, t[200];
    int only = mgf_combo_current(which) - 1, at = -1;
    int *p = realloc(shown, (size_t)(nall + 1) * sizeof *p);
    if (!p) {
        free(keep);
        return;
    }
    shown = p;
    nshown = 0;
    for (int i = 0; i < nall; i++) {
        if (only >= 0 && only < nbooks && all[i].b != &books[only]) continue;
        if (!matches(&all[i], mgf_text(search))) continue;
        if (keep && !strcmp(all[i].uid, keep)) at = nshown;
        shown[nshown++] = i;
    }
    free(keep);
    filling = 1;
    mgf_list_set_virtual(list, nshown, cell, NULL);
    if (nshown) mgf_list_set_current(list, at < 0 ? 0 : at);
    filling = 0;
    mgf_update(list);
    show_one();
    snprintf(t, sizeof t, ngettext("%d contact", "%d contacts", (unsigned)nshown), nshown);
    say(t);
}

static void look_again(const char *uid)
{
    const struct person *was = uid ? NULL : current();
    char *keep = uid ? strdup(uid) : was ? strdup(was->uid) : NULL;
    nshown = 0;                         /* (they point into what goes) */
    collect();
    show_all(keep ? keep : "");
    free(keep);
}

static void show_books(void)
{
    int at = mgf_combo_current(which);
    filling = 1;
    mgf_combo_clear(which);
    mgf_combo_add(which, _("All"));
    for (int i = 0; i < nbooks; i++) mgf_combo_add(which, books[i].s->name);
    mgf_combo_set_current(which, at < 0 || at > nbooks ? 0 : at);
    filling = 0;
}

/* ---- What one can do ----------------------------------------------------------------------------- */

static void changed(const char *uid)
{
    look_again(uid);
    unsent = 3;
}

static struct book *here(void)          /* where a new one goes */
{
    int i = mgf_combo_current(which) - 1;
    return i >= 0 && i < nbooks && !books[i].s->readonly ? &books[i] : book_to_write();
}

static void do_new(void)
{
    char uid[100];
    struct book *b = here();
    if (!b) mgf_message(win, "info", "ok", _("There is no address book that can be written. File, New Address Book makes one."));
    else if (contact_dialog(win, b, NULL, NULL, uid)) {
        mgf_set_text(search, "");
        changed(uid);
    }
}

static void do_edit(void)
{
    char uid[100];
    const struct person *p = current();
    if (!p)
        return;
    if (p->b->s->readonly) {
        mgf_message(win, "info", "ok", _("This address book can only be read."));
        return;
    }
    char *id = strdup(p->uid);
    if (id && contact_dialog(win, p->b, id, NULL, uid)) changed(uid);
    free(id);
}

static void do_delete(void)
{
    char q[500];
    const struct person *p = current();
    if (!p || p->b->s->readonly)
        return;
    snprintf(q, sizeof q, _("Delete %.300s?"), p->name);
    if (!sure(win, q) || !(p = current()))
        return;
    int i = mgf_list_current(list);
    char *next = i + 1 < nshown ? strdup(all[shown[i + 1]].uid) : i > 0 ? strdup(all[shown[i - 1]].uid) : NULL;
    if (pim_store_delete(p->b->s, p->uid) != 0) mgf_message(win, "error", "ok", _("It could not be deleted."));
    changed(next ? next : "");
    free(next);
}

static void do_write(void)
{
    const struct person *p = current();
    char to[600];
    size_t k = 0;
    pid_t pid;
    if (!p || !*p->email)
        return;
    k = (size_t)snprintf(to, sizeof to, "mailto:");
    for (const char *s = p->email; *s && k < sizeof to - 4; s++) {
        if (strchr("%?&# <>\"", *s) || (unsigned char)*s < 33) k += (size_t)snprintf(to + k, sizeof to - k, "%%%02X", (unsigned char)*s);
        else to[k++] = *s;
    }
    to[k] = 0;
    char *argv[] = { "applaunch", "mail", to, NULL };
    if (posix_spawn(&pid, "/bin/applaunch", NULL, NULL, argv, environ) != 0) mgf_message(win, "error", "ok", _("Mail cannot be started."));
}

static void do_find(void) { mgf_set_focus(search); }
static void do_quit(void) { mgf_quit(0); }
static void do_new_book(void)
{
    if (book_dialog(win, NULL)) {
        show_books();
        look_again(NULL);
    }
}
static void do_change_book(void)
{
    int i = mgf_combo_current(which) - 1;
    if (i < 0 && nbooks == 1) i = 0;
    if (i < 0 || i >= nbooks) mgf_message(win, "info", "ok", _("Choose the address book first, at the top."));
    else if (book_dialog(win, &books[i])) {
        show_books();
        look_again(NULL);
    }
}

static void do_sync(void)
{
    PimAccount *a;
    int n = pim_accounts(&a);
    free(a);
    unsent = 0;
    if (n <= 0) say(_("There is no account yet: File, Accounts."));
    else if (sync_start()) say(_("Synchronising..."));
}

static void do_accounts(void)
{
    nshown = 0;
    all_free();                         /* (the books become others) */
    mgf_list_set_virtual(list, 0, cell, NULL);
    accounts_dialog(win);
    show_books();
    look_again(NULL);
}

static int open_vcf(const char *path)
{
    const char *base = strrchr(path, '/') ? strrchr(path, '/') + 1 : path;
    char m[700], names[500] = "", uid[100] = "";
    FILE *f = fopen(path, "rb");
    PimNode *file = NULL;
    if (f) {
        fseek(f, 0, SEEK_END);
        long n = ftell(f);
        rewind(f);
        char *s = n >= 0 && n < (64L << 20) ? malloc((size_t)n + 1) : NULL;
        size_t k = s ? fread(s, 1, (size_t)n, f) : 0;
        if (s && !ferror(f)) file = pim_parse(s, k);
        free(s);
        fclose(f);
    }
    int n = 0;
    for (const PimNode *c = pim_child(file, "VCARD"); c; c = pim_next(c, "VCARD")) {
        char *t = card_name(c);
        size_t k = strlen(names);
        if (n < 4) snprintf(names + k, sizeof names - k, "%s%.100s", n ? "\n" : "", t ? t : "");
        else if (n == 4) snprintf(names + k, sizeof names - k, "\n...");
        if (!n) snprintf(uid, sizeof uid, "%s", pim_value(c, "UID"));
        free(t);
        n++;
    }
    struct book *b = here();
    if (!n) snprintf(m, sizeof m, _("%.300s has no contacts in it, or could not be read."), base);
    else if (!b) snprintf(m, sizeof m, "%s", _("There is no address book that can be written. File, New Address Book makes one."));
    if (!n || !b) mgf_message(win, "warning", "ok", m);
    else {
        snprintf(m, sizeof m, ngettext("Add %d contact to \"%s\"?\n\n%s", "Add %d contacts to \"%s\"?\n\n%s", (unsigned)n), n, b->s->name, names);
        if (sure(win, m)) {
            n = pim_import(b->s, file);
            if (n < 0) mgf_message(win, "error", "ok", _("They could not be saved."));
            changed(uid);
        } else n = 0;
    }
    pim_free(file);
    return n;
}

static void do_import(void)
{
    char path[512];
    if (mgf_open_file(win, ".vcf;.vcard", NULL, path, sizeof path) == 0) open_vcf(path);
}

static void export_to(char *s, size_t n, const char *title_)
{
    char offer[700], path[512];
    const char *home = getenv("HOME");
    snprintf(offer, sizeof offer, "%s/%.200s.vcf", home ? home : "", title_);
    for (char *p = offer + (home ? strlen(home) + 1 : 1); *p; p++)
        if (*p == '/') *p = '-';
    if (s && mgf_save_file(win, ".vcf", offer, path, sizeof path) == 0) {
        FILE *f = fopen(path, "wb");
        int bad = !f || fwrite(s, 1, n, f) != n;
        if (f && fclose(f) != 0) bad = 1;
        if (bad) mgf_message(win, "error", "ok", _("The file could not be written."));
        else say(_("Exported."));
    }
    free(s);
}

static void do_export_one(void)
{
    const struct person *p = current();
    PimItem *it = p ? pim_store_find(p->b->s, p->uid) : NULL;
    size_t n = 0;
    if (it && it->node) {
        char *s = pim_write(it->node, &n);
        export_to(s, n, p->name);
    }
}
static void do_export(void)
{
    int i = mgf_combo_current(which) - 1;
    size_t n = 0;
    if (i < 0) i = 0;
    if (i < nbooks) {
        char *s = pim_export(books[i].s, &n);
        export_to(s, n, books[i].s->name);
    }
}

/* ---- The window -------------------------------------------------------------------------------------- */

static void run_item(MgfMenuItem *item, void *data) { (void)item; ((void (*)(void))data)(); }
static void run_button(MgfWidget *w, void *data) { (void)w; ((void (*)(void))data)(); }
static void on_row(MgfWidget *w, void *data) { (void)w; (void)data; if (!filling) show_one(); }
static void on_search(MgfWidget *w, void *data) { (void)w; (void)data; if (!filling) show_all(NULL); }

static void on_second(void *unused)
{
    char why[400];
    (void)unused;
    if (books_reload()) look_again(NULL);
    switch (sync_look(why, sizeof why)) {
    case SYNC_DONE: say(_("Synchronised.")); break;
    case SYNC_BAD: say(why); break;
    }
    if (unsent && --unsent == 0) sync_start();
}

static void on_context(MgfWidget *w, void *data)
{
    static MgfMenu *menu;
    int x, y;
    const struct person *p = current();
    (void)data;
    mgf_context_pos(w, &x, &y);
    if (menu) mgf_menu_free(menu);
    menu = mgf_menu_new();
    mgf_menu_item_set_enabled(mgf_menu_add(menu, _("&Edit..."), NULL, run_item, (void *)do_edit), p != NULL);
    mgf_menu_item_set_enabled(mgf_menu_add(menu, _("&Write a Message"), NULL, run_item, (void *)do_write), p && *p->email);
    mgf_menu_item_set_enabled(mgf_menu_add(menu, _("E&xport..."), NULL, run_item, (void *)do_export_one), p != NULL);
    mgf_menu_add_separator(menu);
    mgf_menu_item_set_enabled(mgf_menu_add(menu, _("&Delete..."), NULL, run_item, (void *)do_delete), p && !p->b->s->readonly);
    mgf_menu_popup(menu, w, x, y);
}

static void build(void)
{
    MgfWidget *bar = mgf_menubar(win), *tb;
    MgfMenu *m = mgf_menu_new();
    mgf_menu_add(m, _("New &Address Book..."), NULL, run_item, (void *)do_new_book);
    mgf_menu_add(m, _("&Change the Address Book..."), NULL, run_item, (void *)do_change_book);
    mgf_menu_add_separator(m);
    mgf_menu_add(m, _("&Import..."), NULL, run_item, (void *)do_import);
    mgf_menu_add(m, _("&Export the Address Book..."), NULL, run_item, (void *)do_export);
    mgf_menu_add_separator(m);
    mgf_menu_add(m, _("Acc&ounts..."), NULL, run_item, (void *)do_accounts);
    mgf_menu_add(m, _("&Synchronise"), "F5", run_item, (void *)do_sync);
    mgf_menu_add_separator(m);
    mgf_menu_add(m, _("&Quit"), "Ctrl+Q", run_item, (void *)do_quit);
    mgf_menubar_add(bar, _("&File"), m);
    m = mgf_menu_new();
    mgf_menu_add(m, _("&New..."), "Ctrl+N", run_item, (void *)do_new);
    mgf_menu_add(m, _("&Edit..."), "Ctrl+E", run_item, (void *)do_edit);
    mgf_menu_add(m, _("&Delete..."), NULL, run_item, (void *)do_delete);
    mgf_menu_add_separator(m);
    mgf_menu_add(m, _("&Write a Message"), "Ctrl+M", run_item, (void *)do_write);
    mgf_menu_add(m, _("E&xport..."), NULL, run_item, (void *)do_export_one);
    mgf_menu_add_separator(m);
    mgf_menu_add(m, _("&Find"), "Ctrl+F", run_item, (void *)do_find);
    mgf_menubar_add(bar, _("&Contact"), m);
    tb = mgf_toolbar(win);
    mgf_on(mgf_toolbar_add(tb, _("New"), NULL, 0, 0), MGF_CLICKED, run_button, (void *)do_new);
    mgf_on(edit_ = mgf_toolbar_add(tb, _("Edit"), NULL, 0, 0), MGF_CLICKED, run_button, (void *)do_edit);
    mgf_on(delete_ = mgf_toolbar_add(tb, _("Delete"), NULL, 0, 0), MGF_CLICKED, run_button, (void *)do_delete);
    mgf_toolbar_add_separator(tb);
    mgf_on(write_ = mgf_toolbar_add(tb, _("Write a Message"), NULL, 0, 0), MGF_CLICKED, run_button, (void *)do_write);
    mgf_toolbar_add_separator(tb);
    mgf_on(mgf_toolbar_add(tb, _("Synchronise"), NULL, 0, 0), MGF_CLICKED, run_button, (void *)do_sync);
    status = mgf_statusbar(win);
    MgfWidget *halves = mgf_splitter(win, 0), *left = mgf_vbox(halves), *right = mgf_vbox(halves), *top = mgf_hbox(left);
    search = mgf_lineedit(top, "");
    mgf_lineedit_set_placeholder(search, _("Search"));
    mgf_set_stretch(search, 1);
    mgf_on(search, MGF_CHANGED, on_search, NULL);
    which = mgf_combobox(top);
    mgf_set_size_hint(which, 150, -1);
    mgf_on(which, MGF_CHANGED, on_search, NULL);
    list = mgf_listview(left);
    mgf_set_stretch(list, 1);
    mgf_list_add_column(list, _("Name"), 170);
    mgf_list_add_column(list, _("E-mail"), -1);
    mgf_list_add_column(list, _("Phone"), 130);
    mgf_on(list, MGF_CHANGED, on_row, NULL);
    mgf_on(list, MGF_ACTIVATED, run_button, (void *)do_edit);
    mgf_on(list, MGF_CONTEXT, on_context, NULL);
    name = mgf_label(right, "");
    mgf_label_set_wrap(name, 1);        /* (its & are no shortcuts) */
    details = mgf_textedit(right, "");
    mgf_textedit_set_readonly(details, 1);
    mgf_textedit_set_wrap(details, 1);
    mgf_set_stretch(details, 1);
    mgf_splitter_set_pos(halves, 520);
    mgf_shortcut(win, "Del", run_button, (void *)do_delete);
}

#include "test.h"

static char *later_file;
static void open_later(void *unused) { (void)unused; open_vcf(later_file); }

int main(int argc, char **argv)
{
    bindtextdomain("contacts", "/apps/contacts/locale");
    textdomain("contacts");
    umask(077);
    mgf_init(argc, argv);
    if (argc > 1 && !strcmp(argv[1], "--test")) return test();
    win = mgf_window(_("Contacts"), 900, 560, MGF_RESIZABLE);
    if (!win) {
        fprintf(stderr, "contacts: cannot open a window\n");
        return 1;
    }
    books_load(PIM_CONTACTS);
    build();
    show_books();
    look_again(NULL);
    mgf_set_focus(search);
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
    return code;
}
