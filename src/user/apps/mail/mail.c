/*
 * mail - Mail: electronic mail over IMAP and SMTP (docs/mail.md), on MGF.
 *
 *   mail                       the window
 *   mail mailto:ann@x.org      and a message begun
 *   mail FILE.eml              a message in a file
 *   mail --test                checks, on windows never shown
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <locale.h>
#include <pwd.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "app.h"
#include "clip.h"
#include "gfx.h"

#define APP N_("Mail")

const size_t posix_stack_size = 4u << 20;
extern char **environ;

MgfWidget *win;
struct account *current;

static MgfWidget *status, *tree, *list, *search, *headbox, *h_from, *h_to, *h_subject, *h_date, *picbar, *filebar, *files, *filelabel, *upper, *side;
static MgfMenuItem *i_threads, *i_plain;
static char folder[256] = "INBOX";      /* the one shown, of `current` */
static int folder_role = MAIL_INBOX;

/* The folder's copy, read; rows: what the list shows of it. */
static MailStore *store;
struct row { int at; int depth; };
static struct row *rows;
static int nrows;
static int by_thread = 1, plain_text;
static uint32_t *found;                 /* the server's answer to a search */
static int nfound, searching;
static char looking[200];               /* what is searched for; "" */

static uint32_t reading;                /* the message shown, 0: none */
static int serial, searches, wait_timer, only_view;
static int draft_wanted;                /* `reading` is to be written on when it comes */
static int asking;                      /* a dialog is about what is shown: that stays until it is done */
static struct count { int account, unseen; char folder[256]; struct count *next; } *counts;

/* ---- Small things ------------------------------------------------------------------------ */

void say(const char *format, ...)
{
    char t[500];
    va_list ap;
    va_start(ap, format);
    vsnprintf(t, sizeof t, format, ap);
    va_end(ap);
    if (status) mgf_statusbar_message(status, t);
}

int testing;
static char told[600];                  /* what a test would have been asked or told */
static int test_answer = 1;

void complain(MgfWidget *w, const char *format, ...)
{
    va_list ap;
    va_start(ap, format);
    vsnprintf(told, sizeof told, format, ap);
    va_end(ap);
    if (!testing) mgf_message(w, "error", "ok", told);
}

int sure(MgfWidget *w, const char *question)
{
    snprintf(told, sizeof told, "%.599s", question);
    return testing ? test_answer : mgf_message(w, "warning", "yesno", question) == 0;
}

const char *base(const char *path)
{
    const char *s = strrchr(path, '/');
    return s ? s + 1 : path;
}

void date_text(int64_t date, int brief, char *out, size_t n)
{
    time_t t = (time_t)date, now = time(NULL);
    struct tm a, b;
    *out = '\0';
    if (!date || !localtime_r(&t, &a) || !localtime_r(&now, &b))
        return;
    if (brief && a.tm_year == b.tm_year && a.tm_yday == b.tm_yday) snprintf(out, n, "%02d:%02d", a.tm_hour, a.tm_min);
    else if (brief) snprintf(out, n, "%04d-%02d-%02d", a.tm_year + 1900, a.tm_mon + 1, a.tm_mday);
    else snprintf(out, n, "%04d-%02d-%02d %02d:%02d", a.tm_year + 1900, a.tm_mon + 1, a.tm_mday, a.tm_hour, a.tm_min);
}

void safe_name(const char *name, char *out, size_t n)
{
    size_t o = 0;
    for (const char *s = name; *s && o + 1 < n && o < 100; s++) {
        unsigned char c = (unsigned char)*s;
        out[o] = c < 32 || c == 127 || strchr("/\\:*?\"<>|", c) || (c == '.' && o == 0) ? '_' : (char)c;
        o++;
    }
    while (o && ((unsigned char)out[o - 1] & 0xC0) == 0x80 && ((unsigned char)name[o] & 0xC0) == 0x80) o--;     /* (cut in a letter) */
    out[o] = '\0';
    if (!o) snprintf(out, n, "%s", "file");
}

static int write_file(const char *path, const char *data, size_t n)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    FILE *f = fd < 0 ? NULL : fdopen(fd, "wb");
    if (!f) {
        if (fd >= 0) close(fd);
        return -1;
    }
    int bad = fwrite(data, 1, n, f) != n;
    return fclose(f) != 0 || bad ? -1 : 0;
}

/* The program's temporary directory: only for its user, gone at the end. */
static char temp_dir[100];
static int temp_files;
static int temp_ready(void)
{
    if (!*temp_dir) {
        strcpy(temp_dir, "/tmp/mail-XXXXXX");
        if (!mkdtemp(temp_dir)) {
            *temp_dir = '\0';
            return -1;
        }
    }
    return 0;
}

static const char *part_name(const MailPart *p)         /* an invitation often has none */
{
    return *p->name ? p->name : !strcmp(p->type, "text/calendar") ? "invitation.ics" : _("attachment");
}

int part_to_file(const MailMsg *m, int part, char *out, size_t n)
{
    MailPart p;
    char name[120], dir[130];
    size_t size;
    if (temp_ready() != 0 || mail_part(m, part, &p) != 0)
        return -1;
    safe_name(part_name(&p), name, sizeof name);
    snprintf(dir, sizeof dir, "%s/%d", temp_dir, ++temp_files);         /* (names may come twice) */
    if (mkdir(dir, 0700) != 0)
        return -1;
    snprintf(out, n, "%s/%s", dir, name);
    char *data = mail_part_data(m, part, &size);
    int bad = !data || write_file(out, data, size) != 0;
    free(data);
    return bad ? -1 : 0;
}

static void temp_clean(void)
{
    if (!*temp_dir)
        return;
    pid_t pid;
    char *argv[] = { "rm", "-r", "-f", temp_dir, NULL };
    posix_spawn(&pid, "/bin/rm", NULL, NULL, argv, environ);
}

/* Those that were started and have ended are let go. */
#define STARTED 32
static pid_t started[STARTED];
static void reap(void)
{
    int code;
    for (int i = 0; i < STARTED; i++)
        if (started[i] && waitpid(started[i], &code, WNOHANG) != 0) started[i] = 0;
}

static void run(const char *program, const char *a, const char *b)
{
    pid_t pid;
    char *argv[] = { (char *)(uintptr_t)base(program), (char *)(uintptr_t)a, (char *)(uintptr_t)b, NULL };
    if (posix_spawn(&pid, program, NULL, NULL, argv, environ) != 0) {
        complain(win, _("%s cannot be started."), program);
        return;
    }
    for (int i = 0; i < STARTED; i++)
        if (!started[i]) {
            started[i] = pid;
            break;
        }
}

/* ---- Unread messages, by folder --------------------------------------------------------------- */

static struct count *count_of(int account, const char *raw)
{
    for (struct count *c = counts; c; c = c->next)
        if (c->account == account && !strcmp(c->folder, raw))
            return c;
    return NULL;
}

static const char *folder_title(const MailFolder *f)
{
    static const char *const roles[] = { NULL, N_("Inbox"), N_("Sent"), N_("Drafts"), N_("Trash"), N_("Junk"), N_("Archive"), N_("All Mail") };
    if (f->role > 0 && f->role < 8)
        return _(roles[f->role]);
    const char *s = f->separator ? strrchr(f->name, f->separator) : NULL;
    return s && s[1] ? s + 1 : f->name;
}

static void item_text(const struct account *a, const MailFolder *f, char *out, size_t n)
{
    const struct count *c = count_of(a->id, f->raw);
    if (c && c->unseen && f->role != MAIL_SENT && f->role != MAIL_DRAFTS && f->role != MAIL_TRASH) snprintf(out, n, "%s (%d)", folder_title(f), c->unseen);
    else snprintf(out, n, "%s", folder_title(f));
}

