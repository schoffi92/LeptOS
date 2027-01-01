/* edit.c - see app.h: a contact's dialog, and the card it makes. */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "app.h"

/* ---- Reading a card -------------------------------------------------------------------- */

char *card_name(const PimNode *card)
{
    char *s = pim_text_of(card, "FN"), *a, *b;
    if (s && *s) return s;
    free(s);
    a = pim_field(pim_prop(card, "N"), 1);
    b = pim_field(pim_prop(card, "N"), 0);
    s = NULL;
    if (asprintf(&s, "%s%s%s", a ? a : "", a && *a && b && *b ? " " : "", b ? b : "") < 0) s = NULL;
    free(a);
    free(b);
    if (s && *s) return s;
    free(s);
    if ((s = pim_field(pim_prop(card, "ORG"), 0)) && *s) return s;
    free(s);
    if ((s = pim_text_of(card, "EMAIL")) && *s) return s;
    free(s);
    return pim_text_of(card, "TEL");
}

static const char *const mail_types[] = { "HOME", "WORK", "" };
static const char *const mail_names[] = { N_("Home"), N_("Work"), N_("Other") };
static const char *const phone_types[] = { "CELL", "HOME", "WORK", "FAX", "" };
static const char *const phone_names[] = { N_("Mobile"), N_("Home"), N_("Work"), N_("Fax"), N_("Other") };
#define OF_MAIL 3
#define OF_PHONE 5

static int type_of(const PimProp *p, int phone)
{
    if (!phone) return pim_has_type(p, "HOME") ? 0 : pim_has_type(p, "WORK") ? 1 : 2;
    return pim_has_type(p, "CELL") ? 0 : pim_has_type(p, "FAX") ? 3 : pim_has_type(p, "HOME") ? 1 : pim_has_type(p, "WORK") ? 2 : 4;
}

static void take_field(const PimProp *p, int i, char *out, size_t n)
{
    char *s = pim_field(p, i);
    snprintf(out, n, "%s", s ? s : "");
    free(s);
}

static void birthday_text(const char *v, char *out, size_t n)   /* 1985-04-12, 19850412, --0412 */
{
    int y = 0, m, d;
    char g = 0;
    *out = 0;
    if (sscanf(v, "%4d-%2d-%2d", &y, &m, &d) == 3 || sscanf(v, "%4d%2d%2d", &y, &m, &d) == 3) short_day(pim_day(y, m, d), out, n);
    else if (sscanf(v, "--%2d%c%2d", &m, &g, &d) == 3 && g == '-') snprintf(out, n, "--%02d-%02d", m, d);
    else if (sscanf(v, "--%2d%2d", &m, &d) == 2) snprintf(out, n, "--%02d-%02d", m, d);
}

static int entries_from(PimNode *card, const char *name, int phone, struct entry *e)
{
    int n = 0;
    for (PimProp *p = pim_prop(card, name); p && n < ROWS; p = pim_prop_next(p), n++) {
        char *t = pim_text(p);
        e[n] = (struct entry){ .was = p, .type = type_of(p, phone) };
        const char *s = t ? t : "";
        if (phone && !strncasecmp(s, "tel:", 4)) s += 4;
        snprintf(e[n].value, sizeof e[n].value, "%s", s);
        free(t);
    }
    return n;
}

void fields_from(PimNode *card, struct fields *f)
{
    memset(f, 0, sizeof *f);
    take_field(pim_prop(card, "N"), 1, f->first, sizeof f->first);
    take_field(pim_prop(card, "N"), 0, f->last, sizeof f->last);
    take_field(pim_prop(card, "ORG"), 0, f->org, sizeof f->org);
    take_field(pim_prop(card, "TITLE"), 0, f->role, sizeof f->role);
    take_field(pim_prop(card, "URL"), 0, f->web, sizeof f->web);
    if (pim_prop(card, "URL")) {                /* (its ; are no separators) */
        char *s = pim_text_of(card, "URL");
        snprintf(f->web, sizeof f->web, "%s", s ? s : "");
        free(s);
    }
    if (!pim_prop(card, "N")) {                 /* the name alone: the last word is the last name */
        char *s = pim_text_of(card, "FN"), *at = s ? strrchr(s, ' ') : NULL;
        if (at) *at++ = 0;
        snprintf(f->first, sizeof f->first, "%s", s ? s : "");
        snprintf(f->last, sizeof f->last, "%s", at ? at : "");
        free(s);
    }
    f->nemail = entries_from(card, "EMAIL", 0, f->email);
    f->nphone = entries_from(card, "TEL", 1, f->phone);
    f->addr = pim_prop(card, "ADR");
    take_field(f->addr, 2, f->street, sizeof f->street);
    take_field(f->addr, 3, f->city, sizeof f->city);
    take_field(f->addr, 4, f->region, sizeof f->region);
    take_field(f->addr, 5, f->zip, sizeof f->zip);
    take_field(f->addr, 6, f->country, sizeof f->country);
    birthday_text(pim_value(card, "BDAY"), f->birthday, sizeof f->birthday);
}

