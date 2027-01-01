/*
 * compose.c - writing: a window for each message being written. Sending is
 * a thread's work (worker.c); the window stays until it went well.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include "app.h"

#define FILES 1000

struct composing {
    int serial;                         /* 0: not used */
    MgfWidget *w, *from, *to, *cc, *bcc, *subject, *files, *filebar, *text, *status, *send, *draft, *offer;
    char **file;                        /* their paths; NULL after the last */
    int nfiles, *senders;               /* the accounts' ids, as in `from` */
    char *id, *refs;                    /* In-Reply-To, References; NULL */
    int account, how;
    char folder[256];                   /* the message answered or the draft */
    uint32_t uid, validity;
    int dirty, busy, drafting;          /* busy: a thread has it */
};
#define WINDOWS 16
static struct composing windows[WINDOWS];
static int serials;

/* ---- Texts --------------------------------------------------------------------------- */

struct text { char *s; size_t n, cap; };
static void add(struct text *t, const char *s, size_t n)
{
    if (t->n + n + 1 > t->cap) {
        size_t cap = (t->cap + n + 1) * 2;
        char *p = realloc(t->s, cap);
        if (!p)
            return;
        t->s = p;
        t->cap = cap;
    }
    memcpy(t->s + t->n, s, n);
    t->n += n;
    t->s[t->n] = '\0';
}
static void adds(struct text *t, const char *s) { add(t, s, strlen(s)); }

char *quoted(const char *s)
{
    struct text t = { 0 };
    size_t end = strlen(s);
    while (end && strchr(" \r\n\t", s[end - 1])) end--;
    const char *e = s + end;
    while (s < e) {
        size_t n = strcspn(s, "\n");
        if (n > (size_t)(e - s)) n = (size_t)(e - s);
        size_t k = n && s[n - 1] == '\r' ? n - 1 : n;
        adds(&t, *s == '>' ? ">" : k ? "> " : ">");
        add(&t, s, k);
        adds(&t, "\n");
        s += n + (s + n < e);
    }
    if (!t.s) adds(&t, "");
    return t.s;
}

/* The message's text to answer: plain, or its HTML's. */
static char *text_of(const MailMsg *m)
{
    int i = mail_body(m, 0);
    MailPart p;
    char *t = i < 0 ? NULL : mail_part_text(m, i);
    if (t && mail_part(m, i, &p) == 0 && !strcmp(p.type, "text/html")) {
        char *u = mail_html_text(t);
        free(t);
        t = u;
    }
    return t ? t : strdup("");
}

/* ---- The window's parts ------------------------------------------------------------------- */

static struct composing *of(MgfWidget *w)
{
    MgfWidget *top = mgf_window_of(w);
    for (int i = 0; i < WINDOWS; i++)
        if (windows[i].serial && windows[i].w == top)
            return &windows[i];
    return NULL;
}

static struct account *chosen(struct composing *c)
{
    int i = mgf_combo_current(c->from);
    return i >= 0 && c->senders ? account_by_id(c->senders[i]) : NULL;
}

/* The senders to choose from; the one with this id chosen (0: the first). */
static void fill_from(struct composing *c, int id)
{
    int n = 0, i = 0;
    for (const struct account *x = accounts; x; x = x->next) n++;
    int *ids = malloc((size_t)(n + 1) * sizeof *ids);
    mgf_combo_clear(c->from);
    free(c->senders);
    if (!(c->senders = ids))
        return;
    for (const struct account *x = accounts; x; x = x->next, i++) {
        char t[600];
        MailAddress m;
        snprintf(m.name, sizeof m.name, "%s", x->name);
        snprintf(m.address, sizeof m.address, "%s", x->address);
        mail_address_text(&m, t, sizeof t);
        ids[i] = x->id;
        mgf_combo_add(c->from, t);
    }
    mgf_combo_set_current(c->from, -1);
    for (i = 0; i < n; i++)
        if (ids[i] == id || (!id && !i)) mgf_combo_set_current(c->from, i);
}

