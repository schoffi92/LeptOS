/*
 * accounts.c - the accounts: ~/.config/mail/accounts (readable by its owner
 * alone: the passwords are in it), and the dialogs that change them.
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include "app.h"

struct account *accounts;
char data_dir[400], config_dir[400];

struct account *account_by_id(int id)
{
    for (struct account *a = accounts; a; a = a->next)
        if (a->id == id)
            return a;
    return NULL;
}

void account_dir(int id, char *out, size_t n) { snprintf(out, n, "%.380s/%d", data_dir, id); }

void folder_dir(const struct account *a, const char *raw, char *out, size_t n)
{
    char t[400];
    size_t o = 0;
    account_dir(a->id, t, sizeof t);
    size_t at = (size_t)snprintf(out, n, "%s/", t);
    const unsigned char *s = (const unsigned char *)raw;
    for (; *s && at + o + 14 < n && o < 100; s++) {
        if (*s < 33 || *s > 126 || strchr("/%\\:.", *s)) o += (size_t)snprintf(out + at + o, n - at - o, "%%%02X", *s);
        else out[at + o++] = (char)*s;
    }
    out[at + o] = '\0';
    if (*s) {                           /* cut (RatFS: 123 letters): made its own again by a number */
        unsigned h = 5381;
        for (s = (const unsigned char *)raw; *s; s++) h = h * 33 + *s;
        snprintf(out + at + o, n - at - o, "%%%08x", h);
    }
}

const MailFolder *folder_of_role(const struct account *a, int role)
{
    for (int i = 0; a && i < a->nfolders; i++)
        if (a->folders[i].role == role && !a->folders[i].closed)
            return &a->folders[i];
    return NULL;
}

/* ---- The folders as last seen: to begin with, before the server answers ------------------ */

void folders_save(const struct account *a)
{
    char f[500];
    account_dir(a->id, f, sizeof f);
    mkdir(f, 0700);
    strcat(f, "/%folders");             /* (a folder's own copy cannot be called so) */
    FILE *o = fopen(f, "w");
    for (int i = 0; o && i < a->nfolders; i++) {
        const MailFolder *m = &a->folders[i];
        if (!strpbrk(m->raw, "\t\n") && !strpbrk(m->name, "\t\n")) fprintf(o, "%d\t%d\t%d\t%s\t%s\n", m->role, m->closed, m->separator, m->raw, m->name);
    }
    if (o) fclose(o);
}

static void folders_load(struct account *a)
{
    char f[500], l[700];
    account_dir(a->id, f, sizeof f);
    strcat(f, "/%folders");
    FILE *in = fopen(f, "r");
    while (in && fgets(l, sizeof l, in) && a->nfolders < 2000) {
        MailFolder m = { 0 };
        int sep, at = 0;
        if (sscanf(l, "%d\t%d\t%d\t%n", &m.role, &m.closed, &sep, &at) < 3 || !at)
            continue;
        char *raw = l + at, *name = strchr(raw, '\t');
        if (!name)
            continue;
        *name++ = '\0';
        name[strcspn(name, "\n")] = '\0';
        m.separator = (char)sep;
        snprintf(m.raw, sizeof m.raw, "%s", raw);
        snprintf(m.name, sizeof m.name, "%s", name);
        MailFolder *p = realloc(a->folders, (size_t)(a->nfolders + 1) * sizeof *p);
        if (!p)
            break;
        a->folders = p;
        p[a->nfolders++] = m;
    }
    if (in) fclose(in);
}

/* ---- The file ------------------------------------------------------------------------------- */

static void put_line(FILE *f, const char *key, const char *s)
{
    fprintf(f, "%s=", key);
    for (; *s; s++) {
        if (*s == '\n') fputs("\\n", f);
        else if (*s == '\\') fputs("\\\\", f);
        else fputc(*s, f);
    }
    fputc('\n', f);
}