static void retitle(MgfTreeItem *i, const struct account *a)
{
    char t[300];
    for (; i; i = mgf_tree_next_sibling(i)) {
        const MailFolder *f = mgf_tree_data(i);
        if (f) {
            item_text(a, f, t, sizeof t);
            if (strcmp(t, mgf_tree_text(i))) mgf_tree_set_text(tree, i, t);
        }
        retitle(mgf_tree_first_child(tree, i), a);
    }
}

static void set_unseen(int account, const char *raw, int n)
{
    struct count *c = count_of(account, raw);
    if (!c) {
        c = calloc(1, sizeof *c);
        if (!c)
            return;
        c->account = account;
        snprintf(c->folder, sizeof c->folder, "%s", raw);
        c->next = counts;
        counts = c;
    }
    c->unseen = n;
    MgfTreeItem *i = mgf_tree_first_child(tree, NULL);
    for (struct account *a = accounts; a && i; a = a->next, i = mgf_tree_next_sibling(i))
        if (a->id == account) retitle(mgf_tree_first_child(tree, i), a);
}

/* ---- The folders' tree ---------------------------------------------------------------------------- */

static int filling_tree;

static int folder_order(const void *x, const void *y)
{
    const MailFolder *a = x, *b = y;
    int ra = a->role ? a->role : 99, rb = b->role ? b->role : 99;
    return ra != rb ? ra - rb : mgf_compare_natural(a->name, b->name);
}

static void fill_tree(void)
{
    MgfTreeItem *here = NULL;
    char t[300];
    filling_tree = 1;
    mgf_tree_clear(tree);
    for (struct account *a = accounts; a; a = a->next) {
        if (!a->nfolders && (a->folders = calloc(1, sizeof *a->folders)) != NULL) {     /* nothing known yet */
            a->nfolders = 1;
            strcpy(a->folders->name, "INBOX");
            strcpy(a->folders->raw, "INBOX");
            a->folders->role = MAIL_INBOX;
        }
        MgfTreeItem *top = mgf_tree_add(tree, NULL, a->address);
        MgfTreeItem **items = calloc((size_t)a->nfolders + 1, sizeof *items);
        for (int i = 0; items && i < a->nfolders; i++) {
            const MailFolder *f = &a->folders[i];
            MgfTreeItem *under = top;
            /* Under the folder whose name its own begins with. */
            size_t best = 0;
            for (int k = 0; k < i && !f->role; k++) {
                size_t n = strlen(a->folders[k].name);
                if (n > best && f->separator && f->name[n] == f->separator && !strncmp(f->name, a->folders[k].name, n)) {
                    under = items[k];
                    best = n;
                }
            }
            item_text(a, f, t, sizeof t);
            items[i] = mgf_tree_add(tree, under, t);
            mgf_tree_set_data(items[i], (void *)(uintptr_t)f);
            if (a == current && !strcmp(f->raw, folder)) here = items[i];
        }
        free(items);
        mgf_tree_expand(tree, top, 1);
    }
    if (here) mgf_tree_set_current(tree, here);
    filling_tree = 0;
}

/* ---- The list ----------------------------------------------------------------------------------------- */

static MailHead *head(int row) { return store && row >= 0 && row < nrows ? store_head(store, rows[row].at) : NULL; }

static const char *person(const MailHead *h)
{
    static char t[300];
    const char *l = folder_role == MAIL_SENT || folder_role == MAIL_DRAFTS ? h->to : h->from;
    MailAddress a;
    if (mail_address(l, 0, &a) != 0)
        return l;
    snprintf(t, sizeof t, "%s", *a.name ? a.name : a.address);
    return t;
}

static const char *cell(MgfWidget *w, int row, int col, void *data)
{
    static char t[700];
    const MailHead *h = head(row);
    (void)w, (void)data;
    if (!h)
        return "";
    switch (col) {
    case 1: return person(h);
    case 2:
        snprintf(t, sizeof t, "%s%.600s", rows[row].depth ? "     " : "", *h->subject ? h->subject : _("(no subject)"));
        return t;
    case 3: date_text(h->date, 1, t, sizeof t); return t;
    case 4: snprintf(t, sizeof t, h->size < 10 << 20 ? _("%u KB") : _("%u MB"), h->size < 10 << 20 ? (h->size + 1023) >> 10 : h->size >> 20); return t;
    }
    return "";
}

static int strong(MgfWidget *w, int row, void *data)
{
    const MailHead *h = head(row);
    (void)w, (void)data;
    return h && !(h->flags & MAIL_SEEN);
}

/* The marks before a message: flagged, answered, with files; as RGBA. */
static const uint8_t *icon(MgfWidget *w, int row, int *width, int *height, void *data)
{
    enum { S = 11, W = 3 * (S + 2) };
    static uint8_t px[8][S * W * 4];
    static int made;
    static const char *const marks[3][S] = {
        { "     #     ", "    ###    ", "    ###    ", "###########", " ######### ", "  #######  ", "   #####   ", "  #######  ", "  ### ###  ", " ##     ## ", "           " },
        { "    #      ", "   ##      ", "  ########  ", " ##########", "  #########", "   ##   ###", "    #    ##", "         ##", "        ## ", "       ##  ", "           " },
        { "     ###   ", "    #   #  ", "    # # #  ", "    # # #  ", "    # # #  ", "    # # #  ", "    # # #  ", "    # # #  ", "    #  #   ", "     ##    ", "           " },
    };
    static const uint32_t color[3] = { 0xE0A000, 0x3070C0, 0x707070 };
    const MailHead *h = head(row);
    (void)w, (void)data;
    if (!made) {
        for (int k = 0; k < 8; k++)
            for (int m = 0; m < 3; m++)
                for (int y = 0; y < S && k >> m & 1; y++)
                    for (int x = 0; x < S; x++)
                        if (marks[m][y][x] == '#') {
                            uint8_t *p = px[k] + (y * W + m * (S + 2) + x) * 4;
                            p[0] = (uint8_t)(color[m] >> 16);
                            p[1] = (uint8_t)(color[m] >> 8);
                            p[2] = (uint8_t)color[m];
                            p[3] = 255;
                        }
        made = 1;
    }
    if (!h)
        return NULL;
    *width = W;
    *height = S;
    return px[(h->flags & MAIL_FLAGGED ? 1 : 0) | (h->flags & MAIL_ANSWERED ? 2 : 0) | (h->flags & MAIL_FILES ? 4 : 0)];
}

static int sort_col = 3, sort_down = 1;
static int row_order(const void *x, const void *y)
{
    const MailHead *a = store_head(store, ((const struct row *)x)->at), *b = store_head(store, ((const struct row *)y)->at);
    int r = 0;
    if (sort_col == 1) {
        char t[300];
        snprintf(t, sizeof t, "%s", person(a));
        r = mgf_compare_natural(t, person(b));
    } else if (sort_col == 2) {
        const char *s = a->subject, *u = b->subject;
        while (!strncasecmp(s, "re: ", 4)) s += 4;
        while (!strncasecmp(u, "re: ", 4)) u += 4;
        r = mgf_compare_natural(s, u);
    } else if (sort_col == 4) {
        r = a->size < b->size ? -1 : a->size > b->size;
    }
    if (!r) r = a->date < b->date ? -1 : a->date > b->date ? 1 : a->uid < b->uid ? -1 : a->uid > b->uid;
    return sort_down ? -r : r;
}

/* Conversations: messages which name each other. Each gets the number of
   the group it is in (a group is known by one of its rows). */
struct id { const char *s; size_t n; int row; };
static int id_order(const void *x, const void *y)
{
    const struct id *a = x, *b = y;
    int r = memcmp(a->s, b->s, a->n < b->n ? a->n : b->n);
    return r ? r : a->n < b->n ? -1 : a->n > b->n;
}
static int group(int *of, int i)
{
    while (of[i] != i) i = of[i] = of[of[i]];
    return i;
}