/* One that is gone is not replaced by another: the user chooses. */
void compose_accounts(void)
{
    for (int i = 0; i < WINDOWS; i++) {
        struct composing *c = &windows[i];
        int at = c->serial ? mgf_combo_current(c->from) : -1;
        if (c->serial) fill_from(c, at >= 0 && c->senders ? c->senders[at] : -1);
    }
}

static void show_files(struct composing *c)
{
    char t[700];
    mgf_combo_clear(c->files);
    for (int i = 0; i < c->nfiles; i++) {
        struct stat st;
        long k = stat(c->file[i], &st) == 0 ? (long)((st.st_size + 1023) / 1024) : 0;
        snprintf(t, sizeof t, "%s (%ld KB)", base(c->file[i]), k);
        mgf_combo_add(c->files, t);
    }
    if (c->nfiles) mgf_combo_set_current(c->files, c->nfiles - 1);
    mgf_set_visible(c->filebar, c->nfiles > 0);
    mgf_layout(c->w);
    mgf_update(c->w);
}

static int add_file(struct composing *c, const char *path)
{
    char **p = c->nfiles < FILES ? realloc(c->file, (size_t)(c->nfiles + 2) * sizeof *p) : NULL;
    if (!p)
        return -1;
    c->file = p;
    if (!(p[c->nfiles] = strdup(path)))
        return -1;
    p[++c->nfiles] = NULL;
    return 0;
}

/* What a window had, freed; its place is free again. */
static void forget(struct composing *c)
{
    for (int i = 0; i < c->nfiles; i++) free(c->file[i]);
    free(c->file);
    free(c->senders);
    free(c->id);
    free(c->refs);
    c->file = NULL;
    c->senders = NULL;
    c->id = c->refs = NULL;
    c->nfiles = 0;
    c->serial = 0;                      /* (its answer, if one still comes, finds no window) */
}

static void on_changed(MgfWidget *w, void *data)
{
    struct composing *c = of(w);
    (void)data;
    if (c) c->dirty = 1;
}

static void on_attach(MgfWidget *w, void *data)
{
    struct composing *c = of(w);
    char path[512];
    (void)data;
    if (!c || c->busy || mgf_open_file(c->w, NULL, NULL, path, sizeof path) != 0)
        return;
    if (add_file(c, path) != 0) complain(c->w, "%s", _("No more files can be attached."));
    c->dirty = 1;
    show_files(c);
}

static void on_detach(MgfWidget *w, void *data)
{
    struct composing *c = of(w);
    int i = c ? mgf_combo_current(c->files) : -1;
    (void)data;
    if (i < 0 || c->busy)
        return;
    free(c->file[i]);
    memmove(&c->file[i], &c->file[i + 1], (size_t)(c->nfiles - i) * sizeof c->file[0]);        /* (with the NULL) */
    c->nfiles--;
    c->dirty = 1;
    show_files(c);
}

static void discard(struct composing *c)
{
    forget(c);
    mgf_close(c->w);
}

static void on_close(MgfWidget *w, void *data)
{
    struct composing *c = of(w);
    (void)data;
    if (!c)
        return;
    if (c->busy || (c->dirty && !sure(c->w, _("Throw this message away? (Save Draft keeps it.)")))) {
        mgf_cancel(w);
        return;
    }
    forget(c);
}
static void on_close_key(MgfWidget *w, void *data)
{
    struct composing *c = of(w);
    (void)data;
    if (c && !c->busy && (!c->dirty || sure(c->w, _("Throw this message away? (Save Draft keeps it.)")))) discard(c);
}

static void set_busy(struct composing *c, int on, const char *text)
{
    c->busy = on;
    mgf_set_enabled(c->send, !on);
    mgf_set_enabled(c->draft, !on);
    mgf_set_enabled(c->text, !on);
    mgf_statusbar_message(c->status, text);
}