static int unread;                      /* the file is there, but could not be read: errno */
int accounts_save(void)
{
    char p[500], q[520];
    if (unread) {                       /* not over what was not seen */
        errno = unread;
        return -1;
    }
    mkdir(config_dir, 0700);
    snprintf(p, sizeof p, "%s/accounts", config_dir);
    snprintf(q, sizeof q, "%s.new", p);
    unlink(q);
    int fd = open(q, O_WRONLY | O_CREAT | O_EXCL, 0600);
    FILE *f = fd < 0 ? NULL : fdopen(fd, "w");
    if (!f) {
        if (fd >= 0) close(fd);
        return -1;
    }
    fputs("# Mail's accounts, with their passwords: keep this file to yourself.\n", f);
    for (const struct account *a = accounts; a; a = a->next) {
        fprintf(f, "[%d]\n", a->id);
        put_line(f, "name", a->name);
        put_line(f, "address", a->address);
        put_line(f, "signature", a->signature);
        fprintf(f, "copy=%d\n", a->copy);
        for (int k = 0; k < 2; k++) {
            const MailServer *s = k ? &a->out : &a->in;
            char key[20];
            #define KEY(what) (snprintf(key, sizeof key, "%s.%s", k ? "smtp" : "imap", what), key)
            put_line(f, KEY("host"), s->host);
            fprintf(f, "%s=%d\n", KEY("port"), s->port);
            fprintf(f, "%s=%d\n", KEY("security"), s->security);
            put_line(f, KEY("user"), s->user);
            put_line(f, KEY("password"), s->password);
            #undef KEY
        }
    }
    int bad = ferror(f);
    if (fclose(f) != 0 || bad || rename(q, p) != 0) {
        unlink(q);
        return -1;
    }
    return 0;
}

/* The copies of accounts removed earlier: their workers are surely gone. */
static void sweep(void)
{
    DIR *d = opendir(data_dir), *e, *g;
    struct dirent *x, *y, *z;
    char p[700], q[1000], r[1300];
    while (d && (x = readdir(d)) != NULL) {
        if (!isdigit((unsigned char)*x->d_name) || account_by_id(atoi(x->d_name)))
            continue;
        snprintf(p, sizeof p, "%s/%s", data_dir, x->d_name);
        e = opendir(p);
        while (e && (y = readdir(e)) != NULL) {
            if (!strcmp(y->d_name, ".") || !strcmp(y->d_name, ".."))
                continue;
            snprintf(q, sizeof q, "%s/%s", p, y->d_name);
            g = opendir(q);
            while (g && (z = readdir(g)) != NULL) {
                snprintf(r, sizeof r, "%s/%s", q, z->d_name);
                if (strcmp(z->d_name, ".") && strcmp(z->d_name, "..")) unlink(r);
            }
            if (g) closedir(g);
            if (rmdir(q) != 0) unlink(q);
        }
        if (e) closedir(e);
        rmdir(p);
    }
    if (d) closedir(d);
}

void accounts_load(void)
{
    char p[500], l[2600];
    struct account *a = NULL, **last = &accounts;
    snprintf(p, sizeof p, "%s/accounts", config_dir);
    FILE *f = fopen(p, "r");
    if (!f && errno != ENOENT) unread = errno;
    while (f && fgets(l, sizeof l, f)) {
        l[strcspn(l, "\n")] = '\0';
        int id;
        if (sscanf(l, "[%d]", &id) == 1) {
            a = id > 0 && !account_by_id(id) ? calloc(1, sizeof *a) : NULL;
            if (!a)
                continue;
            a->id = id;
            a->copy = 1;
            *last = a;
            last = &a->next;
            continue;
        }
        char *v = strchr(l, '=');
        if (!a || !v || *l == '#')
            continue;
        *v++ = '\0';
        char *o = v;
        for (char *s = v; *s; s++) {
            if (*s == '\\' && s[1]) {
                s++;
                *o++ = *s == 'n' ? '\n' : *s;
            } else {
                *o++ = *s;
            }
        }
        *o = '\0';
        MailServer *s = !strncmp(l, "smtp.", 5) ? &a->out : &a->in;
        const char *k = strchr(l, '.');
        if (!k) {
            if (!strcmp(l, "name")) snprintf(a->name, sizeof a->name, "%s", v);
            else if (!strcmp(l, "address")) snprintf(a->address, sizeof a->address, "%s", v);
            else if (!strcmp(l, "signature")) snprintf(a->signature, sizeof a->signature, "%s", v);
            else if (!strcmp(l, "copy")) a->copy = atoi(v);
        } else {
            k++;
            if (!strcmp(k, "host")) snprintf(s->host, sizeof s->host, "%s", v);
            else if (!strcmp(k, "port")) s->port = atoi(v);
            else if (!strcmp(k, "security")) s->security = atoi(v);
            else if (!strcmp(k, "user")) snprintf(s->user, sizeof s->user, "%s", v);
            else if (!strcmp(k, "password")) snprintf(s->password, sizeof s->password, "%s", v);
        }
    }
    if (f && ferror(f)) unread = EIO;
    if (f) fclose(f);
    memset(l, 0, sizeof l);
    for (a = accounts; a; a = a->next) folders_load(a);
    if (f && !unread) sweep();                     /* (not when the file could not be read) */
}

