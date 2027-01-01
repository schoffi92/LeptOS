/*
 * worker.c - the threads: one for each account, which holds the connection
 * to its server, and short ones for sending. They give the window answers;
 * it looks for them now and then (MGF has one thread).
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "app.h"

#define WAIT_MS   120000                /* a server without IDLE is asked so often */
#define SYNC_S    300                   /* and the folder looked through */
#define NAP_S     60                    /* after a refusal that would only come again */
#define REFUSED_S 3600                  /* a wrong password is not tried again and again: that locks accounts */

/* ---- Answers -------------------------------------------------------------------------- */

static pthread_mutex_t answers_lock = PTHREAD_MUTEX_INITIALIZER;
static struct answer *answers, *last_answer;

void answer_put(struct answer *a)
{
    pthread_mutex_lock(&answers_lock);
    a->next = NULL;
    if (last_answer) last_answer->next = a;
    else answers = a;
    last_answer = a;
    pthread_mutex_unlock(&answers_lock);
}

struct answer *answer_next(void)
{
    pthread_mutex_lock(&answers_lock);
    struct answer *a = answers;
    if (a) {
        answers = a->next;
        if (!answers) last_answer = NULL;
    }
    pthread_mutex_unlock(&answers_lock);
    return a;
}

void answer_free(struct answer *a)
{
    if (!a)
        return;
    free(a->folders);
    free(a->uids);
    free(a->raw);
    free(a);
}

/* ---- Jobs -------------------------------------------------------------------------------- */

struct worker {
    pthread_mutex_t lock;
    pthread_cond_t more;
    struct job *jobs, *doing;
    volatile int stop;
    MailImap *c;                        /* set under the lock: others only wake or abort it */
    struct account a;                   /* its own copy */
    MailState seen;                     /* the inbox when it was last looked through */
    struct worker *holding;             /* the next of those that hold their account's copies */
};

static int is_kept(const struct job *j) { return j->what == J_MARK || j->what == J_MOVE || j->what == J_DELETE; }

struct job *job_new(int what, const char *folder, const uint32_t *uids, int n)
{
    struct job *j = calloc(1, sizeof *j);
    if (!j)
        return NULL;
    j->what = what;
    snprintf(j->folder, sizeof j->folder, "%s", folder ? folder : "INBOX");
    if (n > 0) {
        j->uids = malloc((size_t)n * sizeof *j->uids);
        if (!j->uids) {
            free(j);
            return NULL;
        }
        memcpy(j->uids, uids, (size_t)n * sizeof *j->uids);
        j->n = n;
    }
    return j;
}

/* A change the user made is written down until the server has it: neither the
   program's end nor a power cut loses it. A file for each, in %todo of the
   account's directory (no folder's copy can have that name). */
static void job_path(int account, uint64_t file, char *out, size_t n)
{
    char dir[420];
    account_dir(account, dir, sizeof dir);
    snprintf(out, n, file ? "%s/%%todo/%llu" : "%s/%%todo", dir, (unsigned long long)file);
}

static void job_write(int account, struct job *j)
{
    static uint64_t last;               /* (only the window's thread comes here) */
    char p[500], q[510];
    if (strpbrk(j->folder, "\n") || strpbrk(j->to, "\n"))
        return;
    account_dir(account, p, sizeof p);
    mkdir(p, 0700);
    job_path(account, 0, p, sizeof p);
    mkdir(p, 0700);
    uint64_t now = (uint64_t)time(NULL) * 1000;
    last = now > last ? now : last + 1;
    job_path(account, last, p, sizeof p);
    snprintf(q, sizeof q, "%s.new", p);
    FILE *f = fopen(q, "w");
    if (!f)
        return;                         /* (then it lives only as long as the program) */
    fprintf(f, "%d %u %d %d %d\n%s\n%s\n", j->what, (unsigned)j->validity, j->flags, j->on, j->n, j->folder, j->to);
    for (int i = 0; i < j->n; i++) fprintf(f, "%u\n", (unsigned)j->uids[i]);
    int bad = ferror(f);
    if (fclose(f) != 0 || bad || rename(q, p) != 0) unlink(q);
    else j->file = last;
}