/* ---- Writing it ------------------------------------------------------------------------------ */

/* A line whose value is fields between ; : those given replace the old ones,
   what else it has stays. */
static void put_fields(PimNode *card, PimProp *p, const char *name, const char *const *with, int n)
{
    char *all[16] = { 0 }, *v = NULL, *next;
    int most = n;
    for (int i = 0; i < 16; i++) {
        char *s = i < n && with[i] ? strdup(with[i]) : pim_field(p, i);
        all[i] = s ? pim_escape(s) : NULL;
        if (s && *s && i >= most) most = i + 1;
        free(s);
    }
    int any = 0;
    for (int i = 0; i < most; i++) {
        any |= all[i] && *all[i];
        if (asprintf(&next, "%s%s%s", v ? v : "", i ? ";" : "", all[i] ? all[i] : "") < 0) next = NULL;
        free(v);
        v = next;
    }
    for (int i = 0; i < 16; i++) free(all[i]);
    if (v && any) {
        if (p) {
            free(p->value);
            p->value = v;
            v = NULL;
        } else pim_add(card, name, v);
    } else if (p) pim_remove(card, p);
    free(v);
}

static void set_type(PimProp *p, const char *type, const char *const *known, int n)
{
    char out[300];
    size_t k = (size_t)snprintf(out, sizeof out, "%s", type);
    for (int i = 0; p && i < p->nparams; i++) {
        if (strcmp(p->params[i * 2], "TYPE")) continue;
        for (const char *s = p->params[i * 2 + 1]; *s; ) {
            size_t m = strcspn(s, ",");
            int is = 0;
            for (int q = 0; q < n; q++) is |= strlen(known[q]) == m && !strncasecmp(known[q], s, m);
            if (!is && m && k + m + 2 < sizeof out) k += (size_t)snprintf(out + k, sizeof out - k, "%s%.*s", k ? "," : "", (int)m, s);
            s += m + (s[m] == ',');
        }
    }
    pim_set_param(p, "TYPE", k ? out : NULL);
}

static void entries_to(PimNode *card, const char *name, int phone, const struct entry *e, int n)
{
    const char *const *types = phone ? phone_types : mail_types;
    for (int i = 0; i < n; i++) {
        PimProp *p = e[i].was;
        if (!*e[i].value) {
            if (!p) continue;
            char *group = p->group && *p->group ? strdup(p->group) : NULL;
            pim_remove(card, p);
            for (PimProp *q = card->props, *next; q && group; q = next) {       /* its label goes with it */
                next = q->next;
                if (q->group && !strcmp(q->group, group) && !strncmp(q->name, "X-AB", 4)) pim_remove(card, q);
            }
            free(group);
            continue;
        }
        if (!p) p = pim_add_text(card, name, e[i].value);
        else {
            char *t = pim_text(p), *v;
            const char *s = t ? t : "";
            if (phone && !strncasecmp(s, "tel:", 4)) s += 4;
            if (strcmp(s, e[i].value) && (v = pim_escape(e[i].value))) {
                free(p->value);
                p->value = v;
                pim_set_param(p, "VALUE", NULL);        /* (it was a tel: address) */
            }
            free(t);
        }
        if (p && (!e[i].was || type_of(p, phone) != e[i].type)) set_type(p, types[e[i].type], types, phone ? OF_PHONE : OF_MAIL);
    }
}