/* ---- The dialog for one ------------------------------------------------------------------------ */

static const struct preset {
    const char *name, *domains;         /* of addresses that are surely theirs */
    const char *imap;
    int iport, isec;
    const char *smtp;
    int sport, ssec, copy;
    const char *note;
} presets[] = {
    { "Gmail", "gmail.com googlemail.com", "imap.gmail.com", 993, MAIL_TLS, "smtp.gmail.com", 465, MAIL_TLS, 0,
      N_("Google wants an app password here, not your usual one: myaccount.google.com, Security, 2-Step Verification, App passwords.") },
    { "Fastmail", "fastmail.com fastmail.fm", "imap.fastmail.com", 993, MAIL_TLS, "smtp.fastmail.com", 465, MAIL_TLS, 1,
      N_("Fastmail wants an app password here: Settings, Privacy & Security, Manage app passwords.") },
    { "iCloud", "icloud.com me.com mac.com", "imap.mail.me.com", 993, MAIL_TLS, "smtp.mail.me.com", 587, MAIL_STARTTLS, 1,
      N_("Apple wants an app-specific password here: account.apple.com, Sign-In and Security.") },
    { "Yahoo", "yahoo.com yahoo.de yahoo.fr yahoo.co.uk ymail.com", "imap.mail.yahoo.com", 993, MAIL_TLS, "smtp.mail.yahoo.com", 465, MAIL_TLS, 0,
      N_("Yahoo wants an app password here: Account Info, Security, Generate app password.") },
    { "GMX", "gmx.net gmx.de gmx.at gmx.ch", "imap.gmx.net", 993, MAIL_TLS, "mail.gmx.net", 465, MAIL_TLS, 1,
      N_("IMAP has to be allowed first, in the settings on GMX's pages.") },
    { NULL, "", "", 993, MAIL_TLS, "", 465, MAIL_TLS, 1, N_("The servers' names are in your provider's help, or ask who runs them.") },
};
#define NPRESETS ((int)(sizeof presets / sizeof *presets))

struct dialog {
    MgfWidget *d, *name, *address, *password, *provider, *note, *sign, *copy, *state, *ok;
    MgfWidget *host[2], *port[2], *security[2], *user, *out_user, *out_password;
    int chosen;                         /* the provider was picked by hand */
    int filling, testing;
};

static int in_words(const char *word, const char *list)
{
    size_t n = strlen(word);
    for (const char *p = list; n && (p = strcasestr(p, word)) != NULL; p += n)
        if ((p == list || p[-1] == ' ') && (p[n] == ' ' || !p[n]))
            return 1;
    return 0;
}

static void set_number(MgfWidget *w, int v)
{
    char t[16];
    snprintf(t, sizeof t, "%d", v);
    mgf_set_text(w, t);
}

static void use_preset(struct dialog *g, int i, int servers)
{
    const struct preset *p = &presets[i];
    mgf_set_text(g->note, _(p->note));
    if (!servers)
        return;
    mgf_set_text(g->host[0], p->imap);
    mgf_set_text(g->host[1], p->smtp);
    set_number(g->port[0], p->iport);
    set_number(g->port[1], p->sport);
    mgf_combo_set_current(g->security[0], p->isec);
    mgf_combo_set_current(g->security[1], p->ssec);
    mgf_set_checked(g->copy, p->copy);
}

static void on_provider(MgfWidget *w, void *data)
{
    struct dialog *g = data;
    if (g->filling)
        return;
    g->chosen = 1;
    use_preset(g, mgf_combo_current(w), 1);
}

static void on_address(MgfWidget *w, void *data)
{
    struct dialog *g = data;
    const char *at = strchr(mgf_text(w), '@');
    if (g->filling || g->chosen || !at)
        return;
    if (in_words(at + 1, "outlook.com hotmail.com live.com msn.com")) {
        mgf_set_text(g->note, _("Microsoft's servers no longer take passwords, only a sign-in in a browser, which Mail does not have. This account cannot be used here."));
        return;
    }
    for (int i = 0; i < NPRESETS; i++)
        if (!presets[i].name || in_words(at + 1, presets[i].domains)) {
            g->filling = 1;
            mgf_combo_set_current(g->provider, i);
            use_preset(g, i, presets[i].name != NULL);
            g->filling = 0;
            break;
        }
}