struct conversation { int first; int64_t newest; };
static const int *group_of;
static const int64_t *newest_of;
static int thread_order(const void *x, const void *y)
{
    const struct row *a = x, *b = y;
    int ga = group_of[a->at], gb = group_of[b->at];
    if (ga != gb) {
        int64_t d = newest_of[ga] - newest_of[gb];
        int r = d < 0 ? -1 : d > 0 ? 1 : ga - gb;
        return sort_down ? -r : r;
    }
    const MailHead *p = store_head(store, a->at), *q = store_head(store, b->at);
    return p->date < q->date ? -1 : p->date > q->date ? 1 : p->uid < q->uid ? -1 : 1;
}

static void order_threads(void)
{
    int all = store_count(store), n = 0, cap = all * 2 + 16;
    struct id *ids = malloc((size_t)cap * sizeof *ids);
    int *of = malloc((size_t)(all + 1) * sizeof *of);
    int64_t *newest = calloc((size_t)all + 1, sizeof *newest);
    if (!ids || !of || !newest) goto out;
    for (int i = 0; i < all; i++) of[i] = i;
    for (int r = 0; r < nrows; r++) {
        const MailHead *h = store_head(store, rows[r].at);
        const char *const lists[] = { h->id, h->refs };
        for (int k = 0; k < 2; k++)
            for (const char *s = lists[k]; (s = strchr(s, '<')) != NULL;) {
                size_t len = strcspn(s, ">");
                if (n == cap) {
                    struct id *p = realloc(ids, (size_t)cap * 2 * sizeof *p);
                    if (!p) goto out;
                    ids = p;
                    cap *= 2;
                }
                if (len > 3) ids[n++] = (struct id){ s, len, rows[r].at };
                s += len;
            }
    }
    qsort(ids, (size_t)n, sizeof *ids, id_order);
    for (int i = 1; i < n; i++)
        if (!id_order(&ids[i - 1], &ids[i])) of[group(of, ids[i].row)] = group(of, ids[i - 1].row);
    for (int r = 0; r < nrows; r++) {
        int g = group(of, rows[r].at);
        const MailHead *h = store_head(store, rows[r].at);
        if (h->date > newest[g]) newest[g] = h->date;
    }
    for (int r = 0; r < nrows; r++) of[rows[r].at] = group(of, rows[r].at);
    group_of = of;
    newest_of = newest;
    qsort(rows, (size_t)nrows, sizeof *rows, thread_order);
    for (int r = 0; r < nrows; r++) rows[r].depth = r > 0 && of[rows[r].at] == of[rows[r - 1].at];
out:
    free(ids);
    free(of);
    free(newest);
}

static int is_found(const MailHead *h)
{
    if (!*looking || strcasestr(h->from, looking) || strcasestr(h->to, looking) || strcasestr(h->subject, looking))
        return 1;
    for (int i = 0; i < nfound; i++)
        if (found[i] == h->uid)
            return 1;
    return 0;
}

/* What the user did and the server does not know yet: messages moved or
   deleted are not listed, marks are as they were made. */
static uint32_t *gone;                  /* in order */
static int ngone;

static int uid_order(const void *x, const void *y)
{
    uint32_t a = *(const uint32_t *)x, b = *(const uint32_t *)y;
    return a < b ? -1 : a > b;
}
static int is_gone(uint32_t uid) { return ngone && bsearch(&uid, gone, (size_t)ngone, sizeof *gone, uid_order) != NULL; }

static void waits(void *data, const struct job *j)
{
    (void)data;
    if (j->validity && j->validity != store_validity(store))
        return;
    if (j->what == J_MARK) {
        for (int i = 0; i < j->n; i++) {
            MailHead *h = store_head(store, store_find(store, j->uids[i]));
            if (h) h->flags = j->on ? h->flags | j->flags : h->flags & ~j->flags;
        }
        return;
    }
    uint32_t *t = realloc(gone, (size_t)(ngone + j->n) * sizeof *t);
    if (!t)
        return;
    gone = t;
    memcpy(gone + ngone, j->uids, (size_t)j->n * sizeof *gone);
    ngone += j->n;
}

static void look_waiting(void)
{
    ngone = 0;
    if (!store || !current)
        return;
    worker_waiting(current->worker, folder, waits, NULL);
    if (ngone) qsort(gone, (size_t)ngone, sizeof *gone, uid_order);
}

static void show_state(void)
{
    if (!current)
        return;
    int unseen = 0;
    for (int i = 0; store && i < store_count(store); i++) unseen += !(store_head(store, i)->flags & MAIL_SEEN);
    char t[400];
    for (int i = 0; i < ngone; i++) {   /* (on their way out) */
        const MailHead *h = store ? store_head(store, store_find(store, gone[i])) : NULL;
        unseen -= h && !(h->flags & MAIL_SEEN);
    }
    if (*looking) snprintf(t, sizeof t, ngettext("%d message found", "%d messages found", (unsigned)nrows), nrows);
    else snprintf(t, sizeof t, ngettext("%d message, %d unread", "%d messages, %d unread", (unsigned)nrows), nrows, unseen);
    if (*current->trouble) say(_("%s. Not connected: %s"), t, current->trouble);
    else say("%s", t);
}

/* The rows anew: filtered, in order. The chosen message stays chosen. */
static int filling_list;
static void fill_list(void)
{
    int n = store ? store_count(store) : 0;
    look_waiting();
    const MailHead *was = head(mgf_list_current(list));
    uint32_t uid = was ? was->uid : 0;
    filling_list = 1;
    free(rows);
    rows = malloc((size_t)(n + 1) * sizeof *rows);
    nrows = 0;
    for (int i = 0; rows && i < n; i++)
        if (is_found(store_head(store, i)) && !is_gone(store_head(store, i)->uid)) rows[nrows++] = (struct row){ i, 0 };
    if (by_thread && sort_col == 3) order_threads();
    else if (nrows) qsort(rows, (size_t)nrows, sizeof *rows, row_order);
    mgf_list_set_virtual(list, nrows, cell, NULL);
    for (int r = 0; uid && r < nrows; r++)
        if (head(r)->uid == uid) {
            mgf_list_set_current(list, r);
            break;
        }
    filling_list = 0;
    show_state();
}

/* Read the folder's copy from the disk again. */
static void load_folder(void)
{
    char dir[512];
    MailStore *old = store;
    uint32_t uid = 0;
    if (!current)
        return;
    int row = mgf_list_current(list);
    if (head(row)) uid = head(row)->uid;
    folder_dir(current, folder, dir, sizeof dir);
    store = store_open(dir);
    /* The same messages: only their marks may be others. */
    int same = old && store && store_count(old) == store_count(store) && store_validity(old) == store_validity(store);
    for (int i = 0; same && i < store_count(store); i++) same = store_head(old, i)->uid == store_head(store, i)->uid;
    if (same) {
        store_close(old);
        look_waiting();
        mgf_update(list);
        show_state();
        return;
    }
    nrows = 0;                          /* (they are of the old one) */
    mgf_list_set_virtual(list, 0, cell, NULL);
    store_close(old);
    fill_list();
    if (!uid)
        return;
    filling_list = 1;
    int at = -1;
    for (int r = 0; r < nrows; r++)
        if (head(r)->uid == uid) at = r;
    if (at >= 0) mgf_list_set_current(list, at);
    else if (nrows) mgf_list_set_current(list, row < nrows ? row : nrows - 1);
    filling_list = 0;
}

/* ---- The message shown --------------------------------------------------------------------------------- */

static void show_heads(void)
{
    MailMsg *m = view_current();
    char t[700], when[60];
    mgf_set_visible(headbox, m != NULL);
    int n = 0;
    MailPart p;
    mgf_combo_clear(files);
    for (int i = 0; m && mail_part(m, i, &p) == 0; i++)
        if (p.attachment) {
            size_t size = 0;
            free(mail_part_data(m, i, &size));
            snprintf(t, sizeof t, "%.400s (%lu KB)", *p.name || !strcmp(p.type, "text/calendar") ? part_name(&p) : p.type, (unsigned long)((size + 1023) / 1024));
            mgf_combo_add(files, t);
            n++;
        }
    if (n) mgf_combo_set_current(files, 0);
    snprintf(t, sizeof t, ngettext("%d attachment:", "%d attachments:", (unsigned)n), n);
    mgf_set_text(filelabel, t);
    mgf_set_visible(filebar, n > 0);
    mgf_set_visible(picbar, view_remote() > 0);
    if (m) {
        mgf_set_text(h_subject, *mail_header(m, "Subject") ? mail_header(m, "Subject") : _("(no subject)"));
        mgf_set_text(h_from, mail_header(m, "From"));
        snprintf(t, sizeof t, "%.330s%s%.330s", mail_header(m, "To"), *mail_header(m, "Cc") ? ", " : "", mail_header(m, "Cc"));
        mgf_set_text(h_to, t);
        date_text(mail_date(m), 0, when, sizeof when);
        mgf_set_text(h_date, when);
    }
    mgf_layout(win);
}