static struct job *job_read(const char *path)
{
    FILE *f = fopen(path, "r");
    struct job *j = calloc(1, sizeof *j);
    unsigned validity, uid;
    char from[300], to[300];
    int n = 0, ok = f && j && fscanf(f, "%d %u %d %d %d", &j->what, &validity, &j->flags, &j->on, &n) == 5 && fgetc(f) == '\n' &&
                    fgets(from, sizeof from, f) && fgets(to, sizeof to, f) && n > 0 && n < 10000000 && is_kept(j);
    if (ok) {
        j->validity = validity;
        snprintf(j->folder, sizeof j->folder, "%.*s", (int)strcspn(from, "\n"), from);
        snprintf(j->to, sizeof j->to, "%.*s", (int)strcspn(to, "\n"), to);
        ok = (j->uids = malloc((size_t)n * sizeof *j->uids)) != NULL;
        while (ok && j->n < n && fscanf(f, "%u", &uid) == 1) j->uids[j->n++] = uid;
        ok = ok && j->n == n;
    }
    if (f) fclose(f);
    if (ok)
        return j;
    if (j) free(j->uids);
    free(j);
    return NULL;
}

static int newest_last(const void *a, const void *b)
{
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

/* What an earlier worker left, in its order. */
static struct job *jobs_left(int account)
{
    char p[500];
    uint64_t *files = NULL;
    int n = 0;
    struct job *first = NULL, **to = &first;
    job_path(account, 0, p, sizeof p);
    DIR *d = opendir(p);
    for (struct dirent *e; d && (e = readdir(d)) != NULL;) {
        char *end;
        uint64_t file = strtoull(e->d_name, &end, 10);
        if (!file || *end)
            continue;
        uint64_t *t = realloc(files, (size_t)(n + 1) * sizeof *t);
        if (!t)
            break;
        files = t;
        files[n++] = file;
    }
    if (d) closedir(d);
    if (n) qsort(files, (size_t)n, sizeof *files, newest_last);
    for (int i = 0; i < n; i++) {
        job_path(account, files[i], p, sizeof p);
        struct job *j = job_read(p);
        if (!j) {
            unlink(p);
            continue;
        }
        j->file = files[i];
        j->old = 1;
        *to = j;
        to = &j->next;
    }
    free(files);
    return first;
}

static void job_free(struct job *j)
{
    free(j->uids);
    free(j->text);
    free(j);
}

void worker_do(struct worker *w, struct job *j)
{
    if (!j)
        return;
    if (!w) {
        job_free(j);
        return;
    }
    if (is_kept(j)) job_write(w->a.id, j);
    pthread_mutex_lock(&w->lock);
    struct job **p = &w->jobs;
    if (j->what == J_GET)               /* somebody waits to read: before the other work, after marks */
        while (*p && ((*p)->what == J_MARK || (*p)->what == J_MOVE || (*p)->what == J_DELETE || (*p)->tries)) p = &(*p)->next;
    else
        while (*p) p = &(*p)->next;
    j->next = *p;
    *p = j;
    if (w->c) imap_wake(w->c);
    pthread_cond_signal(&w->more);
    pthread_mutex_unlock(&w->lock);
}

void worker_stop(struct worker *w)
{
    if (!w)
        return;
    pthread_mutex_lock(&w->lock);
    w->stop = 1;
    if (w->c && w->doing && is_kept(w->doing)) imap_wake(w->c);        /* that is finished first */
    else if (w->c) imap_abort(w->c);
    pthread_cond_signal(&w->more);
    pthread_mutex_unlock(&w->lock);
}

void worker_waiting(struct worker *w, const char *folder, void (*fn)(void *, const struct job *), void *data)
{
    if (!w)
        return;
    pthread_mutex_lock(&w->lock);
    if (w->doing && is_kept(w->doing) && !strcmp(w->doing->folder, folder)) fn(data, w->doing);
    for (const struct job *j = w->jobs; j; j = j->next)
        if (is_kept(j) && !strcmp(j->folder, folder)) fn(data, j);
    pthread_mutex_unlock(&w->lock);
}

int worker_busy(struct worker *w)
{
    int busy = 0;
    if (!w)
        return 0;
    pthread_mutex_lock(&w->lock);
    if (w->c) {
        busy = w->doing && is_kept(w->doing);
        for (const struct job *j = w->jobs; j; j = j->next) busy |= is_kept(j);
    }
    pthread_mutex_unlock(&w->lock);
    return busy;
}

/* An account's copies are written by one worker at a time: after a change of
   the accounts the new one waits until the former has ended. */
static pthread_mutex_t holding_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t holding_less = PTHREAD_COND_INITIALIZER;
static struct worker *holders;

static int hold(struct worker *w)       /* 0; -1: it is to stop */
{
    pthread_mutex_lock(&holding_lock);
    for (;;) {
        struct worker *h = holders;
        while (h && h->a.id != w->a.id) h = h->holding;
        if (w->stop || !h)
            break;
        struct timespec t;
        clock_gettime(CLOCK_REALTIME, &t);
        t.tv_sec++;
        pthread_cond_timedwait(&holding_less, &holding_lock, &t);
    }
    int r = w->stop ? -1 : 0;
    if (!r) {
        w->holding = holders;
        holders = w;
    }
    pthread_mutex_unlock(&holding_lock);
    return r;
}

static void let_go(struct worker *w)
{
    pthread_mutex_lock(&holding_lock);
    for (struct worker **p = &holders; *p; p = &(*p)->holding)
        if (*p == w) {
            *p = w->holding;
            break;
        }
    pthread_cond_broadcast(&holding_less);
    pthread_mutex_unlock(&holding_lock);
}

static struct answer *answer(struct worker *w, int what)
{
    struct answer *a = calloc(1, sizeof *a);
    if (a) {
        a->what = what;
        a->account = w->a.id;
    }
    return a;
}

static void state(struct worker *w, const char *why)    /* NULL: connected */
{
    struct answer *a = answer(w, A_STATE);
    if (!a)
        return;
    a->bad = why != NULL;
    snprintf(a->why, sizeof a->why, "%s", why ? why : "");
    answer_put(a);
}

static void failed(struct worker *w, const struct job *j, const char *why)
{
    struct answer *a = answer(w, A_FAILED);
    if (!a)
        return;
    a->bad = 1;
    a->job = j->what;
    a->serial = j->serial;
    snprintf(a->folder, sizeof a->folder, "%s", j->folder);
    snprintf(a->why, sizeof a->why, "%s", why);
    answer_put(a);
}

static MailStore *open_store(struct worker *w, const char *folder)
{
    char dir[512];
    folder_dir(&w->a, folder, dir, sizeof dir);
    return store_open(dir);
}

/* The folder's copy told to the window. */
static void synced(struct worker *w, MailStore *s, const char *folder, int news)
{
    struct answer *a = answer(w, A_SYNCED);
    if (!a)
        return;
    snprintf(a->folder, sizeof a->folder, "%s", folder);
    a->news = news;
    for (int i = 0; i < store_count(s); i++) {
        const MailHead *h = store_head(s, i);
        if (h->flags & MAIL_SEEN)
            continue;
        a->unseen++;
        MailAddress from;
        if (mail_address(h->from, 0, &from) != 0) memset(&from, 0, sizeof from);
        snprintf(a->from, sizeof a->from, "%.199s", *from.name ? from.name : from.address);
        snprintf(a->subject, sizeof a->subject, "%s", h->subject);
    }
    answer_put(a);
}

/* why: if it is not the server's fault. */
static int sync_folder(struct worker *w, MailImap *c, const char *folder, char why[300])
{
    MailState st;
    int news = 0;
    if (imap_select(c, folder, &st) != 0)
        return -1;
    if (!strcasecmp(folder, "INBOX")) w->seen = st;
    MailStore *s = open_store(w, folder);
    if (!s) {
        snprintf(why, 300, _("the copy on this computer cannot be written: %s"), strerror(errno));
        return -1;
    }
    int first = store_validity(s) != st.validity, r = store_sync(s, c, &st, &news);
    if (store_save(s) != 0) {
        snprintf(why, 300, _("the copy on this computer cannot be written: %s"), strerror(errno));
        r = -1;
    }
    synced(w, s, folder, first ? 0 : news);
    store_close(s);
    return r;
}

/* The messages' numbers a job has are of another counting: the same numbers
   are other messages now. */
static int renumbered(struct worker *w, MailImap *c, const struct job *j, const MailState *st, char why[300])
{
    if (!j->validity || j->validity == st->validity)
        return 0;
    sync_folder(w, c, j->folder, why);
    snprintf(why, 300, "%s", _("the server has numbered this folder anew; it was read again"));
    return 1;
}

static int tell_folders(struct worker *w, MailImap *c)
{
    struct answer *a = answer(w, A_FOLDERS);
    if (!a)
        return -1;
    a->n = imap_folders(c, &a->folders);
    if (a->n < 0) {
        answer_free(a);
        return -1;
    }
    answer_put(a);
    return 0;
}

/* 0: done, 1: not (why), -1: the connection was lost in it. */
static int work(struct worker *w, MailImap *c, struct job *j, char why[300])
{
    MailState st;
    struct answer *a;
    int bad = 0;
    if (j->what == J_SYNC) {
        bad = sync_folder(w, c, j->folder, why);
    } else if (j->what == J_CREATE) {
        bad = imap_create(c, j->to) != 0 || tell_folders(w, c) != 0;
    } else if (j->what == J_GET) {
        MailStore *s = open_store(w, j->folder);
        size_t n = 0;
        int same = s && (!j->validity || store_validity(s) == j->validity);
        char *raw = same ? store_message(s, j->uids[0], &n) : NULL;
        if (!raw && imap_select(c, j->folder, &st) == 0) {
            if (j->validity && j->validity != st.validity) {
                store_close(s);
                return renumbered(w, c, j, &st, why);
            }
            raw = imap_message(c, j->uids[0], &n);
            if (raw && same && store_validity(s) == st.validity) store_put(s, j->uids[0], raw, n);
        }
        store_close(s);
        bad = !raw;
        if (raw && (a = answer(w, A_MESSAGE)) != NULL) {
            a->raw = raw;
            a->size = n;
            a->serial = j->serial;
            answer_put(a);
        } else {
            free(raw);
        }
    } else if (j->what == J_SEARCH) {
        a = answer(w, A_FOUND);
        if (!a)
            return 0;
        a->serial = j->serial;
        snprintf(a->folder, sizeof a->folder, "%s", j->folder);
        if (imap_select(c, j->folder, &st) != 0 || (a->n = imap_search(c, j->text, &a->uids)) < 0) {
            a->n = 0;
            answer_free(a);
            bad = 1;
        } else {
            answer_put(a);
        }
    } else {
        bad = imap_select(c, j->folder, &st) != 0;
        if (!bad && renumbered(w, c, j, &st, why))
            return 1;
        if (!bad) bad = j->what == J_MARK ? imap_mark(c, j->uids, j->n, j->flags, j->on) : j->what == J_MOVE ? imap_move(c, j->uids, j->n, j->to) : imap_delete(c, j->uids, j->n);
        MailStore *s = open_store(w, j->folder);
        if (s && !bad)
            for (int i = 0; i < j->n; i++) {
                if (j->what == J_MARK) store_mark(s, j->uids[i], j->flags, j->on);
                else store_remove(s, j->uids[i]);
            }
        if (s && !strcasecmp(j->folder, "INBOX") && !bad && j->what != J_MARK) w->seen.messages -= w->seen.messages > (uint32_t)j->n ? (uint32_t)j->n : w->seen.messages;
        if (s) synced(w, s, j->folder, 0);      /* (failed: the window has it as it is again) */
        store_close(s);
        if (!bad && j->what == J_MOVE) sync_folder(w, c, j->to, why);
    }
    if (!bad)
        return 0;
    if (imap_lost(c))
        return -1;
    if (!*why) snprintf(why, 300, "%s", *imap_error(c) ? imap_error(c) : "the server refused");
    return 1;
}

static void set_connection(struct worker *w, MailImap *c)
{
    pthread_mutex_lock(&w->lock);
    MailImap *old = w->c;
    w->c = c;
    pthread_mutex_unlock(&w->lock);
    if (old && !c) imap_close(old);
}

/* Both with the lock held. What waits for an answer gets one; marks and moves are done later. */
static void fail_waiting(struct worker *w, const char *why)
{
    for (struct job **p = &w->jobs; *p;) {
        struct job *j = *p;
        if (is_kept(j)) {
            p = &j->next;
            continue;
        }
        *p = j->next;
        failed(w, j, why);
        job_free(j);
    }
}

/* Until the time is over or there is work; refused: until the user asks (F5). */
static void rest(struct worker *w, int seconds, int refused, const char *why)
{
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    t.tv_sec += seconds;
    while (!w->stop && pthread_cond_timedwait(&w->more, &w->lock, &t) == 0 && refused && !w->stop) {
        for (const struct job *j = w->jobs; j; j = j->next)
            if (j->what == J_SYNC && j->on) return;
        fail_waiting(w, why);
    }
}

static MailImap *connect_(struct worker *w, char why[300], int *refused)
{
    MailImap *c = imap_open(&w->a.in, why, 300);
    *refused = !c && errno == EACCES;
    if (!c)
        return NULL;
    if (hold(w) != 0) {
        imap_close(c);
        return NULL;
    }
    set_connection(w, c);
    if (tell_folders(w, c) == 0)
        return c;
    snprintf(why, 300, "%s", *imap_error(c) ? imap_error(c) : "the server refused");
    set_connection(w, NULL);
    let_go(w);
    return NULL;
}

static void *run(void *arg)
{
    struct worker *w = arg;
    char why[300], path[500];
    int delay = 0, refused = 0;
    time_t looked = 0;
    pthread_mutex_lock(&w->lock);
    while (!w->stop) {
        if (!w->c) {
            /* Connect: at once, then after longer and longer pauses, or when there is work. */
            if (delay) rest(w, refused ? REFUSED_S : delay, refused, why);
            if (w->stop) break;
            pthread_mutex_unlock(&w->lock);
            MailImap *c = connect_(w, why, &refused);
            if (!w->stop) state(w, c ? NULL : why);
            pthread_mutex_lock(&w->lock);
            if (!c) {
                delay = delay ? delay < 300 ? delay * 2 : 300 : 15;
                if (!w->stop) fail_waiting(w, why);
                continue;
            }
            delay = 0;
            looked = 0;
            continue;
        }
        struct job *j = w->jobs;
        if (j) {
            w->jobs = j->next;
            j->next = NULL;
        }
        w->doing = j;
        MailImap *c = w->c;
        pthread_mutex_unlock(&w->lock);

        int r = 0, lost, nap = 0;
        *why = '\0';
        if (j && j->file) job_path(w->a.id, j->file, path, sizeof path);
        if (j && j->old && access(path, F_OK) != 0) {
            ;                           /* the worker before this one did it */
        } else if (j) {
            r = work(w, c, j, why);
        } else if (time(NULL) - looked >= SYNC_S || time(NULL) < looked) {
            looked = time(NULL);
            nap = r = sync_folder(w, c, "INBOX", why);
        } else {
            MailState st, *s = &w->seen;
            if (imap_select(c, "INBOX", &st) != 0) nap = r = -1;
            else if (st.messages != s->messages || st.next != s->next || st.validity != s->validity) looked = 0;        /* since we looked */
            else if ((r = imap_wait(c, WAIT_MS)) > 0) looked = r = 0;
            else nap = r;
        }
        lost = r < 0 && imap_lost(c);
        if (lost || (nap && !*why)) snprintf(why, sizeof why, "%s", *imap_error(c) ? imap_error(c) : "the server refused");
        if (lost) {
            set_connection(w, NULL);
            let_go(w);
            if (!w->stop) state(w, why);
        }
        pthread_mutex_lock(&w->lock);
        w->doing = NULL;
        if (j && lost && !j->tries) {   /* once more, on a new connection */
            j->tries = 1;
            j->next = w->jobs;
            w->jobs = j;
        } else if (j) {
            if (j->file) unlink(path);
            if (r) failed(w, j, why);
            job_free(j);
        } else if (nap && !lost && !w->stop) {  /* refused: it would be again at once */
            struct job look = { .what = J_SYNC, .folder = "INBOX" };
            failed(w, &look, why);
            if (!w->jobs) rest(w, NAP_S, 0, why);
        }
    }
    MailImap *c = w->c;
    w->c = NULL;
    pthread_mutex_unlock(&w->lock);
    if (c) {
        imap_close(c);
        let_go(w);
    }
    while (w->jobs) {
        struct job *j = w->jobs;
        w->jobs = j->next;
        job_free(j);
    }
    pthread_cond_destroy(&w->more);
    pthread_mutex_destroy(&w->lock);
    free(w);
    return NULL;
}

static int thread(void *(*fn)(void *), void *arg)
{
    pthread_t t;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 512 * 1024);       /* (the TLS library's calculations) */
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    int r = pthread_create(&t, &attr, fn, arg);
    pthread_attr_destroy(&attr);
    return r == 0 ? 0 : -1;
}