/* The port goes with the way it is protected, if it was the usual one. */
static void on_security(MgfWidget *w, void *data)
{
    struct dialog *g = data;
    static const int usual[2][3] = { { 993, 143, 143 }, { 465, 587, 25 } };
    int k = w == g->security[1], port = atoi(mgf_text(g->port[k])), now = mgf_combo_current(w);
    if (g->filling || now < 0)
        return;
    for (int i = 0; i < 3; i++)
        if (port == usual[k][i]) {
            set_number(g->port[k], usual[k][now]);
            break;
        }
}

struct trial { MailServer s; char why[300]; int ok; volatile int done; };
static void *try_it(void *arg)
{
    struct trial *t = arg;
    MailImap *c = imap_open(&t->s, t->why, sizeof t->why);
    t->ok = c != NULL;
    if (c) imap_close(c);
    t->done = 1;
    return NULL;
}

static void copy_text(char *out, size_t n, MgfWidget *w)        /* without spaces around */
{
    const char *s = mgf_text(w);
    while (*s == ' ') s++;
    snprintf(out, n, "%s", s);
    for (size_t k = strlen(out); k && out[k - 1] == ' ';) out[--k] = '\0';
}

static int read_dialog(struct dialog *g, struct account *a)
{
    copy_text(a->name, sizeof a->name, g->name);
    copy_text(a->address, sizeof a->address, g->address);
    snprintf(a->signature, sizeof a->signature, "%s", mgf_text(g->sign));
    a->copy = mgf_checked(g->copy);
    for (int k = 0; k < 2; k++) {
        MailServer *s = k ? &a->out : &a->in;
        copy_text(s->host, sizeof s->host, g->host[k]);
        s->port = atoi(mgf_text(g->port[k]));
        s->security = mgf_combo_current(g->security[k]);
        copy_text(s->user, sizeof s->user, g->user);
        if (!*s->user) snprintf(s->user, sizeof s->user, "%s", a->address);
        snprintf(s->password, sizeof s->password, "%s", mgf_text(g->password));
        if (s->port < 1 || s->port > 65535 || !*s->host) {
            complain(g->d, "%s", _("The servers' names and ports are missing (the Servers tab)."));
            return -1;
        }
        if (s->security == MAIL_PLAIN && !mail_host_local(s->host)) {
            complain(g->d, "%s", _("Without encryption, only a server on this computer can be used: the password would be readable on the way."));
            return -1;
        }
    }
    if (*mgf_text(g->out_user)) {
        copy_text(a->out.user, sizeof a->out.user, g->out_user);
        snprintf(a->out.password, sizeof a->out.password, "%s", mgf_text(g->out_password));
    }
    if (!mail_address_ok(a->address)) {
        complain(g->d, "%s", _("That is not a mail address."));
        return -1;
    }
    if (!*a->in.password) {
        complain(g->d, "%s", _("The password is missing."));
        return -1;
    }
    return 0;
}

static void on_ok(MgfWidget *w, void *data)
{
    struct dialog *g = data;
    static struct account a;            /* (big) */
    (void)w;
    if (g->testing || read_dialog(g, &a) != 0)
        return;
    struct trial *t = calloc(1, sizeof *t);
    pthread_t id;
    if (!t)
        return;
    t->s = a.in;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 512 * 1024);
    int r = pthread_create(&id, &attr, try_it, t);
    pthread_attr_destroy(&attr);
    if (r != 0) {
        free(t);
        return;
    }
    g->testing = 1;
    mgf_set_enabled(g->ok, 0);
    mgf_set_text(g->state, _("Connecting..."));
    while (!t->done)
        mgf_process(50);
    pthread_join(id, NULL);
    g->testing = 0;
    mgf_set_enabled(g->ok, 1);
    mgf_set_text(g->state, "");
    int ok = t->ok;
    if (!ok) {
        char q[600];
        snprintf(q, sizeof q, _("The server did not let us in:\n%s\n\nKeep the account as it is anyway?"), t->why);
        ok = sure(g->d, q);
    }
    memset(t, 0, sizeof *t);
    free(t);
    memset(&a, 0, sizeof a);
    if (ok) mgf_dialog_done(g->d, 1);
}