/* ---- Sending ---------------------------------------------------------------------------------- */

/* Every address in a list is one: 0, or -1 (told). *n: how many more. */
static int check_list(struct composing *c, MgfWidget *w, int *n)
{
    MailAddress a;
    const char *s = mgf_text(w), *p = s;
    int i = 0;
    for (; mail_address_next(&p, &a) == 0; i++)
        if (!mail_address_ok(a.address)) {
            complain(c->w, _("This is not a mail address: %.200s"), *a.address ? a.address : a.name);
            mgf_set_focus(w);
            return -1;
        }
    if (!i && s[strspn(s, " ,;")]) {
        complain(c->w, _("This is not a mail address: %.200s"), s);
        mgf_set_focus(w);
        return -1;
    }
    *n += i;
    return 0;
}

/* A copy without the Bcc header: what is sent. NULL: no memory. */
static char *without_bcc(const char *s, size_t n, size_t *out)
{
    char *t = malloc(n + 1), *w = t;
    int heads = 1, skip = 0;
    if (!t)
        return NULL;
    while (n) {
        const char *e = memchr(s, '\n', n);
        size_t k = e ? (size_t)(e - s) + 1 : n;
        if (heads && (*s == '\r' || *s == '\n')) heads = skip = 0;
        if (heads && *s != ' ' && *s != '\t') skip = k >= 4 && !strncasecmp(s, "Bcc:", 4);
        if (!skip) {
            memcpy(w, s, k);
            w += k;
        }
        s += k;
        n -= k;
    }
    *w = '\0';
    *out = (size_t)(w - t);
    return t;
}

static void post(struct composing *c, int send)
{
    struct account *a = chosen(c);
    int n = 0;
    char why[300];
    if (c->busy)
        return;
    if (!a) {
        complain(c->w, "%s", _("Choose who sends it: the account it was written with is gone."));
        mgf_set_focus(c->from);
        return;
    }
    if (check_list(c, c->to, &n) || check_list(c, c->cc, &n) || check_list(c, c->bcc, &n))
        return;
    if (send && !n) {
        complain(c->w, "%s", _("To whom? There is no address."));
        mgf_set_focus(c->to);
        return;
    }
    if (send && !*mgf_text(c->subject) && !sure(c->w, _("Send it without a subject?")))
        return;
    const MailFolder *keep = folder_of_role(a, send ? MAIL_SENT : MAIL_DRAFTS);
    if (!send && !keep) {
        complain(c->w, "%s", _("The server has no folder for drafts."));
        return;
    }
    MailDraft d = { .to = mgf_text(c->to), .cc = mgf_text(c->cc), .bcc = mgf_text(c->bcc), .subject = mgf_text(c->subject), .body = mgf_text(c->text),
                    .in_reply_to = c->id, .references = c->refs, .files = (const char *const *)c->file };
    snprintf(d.from.name, sizeof d.from.name, "%s", a->name);
    snprintf(d.from.address, sizeof d.from.address, "%s", a->address);
    struct post *p = calloc(1, sizeof *p);
    if (!p)
        return;
    /* The copy kept says who got it secretly; what is sent does not. */
    p->keep = mail_write(&d, 1, &p->nkeep, why, sizeof why);
    if (!p->keep) {
        complain(c->w, "%s", why);
        free(p);
        return;
    }
    p->raw = p->keep;
    p->n = p->nkeep;
    if (send && d.bcc[strspn(d.bcc, " ,;")] && !(p->raw = without_bcc(p->keep, p->nkeep, &p->n))) {
        free(p->keep);
        free(p);
        complain(c->w, "%s", _("There is not enough memory."));
        return;
    }
    p->account = a->id;
    p->serial = c->serial;
    p->in = a->in;
    p->out = a->out;
    p->send = send;
    p->from = d.from;
    p->lists[0] = strdup(d.to);
    p->lists[1] = strdup(d.cc);
    p->lists[2] = strdup(d.bcc);
    p->flags = MAIL_SEEN | (send ? 0 : MAIL_DRAFT);
    if (keep && (!send || a->copy)) snprintf(p->folder, sizeof p->folder, "%s", keep->raw);
    if (c->how == C_DRAFT && c->account == a->id) {
        snprintf(p->old_folder, sizeof p->old_folder, "%s", c->folder);
        p->old_uid = c->uid;
        p->old_validity = c->validity;
    }
    c->drafting = !send;
    if (!p->lists[0] || !p->lists[1] || !p->lists[2] || post_start(p) != 0) {
        for (int i = 0; i < 3; i++) free(p->lists[i]);
        if (p->keep != p->raw) free(p->keep);
        free(p->raw);
        free(p);
        complain(c->w, "%s", _("There is not enough memory."));
        return;
    }
    set_busy(c, 1, send ? _("Sending...") : _("Saving the draft..."));
}

