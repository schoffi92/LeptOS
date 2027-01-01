/*
 * store.c - a calendar or an address book kept here: one file, `data`, with
 * every item in it and what the server knows of it. It is written anew
 * beside the old one and then takes its place, under a lock, so that the
 * programs, the reminders and the synchronising do not lose each other's
 * changes.
 */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>

#include "pim_in.h"

struct full {                           /* what a PimStore is inside */
    PimStore s;
    char dir[400];
    unsigned long serial;               /* the file's: another one means that somebody wrote */
    int depth, lock;                    /* pim_store_begin's */
};
static struct full *F(PimStore *s) { return (struct full *)s; }

/* A process' own locks do not keep its threads apart. */
static pthread_mutex_t threads = PTHREAD_MUTEX_INITIALIZER;

int store_lock(const char *dir, const char *name, int wait)
{
    char path[440];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    int fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    struct flock l = { .l_type = F_WRLCK, .l_whence = SEEK_SET };
    while (fd >= 0 && fcntl(fd, wait ? F_SETLKW : F_SETLK, &l) != 0) {
        if (errno == EINTR) continue;
        close(fd);
        fd = -1;
    }
    return fd;
}

/* ---- Items ----------------------------------------------------------------------- */

static void item_free(PimItem *it)
{
    free(it->href);
    free(it->etag);
    free(it->text);
    PimNode *top = it->node;
    while (top && top->parent) top = top->parent;
    pim_free(top);
}

void item_parse(PimItem *it, int kind)
{
    PimNode *f = pim_parse(it->text, strlen(it->text));
    it->node = f ? pim_child(f, kind == PIM_CALENDAR ? "VCALENDAR" : "VCARD") : NULL;
    if (!it->node) pim_free(f);
}

static const PimNode *main_of(const PimNode *n)
{
    if (!n || !strcmp(n->name, "VCARD"))
        return n;
    for (const PimNode *c = n->child; c; c = c->next)
        if (strcmp(c->name, "VTIMEZONE")) return c;
    return NULL;
}

const char *item_uid(const PimItem *it)
{
    const char *u = pim_value(main_of(it->node), "UID");
    return *u ? u : it->href;
}

static char *clean(const char *s)       /* one line, no tabs */
{
    char *p = strdup(s ? s : "");
    for (char *q = p; q && *q; q++)
        if ((unsigned char)*q < 0x20) *q = ' ';
    return p;
}

PimItem *store_append(PimStore *s, const char *href, const char *etag, const char *text, int flags)
{
    if (s->nitems % 32 == 0) {
        PimItem *p = realloc(s->items, (size_t)(s->nitems + 32) * sizeof *p);
        if (!p)
            return NULL;
        s->items = p;
    }
    PimItem *it = &s->items[s->nitems];
    *it = (PimItem){ .href = clean(href), .etag = clean(etag), .text = strdup(text), .flags = flags };
    if (!it->href || !it->etag || !it->text) {
        item_free(it);
        return NULL;
    }
    item_parse(it, s->kind);
    s->nitems++;
    return it;
}

void store_drop(PimStore *s, int i)
{
    item_free(&s->items[i]);
    memmove(&s->items[i], &s->items[i + 1], (size_t)(s->nitems - i - 1) * sizeof *s->items);
    s->nitems--;
}

PimItem *pim_store_find(PimStore *s, const char *uid)
{
    for (int i = 0; i < s->nitems; i++)
        if (!(s->items[i].flags & PIM_DELETED) && !strcmp(item_uid(&s->items[i]), uid)) return &s->items[i];
    return NULL;
}

/* ---- The file ---------------------------------------------------------------------- */

static void path_of(const struct full *f, const char *name, char out[440]) { snprintf(out, 440, "%s/%s", f->dir, name); }

static void forget(struct full *f)
{
    for (int i = 0; i < f->s.nitems; i++) item_free(&f->s.items[i]);
    free(f->s.items);
    f->s.items = NULL;
    f->s.nitems = 0;
}

static char *slurp(const char *path, size_t *n)
{
    FILE *f = fopen(path, "rb");
    struct stat st;
    if (!f)
        return NULL;
    char *p = fstat(fileno(f), &st) == 0 ? malloc((size_t)st.st_size + 1) : NULL;
    *n = p ? fread(p, 1, (size_t)st.st_size, f) : 0;
    if (p) p[*n] = 0;
    fclose(f);
    return p;
}

