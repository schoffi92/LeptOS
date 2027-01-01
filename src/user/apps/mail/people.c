/*
 * people.c - Mail and the contacts (libpim; docs/pim.md): the addresses
 * offered while one is typed, and the writer of a message put among them.
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "app.h"
#include "pim.h"

struct one { char name[128], address[256]; };
static struct one *people;
static int npeople;
static time_t loaded;

static void people_load(void)
{
    char **dirs;
    int n = pim_store_dirs(PIM_CONTACTS, &dirs), room = 0;
    free(people);
    people = NULL;
    npeople = 0;
    for (int i = 0; i < n; i++) {
        PimStore *s = pim_store_open(dirs[i], PIM_CONTACTS, 0);
        for (int k = 0; s && k < s->nitems; k++) {
            if (!s->items[k].node || (s->items[k].flags & PIM_DELETED)) continue;
            char *name = pim_text_of(s->items[k].node, "FN");
            for (const PimProp *p = pim_prop(s->items[k].node, "EMAIL"); p; p = pim_prop_next(p)) {
                char *a = pim_text(p);
                if (npeople == room) {
                    struct one *q = realloc(people, (size_t)(room += 200) * sizeof *q);
                    if (q) people = q;
                    else room = npeople;
                }
                if (a && mail_address_ok(a) && npeople < room) {
                    snprintf(people[npeople].name, sizeof people->name, "%s", name ? name : "");
                    snprintf(people[npeople++].address, sizeof people->address, "%s", a);
                }
                free(a);
            }
            free(name);
        }
        pim_store_close(s);
    }
    free(dirs);
    loaded = time(NULL);
}

static int begins(const char *s, const char *what, size_t n)    /* one of its words */
{
    for (const char *p = s; *p; p++)
        if ((p == s || strchr(" -.@_\"'(", p[-1])) && !strncasecmp(p, what, n)) return 1;
    return 0;
}

int people_find(const char *typed, char (*out)[MAIL_LINE], int most)
{
    size_t n = strlen(typed);
    int k = 0;
    if (!n) return 0;
    if (time(NULL) - loaded > 20) people_load();
    for (int i = 0; i < npeople && k < most; i++) {
        if (!begins(people[i].name, typed, n) && !begins(people[i].address, typed, n)) continue;
        MailAddress a;
        snprintf(a.name, sizeof a.name, "%s", people[i].name);
        snprintf(a.address, sizeof a.address, "%s", people[i].address);
        mail_address_text(&a, out[k++], MAIL_LINE);
    }
    return k;
}

int people_add(const char *from)
{
    MailAddress a;
    char **dirs, *dir = NULL;
    if (mail_address(from, 0, &a) != 0 || !mail_address_ok(a.address))
        return -1;
    people_load();
    for (int i = 0; i < npeople; i++)
        if (!strcasecmp(people[i].address, a.address)) return 0;
    PimStore *s = NULL;
    int n = pim_store_dirs(PIM_CONTACTS, &dirs), ok = 0;
    for (int i = 0; i < n && !s; i++) {
        s = pim_store_open(dirs[i], PIM_CONTACTS, 0);
        if (s && s->readonly) {
            pim_store_close(s);
            s = NULL;
        }
    }
    free(dirs);
    if (!s && (dir = pim_new_store_dir(PIM_CONTACTS)) && (s = pim_store_open(dir, PIM_CONTACTS, 1))) {
        snprintf(s->name, sizeof s->name, "%s", _("Contacts"));
        pim_store_save(s);
    }
    free(dir);
    PimNode *c = s ? pim_new(NULL, "VCARD") : NULL;
    if (c) {
        /* "Ann Lee", "Lee, Ann": the last name first in the card. */
        char first[128], last[128] = "", t[600], *e1, *e2, *p;
        snprintf(first, sizeof first, "%s", a.name);
        if ((p = strchr(first, ','))) {
            *p = 0;
            strcpy(last, first);
            for (p++; *p == ' '; p++) ;
            memmove(first, p, strlen(p) + 1);
        } else if ((p = strrchr(first, ' '))) {
            *p = 0;
            strcpy(last, p + 1);
        }
        e1 = pim_escape(last);
        e2 = pim_escape(first);
        snprintf(t, sizeof t, "%s;%s;;;", e1 ? e1 : "", e2 ? e2 : "");
        free(e1);
        free(e2);
        pim_set(c, "VERSION", "3.0");
        pim_set(c, "N", t);
        pim_set_text(c, "FN", *a.name ? a.name : a.address);
        pim_set_text(c, "EMAIL", a.address);
        pim_touch(c);
        ok = pim_store_put(s, pim_value(c, "UID"), c) == 0;
    }
    pim_free(c);
    pim_store_close(s);
    loaded = 0;
    return ok ? 1 : -1;
}