void fields_to(PimNode *card, const struct fields *f)
{
    struct fields was;
    fields_from(card, &was);
    int renamed = strcmp(was.first, f->first) || strcmp(was.last, f->last);
    if (renamed || !pim_prop(card, "N")) put_fields(card, pim_prop(card, "N"), "N", (const char *const[]){ f->last, f->first }, 2);
    if (strcmp(was.org, f->org)) put_fields(card, pim_prop(card, "ORG"), "ORG", (const char *const[]){ f->org }, 1);
    if (strcmp(was.role, f->role)) pim_set_text(card, "TITLE", f->role);
    if (strcmp(was.web, f->web)) pim_set_text(card, "URL", f->web);
    if (strcmp(was.birthday, f->birthday)) {
        int64_t d;
        int m, day, y;
        char t[20] = "";
        if (sscanf(f->birthday, "--%2d-%2d", &m, &day) == 2) snprintf(t, sizeof t, "--%02d-%02d", m % 100, day % 100);
        else if (parse_day(f->birthday, &d) == 0) {
            pim_date(d, &y, &m, &day);
            snprintf(t, sizeof t, "%04d-%02d-%02d", y % 10000, m % 100, day % 100);
        }
        pim_set(card, "BDAY", *t ? t : NULL);
    }
    entries_to(card, "EMAIL", 0, f->email, f->nemail);
    entries_to(card, "TEL", 1, f->phone, f->nphone);
    if (strcmp(was.street, f->street) || strcmp(was.city, f->city) || strcmp(was.region, f->region) || strcmp(was.zip, f->zip) || strcmp(was.country, f->country))
        put_fields(card, pim_prop(card, "ADR"), "ADR", (const char *const[]){ NULL, NULL, f->street, f->city, f->region, f->zip, f->country }, 7);
    if (f->notes) {
        char *n = pim_text_of(card, "NOTE");
        if (!n || strcmp(n, f->notes)) pim_set_text(card, "NOTE", f->notes);
        free(n);
    }
    char *fn = pim_text_of(card, "FN");
    if (renamed || !fn || !*fn) {
        /* Hungarian says the family name first. */
        int turned = !strncmp(intl_language(), "hu", 2);
        const char *a = turned ? f->last : f->first, *b = turned ? f->first : f->last;
        char t[400];
        snprintf(t, sizeof t, "%s%s%s", a, *a && *b ? " " : "", b);
        if (!*t) snprintf(t, sizeof t, "%s", *f->org ? f->org : f->email[0].value);
        if (!*t) snprintf(t, sizeof t, "%s", f->phone[0].value);
        pim_set_text(card, "FN", t);
    }
    free(fn);
}

/* ---- As text ------------------------------------------------------------------------------------- */

static void line(char *out, size_t n, const char *name, const char *text)       /* names in a column 17 digits wide */
{
    size_t k = strlen(out);
    int one = mgf_text_width(" "), gap = one > 0 ? (17 * mgf_text_width("0") - mgf_text_width(name)) / one : 1;
    if (text && *text && k < n) snprintf(out + k, n - k, "%s:%*s%s\n", name, gap > 1 ? gap : 1, "", text);
}

void card_details(const PimNode *card, char *out, size_t n)
{
    char t[1000];
    *out = 0;
    char org[400] = "", *role = pim_text_of(card, "TITLE"), *web = pim_text_of(card, "URL"), *note = pim_text_of(card, "NOTE"), *nick = pim_text_of(card, "NICKNAME");
    for (int i = 0; i < 5; i++) {               /* the company, its departments */
        char *s = pim_field(pim_prop(card, "ORG"), i);
        size_t k = strlen(org);
        if (s && *s) snprintf(org + k, sizeof org - k, "%s%s", k ? ", " : "", s);
        free(s);
    }
    line(out, n, _("Company"), org);
    line(out, n, _("Position"), role);
    line(out, n, _("Nickname"), nick);
    for (int phone = 0; phone < 2; phone++)
        for (const PimProp *p = pim_prop(card, phone ? "TEL" : "EMAIL"); p; p = pim_prop_next(p)) {
            char *v = pim_text(p);
            int k = type_of(p, phone);
            snprintf(t, sizeof t, phone ? _("Phone, %s") : _("E-mail, %s"), _((phone ? phone_names : mail_names)[k]));
            line(out, n, t, v && phone && !strncasecmp(v, "tel:", 4) ? v + 4 : v);
            free(v);
        }
    for (const PimProp *p = pim_prop(card, "ADR"); p; p = pim_prop_next(p)) {
        static const int order[] = { 2, 1, 0, 5, 3, 4, 6 };     /* street, more, box, zip, city, region, country */
        size_t k = 0;
        *t = 0;
        for (int i = 0; i < 7; i++) {
            char *s = pim_field(p, order[i]);
            for (char *c = s; c && *c; c++)
                if (*c == '\n') *c = ' ';
            if (s && *s && k < sizeof t) k += (size_t)snprintf(t + k, sizeof t - k, "%s%s", k ? i == 4 ? " " : ", " : "", s);
            free(s);
        }
        line(out, n, pim_has_type(p, "WORK") ? _("Address, work") : _("Address"), t);
    }
    birthday_text(pim_value(card, "BDAY"), t, sizeof t);
    line(out, n, _("Birthday"), t);
    line(out, n, _("Web"), web);
    size_t k = strlen(out);
    if (note && *note) snprintf(out + k, n - k, "%s%s\n", k ? "\n" : "", note);
    free(role);
    free(web);
    free(note);
    free(nick);
}