static void take_line(PimStore *s, const char *l)
{
    static const struct { const char *name; size_t at, size; } texts[] = {
        { "name ", offsetof(PimStore, name), sizeof s->name }, { "color ", offsetof(PimStore, color), sizeof s->color }, { "url ", offsetof(PimStore, url), sizeof s->url },
        { "account ", offsetof(PimStore, account), sizeof s->account }, { "token ", offsetof(PimStore, token), sizeof s->token } };
    for (size_t i = 0; i < sizeof texts / sizeof *texts; i++)
        if (!strncmp(l, texts[i].name, strlen(texts[i].name))) snprintf((char *)s + texts[i].at, texts[i].size, "%s", l + strlen(texts[i].name));
    if (!strcmp(l, "readonly")) s->readonly = 1;
    if (!strcmp(l, "hidden")) s->hidden = 1;
}

/* 0; -1: there is no such file, or it is not one of ours (errno). */
static int load(struct full *f)
{
    char path[440];
    size_t n = 0;
    path_of(f, "data", path);
    char *text = slurp(path, &n), *p = text, *end = text + n;
    if (!text)
        return -1;
    if (strncmp(text, "pim 1 ", 6)) {
        free(text);
        errno = EINVAL;
        return -1;
    }
    forget(f);
    f->serial = strtoul(text + 6, NULL, 10);
    f->s.readonly = f->s.hidden = 0;
    *f->s.name = *f->s.color = *f->s.url = *f->s.account = *f->s.token = 0;
    while (p < end) {
        char *e = memchr(p, '\n', (size_t)(end - p));
        if (!e)
            break;
        *e = 0;
        if (*p != '@') {
            take_line(&f->s, p);
            p = e + 1;
            continue;
        }
        int flags = 0, at = 0;
        unsigned rev = 0;
        unsigned long len = 0;
        if (sscanf(p, "@ %d %u %lu%n", &flags, &rev, &len, &at) < 3 || !at || p[at] != '\t' || len >= (unsigned long)(end - e)) break;
        char *href = p + at + 1, *etag = strchr(href, '\t');
        if (!etag)
            break;
        *etag++ = 0;
        char *body = e + 1;
        body[len] = 0;                          /* (its \n) */
        PimItem *it = store_append(&f->s, href, etag, body, flags);
        if (it) it->rev = rev;
        p = body + len + 1;
    }
    free(text);
    return 0;
}

static int save(struct full *f)
{
    char to[440], tmp[440];
    path_of(f, "data", to);
    path_of(f, "data.new", tmp);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    FILE *o = fd < 0 ? NULL : fdopen(fd, "wb");
    if (!o) {
        if (fd >= 0) close(fd);
        return -1;
    }
    PimStore *s = &f->s;
    for (char *q = s->name; *q; q++)
        if ((unsigned char)*q < 0x20) *q = ' ';
    fprintf(o, "pim 1 %lu\nname %s\ncolor %s\nurl %s\naccount %s\ntoken %s\n", ++f->serial, s->name, s->color, s->url, s->account, s->token);
    if (s->readonly) fputs("readonly\n", o);
    if (s->hidden) fputs("hidden\n", o);
    for (int i = 0; i < s->nitems; i++) {
        const PimItem *it = &s->items[i];
        size_t n = strlen(it->text);
        fprintf(o, "@ %d %u %lu\t%s\t%s\n", it->flags, (unsigned)it->rev, (unsigned long)n, it->href, it->etag);
        fwrite(it->text, 1, n, o);
        fputc('\n', o);
    }
    int bad = fflush(o) != 0 || ferror(o) || fsync(fd) != 0;
    if (fclose(o) != 0) bad = 1;
    if (bad || rename(tmp, to) != 0) {
        int e = errno;
        unlink(tmp);
        errno = e;
        return -1;
    }
    return 0;
}

static unsigned long serial_now(struct full *f)
{
    char path[440], l[64] = "";
    path_of(f, "data", path);
    FILE *in = fopen(path, "rb");
    if (!in)
        return 0;
    if (!fgets(l, sizeof l, in)) *l = 0;
    fclose(in);
    return strncmp(l, "pim 1 ", 6) ? 0 : strtoul(l + 6, NULL, 10);
}