static void show_message(MailMsg *m)
{
    view_message(m);
    show_heads();
}

/* Flags of messages: here at once, on the server when it can be. */
void mark_messages(const struct account *a, const char *f, uint32_t validity, const uint32_t *uids, int n, int flags, int on)
{
    if (a == current && !strcmp(f, folder) && store && store_validity(store) == validity) {
        for (int i = 0; i < n; i++) {
            int k = store_find(store, uids[i]);
            if (k < 0)
                continue;
            MailHead *h = store_head(store, k);
            h->flags = on ? h->flags | flags : h->flags & ~flags;       /* (not saved from here: the worker's) */
        }
        int unseen = 0;
        for (int i = 0; i < store_count(store); i++) unseen += !(store_head(store, i)->flags & MAIL_SEEN);
        set_unseen(a->id, folder, unseen);
        mgf_update(list);
        show_state();
    }
    struct job *j = job_new(J_MARK, f, uids, n);
    if (!j)
        return;
    j->flags = flags;
    j->on = on;
    j->validity = validity;
    worker_do(a->worker, j);
}

static uint32_t validity(void) { return store ? store_validity(store) : 0; }
static void answer_with(int how);

static void take_message(char *raw, size_t n)
{
    MailMsg *m = raw ? mail_parse(raw, n) : NULL;
    free(raw);
    if (!m) {
        view_say(_("The message could not be read."));
        show_heads();
        return;
    }
    show_message(m);
    int i = store ? store_find(store, reading) : -1;
    if (i >= 0 && !(store_head(store, i)->flags & MAIL_SEEN)) mark_messages(current, folder, validity(), &reading, 1, MAIL_SEEN, 1);
    if (draft_wanted && folder_role == MAIL_DRAFTS) {
        draft_wanted = 0;
        answer_with(C_DRAFT);
    }
}

static void read_now(void *data)
{
    const MailHead *h = head(mgf_list_current(list));
    size_t n = 0;
    (void)data;
    wait_timer = 0;
    if (asking) {
        wait_timer = mgf_timer(300, 0, read_now, NULL);
        return;
    }
    draft_wanted = 0;
    if (!h || !current) {
        reading = 0;
        show_message(NULL);
        return;
    }
    if (h->uid == reading && view_current())
        return;
    reading = h->uid;
    serial++;
    char *raw = store_message(store, h->uid, &n);
    if (raw) {
        take_message(raw, n);
        return;
    }
    if (!current->worker || *current->trouble) {
        view_say(_("This message is not on this computer, and there is no connection."));
        show_heads();
        if (!current->worker) return;
    } else {
        view_say(_("Getting the message..."));
        show_heads();
    }
    struct job *j = job_new(J_GET, folder, &h->uid, 1);
    if (!j)
        return;
    j->serial = serial;
    j->validity = validity();
    worker_do(current->worker, j);
}

/* The current row changed: read it when the keys rest. */
static void on_row(MgfWidget *w, void *data)
{
    (void)w, (void)data;
    if (filling_list)
        return;
    if (wait_timer) mgf_timer_stop(wait_timer);
    wait_timer = mgf_timer(120, 0, read_now, NULL);
}

/* ---- Folders and searching ---------------------------------------------------------------------------------- */

static void end_search(void)
{
    looking[0] = '\0';
    free(found);
    found = NULL;
    nfound = 0;
    searching = 0;
}

static void open_folder(struct account *a, const MailFolder *f)
{
    if (f->closed)
        return;
    current = a;
    snprintf(folder, sizeof folder, "%s", f->raw);
    folder_role = f->role;
    end_search();
    mgf_set_text(search, "");
    store_close(store);
    store = NULL;
    ngone = 0;
    nrows = 0;
    mgf_list_set_virtual(list, 0, cell, NULL);
    reading = 0;
    show_message(NULL);
    load_folder();
    worker_do(a->worker, job_new(J_SYNC, folder, NULL, 0));
    char t[700];
    /* TRANSLATORS: the window's title: the folder, the account */
    snprintf(t, sizeof t, _("%s - %s - Mail"), folder_title(f), a->address);
    mgf_set_text(win, t);
}

static struct account *account_of(MgfTreeItem *i)
{
    MgfTreeItem *t = mgf_tree_first_child(tree, NULL), *up;
    while ((up = mgf_tree_parent(i)) != NULL) i = up;
    struct account *a = accounts;
    for (; a && t && t != i; t = mgf_tree_next_sibling(t)) a = a->next;
    return a;
}

static void on_folder(MgfWidget *w, void *data)
{
    MgfTreeItem *i = mgf_tree_current(tree);
    (void)w, (void)data;
    if (filling_tree || !i || !mgf_tree_data(i))
        return;
    struct account *a = account_of(i);
    const MailFolder *f = mgf_tree_data(i);
    if (a && (a != current || strcmp(f->raw, folder))) open_folder(a, f);
}

static void on_search(MgfWidget *w, void *data)
{
    (void)w, (void)data;
    if (!current)
        return;
    end_search();
    snprintf(looking, sizeof looking, "%s", mgf_text(search));
    fill_list();
    if (*looking) {
        struct job *j = job_new(J_SEARCH, folder, NULL, 0);
        if (j && (j->text = strdup(looking)) != NULL) {
            j->serial = searching = ++searches;
            worker_do(current->worker, j);
        }
    }
}
static void on_search_end(MgfWidget *w, void *data)
{
    (void)w, (void)data;
    mgf_set_text(search, "");
    if (*looking) {
        end_search();
        fill_list();
    }
    mgf_set_focus(list);
}

static void on_sorted(MgfWidget *w, void *data)
{
    int down, col = mgf_list_sort_column(w, &down);
    (void)data;
    if (col < 0)
        return;
    sort_col = col ? col : 3;
    sort_down = down;
    fill_list();
}

/* ---- What the menus do ------------------------------------------------------------------------------------------ */

enum { A_NEW = 1000, A_OPEN, A_SAVE, A_CHECK, A_NEW_FOLDER, A_ACCOUNTS, A_QUIT, A_COPY, A_SELECT, A_FIND, A_SEARCH, A_THREADS, A_PLAIN, A_PICTURES_, A_ZOOM_IN, A_ZOOM_OUT, A_ZOOM_1,
       A_SOURCE, A_REPLY, A_REPLY_ALL, A_FORWARD, A_READ, A_UNREAD, A_FLAG, A_ARCHIVE, A_JUNK, A_MOVE, A_DELETE, A_ALL_READ, A_FILE_OPEN, A_FILE_SAVE, A_FILE_SAVE_ALL, A_NEXT, A_COPY_LINK, A_PERSON };

/* The chosen messages: an array to free. */
static uint32_t *chosen(int *n)
{
    uint32_t *u = malloc((size_t)(nrows + 1) * sizeof *u);
    *n = 0;
    for (int i = 0; u && i < nrows; i++)
        if (mgf_list_selected(list, i)) u[(*n)++] = head(i)->uid;
    if (u && !*n && head(mgf_list_current(list))) u[(*n)++] = head(mgf_list_current(list))->uid;
    return u;
}