static void on_send(MgfWidget *w, void *data)
{
    struct composing *c = of(w);
    if (c) post(c, (int)(intptr_t)data);
}

void compose_posted(const struct answer *an)
{
    struct composing *c = NULL;
    for (int i = 0; i < WINDOWS; i++)
        if (windows[i].serial == an->serial && an->serial) c = &windows[i];
    if (!c)
        return;
    set_busy(c, 0, "");
    if (an->bad) {
        complain(c->w, c->drafting ? _("The draft was not saved: %s") : _("The message was not sent: %s"), an->why);
        return;
    }
    if (!c->drafting && (c->how == C_REPLY || c->how == C_REPLY_ALL) && c->uid && account_by_id(c->account))
        mark_messages(account_by_id(c->account), c->folder, c->validity, &c->uid, 1, MAIL_ANSWERED, 1);
    int drafting = c->drafting;
    discard(c);
    if (*an->why) complain(win, _("The message was sent, but no copy of it was kept: %s"), an->why);
    else say("%s", drafting ? _("The draft was saved") : _("The message was sent"));
}

char *without_bcc_test(const char *s, size_t *n) { return without_bcc(s, strlen(s), n); }

MgfWidget *compose_field(int which)
{
    struct composing *c = &windows[0];
    for (int i = 1; i < WINDOWS; i++)
        if (windows[i].serial > c->serial) c = &windows[i];
    MgfWidget *f[] = { c->to, c->cc, c->subject, c->text, c->offer, c->files };
    return f[which];
}

int compose_unsaved(void)
{
    int n = 0;
    for (int i = 0; i < WINDOWS; i++) n += windows[i].serial && windows[i].dirty && !windows[i].busy;
    return n;
}
int compose_waiting(void)
{
    int n = 0;
    for (int i = 0; i < WINDOWS; i++) n += windows[i].serial && windows[i].busy;
    return n;
}

/* ---- A new one ----------------------------------------------------------------------------------- */