/* ---- Opened ------------------------------------------------------------------------- */

static int make_dirs(const char *dir)
{
    char p[400];
    snprintf(p, sizeof p, "%s", dir);
    for (char *q = p + 1; *q; q++)
        if (*q == '/') {
            *q = 0;
            mkdir(p, 0700);
            *q = '/';
        }
    return mkdir(p, 0700) == 0 || errno == EEXIST ? 0 : -1;
}

PimStore *pim_store_open(const char *dir, int kind, int create)
{
    struct full *f = calloc(1, sizeof *f);
    if (!f)
        return NULL;
    if (strlen(dir) >= sizeof f->dir) {
        free(f);
        errno = ENAMETOOLONG;
        return NULL;
    }
    strcpy(f->dir, dir);
    f->s.kind = kind;
    f->lock = -1;
    if (load(f) == 0)
        return &f->s;
    if (create && errno == ENOENT && make_dirs(dir) == 0) {
        const char *base = strrchr(dir, '/');
        snprintf(f->s.name, sizeof f->s.name, "%s", base ? base + 1 : dir);
        snprintf(f->s.color, sizeof f->s.color, "#3F6FB0");
        if (save(f) == 0) return &f->s;
    }
    free(f);
    return NULL;
}

void pim_store_close(PimStore *s)
{
    if (!s)
        return;
    if (F(s)->depth) {
        F(s)->depth = 1;
        pim_store_end(s);
    }
    forget(F(s));
    free(s);
}

int pim_store_changed(PimStore *s) { return serial_now(F(s)) != F(s)->serial; }
int pim_store_reload(PimStore *s) { return pim_store_changed(s) && load(F(s)) == 0; }

int pim_store_begin(PimStore *s)
{
    struct full *f = F(s);
    if (f->depth++)
        return 0;
    pthread_mutex_lock(&threads);
    f->lock = store_lock(f->dir, "lock", 1);
    if (f->lock < 0) {
        f->depth = 0;
        pthread_mutex_unlock(&threads);
        return -1;
    }
    pim_store_reload(s);
    return 0;
}

int pim_store_end(PimStore *s)
{
    struct full *f = F(s);
    if (!f->depth || --f->depth)
        return 0;
    int r = save(f), e = errno;
    close(f->lock);
    f->lock = -1;
    pthread_mutex_unlock(&threads);
    errno = e;
    return r;
}

int pim_store_save(PimStore *s)
{
    /* Its own fields are to stay as the caller set them, over a reading anew. */
    PimStore want = *s;
    if (pim_store_begin(s) != 0)
        return -1;
    snprintf(s->name, sizeof s->name, "%s", want.name);
    snprintf(s->color, sizeof s->color, "%s", want.color);
    snprintf(s->url, sizeof s->url, "%s", want.url);
    snprintf(s->account, sizeof s->account, "%s", want.account);
    s->readonly = want.readonly;
    s->hidden = want.hidden;
    return pim_store_end(s);
}

int pim_store_put(PimStore *s, const char *uid, const PimNode *node)
{
    char *text = pim_write(node, NULL);
    if (!text || pim_store_begin(s) != 0) {
        free(text);
        return -1;
    }
    PimItem *it = pim_store_find(s, uid);
    int flags = *s->url ? PIM_CHANGED : 0, ok = 1;
    if (it) {
        PimItem was = *it;
        *it = (PimItem){ .href = was.href, .etag = was.etag, .text = text, .flags = flags, .rev = was.rev + 1 };
        item_parse(it, s->kind);
        was.href = was.etag = NULL;
        item_free(&was);
        text = NULL;
    } else {
        it = store_append(s, "", "", text, flags);
        if (it) it->rev = 1;
        else ok = 0;
    }
    free(text);
    return pim_store_end(s) == 0 && ok ? 0 : -1;
}

int pim_store_delete(PimStore *s, const char *uid)
{
    if (pim_store_begin(s) != 0)
        return -1;
    PimItem *it = pim_store_find(s, uid);
    if (it && *it->href) {
        it->flags = PIM_DELETED | PIM_CHANGED;
        it->rev++;
    } else if (it) store_drop(s, (int)(it - s->items));
    return pim_store_end(s);
}

/* ---- Files of others -------------------------------------------------------------------- */