/* Taken out of the list at once; the worker moves them on the server. */
static void take_out(const uint32_t *uids, int n)
{
    int first = nrows, k = 0;
    uint8_t *gone = calloc((size_t)nrows + 1, 1);
    if (!gone)
        return;
    for (int i = 0; i < nrows; i++)
        for (int m = 0; m < n && !gone[i]; m++)
            if (head(i)->uid == uids[m]) {
                gone[i] = 1;
                if (i < first) first = i;
            }
    for (int i = 0; i < nrows; i++)
        if (!gone[i]) rows[k++] = rows[i];
    free(gone);
    filling_list = 1;
    nrows = k;
    mgf_list_set_virtual(list, nrows, cell, NULL);
    filling_list = 0;
    if (nrows) mgf_list_set_current(list, first < nrows ? first : nrows - 1);
    read_now(NULL);
    show_state();
}

static void move_to(const MailFolder *to)
{
    int n;
    uint32_t *u = chosen(&n);
    struct job *j = u && n && strcmp(to->raw, folder) ? job_new(J_MOVE, folder, u, n) : NULL;
    if (j) {
        snprintf(j->to, sizeof j->to, "%s", to->raw);
        j->validity = validity();
        take_out(u, n);
        worker_do(current->worker, j);
        say(ngettext("%d message moved to %s", "%d messages moved to %s", (unsigned)n), n, folder_title(to));
    }
    free(u);
}

static void delete(void)
{
    const MailFolder *trash = folder_of_role(current, MAIL_TRASH);
    int n;
    if (trash && strcmp(trash->raw, folder)) {
        move_to(trash);
        return;
    }
    uint32_t *u = chosen(&n);
    if (u && n && sure(win, ngettext("Delete this message for good?", "Delete these messages for good?", (unsigned)n))) {
        struct job *j = job_new(J_DELETE, folder, u, n);
        if (j) j->validity = validity();
        take_out(u, n);
        worker_do(current->worker, j);
    }
    free(u);
}

static void move_dialog(void)
{
    /* (The server's list may come, and take the place of this one, while the dialog is open.) */
    int n = current->nfolders;
    MailFolder *folders = malloc((size_t)(n + 1) * sizeof *folders);
    if (!folders)
        return;
    if (n) memcpy(folders, current->folders, (size_t)n * sizeof *folders);
    MgfWidget *d = mgf_dialog(win, _("Move to Folder"), 340, 380);
    if (!d) {
        free(folders);
        return;
    }
    MgfWidget *col = mgf_vbox(d), *l = mgf_listbox(col);
    mgf_set_stretch(l, 1);
    for (int i = 0; i < n; i++) {
        const MailFolder *f = &folders[i];
        if (!f->closed && strcmp(f->raw, folder)) mgf_list_set_data(l, mgf_list_add(l, f->role ? folder_title(f) : f->name), (void *)(uintptr_t)f);
    }
    mgf_list_set_current(l, 0);
    mgf_dialog_buttons(d, col, MGF_OK | MGF_CANCEL);
    mgf_set_focus(l);
    asking++;
    int r = mgf_dialog_run(d), i = mgf_list_current(l);
    asking--;
    MailFolder to = { 0 };
    if (r == 1 && i >= 0) to = *(const MailFolder *)mgf_list_data(l, i);
    mgf_close(d);
    free(folders);
    if (*to.raw) move_to(&to);
}

static void mark_chosen(int flags, int on)
{
    int n;
    uint32_t *u = chosen(&n);
    if (u && n) mark_messages(current, folder, validity(), u, n, flags, on);
    free(u);
}

/* The part of the chosen attachment. */
static int file_part(int which)
{
    MailMsg *m = view_current();
    MailPart p;
    for (int i = 0; m && mail_part(m, i, &p) == 0; i++)
        if (p.attachment && which-- == 0)
            return i;
    return -1;
}

static void save_attachment(int part, const char *path)
{
    size_t n;
    char *data = mail_part_data(view_current(), part, &n);
    if (!data || write_file(path, data, n) != 0) complain(win, _("%.300s could not be written: %s"), path, strerror(errno));
    else say(_("Saved: %.300s"), path);
    free(data);
}

static const char *home(void)
{
    struct passwd *pw = getpwuid(getuid());
    return pw && pw->pw_dir ? pw->pw_dir : "/";
}

static void save_all(void)
{
    char dir[400], path[600], name[120];
    MailPart p;
    asking++;
    int r = mgf_pick_folder(win, home(), dir, sizeof dir);
    asking--;
    if (r != 0)
        return;
    for (int i = 0, part; (part = file_part(i)) >= 0; i++) {
        struct stat st;
        mail_part(view_current(), part, &p);
        safe_name(part_name(&p), name, sizeof name);
        snprintf(path, sizeof path, "%s/%s", dir, name);
        for (int k = 2; stat(path, &st) == 0 && k < 1000; k++) snprintf(path, sizeof path, "%s/%d-%s", dir, k, name);
        save_attachment(part, path);
    }
}

static void show_source(void)
{
    char path[200];
    size_t n = 0;
    char *raw = reading && store ? store_message(store, reading, &n) : NULL;
    if (raw && temp_ready() == 0) {
        snprintf(path, sizeof path, "%s/source-%u.txt", temp_dir, (unsigned)reading);
        if (write_file(path, raw, n) == 0) run("/bin/open", path, NULL);
    }
    free(raw);
}

static void open_eml(const char *path)
{
    struct stat st;
    FILE *f = fopen(path, "rb");
    char *raw = f && fstat(fileno(f), &st) == 0 && st.st_size < 64 << 20 ? malloc((size_t)st.st_size + 1) : NULL;
    size_t n = raw ? fread(raw, 1, (size_t)st.st_size, f) : 0;
    if (f) fclose(f);
    if (!raw) {
        complain(win, _("%.300s could not be read."), path);
        return;
    }
    filling_list = 1;                   /* (nothing else is to be shown because of it) */
    if (store) mgf_list_set_current(list, -1);
    filling_list = 0;
    if (wait_timer) mgf_timer_stop(wait_timer);
    wait_timer = 0;
    serial++;                           /* nor one still on its way */
    reading = 0;
    MailMsg *m = mail_parse(raw, n);
    free(raw);
    show_message(m);
    say("%.300s", path);
}

/* The next message not read, or on in this one. */
static void next_unread(void)
{
    if (view_current() && !view_at_end()) {
        view_page_down();
        return;
    }
    int from = mgf_list_current(list);
    for (int k = 1; k <= nrows; k++) {
        int i = (from + k) % nrows;
        if (!(head(i)->flags & MAIL_SEEN)) {
            mgf_list_set_current(list, i);
            return;
        }
    }
    say("%s", _("There is no other unread message here"));
}

static void answer_with(int how)
{
    MailMsg *m = view_current();
    if (m) compose(how, current, m, folder, reading, validity());
}

static char link_menu[2100];
static void quit(void)
{
    static int leaving;
    if (leaving)
        return;
    if (compose_waiting() && !sure(win, _("A message is being sent. Quit anyway? Then it may not arrive.")))
        return;
    if (compose_unsaved() && !sure(win, _("There are messages not sent yet. Throw them away?")))
        return;
    /* What was just done here is done on the server too, if it answers soon;
       else at the next start. */
    leaving = 1;
    for (int t = 0, busy = 1; busy && t < 100; t++) {
        busy = 0;
        for (struct account *a = accounts; a; a = a->next) busy |= worker_busy(a->worker);
        if (busy && !t) say("%s", _("Finishing on the server..."));
        if (busy) mgf_process(50);
    }
    mgf_quit(0);
}

