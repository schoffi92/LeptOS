/*
 * store.c - a folder's copy on this computer: heads in `index`, a line
 * each, and the messages that were read, UID.eml.
 */
#include <dirent.h>
#include <errno.h>
#include <sys/stat.h>
#include <unistd.h>

#include "mail_in.h"

#define NEWEST 5000                     /* of a bigger folder only so many are kept here */

struct MailStore { char dir[512]; uint32_t validity; MailHead *h; int n, cap, changed; };

PRIVATE uint32_t imap_uid(MailImap *c, uint32_t seq);

static int make_dirs(const char *dir)
{
    char p[512];
    snprintf(p, sizeof p, "%s", dir);
    for (char *s = p + 1; *s; s++)
        if (*s == '/') {
            *s = '\0';
            mkdir(p, 0700);
            *s = '/';
        }
    return mkdir(p, 0700) == 0 || errno == EEXIST ? 0 : -1;
}

static void field(FILE *f, const char *s)       /* tabs and line ends are the index's */
{
    fputc('\t', f);
    for (; *s; s++) fputc((unsigned char)*s < 32 ? ' ' : *s, f);
}

int store_save(MailStore *s)
{
    char a[560], b[560];
    if (!s->changed)
        return 0;
    snprintf(a, sizeof a, "%s/index", s->dir);
    snprintf(b, sizeof b, "%s/index.new", s->dir);
    FILE *f = fopen(b, "w");
    if (!f)
        return -1;
    fprintf(f, "leptos-mail 2 %u\n", (unsigned)s->validity);
    for (int i = 0; i < s->n; i++) {
        const MailHead *h = &s->h[i];
        fprintf(f, "%u\t%u\t%d\t%lld", (unsigned)h->uid, (unsigned)h->size, h->flags, (long long)h->date);
        field(f, h->from);
        field(f, h->to);
        field(f, h->subject);
        field(f, h->id);
        field(f, h->refs);
        fputc('\n', f);
    }
    int bad = ferror(f);
    if (fclose(f) != 0 || bad || rename(b, a) != 0) {
        unlink(b);
        return -1;
    }
    s->changed = 0;
    return 0;
}

static char *line_of(FILE *f, struct buf *b)
{
    char t[2000];
    b->n = 0;
    while (fgets(t, sizeof t, f)) {
        puts_(b, t);
        if (b->n && b->s[b->n - 1] == '\n') {
            b->s[--b->n] = '\0';
            return b->s;
        }
    }
    return b->n ? b->s : NULL;
}

MailStore *store_open(const char *dir)
{
    MailStore *s = calloc(1, sizeof *s);
    struct buf b = { 0 };
    char t[560];
    unsigned v;
    if (!s || strlen(dir) >= sizeof s->dir || make_dirs(dir) != 0) {
        free(s);
        return NULL;
    }
    strcpy(s->dir, dir);
    snprintf(t, sizeof t, "%s/index", dir);
    FILE *f = fopen(t, "r");
    char *l = f ? line_of(f, &b) : NULL;
    if (l && sscanf(l, "leptos-mail 2 %u", &v) == 1) {
        s->validity = v;
        while ((l = line_of(f, &b)) != NULL) {
            MailHead h = { 0 };
            unsigned uid, size;
            long long date;
            int at = 0;
            char *x[5];
            if (sscanf(l, "%u\t%u\t%d\t%lld%n", &uid, &size, &h.flags, &date, &at) < 4 || l[at] != '\t')
                continue;
            char *p = l + at;
            int k = 0;
            for (; k < 5 && p; k++) {
                x[k] = p + 1;
                p = strchr(p + 1, '\t');
                if (p) *p = '\0';
            }
            if (k < 5)
                continue;
            h.uid = uid;
            h.size = size;
            h.date = date;
            h.from = strdup(x[0]);
            h.to = strdup(x[1]);
            h.subject = strdup(x[2]);
            h.id = strdup(x[3]);
            h.refs = strdup(x[4]);
            if (!h.from || !h.to || !h.subject || !h.id || !h.refs || store_add(s, &h) != 0) mail_head_free(&h);
        }
    }
    if (f) fclose(f);
    free(b.s);
    s->changed = 0;
    return s;
}

static void drop(MailStore *s)
{
    for (int i = 0; i < s->n; i++) mail_head_free(&s->h[i]);
    s->n = 0;
}

void store_close(MailStore *s)
{
    if (!s)
        return;
    store_save(s);
    drop(s);
    free(s->h);
    free(s);
}

static void eml(const MailStore *s, uint32_t uid, char out[560]) { snprintf(out, 560, "%s/%u.eml", s->dir, (unsigned)uid); }

void store_reset(MailStore *s, uint32_t validity)
{
    char p[1100];
    DIR *d = opendir(s->dir);
    for (struct dirent *e; d && (e = readdir(d)) != NULL;) {
        size_t n = strlen(e->d_name);
        if (n > 4 && !strcmp(e->d_name + n - 4, ".eml") && strspn(e->d_name, "0123456789") == n - 4) {
            snprintf(p, sizeof p, "%s/%s", s->dir, e->d_name);
            unlink(p);
        }
    }
    if (d) closedir(d);
    drop(s);
    s->validity = validity;
    s->changed = 1;
}

uint32_t store_validity(const MailStore *s) { return s->validity; }
int store_count(const MailStore *s) { return s->n; }
MailHead *store_head(MailStore *s, int i) { return i >= 0 && i < s->n ? &s->h[i] : NULL; }