int pim_import(PimStore *s, const PimNode *file)
{
    int n = 0, bad = 0;
    if (pim_store_begin(s) != 0)
        return -1;
    if (s->kind == PIM_CONTACTS) {
        for (const PimNode *c = pim_child(file, "VCARD"); c; c = pim_next(c, "VCARD")) {
            PimNode *k = pim_copy(c);
            if (!k) bad = 1;
            else {
                if (!*pim_value(k, "UID")) pim_touch(k);
                if (!strcmp(pim_value(k, "VERSION"), "2.1") || !*pim_value(k, "VERSION")) pim_set(k, "VERSION", "3.0");
                if (pim_store_put(s, pim_value(k, "UID"), k) == 0) n++;
                else bad = 1;
            }
            pim_free(k);
        }
    } else for (const PimNode *cal = pim_child(file, "VCALENDAR"); cal; cal = pim_next(cal, "VCALENDAR")) {
        for (const PimNode *ev = cal->child; ev; ev = ev->next) {
            if (strcmp(ev->name, "VEVENT") && strcmp(ev->name, "VTODO") && strcmp(ev->name, "VJOURNAL")) continue;
            const char *uid = pim_value(ev, "UID");
            const PimNode *x = cal->child;      /* its exceptions go with the first of its name */
            while (x != ev && (!*uid || strcmp(pim_value(x, "UID"), uid))) x = x->next;
            if (x != ev) continue;
            PimNode *to = pim_new_calendar(), *k;
            for (x = cal->child; to && x; x = x->next) {
                int mine = x == ev || (*uid && !strcmp(pim_value(x, "UID"), uid));
                if (!strcmp(x->name, "VTIMEZONE")) {
                    /* Only the zones it speaks of. */
                    const char *z = pim_value(x, "TZID");
                    for (const PimNode *e = cal->child; e && !mine; e = e->next)
                        if (e == ev || (*uid && !strcmp(pim_value(e, "UID"), uid)))
                            for (const PimProp *p = e->props; p; p = p->next) mine |= !strcmp(pim_param(p, "TZID"), z) && *z;
                }
                if (!mine) continue;
                if ((k = pim_copy(x))) pim_adopt(to, k);
                else bad = 1;
            }
            const PimNode *m = to ? main_of(to) : NULL;
            if (m && !*uid) pim_touch((PimNode *)m);
            if (m && pim_store_put(s, pim_value(m, "UID"), to) == 0) n++;
            else bad = 1;
            pim_free(to);
        }
    }
    return pim_store_end(s) != 0 || (bad && !n) ? -1 : n;
}

char *pim_export(const PimStore *s, size_t *n)
{
    PimNode *file = pim_new(NULL, ""), *cal = s->kind == PIM_CALENDAR ? pim_new_calendar() : NULL;
    if (file && cal) pim_adopt(file, cal);
    for (int i = 0; file && i < s->nitems; i++) {
        const PimItem *it = &s->items[i];
        if (!it->node || (it->flags & PIM_DELETED)) continue;
        if (!cal) {
            PimNode *c = pim_copy(it->node);
            if (c) pim_adopt(file, c);
            continue;
        }
        for (const PimNode *c = it->node->child; c; c = c->next) {
            PimNode *z = !strcmp(c->name, "VTIMEZONE") ? pim_child(cal, "VTIMEZONE") : NULL;
            while (z && strcmp(pim_value(z, "TZID"), pim_value(c, "TZID"))) z = pim_next(z, "VTIMEZONE");
            PimNode *k = z ? NULL : pim_copy(c);
            if (k) pim_adopt(cal, k);
        }
    }
    char *t = file ? pim_write(file, n) : NULL;
    pim_free(file);
    return t;
}

/* ---- The user's own ------------------------------------------------------------------------ */

static int home(const char *rest, char *out, size_t n)
{
    const char *h = getenv("HOME");
    if (!h || !*h) return -1;
    return snprintf(out, n, "%s/%s", h, rest) < (int)n ? 0 : -1;
}

static const char *kind_dir(int kind) { return kind == PIM_CALENDAR ? ".local/share/pim/calendars" : ".local/share/pim/contacts"; }