static void act(int what)
{
    char path[600], name[120];
    int part;
    switch (what) {
    case A_NEW: compose(C_NEW, current, NULL, NULL, 0, 0); return;
    case A_OPEN:
        if (mgf_open_file(win, ".eml", home(), path, sizeof path) == 0) open_eml(path);
        return;
    case A_ACCOUNTS:
        if (only_view) complain(win, "%s", _("The accounts are changed in the Mail that was started first."));
        else accounts_dialog(win);
        return;
    case A_QUIT: quit(); return;
    case A_COPY: view_copy(); return;
    case A_SELECT: view_select_all(); return;
    case A_FIND:
        if (mgf_input(win, _("Find in the message:"), "", path, sizeof path) == 0) view_find(path);
        return;
    case A_SEARCH: mgf_set_focus(search); return;
    case A_PLAIN:
        plain_text = !plain_text;
        mgf_menu_item_set_checked(i_plain, plain_text);
        view_set_plain(plain_text);
        show_heads();
        return;
    case A_PICTURES_: view_fetch_pictures(); return;
    case A_ZOOM_IN: view_zoom(1); return;
    case A_ZOOM_OUT: view_zoom(-1); return;
    case A_ZOOM_1: view_zoom(0); return;
    case A_PERSON: {
        const char *from = view_current() ? mail_header(view_current(), "From") : "";
        int r = *from ? people_add(from) : -1;
        if (r < 0) say("%s", _("The writer could not be added to the contacts."));
        else say(r ? _("%.200s is in the contacts now.") : _("%.200s is in the contacts already."), from);
        return;
    }
    case A_COPY_LINK: clip_set_text(link_menu, strlen(link_menu)); return;
    case A_REPLY: answer_with(C_REPLY); return;
    case A_REPLY_ALL: answer_with(C_REPLY_ALL); return;
    case A_FORWARD: answer_with(C_FORWARD); return;
    case A_FILE_OPEN:
        part = file_part(mgf_combo_current(files));
        if (part >= 0 && part_to_file(view_current(), part, path, sizeof path) == 0) run("/bin/open", path, NULL);
        return;
    case A_FILE_SAVE: {
        MailPart p;
        char offer[600];
        part = file_part(mgf_combo_current(files));
        if (part < 0 || mail_part(view_current(), part, &p) != 0) return;
        safe_name(part_name(&p), name, sizeof name);
        snprintf(offer, sizeof offer, "%s/%s", home(), name);
        asking++;
        int r = mgf_save_file(win, NULL, offer, path, sizeof path);
        asking--;
        if (r == 0) save_attachment(part, path);
        return;
    }
    case A_FILE_SAVE_ALL: save_all(); return;
    }
    if (!current)
        return;
    switch (what) {
    case A_CHECK:
        for (struct account *a = accounts; a; a = a->next) {
            struct job *j = job_new(J_SYNC, "INBOX", NULL, 0);
            if (j) j->on = 1;           /* also with a password that was refused */
            worker_do(a->worker, j);
        }
        if (strcmp(folder, "INBOX")) worker_do(current->worker, job_new(J_SYNC, folder, NULL, 0));
        say("%s", _("Checking for mail..."));
        break;
    case A_NEW_FOLDER:
        if (mgf_input(win, _("The new folder's name:"), "", path, sizeof path) == 0 && *path) {
            struct job *j = job_new(J_CREATE, "INBOX", NULL, 0);
            if (j) snprintf(j->to, sizeof j->to, "%.255s", path);
            worker_do(current->worker, j);
        }
        break;
    case A_SAVE: {
        size_t n = 0;
        char *raw = reading && store ? store_message(store, reading, &n) : NULL;
        if (raw) {
            char offer[600];
            safe_name(mail_header(view_current(), "Subject"), name, sizeof name);
            snprintf(offer, sizeof offer, "%s/%s.eml", home(), name);
            if (mgf_save_file(win, ".eml", offer, path, sizeof path) == 0 && write_file(path, raw, n) != 0)
                complain(win, _("%.300s could not be written: %s"), path, strerror(errno));
        }
        free(raw);
        break;
    }
    case A_THREADS:
        by_thread = !by_thread;
        mgf_menu_item_set_checked(i_threads, by_thread);
        fill_list();
        break;
    case A_SOURCE: show_source(); break;
    case A_READ: mark_chosen(MAIL_SEEN, 1); break;
    case A_UNREAD: mark_chosen(MAIL_SEEN, 0); break;
    case A_FLAG: {
        const MailHead *h = head(mgf_list_current(list));
        if (h) mark_chosen(MAIL_FLAGGED, !(h->flags & MAIL_FLAGGED));
        break;
    }
    case A_ALL_READ: {
        int n = 0;
        uint32_t *u = malloc((size_t)(nrows + 1) * sizeof *u);
        for (int i = 0; u && i < nrows; i++)
            if (!(head(i)->flags & MAIL_SEEN)) u[n++] = head(i)->uid;
        if (n) mark_messages(current, folder, validity(), u, n, MAIL_SEEN, 1);
        free(u);
        break;
    }
    case A_ARCHIVE:
    case A_JUNK: {
        const MailFolder *f = folder_of_role(current, what == A_JUNK ? MAIL_JUNK : MAIL_ARCHIVE);
        if (!f && what == A_ARCHIVE) f = folder_of_role(current, MAIL_ALL);
        if (f) move_to(f);
        else complain(win, "%s", what == A_JUNK ? _("The server has no folder for junk.") : _("The server has no archive folder."));
        break;
    }
    case A_MOVE: move_dialog(); break;
    case A_DELETE: delete(); break;
    case A_NEXT: next_unread(); break;
    }
}

static void menu_act(MgfMenuItem *i, void *data) { (void)i; act((int)(intptr_t)data); }
static void on_act(MgfWidget *w, void *data) { (void)w; act((int)(intptr_t)data); }

/* Enter or a double click on a message: a draft is written on, others are read. */
static void on_open(MgfWidget *w, void *data)
{
    (void)w, (void)data;
    if (wait_timer) {
        mgf_timer_stop(wait_timer);
        read_now(NULL);
    }
    if (folder_role == MAIL_DRAFTS && view_current()) answer_with(C_DRAFT);
    else if (folder_role == MAIL_DRAFTS && reading) draft_wanted = 1;   /* on its way from the server */
    else mgf_set_focus(view_page);
}

/* ---- Links ------------------------------------------------------------------------------------------------------------- */

static void whole(char *s)              /* cut in a letter: without its beginning */
{
    size_t n = strlen(s), k = n;
    while (k && ((unsigned char)s[k - 1] & 0xC0) == 0x80) k--;
    if (k && (unsigned char)s[k - 1] >= 0xC0) {
        unsigned char c = (unsigned char)s[k - 1];
        if (n - k + 1 < (c < 0xE0 ? 2u : c < 0xF0 ? 3u : 4u)) s[k - 1] = '\0';
    }
}

static void follow(const char *link)
{
    if (!strncasecmp(link, "mailto:", 7)) {
        compose_mailto(link);
        return;
    }
    char q[1300], shown[1010];
    snprintf(shown, sizeof shown, "%.990s", link);
    whole(shown);
    if (strlen(link) > strlen(shown)) strcat(shown, "...");
    snprintf(q, sizeof q, _("Open this address in the browser?\n%.1000s"), shown);
    if (sure(win, q)) run("/bin/applaunch", access("/apps/netsurf", F_OK) == 0 ? "netsurf" : "links", link);
}
static void on_hover(const char *link)
{
    if (link) say("%.300s", link);
    else if (only_view || !current) say("%s", "");
    else show_state();
}

/* ---- The window ------------------------------------------------------------------------------------------------------------ */

struct entry { const char *text, *keys; int what; };
#define LINE { NULL, NULL, 1 }
#define END  { NULL, NULL, 0 }
static MgfMenu *menu_of(const struct entry *e)
{
    MgfMenu *m = mgf_menu_new();
    for (; e->text || e->what; e++) {
        if (!e->text) {
            mgf_menu_add_separator(m);
            continue;
        }
        MgfMenuItem *i = mgf_menu_add(m, _(e->text), e->keys, menu_act, (void *)(intptr_t)e->what);
        MgfMenuItem **keep = e->what == A_THREADS ? &i_threads : e->what == A_PLAIN ? &i_plain : NULL;
        if (keep) {
            mgf_menu_item_set_checkable(i, 1);
            mgf_menu_item_set_checked(i, e->what == A_THREADS ? by_thread : plain_text);
            *keep = i;
        }
    }
    return m;
}