static struct composing *open_window(const char *title, const struct account *a)
{
    struct composing *c = NULL;
    for (int i = 0; i < WINDOWS && !c; i++)
        if (!windows[i].serial) c = &windows[i];
    if (!accounts) {
        complain(win, "%s", _("An account is needed first: File, Accounts."));
        return NULL;
    }
    if (!c) {
        complain(win, "%s", _("Too many messages are being written."));
        return NULL;
    }
    memset(c, 0, sizeof *c);
    c->w = testing ? mgf_window_offscreen(700, 560) : mgf_window(title, 700, 560, MGF_RESIZABLE);
    if (!c->w)
        return NULL;
    c->serial = ++serials;
    MgfWidget *tb = mgf_toolbar(c->w), *b;
    mgf_on(c->send = mgf_toolbar_add(tb, _("Send"), NULL, 0, 0), MGF_CLICKED, on_send, (void *)1);
    mgf_on(c->draft = mgf_toolbar_add(tb, _("Save Draft"), NULL, 0, 0), MGF_CLICKED, on_send, (void *)0);
    mgf_toolbar_add_separator(tb);
    mgf_on(mgf_toolbar_add(tb, _("Attach..."), NULL, 0, 0), MGF_CLICKED, on_attach, NULL);
    MgfWidget *col = mgf_vbox(c->w), *form = mgf_form(col);
    c->from = mgf_combobox(form);
    mgf_form_row(form, _("From:"), c->from);
    fill_from(c, a ? a->id : 0);
    mgf_form_row(form, _("&To:"), c->to = mgf_lineedit(form, ""));
    mgf_form_row(form, _("&Cc:"), c->cc = mgf_lineedit(form, ""));
    mgf_form_row(form, _("&Bcc:"), c->bcc = mgf_lineedit(form, ""));
    mgf_form_row(form, _("&Subject:"), c->subject = mgf_lineedit(form, ""));
    MgfWidget *people[] = { c->to, c->cc, c->bcc };
    for (int i = 0; i < 3; i++) mgf_lineedit_set_room(people[i], 256 * 1024);   /* (thousands of them) */
    c->filebar = mgf_hbox(col);
    mgf_label(c->filebar, _("Attached:"));
    c->files = mgf_combobox(c->filebar);
    mgf_set_stretch(c->files, 1);
    b = mgf_button(c->filebar, _("Remove"));
    mgf_on(b, MGF_CLICKED, on_detach, NULL);
    mgf_set_visible(c->filebar, 0);
    c->text = mgf_textedit(col, "");
    mgf_textedit_set_wrap(c->text, 1);
    mgf_set_stretch(c->text, 1);
    c->status = mgf_statusbar(c->w);
    mgf_shortcut(c->w, "Ctrl+Enter", on_send, (void *)1);
    mgf_shortcut(c->w, "Ctrl+S", on_send, (void *)0);
    mgf_shortcut(c->w, "Ctrl+W", on_close_key, NULL);
    mgf_on(c->w, MGF_CLOSE, on_close, NULL);
    c->offer = people_offer(c->w, (MgfWidget *const[]){ c->to, c->cc, c->bcc }, 3);
    return c;
}

/* All set in: what changes from now on is the user's. */
static void ready(struct composing *c, MgfWidget *focus)
{
    MgfWidget *w[] = { c->to, c->cc, c->bcc, c->subject, c->text };
    for (int i = 0; i < 5; i++) mgf_on(w[i], MGF_CHANGED, on_changed, NULL);
    c->dirty = 0;
    mgf_layout(c->w);
    if (focus == c->text) mgf_textedit_set_caret(c->text, 0);
    mgf_set_focus(focus);
}

static void set_body(struct composing *c, const struct account *a, const char *below)
{
    struct text t = { 0 };
    if (a && *a->signature) {
        adds(&t, "\n\n-- \n");
        adds(&t, a->signature);
        adds(&t, "\n");
    }
    if (below && *below) {
        adds(&t, t.n ? "\n" : "\n\n");
        adds(&t, below);
    }
    mgf_set_text(c->text, t.s ? t.s : "");
    free(t.s);
}

static int is_mine(const char *address)
{
    for (const struct account *a = accounts; a; a = a->next)
        if (!strcasecmp(a->address, address))
            return 1;
    return 0;
}

/* The addresses in a list added to out, but for one's own and those that
   were added before (seen: with a line end around each). */
static void add_people(struct text *out, struct text *seen, const char *list)
{
    MailAddress a;
    char t[600], line[300];
    while (mail_address_next(&list, &a) == 0) {
        if (!*a.address || is_mine(a.address))
            continue;
        snprintf(line, sizeof line, "\n%s\n", a.address);
        if (seen->s && strcasestr(seen->s, line))
            continue;
        adds(seen, line);
        mail_address_text(&a, t, sizeof t);
        if (out->n) adds(out, ", ");
        adds(out, t);
    }
}