static int by_name(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

int pim_store_dirs(int kind, char ***out)
{
    char base[300], path[400];
    int n = 0;
    char *found[256];
    *out = NULL;
    DIR *d = home(kind_dir(kind), base, sizeof base) == 0 ? opendir(base) : NULL;
    for (struct dirent *e; d && n < 256 && (e = readdir(d)); ) {
        if (*e->d_name == '.' || snprintf(path, sizeof path, "%s/%s/data", base, e->d_name) >= (int)sizeof path || access(path, R_OK) != 0) continue;
        path[strlen(path) - 5] = 0;
        if ((found[n] = strdup(path))) n++;
    }
    if (d) closedir(d);
    qsort(found, (size_t)n, sizeof *found, by_name);
    size_t need = (size_t)(n + 1) * sizeof(char *);
    for (int i = 0; i < n; i++) need += strlen(found[i]) + 1;
    char **a = malloc(need), *p = a ? (char *)(a + n + 1) : NULL;
    for (int i = 0; i < n; i++) {
        if (a) {
            a[i] = p;
            p += sprintf(p, "%s", found[i]) + 1;
        }
        free(found[i]);
    }
    if (!a)
        return -1;
    a[n] = NULL;
    *out = a;
    return n;
}

char *pim_new_store_dir(int kind)
{
    char base[300], uid[40], *p = malloc(400);
    if (!p || home(kind_dir(kind), base, sizeof base) != 0) {
        free(p);
        return NULL;
    }
    pim_new_uid(uid);
    uid[8] = 0;
    snprintf(p, 400, "%s/%s", base, uid);
    return p;
}

/* ~/.config/pim/accounts: name = value lines, an account after each [id]. */
int pim_accounts(PimAccount **out)
{
    char path[400], l[700];
    int n = 0;
    *out = NULL;
    FILE *f = home(".config/pim/accounts", path, sizeof path) == 0 ? fopen(path, "r") : NULL;
    if (!f)
        return 0;
    while (fgets(l, sizeof l, f)) {
        l[strcspn(l, "\n")] = 0;
        if (*l == '[') {
            PimAccount *p = realloc(*out, (size_t)(n + 1) * sizeof *p);
            if (!p)
                break;
            *out = p;
            memset(&p[n], 0, sizeof *p);
            snprintf(p[n].id, sizeof p->id, "%.*s", (int)strcspn(l + 1, "]") > 31 ? 31 : (int)strcspn(l + 1, "]"), l + 1);
            n++;
            continue;
        }
        char *v = strstr(l, " = ");
        if (!v || !n) continue;
        *v = 0;
        v += 3;
        PimAccount *a = &(*out)[n - 1];
        if (!strcmp(l, "name")) snprintf(a->name, sizeof a->name, "%.127s", v);
        if (!strcmp(l, "url")) snprintf(a->url, sizeof a->url, "%.511s", v);
        if (!strcmp(l, "contacts")) snprintf(a->contacts, sizeof a->contacts, "%.511s", v);
        if (!strcmp(l, "user")) snprintf(a->user, sizeof a->user, "%.255s", v);
        if (!strcmp(l, "password")) snprintf(a->password, sizeof a->password, "%.255s", v);
    }
    fclose(f);
    return n;
}

int pim_accounts_save(const PimAccount *a, int n)
{
    char path[400], tmp[410];
    if (home(".config/pim", path, sizeof path) != 0 || make_dirs(path) != 0 || home(".config/pim/accounts", path, sizeof path) != 0)
        return -1;
    snprintf(tmp, sizeof tmp, "%s.new", path);
    unlink(tmp);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL, 0600);
    FILE *f = fd < 0 ? NULL : fdopen(fd, "w");
    if (!f) {
        if (fd >= 0) close(fd);
        return -1;
    }
    for (int i = 0; i < n; i++) {
        const char *v[] = { a[i].name, a[i].url, a[i].contacts, a[i].user, a[i].password };
        static const char *const k[] = { "name", "url", "contacts", "user", "password" };
        fprintf(f, "[%s]\n", a[i].id);
        for (int m = 0; m < 5; m++) {
            char *c = clean(v[m]);
            fprintf(f, "%s = %s\n", k[m], c ? c : "");
            free(c);
        }
    }
    int bad = fflush(f) != 0 || ferror(f) || fsync(fd) != 0;
    if (fclose(f) != 0) bad = 1;
    if (bad || rename(tmp, path) != 0) {
        unlink(tmp);
        return -1;
    }
    return 0;
}