/* ---- The dialog ------------------------------------------------------------------------------------------ */

PimNode *contact_copy(struct book *b, const char *uid)
{
    PimItem *it = pim_store_find(b->s, uid);
    return it && it->node ? pim_copy(it->node) : NULL;
}

struct box {
    MgfWidget *d, *first, *last, *org, *role, *web, *birthday, *street, *city, *zip, *region, *country, *notes, *book;
    MgfWidget *mail[ROWS], *mail_type[ROWS], *phone[ROWS], *phone_type[ROWS];
    int nmail, nphone;
};

static void on_ok(MgfWidget *w, void *data)
{
    struct box *g = data;
    const char *b = mgf_text(g->birthday);
    int64_t d;
    int any = *mgf_text(g->first) || *mgf_text(g->last) || *mgf_text(g->org), m, day;
    (void)w;
    for (int i = 0; i < g->nmail; i++) any |= *mgf_text(g->mail[i]) != 0;
    for (int i = 0; i < g->nphone; i++) any |= *mgf_text(g->phone[i]) != 0;
    if (!any) mgf_message(g->d, "warning", "ok", _("A name, a company, an e-mail address or a phone number is needed."));
    else if (*b && sscanf(b, "--%2d-%2d", &m, &day) != 2 && parse_day(b, &d) != 0) mgf_message(g->d, "warning", "ok", _("The birthday is not a date."));
    else mgf_dialog_done(g->d, 1);
}

static MgfWidget *row(MgfWidget *form, const char *label, const char *text)
{
    MgfWidget *w = mgf_lineedit(form, text);
    mgf_form_row(form, label, w);
    return w;
}

static void rows_of(MgfWidget *form, const char *label, const struct entry *e, int n, int phone, MgfWidget **w, MgfWidget **type)
{
    for (int i = 0; i < n; i++) {
        MgfWidget *r = mgf_hbox(form);
        w[i] = mgf_lineedit(r, e[i].value);
        mgf_set_stretch(w[i], 1);
        type[i] = mgf_combobox(r);
        for (int k = 0; k < (phone ? OF_PHONE : OF_MAIL); k++) mgf_combo_add(type[i], _((phone ? phone_names : mail_names)[k]));
        mgf_combo_set_current(type[i], e[i].type);
        mgf_set_size_hint(type[i], 110, -1);
        MgfWidget *l = mgf_form_row(form, i ? "" : label, r);
        if (!i) mgf_label_set_buddy(l, w[0]);
    }
}

static int more_rows(struct entry *e, int n)            /* one empty row at least */
{
    int want = n < 2 ? 2 : n < ROWS ? n + 1 : ROWS;
    for (int i = n; i < want; i++) e[i] = (struct entry){ .type = i };
    return want;
}