static const struct entry m_file[] = {
    { N_("&New Message"), "Ctrl+N", A_NEW }, { N_("&Check for Mail"), "F5", A_CHECK }, LINE, { N_("&Open a File..."), "Ctrl+O", A_OPEN }, { N_("&Save the Message..."), "Ctrl+S", A_SAVE }, LINE,
    { N_("New &Folder..."), NULL, A_NEW_FOLDER }, { N_("&Accounts..."), NULL, A_ACCOUNTS }, LINE, { N_("&Quit"), "Ctrl+Q", A_QUIT }, END
}, m_edit[] = {
    { N_("&Copy"), "Ctrl+C", A_COPY }, { N_("Select &All"), NULL, A_SELECT }, LINE, { N_("&Find in the Message..."), "Ctrl+Shift+F", A_FIND }, { N_("&Search the Folder"), "Ctrl+F", A_SEARCH }, END
}, m_view[] = {
    { N_("&Conversations"), NULL, A_THREADS }, { N_("&Plain Text"), NULL, A_PLAIN }, { N_("&Get the Pictures"), NULL, A_PICTURES_ }, LINE, { N_("&Larger"), "Ctrl++", A_ZOOM_IN },
    { N_("S&maller"), "Ctrl+-", A_ZOOM_OUT }, { N_("&Usual Size"), "Ctrl+0", A_ZOOM_1 }, LINE, { N_("&Source"), "Ctrl+U", A_SOURCE }, END
}, m_message[] = {
    { N_("&Reply"), "Ctrl+R", A_REPLY }, { N_("Reply to &All"), "Ctrl+Shift+R", A_REPLY_ALL }, { N_("&Forward"), "Ctrl+L", A_FORWARD }, LINE, { N_("Add the &Writer to the Contacts"), NULL, A_PERSON }, { N_("&Next Unread"), "F8", A_NEXT },
    { N_("Mar&k as Read"), NULL, A_READ }, { N_("Mark as &Unread"), "Ctrl+Shift+U", A_UNREAD }, { N_("Mark All as R&ead"), NULL, A_ALL_READ }, { N_("Fla&g"), "Ctrl+G", A_FLAG }, LINE,
    { N_("Arch&ive"), "Ctrl+E", A_ARCHIVE }, { N_("&Junk"), "Ctrl+J", A_JUNK }, { N_("&Move to Folder..."), "Ctrl+M", A_MOVE }, { N_("&Delete"), NULL, A_DELETE }, END
}, m_list[] = {
    { N_("&Reply"), NULL, A_REPLY }, { N_("Reply to &All"), NULL, A_REPLY_ALL }, { N_("&Forward"), NULL, A_FORWARD }, LINE, { N_("Mar&k as Read"), NULL, A_READ }, { N_("Mark as &Unread"), NULL, A_UNREAD },
    { N_("Fla&g"), NULL, A_FLAG }, LINE, { N_("Arch&ive"), NULL, A_ARCHIVE }, { N_("&Junk"), NULL, A_JUNK }, { N_("&Move to Folder..."), NULL, A_MOVE }, { N_("&Delete"), NULL, A_DELETE }, END
}, m_page[] = { { N_("&Copy"), NULL, A_COPY }, { N_("Select &All"), NULL, A_SELECT }, END }, m_link[] = { { N_("Copy the A&ddress"), NULL, A_COPY_LINK }, LINE, { N_("&Copy"), NULL, A_COPY }, { N_("Select &All"), NULL, A_SELECT }, END };

static MgfMenu *popup;
static void pop(const struct entry *e, MgfWidget *w, int x, int y)
{
    if (popup) mgf_menu_free(popup);
    popup = menu_of(e);
    mgf_menu_popup(popup, w, x, y);
}
static void on_list_menu(MgfWidget *w, void *data)
{
    int x, y;
    (void)data;
    mgf_context_pos(w, &x, &y);
    if (head(mgf_list_current(list))) pop(m_list, w, x, y);
}
static void on_page_menu(int x, int y, const char *link)
{
    if (link) snprintf(link_menu, sizeof link_menu, "%s", !strncasecmp(link, "mailto:", 7) ? link + 7 : link);
    pop(link ? m_link : m_page, view_page, x, y);
}

static void on_list_delete(MgfWidget *w, void *data)     /* Del: not while a text is typed */
{
    (void)w, (void)data;
    if (mgf_focus(win) == list || mgf_focus(win) == view_page) act(A_DELETE);
}
static void on_escape(MgfWidget *w, void *data)
{
    if (mgf_focus(win) == search || *looking) on_search_end(w, data);
}

static MgfWidget *plain_label(MgfWidget *form, const char *name)
{
    MgfWidget *l = mgf_label(form, "");
    mgf_label_set_wrap(l, 1);           /* (no letter marked by a &) */
    mgf_form_row(form, name, l);
    return l;
}

static void tool(MgfWidget *tb, const char *text, int what) { mgf_on(mgf_toolbar_add(tb, text, NULL, 0, 0), MGF_CLICKED, on_act, (void *)(intptr_t)what); }

static void on_quit(MgfWidget *w, void *data)
{
    (void)data;
    mgf_cancel(w);
    quit();
}

static void build(void)
{
    MgfWidget *bar = mgf_menubar(win), *b;
    mgf_menubar_add(bar, _("&File"), menu_of(m_file));
    mgf_menubar_add(bar, _("&Edit"), menu_of(m_edit));
    mgf_menubar_add(bar, _("&View"), menu_of(m_view));
    mgf_menubar_add(bar, _("&Message"), menu_of(m_message));
    MgfWidget *tb = mgf_toolbar(win);
    tool(tb, _("New"), A_NEW);
    mgf_toolbar_add_separator(tb);
    tool(tb, _("Reply"), A_REPLY);
    tool(tb, _("Reply to All"), A_REPLY_ALL);
    tool(tb, _("Forward"), A_FORWARD);
    mgf_toolbar_add_separator(tb);
    tool(tb, _("Archive"), A_ARCHIVE);
    tool(tb, _("Junk"), A_JUNK);
    tool(tb, _("Delete"), A_DELETE);

    side = mgf_splitter(win, 0);
    tree = mgf_tree(side);
    mgf_on(tree, MGF_CHANGED, on_folder, NULL);
    MgfWidget *halves = mgf_splitter(side, MGF_VERTICAL);
    upper = mgf_vbox(halves);
    mgf_set_margins(upper, 0);
    mgf_set_spacing(upper, 4);
    search = mgf_lineedit(upper, "");
    mgf_lineedit_set_placeholder(search, _("Search this folder"));
    mgf_on(search, MGF_ACTIVATED, on_search, NULL);
    list = mgf_listview(upper);
    mgf_set_stretch(list, 1);
    mgf_list_add_column(list, "", 48);
    mgf_list_add_column(list, _("From / To"), 170);
    mgf_list_add_column(list, _("Subject"), -1);
    mgf_list_add_column(list, _("Date"), 90);
    mgf_list_add_column(list, _("Size"), 70);
    mgf_list_set_multi(list, 1);
    mgf_list_set_strong(list, strong, NULL);
    mgf_list_set_icons(list, icon, NULL);
    mgf_list_set_virtual(list, 0, cell, NULL);
    mgf_on(list, MGF_CHANGED, on_row, NULL);
    mgf_on(list, MGF_ACTIVATED, on_open, NULL);
    mgf_on(list, MGF_SORTED, on_sorted, NULL);
    mgf_on(list, MGF_CONTEXT, on_list_menu, NULL);

    MgfWidget *lower = mgf_vbox(halves);
    mgf_set_margins(lower, 0);
    mgf_set_spacing(lower, 2);
    headbox = mgf_form(lower);
    mgf_set_margins(headbox, 6);
    mgf_set_spacing(headbox, 2);
    h_subject = plain_label(headbox, _("Subject:"));
    h_from = plain_label(headbox, _("From:"));
    h_to = plain_label(headbox, _("To:"));
    h_date = plain_label(headbox, _("Date:"));
    picbar = mgf_hbox(lower);
    mgf_set_margins(picbar, 4);
    b = mgf_label(picbar, _("Pictures on the net are not shown: getting them tells the sender that you read this."));
    mgf_label_set_wrap(b, 1);
    mgf_set_stretch(b, 1);
    mgf_on(mgf_button(picbar, _("Get Them")), MGF_CLICKED, on_act, (void *)A_PICTURES_);
    filebar = mgf_hbox(lower);
    mgf_set_margins(filebar, 4);
    filelabel = mgf_label(filebar, "");
    files = mgf_combobox(filebar);
    mgf_set_stretch(files, 1);
    mgf_on(mgf_button(filebar, _("Open")), MGF_CLICKED, on_act, (void *)A_FILE_OPEN);
    mgf_on(mgf_button(filebar, _("Save...")), MGF_CLICKED, on_act, (void *)A_FILE_SAVE);
    mgf_on(mgf_button(filebar, _("Save All...")), MGF_CLICKED, on_act, (void *)A_FILE_SAVE_ALL);
    mgf_set_stretch(view_new(lower), 1);
    view_link = follow;
    view_hover = on_hover;
    view_menu = on_page_menu;
    mgf_splitter_set_pos(side, 200);
    mgf_splitter_set_pos(halves, 240);
    status = mgf_statusbar(win);
    mgf_shortcut(win, "Del", on_list_delete, NULL);
    mgf_shortcut(win, "Esc", on_escape, NULL);
    mgf_on(win, MGF_CLOSE, on_quit, NULL);
    show_heads();
}