static int place(const MailStore *s, uint32_t uid)      /* the first not smaller */
{
    int a = 0, b = s->n;
    while (a < b) {
        int m = (a + b) / 2;
        if (s->h[m].uid < uid) a = m + 1;
        else b = m;
    }
    return a;
}
int store_find(const MailStore *s, uint32_t uid)
{
    int i = place(s, uid);
    return i < s->n && s->h[i].uid == uid ? i : -1;
}

int store_add(MailStore *s, MailHead *h)
{
    int i = place(s, h->uid);
    if (i < s->n && s->h[i].uid == h->uid) {
        mail_head_free(&s->h[i]);
    } else {
        if (s->n == s->cap) {
            MailHead *m = realloc(s->h, (size_t)(s->cap ? s->cap * 2 : 64) * sizeof *m);
            if (!m)
                return -1;
            s->h = m;
            s->cap = s->cap ? s->cap * 2 : 64;
        }
        memmove(s->h + i + 1, s->h + i, (size_t)(s->n - i) * sizeof *s->h);
        s->n++;
    }
    s->h[i] = *h;
    s->changed = 1;
    return 0;
}

void store_remove(MailStore *s, uint32_t uid)
{
    int i = store_find(s, uid);
    char p[560];
    if (i < 0)
        return;
    eml(s, uid, p);
    unlink(p);
    mail_head_free(&s->h[i]);
    s->n--;
    memmove(s->h + i, s->h + i + 1, (size_t)(s->n - i) * sizeof *s->h);
    s->changed = 1;
}

void store_mark(MailStore *s, uint32_t uid, int flags, int on)
{
    int i = store_find(s, uid);
    if (i < 0)
        return;
    int now = on ? s->h[i].flags | flags : s->h[i].flags & ~flags;
    if (now != s->h[i].flags) s->changed = 1;
    s->h[i].flags = now;
}

char *store_message(MailStore *s, uint32_t uid, size_t *n)
{
    char p[560];
    struct stat st;
    eml(s, uid, p);
    FILE *f = fopen(p, "rb");
    if (!f)
        return NULL;
    char *t = fstat(fileno(f), &st) == 0 ? malloc((size_t)st.st_size + 1) : NULL;
    if (t && fread(t, 1, (size_t)st.st_size, f) != (size_t)st.st_size) {
        free(t);
        t = NULL;
    }
    fclose(f);
    if (t) {
        t[st.st_size] = '\0';
        if (n) *n = (size_t)st.st_size;
    }
    return t;
}

int store_put(MailStore *s, uint32_t uid, const char *raw, size_t n)
{
    char p[560], q[570];
    eml(s, uid, p);
    snprintf(q, sizeof q, "%s.new", p);
    FILE *f = fopen(q, "wb");
    if (!f)
        return -1;
    int bad = fwrite(raw, 1, n, f) != n;
    if (fclose(f) != 0 || bad || rename(q, p) != 0) {
        unlink(q);
        return -1;
    }
    return 0;
}

struct taking { MailStore *s; int news; };
static int taken(void *data, MailHead *h)
{
    struct taking *t = data;
    int fresh = store_find(t->s, h->uid) < 0;
    int unseen = !(h->flags & MAIL_SEEN);
    if (store_add(t->s, h) != 0) {
        mail_head_free(h);
        return 1;
    }
    t->news += fresh && unseen;
    return 0;
}

struct pair { uint32_t uid; int flags; };
static int pair_order(const void *a, const void *b)
{
    uint32_t x = ((const struct pair *)a)->uid, y = ((const struct pair *)b)->uid;
    return x < y ? -1 : x > y;
}

int store_sync(MailStore *s, MailImap *c, const MailState *state, int *news)
{
    struct taking t = { s, 0 };
    uint32_t *uid = NULL, from = 1;
    int *flags = NULL, n = 0;
    if (news) *news = 0;
    if (s->validity != state->validity) store_reset(s, state->validity);
    if (state->messages > NEWEST && !(from = imap_uid(c, state->messages - NEWEST + 1)))
        return -1;
    if (state->messages && (n = imap_flags(c, from, 0, &uid, &flags)) < 0)
        return -1;
    struct pair *p = malloc((size_t)(n + 1) * sizeof *p);
    if (!p) {
        free(uid);
        free(flags);
        return -1;
    }
    for (int i = 0; i < n; i++) p[i] = (struct pair){ uid[i], flags[i] };
    free(uid);
    free(flags);
    qsort(p, (size_t)n, sizeof *p, pair_order);

    /* Both are in order: what is gone there goes here. */
    int k = 0, kept = 0;
    for (int i = 0; i < s->n; i++) {
        MailHead *h = &s->h[i];
        while (k < n && p[k].uid < h->uid) k++;
        if (k < n && p[k].uid == h->uid) {
            int now = p[k].flags | (h->flags & MAIL_FILES);
            if (now != h->flags) s->changed = 1;
            h->flags = now;
            if (kept != i) s->h[kept] = *h;
            kept++;
        } else {
            char path[560];
            eml(s, h->uid, path);
            unlink(path);
            mail_head_free(h);
            s->changed = 1;
        }
    }
    s->n = kept;
    /* And what is new there comes, some hundred at a time. */
    int bad = 0;
    for (int i = 0; i < n && !bad;) {
        if (store_find(s, p[i].uid) >= 0) {
            i++;
            continue;
        }
        int e = i;
        while (e + 1 < n && e - i < 300 && store_find(s, p[e + 1].uid) < 0) e++;
        bad = imap_heads(c, p[i].uid, p[e].uid, taken, &t) != 0;
        i = e + 1;
    }
    free(p);
    if (news) *news = t.news;
    store_save(s);
    return bad ? -1 : 0;
}