int contact_dialog(MgfWidget *owner, struct book *b, const char *uid, const char *email, char saved[100])
{
    static struct fields f;             /* (big) */
    struct box g = { 0 };
    struct book *mine[200];
    int n = 0, at = 0, ok = 0;
    PimNode *card = uid ? contact_copy(b, uid) : pim_new(NULL, "VCARD");
    if (!card)
        return 0;
    if (!uid) pim_set(card, "VERSION", "3.0");
    fields_from(card, &f);
    if (email) {
        snprintf(f.email[0].value, sizeof f.email[0].value, "%s", email);
        f.nemail = 1;
    }
    f.nemail = more_rows(f.email, f.nemail);
    f.nphone = more_rows(f.phone, f.nphone);
    char *notes = pim_text_of(card, "NOTE");
    g.d = mgf_dialog(owner, uid ? _("Contact") : _("New Contact"), 720, 430);
    if (!g.d) {
        free(notes);
        pim_free(card);
        return 0;
    }
    MgfWidget *col = mgf_vbox(g.d), *halves = mgf_hbox(col), *left = mgf_form(halves), *right = mgf_vbox(halves), *form;
    mgf_set_stretch(left, 1);
    mgf_set_stretch(right, 1);
    mgf_set_stretch(halves, 1);
    mgf_set_margins(right, 0);
    g.first = row(left, _("&First name:"), f.first);
    g.last = row(left, _("&Last name:"), f.last);
    g.org = row(left, _("&Company:"), f.org);
    g.role = row(left, _("&Position:"), f.role);
    g.nmail = f.nemail;
    g.nphone = f.nphone;
    rows_of(left, _("&E-mail:"), f.email, f.nemail, 0, g.mail, g.mail_type);
    rows_of(left, _("P&hone:"), f.phone, f.nphone, 1, g.phone, g.phone_type);
    form = mgf_form(right);
    g.street = row(form, _("&Street:"), f.street);
    g.zip = row(form, _("&Zip code:"), f.zip);
    g.city = row(form, _("C&ity:"), f.city);
    g.region = row(form, _("&Region:"), f.region);
    g.country = row(form, _("Co&untry:"), f.country);
    g.birthday = row(form, _("&Birthday:"), f.birthday);
    char example[60];
    short_day(pim_day(1990, 12, 31), example, sizeof example);
    mgf_lineedit_set_placeholder(g.birthday, example);
    g.web = row(form, _("&Web:"), f.web);
    g.book = mgf_combobox(form);
    mgf_form_row(form, _("&Address book:"), g.book);
    for (int i = 0; i < nbooks && n < 200; i++) {
        if (books[i].s->readonly && b != &books[i]) continue;
        if (b == &books[i]) at = n;
        mine[n++] = &books[i];
        mgf_combo_add(g.book, books[i].s->name);
    }
    mgf_combo_set_current(g.book, at);
    MgfWidget *l = mgf_label(right, _("&Notes:"));
    g.notes = mgf_textedit(right, notes ? notes : "");
    mgf_textedit_set_wrap(g.notes, 1);
    mgf_set_stretch(g.notes, 1);
    mgf_label_set_buddy(l, g.notes);
    MgfWidget *buttons = mgf_hbox(col);
    mgf_spacer(buttons);
    MgfWidget *yes = mgf_button(buttons, _("OK"));
    mgf_button_set_default(yes, 1);
    mgf_on(yes, MGF_CLICKED, on_ok, &g);
    mgf_dialog_buttons(g.d, buttons, MGF_CANCEL);
    mgf_set_focus(g.first);
    if (mgf_dialog_run(g.d) == 1 && n) {
        const struct { MgfWidget *w; char *to; size_t n; } t[] = {
            { g.first, f.first, sizeof f.first }, { g.last, f.last, sizeof f.last }, { g.org, f.org, sizeof f.org }, { g.role, f.role, sizeof f.role },
            { g.street, f.street, sizeof f.street }, { g.zip, f.zip, sizeof f.zip }, { g.city, f.city, sizeof f.city }, { g.region, f.region, sizeof f.region },
            { g.country, f.country, sizeof f.country }, { g.birthday, f.birthday, sizeof f.birthday }, { g.web, f.web, sizeof f.web } };
        for (size_t i = 0; i < sizeof t / sizeof *t; i++) snprintf(t[i].to, t[i].n, "%s", mgf_text(t[i].w));
        for (int i = 0; i < g.nmail; i++) {
            snprintf(f.email[i].value, sizeof f.email[i].value, "%s", mgf_text(g.mail[i]));
            f.email[i].type = mgf_combo_current(g.mail_type[i]);
        }
        for (int i = 0; i < g.nphone; i++) {
            snprintf(f.phone[i].value, sizeof f.phone[i].value, "%s", mgf_text(g.phone[i]));
            f.phone[i].type = mgf_combo_current(g.phone_type[i]);
        }
        f.notes = mgf_text(g.notes);
        fields_to(card, &f);
        pim_touch(card);
        int k = mgf_combo_current(g.book);
        struct book *to = mine[k < 0 ? 0 : k];
        snprintf(saved, 100, "%.99s", pim_value(card, "UID"));
        ok = pim_store_put(to->s, pim_value(card, "UID"), card) == 0;
        if (ok && uid && to != b) pim_store_delete(b->s, uid);
        if (!ok) mgf_message(g.d, "error", "ok", _("It could not be saved."));
    }
    mgf_close(g.d);
    free(notes);
    pim_free(card);
    return ok;
}