/* ---- The list under the field ------------------------------------------------------------------ */

#define MOST 6
struct offer { MgfWidget *list, *edit; int busy, timer; };

static void hide(struct offer *o) { mgf_set_visible(o->list, 0); }

/* What is typed now: after the last comma that is in no quotes. */
static size_t token(const char *s)
{
    size_t at = 0;
    int q = 0;
    for (size_t i = 0; s[i]; i++) {
        if (s[i] == '"') q = !q;
        else if (!q && (s[i] == ',' || s[i] == ';')) at = i + 1;
    }
    while (s[at] == ' ') at++;
    return at;
}

static void take(struct offer *o)
{
    int i = mgf_list_current(o->list);
    if (!o->edit || i < 0)
        return;
    const char *was = mgf_text(o->edit);
    size_t at = token(was);
    char *t = NULL;
    if (asprintf(&t, "%.*s%s, ", (int)at, was, mgf_list_cell(o->list, i, 0)) < 0) return;
    o->busy = 1;
    mgf_set_text(o->edit, t);
    o->busy = 0;
    free(t);
    hide(o);
    mgf_emit(o->edit, MGF_CHANGED);
    mgf_set_focus(o->edit);
}

static void on_typed(MgfWidget *w, void *data)
{
    struct offer *o = data;
    static char found[MOST][MAIL_LINE];
    if (o->busy)
        return;
    const char *s = mgf_text(w);
    int n = mgf_focus(mgf_window_of(w)) == w ? people_find(s + token(s), found, MOST) : 0;
    o->edit = w;
    if (!n) {
        hide(o);
        return;
    }
    o->busy = 1;
    mgf_list_clear(o->list);
    for (int i = 0; i < n; i++) mgf_list_add(o->list, found[i]);
    mgf_list_set_current(o->list, 0);
    o->busy = 0;
    MgfRect r = mgf_window_rect(w);
    mgf_set_geometry(o->list, r.x, r.y + r.h, r.w, n * (mgf_text_height() + 4) + 6);
    mgf_set_visible(o->list, 1);
}

static void on_picked(MgfWidget *w, void *data)         /* with the pointer */
{
    struct offer *o = data;
    (void)w;
    if (!o->busy) take(o);
}
static void on_enter(MgfWidget *w, void *data)
{
    struct offer *o = data;
    (void)w;
    if (mgf_visible(o->list)) take(o);
}
static void move(struct offer *o, int by)
{
    int to = mgf_list_current(o->list) + by;
    if (!mgf_visible(o->list) || to < 0 || to >= mgf_list_count(o->list))
        return;
    o->busy = 1;
    mgf_list_set_current(o->list, to);
    o->busy = 0;
}
static void on_down(MgfWidget *w, void *data) { (void)w; move(data, 1); }
static void on_up(MgfWidget *w, void *data) { (void)w; move(data, -1); }
static void on_esc(MgfWidget *w, void *data) { (void)w; hide(data); }

static void left(void *data)            /* the focus went: to the list itself? */
{
    struct offer *o = data;
    o->timer = 0;
    MgfWidget *f = mgf_focus(mgf_window_of(o->list));
    if (f != o->list && f != o->edit) hide(o);
}
static void on_left(MgfWidget *w, void *data)
{
    struct offer *o = data;
    (void)w;
    if (!o->timer) o->timer = mgf_timer(1, 0, left, o);
}
static void on_gone(MgfWidget *w, void *data)
{
    struct offer *o = data;
    (void)w;
    if (o->timer) mgf_timer_stop(o->timer);
    free(o);
}

MgfWidget *people_offer(MgfWidget *window, MgfWidget *const *edits, int n)
{
    struct offer *o = calloc(1, sizeof *o);
    if (!o)
        return NULL;
    o->list = mgf_listbox(window);      /* the last one made: above the others */
    hide(o);
    mgf_on(o->list, MGF_CHANGED, on_picked, o);
    mgf_on(o->list, MGF_DESTROYED, on_gone, o);
    for (int i = 0; i < n; i++) {
        mgf_on(edits[i], MGF_CHANGED, on_typed, o);
        mgf_on(edits[i], MGF_ACTIVATED, on_enter, o);
        mgf_on(edits[i], MGF_FOCUS_OUT, on_left, o);
    }
    mgf_shortcut(window, "Down", on_down, o);
    mgf_shortcut(window, "Up", on_up, o);
    mgf_shortcut(window, "Esc", on_esc, o);
    return o->list;
}