static void set_subject(struct composing *c, const char *prefix, const char *s)
{
    char t[1000];
    size_t n = strlen(prefix);
    snprintf(t, sizeof t, "%s%s%.900s", strncasecmp(s, prefix, n) ? prefix : "", strncasecmp(s, prefix, n) ? " " : "", s);
    mgf_set_text(c->subject, t);
}

void compose(int how, const struct account *a, const MailMsg *m, const char *folder, uint32_t uid, uint32_t validity)
{
    static const char *const titles[] = { N_("New Message"), N_("Reply"), N_("Reply to All"), N_("Forward"), N_("Draft") };
    struct composing *c = open_window(_(titles[how]), a);
    if (!c)
        return;
    if (!a) a = accounts;
    c->account = a->id;
    c->how = how;
    c->uid = uid;
    c->validity = validity;
    snprintf(c->folder, sizeof c->folder, "%s", folder ? folder : "");
    if (how == C_NEW || !m) {
        set_body(c, a, NULL);
        ready(c, c->to);
        return;
    }
    char *text = text_of(m), when[100];
    const char *from = mail_header(m, "From");
    struct text t = { 0 };
    date_text(mail_date(m), 0, when, sizeof when);
    MailAddress who;
    if (mail_address(from, 0, &who) != 0) memset(&who, 0, sizeof who);
    if (how == C_REPLY || how == C_REPLY_ALL) {
        const char *reply = *mail_header(m, "Reply-To") ? mail_header(m, "Reply-To") : from;
        if (is_mine(who.address)) reply = mail_header(m, "To");         /* one's own message: to whom it went */
        struct text to = { 0 }, cc = { 0 }, seen = { 0 };
        add_people(&to, &seen, reply);
        if (how == C_REPLY_ALL) {
            add_people(&to, &seen, mail_header(m, "To"));
            add_people(&cc, &seen, mail_header(m, "Cc"));
        }
        mgf_set_text(c->to, to.n ? to.s : reply);
        mgf_set_text(c->cc, cc.n ? cc.s : "");
        free(to.s);
        free(cc.s);
        free(seen.s);
        set_subject(c, "Re:", mail_header(m, "Subject"));
        char *q = quoted(text ? text : "");
        char line[500];
        /* TRANSLATORS: above a quoted message: the date, the writer */
        snprintf(line, sizeof line, _("On %s, %s wrote:"), when, *who.name ? who.name : who.address);
        adds(&t, line);
        adds(&t, "\n");
        adds(&t, q ? q : "");
        free(q);
    } else if (how == C_FORWARD) {
        const char *heads[][2] = { { N_("From:"), from }, { N_("Date:"), when }, { N_("Subject:"), mail_header(m, "Subject") }, { N_("To:"), mail_header(m, "To") } };
        set_subject(c, "Fwd:", mail_header(m, "Subject"));
        adds(&t, _("---- Forwarded message ----"));
        for (int i = 0; i < 4; i++) {
            adds(&t, "\n");
            adds(&t, _(heads[i][0]));
            adds(&t, " ");
            adds(&t, heads[i][1]);
        }
        adds(&t, "\n\n");
        adds(&t, text ? text : "");
    } else {                            /* a draft goes on */
        mgf_set_text(c->to, mail_header(m, "To"));
        mgf_set_text(c->cc, mail_header(m, "Cc"));
        mgf_set_text(c->bcc, mail_header(m, "Bcc"));
        mgf_set_text(c->subject, mail_header(m, "Subject"));
        mgf_set_text(c->text, text ? text : "");
        if (*mail_header(m, "In-Reply-To")) c->id = strdup(mail_header(m, "In-Reply-To"));
        if (*mail_header(m, "References")) c->refs = strdup(mail_header(m, "References"));
    }
    if (how == C_REPLY || how == C_REPLY_ALL) {
        const char *id = mail_header(m, "Message-ID"), *refs = mail_header(m, "References");
        if (!*refs) refs = mail_header(m, "In-Reply-To");
        if (*id) {
            c->id = strdup(id);
            if (asprintf(&c->refs, "%s%s%s", refs, *refs ? " " : "", id) < 0) c->refs = NULL;
        }
    }
    if (how == C_FORWARD || how == C_DRAFT) {
        MailPart p;
        char path[512];
        int missing = 0, html = 0;
        for (int i = 0; mail_part(m, i, &p) == 0; i++) {
            int text = !strcmp(p.type, "text/plain") || !strcmp(p.type, "text/html");
            html |= !p.attachment && !strcmp(p.type, "text/html");
            /* (a picture in the text too: the text itself cannot have it here) */
            if (p.attachment || !text) missing += part_to_file(m, i, path, sizeof path) != 0 || add_file(c, path) != 0;
        }
        if (c->nfiles) show_files(c);
        if (missing) complain(c->w, ngettext("%d attached file could not be taken over: it is missing here.", "%d attached files could not be taken over: they are missing here.", (unsigned)missing), missing);
        if (how == C_DRAFT && html) complain(c->w, "%s", _("This draft has formatting, which Mail does not write: only its text is here."));
        if (how == C_DRAFT && (missing || html)) c->uid = 0;    /* the whole one stays on the server */
    }
    if (how != C_DRAFT) set_body(c, a, t.s);
    free(t.s);
    free(text);
    ready(c, how == C_FORWARD || (how == C_DRAFT && !*mgf_text(c->to)) ? c->to : c->text);
}