static void on_close(MgfWidget *w, void *data)
{
    struct dialog *g = data;
    if (g->testing) mgf_cancel(w);      /* its thread is still at it */
}
static void on_cancel(MgfWidget *w, void *data)
{
    struct dialog *g = data;
    (void)w;
    if (!g->testing) mgf_dialog_done(g->d, 0);
}

struct account *account_dialog(MgfWidget *owner, struct account *a)
{
    struct dialog *g = calloc(1, sizeof *g);
    if (!g)
        return NULL;
    g->d = mgf_dialog(owner, a ? _("Account") : _("New Account"), 560, 420);
    if (!g->d) {
        free(g);
        return NULL;
    }
    g->filling = 1;
    MgfWidget *col = mgf_vbox(g->d), *tabs = mgf_tabs(col);
    mgf_set_stretch(tabs, 1);
    MgfWidget *page = mgf_tabs_add(tabs, _("&You")), *form = mgf_form(page);
    mgf_form_row(form, _("Your &name:"), g->name = mgf_lineedit(form, a ? a->name : ""));
    mgf_form_row(form, _("&Address:"), g->address = mgf_lineedit(form, a ? a->address : ""));
    mgf_form_row(form, _("&Password:"), g->password = mgf_lineedit(form, a ? a->in.password : ""));
    mgf_lineedit_set_password(g->password, 1);
    mgf_form_row(form, _("P&rovider:"), g->provider = mgf_combobox(form));
    for (int i = 0; i < NPRESETS; i++) mgf_combo_add(g->provider, presets[i].name ? presets[i].name : _("Another one"));
    g->note = mgf_label(page, "");
    mgf_label_set_wrap(g->note, 3);
    mgf_label(page, _("&Signature, under what you write:"));
    g->sign = mgf_textedit(page, a ? a->signature : "");
    mgf_set_stretch(g->sign, 1);

    page = mgf_tabs_add(tabs, _("Ser&vers"));
    for (int k = 0; k < 2; k++) {
        MgfWidget *box = mgf_groupbox(page, k ? _("Sending (SMTP)") : _("Receiving (IMAP)")), *f = mgf_form(box);
        const MailServer *s = a ? k ? &a->out : &a->in : NULL;
        mgf_form_row(f, _("Server:"), g->host[k] = mgf_lineedit(f, s ? s->host : ""));
        mgf_form_row(f, _("Port:"), g->port[k] = mgf_lineedit(f, ""));
        set_number(g->port[k], s ? s->port : k ? 465 : 993);
        mgf_form_row(f, _("Protected by:"), g->security[k] = mgf_combobox(f));
        mgf_combo_add(g->security[k], "TLS");
        mgf_combo_add(g->security[k], "STARTTLS");
        mgf_combo_add(g->security[k], _("Nothing (only on this computer)"));
        mgf_combo_set_current(g->security[k], s ? s->security : MAIL_TLS);
        mgf_on(g->security[k], MGF_CHANGED, on_security, g);
    }
    page = mgf_tabs_add(tabs, _("&More"));
    form = mgf_form(page);
    mgf_form_row(form, _("&User name:"), g->user = mgf_lineedit(form, a && strcmp(a->in.user, a->address) ? a->in.user : ""));
    mgf_lineedit_set_placeholder(g->user, _("the address"));
    int other = a && (strcmp(a->in.user, a->out.user) || strcmp(a->in.password, a->out.password));
    mgf_form_row(form, _("For sending, &another one:"), g->out_user = mgf_lineedit(form, other ? a->out.user : ""));
    mgf_lineedit_set_placeholder(g->out_user, _("the same"));
    mgf_form_row(form, _("Its pass&word:"), g->out_password = mgf_lineedit(form, other ? a->out.password : ""));
    mgf_lineedit_set_password(g->out_password, 1);
    g->copy = mgf_checkbox(page, _("Put a &copy of sent messages into the Sent folder"), a ? a->copy : 1);
    MgfWidget *l = mgf_label(page, _("Some servers (Gmail) do that by themselves."));
    mgf_label_set_wrap(l, 2);

    MgfWidget *row = mgf_hbox(col);
    g->state = mgf_label(row, "");
    mgf_set_stretch(g->state, 1);
    g->ok = mgf_button(row, _("OK"));
    mgf_button_set_default(g->ok, 1);
    mgf_on(g->ok, MGF_CLICKED, on_ok, g);
    MgfWidget *no = mgf_button(row, _("Cancel"));
    mgf_button_set_cancel(no, 1);
    mgf_on(no, MGF_CLICKED, on_cancel, g);
    mgf_on(g->d, MGF_CLOSE, on_close, g);
    mgf_on(g->provider, MGF_CHANGED, on_provider, g);
    mgf_on(g->address, MGF_CHANGED, on_address, g);