struct worker *worker_start(const struct account *a)
{
    struct worker *w = calloc(1, sizeof *w);
    if (!w)
        return NULL;
    pthread_mutex_init(&w->lock, NULL);
    pthread_cond_init(&w->more, NULL);
    w->a = *a;
    w->a.folders = NULL;
    w->a.worker = NULL;
    w->a.next = NULL;
    w->jobs = jobs_left(a->id);
    if (thread(run, w) != 0) {
        while (w->jobs) {
            struct job *j = w->jobs;
            w->jobs = j->next;
            job_free(j);
        }
        pthread_cond_destroy(&w->more);
        pthread_mutex_destroy(&w->lock);
        free(w);
        return NULL;
    }
    return w;
}

/* ---- Sending ----------------------------------------------------------------------------------- */

static void *post(void *arg)
{
    struct post *p = arg;
    struct answer *a = calloc(1, sizeof *a);
    char why[300] = "";
    int bad = 0;
    if (p->send) {
        const char *lists[4] = { p->lists[0], p->lists[1], p->lists[2], NULL };
        bad = smtp_send(&p->out, &p->from, lists, p->raw, p->n, why, sizeof why) != 0;
    }
    if (!bad && (*p->folder || p->old_uid)) {
        MailImap *c = imap_open(&p->in, why, sizeof why);
        int kept = c != NULL;
        MailState st;
        if (c && *p->folder && imap_append(c, p->folder, p->flags, p->keep, p->nkeep) != 0) kept = 0;
        if (c && kept && p->old_uid && imap_select(c, p->old_folder, &st) == 0 && st.validity == p->old_validity) imap_delete(c, &p->old_uid, 1);
        if (c && !kept) snprintf(why, sizeof why, "%s", imap_error(c));
        if (c) imap_close(c);
        if (!kept && !p->send) bad = 1; /* (sent, but no copy kept: why says it) */
    }
    if (a) {
        a->what = A_POSTED;
        a->account = p->account;
        a->serial = p->serial;
        a->bad = bad;
        snprintf(a->why, sizeof a->why, "%s", why);
        snprintf(a->folder, sizeof a->folder, "%s", *p->folder ? p->folder : p->old_folder);
        answer_put(a);
    }
    for (int i = 0; i < 4; i++) free(p->lists[i]);
    if (p->keep != p->raw) free(p->keep);
    free(p->raw);
    memset(p, 0, sizeof *p);            /* (passwords) */
    free(p);
    return NULL;
}

int post_start(struct post *p) { return thread(post, p); }