/* mailto:a@b.org?subject=x&body=y. Nothing is sent by it: only the window opens. */
void compose_mailto(const char *s)
{
    if (!strncasecmp(s, "mailto:", 7)) s += 7;
    struct composing *c = open_window(_("New Message"), current);
    if (!c)
        return;
    const struct account *a = current ? current : accounts;
    char key[40] = "to", *body = NULL;
    c->account = a->id;
    while (*s || *key) {
        struct text t = { 0 };
        int into_key = !strcmp(key, "?");
        for (; *s && !strchr(into_key ? "=" : strcmp(key, "to") ? "&" : "?&", *s); s++) {
            unsigned v;
            char ch = *s;
            if (*s == '%' && sscanf(s + 1, "%2x", &v) == 1 && s[1] && s[2]) {
                ch = (char)v;
                s += 2;
            }
            if (ch == '\r' || !ch) continue;
            if (ch == '\n' && strcasecmp(key, "body")) ch = ' ';        /* no headers of its own */
            add(&t, &ch, 1);
        }
        const char *v = t.s ? t.s : "";
        if (into_key) {
            snprintf(key, sizeof key, "%s", v);
            if (!*s) *key = '\0';
        } else {
            if (!strcasecmp(key, "to") && *v) mgf_set_text(c->to, v);
            else if (!strcasecmp(key, "cc")) mgf_set_text(c->cc, v);
            else if (!strcasecmp(key, "bcc")) mgf_set_text(c->bcc, v);
            else if (!strcasecmp(key, "subject")) mgf_set_text(c->subject, v);
            else if (!strcasecmp(key, "body")) {
                free(body);
                body = strdup(v);
            }
            strcpy(key, *s ? "?" : "");
        }
        if (*s) s++;
        free(t.s);
    }
    set_body(c, a, NULL);
    if (body) {
        struct text t = { 0 };
        adds(&t, body);
        adds(&t, mgf_text(c->text));
        mgf_set_text(c->text, t.s ? t.s : "");
        free(t.s);
        free(body);
    }
    ready(c, *mgf_text(c->to) ? c->text : c->to);
}