    int p = 0;
    while (p < NPRESETS - 1 && !(a && !strcmp(a->in.host, presets[p].imap))) p++;
    mgf_combo_set_current(g->provider, p);
    use_preset(g, p, 0);
    g->chosen = a != NULL;
    g->filling = 0;
    mgf_set_focus(g->name);

    struct account *out = NULL;
    if (mgf_dialog_run(g->d) == 1) {
        MailServer was = a ? a->in : (MailServer){ 0 };
        char dir[450];
        struct stat st;
        int id = 1;
        while (account_by_id(id) || (account_dir(id, dir, sizeof dir), stat(dir, &st) == 0)) id++;
        out = a ? a : calloc(1, sizeof *out);
        int read = out && read_dialog(g, out) == 0;
        /* Another mailbox: the copies and what waits belong to the former one. */
        if (read && a && (strcasecmp(was.host, a->in.host) || strcmp(was.user, a->in.user))) a->id = id;
        memset(&was, 0, sizeof was);
        if (read && !a) {
            struct account **last = &accounts;
            out->id = id;
            while (*last) last = &(*last)->next;
            *last = out;
        }
        if (accounts_save() != 0) complain(owner, _("The accounts could not be saved: %s"), strerror(errno));
    }
    mgf_close(g->d);
    free(g);
    return out;
}

/* ---- The list of them ------------------------------------------------------------------------------ */

static MgfWidget *list_dialog, *list;
static int list_changed;

static void fill(void)
{
    mgf_list_clear(list);
    for (struct account *a = accounts; a; a = a->next) mgf_list_set_data(list, mgf_list_add(list, a->address), a);
    if (accounts) mgf_list_set_current(list, 0);
}
static void on_add(MgfWidget *w, void *data)
{
    (void)w, (void)data;
    if (account_dialog(list_dialog, NULL)) {
        list_changed = 1;
        fill();
    }
}
static void on_edit(MgfWidget *w, void *data)
{
    int i = mgf_list_current(list);
    (void)w, (void)data;
    if (i >= 0 && account_dialog(list_dialog, mgf_list_data(list, i))) {
        list_changed = 1;
        fill();
    }
}
static void on_remove(MgfWidget *w, void *data)
{
    int i = mgf_list_current(list);
    char q[500];
    (void)w, (void)data;
    if (i < 0)
        return;
    struct account *a = mgf_list_data(list, i);
    snprintf(q, sizeof q, _("Remove the account %s from Mail? The messages stay on the server; their copy on this computer goes."), a->address);
    if (!sure(list_dialog, q))
        return;
    for (struct account **p = &accounts; *p; p = &(*p)->next)
        if (*p == a) {
            *p = a->next;
            break;
        }
    worker_stop(a->worker);
    account_gone(a);
    free(a->folders);
    memset(a, 0, sizeof *a);
    free(a);
    if (accounts_save() != 0) complain(list_dialog, _("The accounts could not be saved: %s"), strerror(errno));
    list_changed = 1;
    fill();
}
static void on_done(MgfWidget *w, void *data) { (void)w, (void)data; mgf_dialog_done(list_dialog, 0); }

void accounts_dialog(MgfWidget *owner)
{
    list_dialog = mgf_dialog(owner, _("Accounts"), 420, 280);
    if (!list_dialog)
        return;
    list_changed = 0;
    MgfWidget *col = mgf_vbox(list_dialog);
    list = mgf_listbox(col);
    mgf_set_stretch(list, 1);
    mgf_on(list, MGF_ACTIVATED, on_edit, NULL);
    MgfWidget *row = mgf_hbox(col);
    mgf_on(mgf_button(row, _("&Add...")), MGF_CLICKED, on_add, NULL);
    mgf_on(mgf_button(row, _("&Change...")), MGF_CLICKED, on_edit, NULL);
    mgf_on(mgf_button(row, _("&Remove")), MGF_CLICKED, on_remove, NULL);
    mgf_spacer(row);
    MgfWidget *b = mgf_button(row, _("Close"));
    mgf_button_set_cancel(b, 1);
    mgf_on(b, MGF_CLICKED, on_done, NULL);
    fill();
    mgf_dialog_run(list_dialog);
    mgf_close(list_dialog);
    if (list_changed) accounts_changed();
}