/* ---- Answers from the threads ------------------------------------------------------------------------------------------------ */

static void take(struct answer *an)
{
    struct account *a = account_by_id(an->account);
    if (an->what == A_POSTED) {
        compose_posted(an);
        if (a && !an->bad && *an->folder) worker_do(a->worker, job_new(J_SYNC, an->folder, NULL, 0));
        return;
    }
    if (an->what == A_PICTURES) {
        view_pictures_came();
        show_heads();
        return;
    }
    if (!a)
        return;
    int here = a == current && !strcmp(an->folder, folder);
    switch (an->what) {
    case A_STATE:
        snprintf(a->trouble, sizeof a->trouble, "%s", an->bad ? an->why : "");
        if (a == current) show_state();
        break;
    case A_FOLDERS: {
        qsort(an->folders, (size_t)an->n, sizeof *an->folders, folder_order);
        int same = a->nfolders == an->n;
        for (int i = 0; same && i < an->n; i++) same = !strcmp(a->folders[i].raw, an->folders[i].raw) && a->folders[i].role == an->folders[i].role && a->folders[i].closed == an->folders[i].closed;
        if (same)
            break;
        MailFolder *old = a->folders;
        a->folders = an->folders;
        a->nfolders = an->n;
        an->folders = NULL;
        folders_save(a);
        fill_tree();
        free(old);
        break;
    }
    case A_SYNCED:
        set_unseen(a->id, an->folder, an->unseen);
        if (here) load_folder();
        if (an->news > 0 && !strcmp(an->folder, "INBOX")) {
            char t[400];
            snprintf(t, sizeof t, ngettext("%d new message", "%d new messages", (unsigned)an->news), an->news);
            if (!testing) gfx_notify_full(_(APP), an->news == 1 ? an->from : t, an->subject, "/usr/share/icons/mail.bmp", 0);
        }
        break;
    case A_MESSAGE:
        if (an->serial != serial)
            break;
        take_message(an->raw, an->size);
        an->raw = NULL;
        break;
    case A_FOUND:
        if (an->serial != searching || !here)
            break;
        free(found);
        found = an->uids;
        nfound = an->n;
        an->uids = NULL;
        fill_list();
        break;
    case A_FAILED:
        if (an->job == J_GET && an->serial == serial) {
            draft_wanted = 0;
            view_say(_("The message could not be fetched."));
            show_heads();
        }
        if (here && (an->job == J_MOVE || an->job == J_DELETE)) fill_list();    /* they are still there */
        if (a == current) say(_("Not done: %s"), an->why);
        break;
    }
}

static void look(void *data)
{
    (void)data;
    reap();
    for (struct answer *a; !asking && (a = answer_next()) != NULL;) {
        take(a);
        answer_free(a);
    }
}

void account_gone(struct account *a)
{
    if (a == current) {
        current = NULL;
        end_search();
        nrows = 0;
        mgf_list_set_virtual(list, 0, cell, NULL);
        store_close(store);
        store = NULL;
        reading = 0;
        serial++;
        show_message(NULL);
    }
    fill_tree();                        /* (it points to the account's folders) */
}

void accounts_changed(void)
{
    if (only_view)
        return;
    for (struct account *a = accounts; a; a = a->next) {
        worker_stop(a->worker);
        a->worker = testing ? NULL : worker_start(a);
        *a->trouble = '\0';
    }
    if (!current) {
        current = accounts;
        strcpy(folder, "INBOX");
        folder_role = MAIL_INBOX;
        nrows = 0;
        mgf_list_set_virtual(list, 0, cell, NULL);
        store_close(store);
        store = NULL;
    }
    fill_tree();
    compose_accounts();
    if (current) {
        for (int i = 0; i < current->nfolders; i++)
            if (!strcmp(current->folders[i].raw, folder)) {
                open_folder(current, &current->folders[i]);
                break;
            }
    } else {
        show_message(NULL);
        say("%s", _("There is no account yet: File, Accounts."));
    }
}

static void first_account(void *data)
{
    (void)data;
    if (!accounts && account_dialog(win, NULL)) accounts_changed();
}

#include "test.h"

int main(int argc, char **argv)
{
    char t[500];
    bindtextdomain("mail", "/apps/mail/locale");
    textdomain("mail");
    umask(077);
    mgf_init(argc, argv);
    if (argc >= 2 && !strcmp(argv[1], "--test"))
        return test();
    snprintf(config_dir, sizeof config_dir, "%s/.config", home());
    mkdir(config_dir, 0755);
    strcat(config_dir, "/mail");
    snprintf(data_dir, sizeof data_dir, "%s/.local", home());
    mkdir(data_dir, 0755);
    strcat(data_dir, "/share");
    mkdir(data_dir, 0755);
    strcat(data_dir, "/mail");
    mkdir(data_dir, 0700);
    const char *file = argc > 1 && strncasecmp(argv[1], "mailto:", 7) ? argv[1] : NULL, *to = argc > 1 && !file ? argv[1] : NULL;

    /* The copies belong to one Mail at a time; another one only shows and writes. */
    snprintf(t, sizeof t, "%s/lock", data_dir);
    int fd = open(t, O_RDWR | O_CREAT, 0600);
    struct flock l = { .l_type = F_WRLCK, .l_whence = SEEK_SET };
    int second = fd >= 0 && fcntl(fd, F_SETLK, &l) != 0;
    only_view = second;
    accounts_load();
    win = mgf_window(_(APP), 1000, 680, MGF_RESIZABLE);
    if (!win) {
        fprintf(stderr, "mail: cannot open a window\n");
        return 1;
    }
    if (second && !file && !to) {
        mgf_message(win, "info", "ok", _("Mail is running already."));
        return 0;
    }
    build();
    if (second) {
        mgf_set_visible(tree, 0);
        mgf_set_visible(upper, 0);
    } else {
        accounts_changed();
        mgf_timer(150, 1, look, NULL);
    }
    mgf_layout(win);
    if (file) open_eml(file);
    if (second) mgf_timer(150, 1, look, NULL);
    if (to) compose_mailto(to);
    else if (!file && !accounts) mgf_timer(50, 0, first_account, NULL);
    mgf_set_focus(second || file ? view_page : list);
    int code = mgf_run();
    for (struct account *a = accounts; a; a = a->next) worker_stop(a->worker);
    temp_clean();
    return code;
}
