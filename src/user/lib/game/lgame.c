/*
 * lgame.c - libgame (lgame.h): achievements, stats, saves, time played.
 *
 * A game's record (LGame) joins two things:
 *   - what the pack declares: its title from manifest.json, and the
 *     achievements in the JSON file the manifest's "achievements" names,
 *     with "title[hu]"-style translations as the manifest has;
 *   - what this user has done, in ~/.local/share/games/<name>/:
 *       achievements   "<id> <unlocked> <progress>" a line (Unix seconds, 0)
 *       stats          "<name> <value>" a line
 *       sessions       "<start> <end>" a line (applaunch writes these)
 *       running        "<start> <pid>" while it runs (applaunch)
 *       save/          the game's own files
 * The two text files are written whole at each change, to a .new file
 * renamed over the old, so a crash leaves one or the other. Two copies of a
 * game may run: each change is made under a lock (the file "lock"), to what
 * the file says then, not to what this copy read when it started.
 */

#include <errno.h>
#include <fcntl.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "cJSON.h"
#include "gfx.h"
#include "libintl.h"
#include "rat.h"
#include "lgame.h"

#define _(s) dgettext("libgame", s)

#define NAME_MAX_ 32
#define PATH_MAX_ 256
#define STAT_NAME 64
#define FILE_MAX  (256 * 1024)          /* a pack's JSON file, at most */

struct ach {
    char *id, *title, *description, *icon;
    int hidden, goal, progress;
    long long unlocked;
};

struct stat_ {
    char name[STAT_NAME];
    long long value;
};

struct LGame {
    char name[NAME_MAX_];
    char title[128];
    char pack[PATH_MAX_];               /* where the pack is mounted */
    char dir[PATH_MAX_];                /* the user's record: ~/.local/share/games/<name> */
    struct ach *a;
    int n;
    struct stat_ *stats;                /* the running game's only */
    int nstats, stats_cap;
};

static LGame *current;
static char save_dir[PATH_MAX_ + 8];
static char save_buf[2 * PATH_MAX_];

/* ---- Small helpers ------------------------------------------------------ */

static char *dupstr(const char *s) { return strdup(s ? s : ""); }

/* The user's home, without a trailing '/' (root's "/" becomes ""). */
static void home_dir(char *out, size_t size)
{
    const char *h = getenv("HOME");
    if (!h || !*h) {
        struct passwd *pw = getpwuid(getuid());
        h = pw && pw->pw_dir ? pw->pw_dir : "/";
    }
    snprintf(out, size, "%s", h);
    size_t n = strlen(out);
    while (n > 0 && out[n - 1] == '/')
        out[--n] = '\0';
}

static void mkdirs(const char *path)
{
    char p[PATH_MAX_ + 16];
    snprintf(p, sizeof p, "%s", path);
    for (char *s = p + 1; *s; s++)
        if (*s == '/') {
            *s = '\0';
            mkdir(p, 0755);
            *s = '/';
        }
    mkdir(p, 0755);
}

/* A whole file, 0-terminated, or NULL. The caller frees it. */
static char *read_file(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    char *buf = malloc(FILE_MAX + 1);
    size_t n = buf ? fread(buf, 1, FILE_MAX, f) : 0;
    fclose(f);
    if (buf) buf[n] = '\0';
    return buf;
}

/* The user's language, "hu" of LANG=hu_HU.UTF-8 ("" for none or C). */
static void lang_code(char *out, size_t size)
{
    const char *l = getenv("LANG");
    out[0] = '\0';
    if (!l || !*l || !strcmp(l, "C") || !strcmp(l, "POSIX")) return;
    size_t n = 0;
    while (l[n] && l[n] != '_' && l[n] != '.' && l[n] != '@' && n < size - 1) n++;
    memcpy(out, l, n);
    out[n] = '\0';
}

/* obj's "key[lang]" if there is one, else its "key", else "". */
static const char *localized(const cJSON *obj, const char *key, const char *lang)
{
    if (lang[0]) {
        char k[64];
        snprintf(k, sizeof k, "%s[%s]", key, lang);
        const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, k);
        if (cJSON_IsString(v) && v->valuestring[0]) return v->valuestring;
    }
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, key);
    return cJSON_IsString(v) ? v->valuestring : "";
}

static int valid_name(const char *s, size_t max)
{
    size_t n = 0;
    if (!s || !*s) return 0;
    for (; s[n]; n++) {
        char c = s[n];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
              c == '_' || c == '.' || c == '-'))
            return 0;
    }
    return n < max && strcmp(s, ".") && strcmp(s, "..");
}

/* Write `text` to path, by way of path.new renamed over it. */
static int write_whole(const char *path, const char *text)
{
    char tmp[PATH_MAX_ + 16];
    snprintf(tmp, sizeof tmp, "%s.new", path);
    FILE *f = fopen(tmp, "wb");
    if (!f) return -1;
    size_t n = strlen(text);
    int ok = fwrite(text, 1, n, f) == n;
    if (fclose(f) != 0) ok = 0;
    if (!ok || rename(tmp, path) != 0) {
        remove(tmp);
        return -1;
    }
    return 0;
}

/* The record is this process's to change until record_unlock. -1: no lock
   (no folder, a full disk): then the change is made without. */
static int record_lock(LGame *g)
{
    char path[PATH_MAX_ + 32];
    mkdirs(g->dir);
    snprintf(path, sizeof path, "%s/lock", g->dir);
    int fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    struct flock l = { .l_type = F_WRLCK, .l_whence = SEEK_SET };
    while (fd >= 0 && fcntl(fd, F_SETLKW, &l) != 0)
        if (errno != EINTR) {
            close(fd);
            return -1;
        }
    return fd;
}

static void record_unlock(int fd)
{
    if (fd >= 0)
        close(fd);
}

/* ---- Loading a game's record ------------------------------------------- */

static void free_achievements(LGame *g)
{
    for (int i = 0; i < g->n; i++) {
        free(g->a[i].id);
        free(g->a[i].title);
        free(g->a[i].description);
        free(g->a[i].icon);
    }
    free(g->a);
    g->a = NULL;
    g->n = 0;
}

/* The pack's title and achievements. */
static void load_pack(LGame *g)
{
    char lang[16], path[PATH_MAX_ + 32];
    lang_code(lang, sizeof lang);
    snprintf(path, sizeof path, "%s/manifest.json", g->pack);
    char *text = read_file(path);
    cJSON *m = text ? cJSON_Parse(text) : NULL;
    free(text);
    snprintf(g->title, sizeof g->title, "%s", m ? localized(m, "title", lang) : "");
    if (!g->title[0]) snprintf(g->title, sizeof g->title, "%s", g->name);
    const cJSON *file = m ? cJSON_GetObjectItemCaseSensitive(m, "achievements") : NULL;
    if (!cJSON_IsString(file) || !file->valuestring[0] || strstr(file->valuestring, "..")) {
        cJSON_Delete(m);
        return;
    }
    snprintf(path, sizeof path, "%s/%s", g->pack, file->valuestring);
    cJSON_Delete(m);
    text = read_file(path);
    cJSON *doc = text ? cJSON_Parse(text) : NULL;
    free(text);
    const cJSON *list = doc ? cJSON_GetObjectItemCaseSensitive(doc, "achievements") : NULL;
    int count = cJSON_IsArray(list) ? cJSON_GetArraySize(list) : 0;
    g->a = count ? calloc((size_t)count, sizeof *g->a) : NULL;
    const cJSON *it;
    cJSON_ArrayForEach(it, list) {
        if (!g->a) break;
        const cJSON *id = cJSON_GetObjectItemCaseSensitive(it, "id");
        if (!cJSON_IsString(id) || !valid_name(id->valuestring, STAT_NAME)) continue;
        struct ach *a = &g->a[g->n++];
        a->id = dupstr(id->valuestring);
        a->title = dupstr(localized(it, "title", lang));
        a->description = dupstr(localized(it, "description", lang));
        const char *icon = localized(it, "icon", "");
        if (icon[0] && !strstr(icon, "..")) {
            char full[PATH_MAX_ * 2];
            snprintf(full, sizeof full, "%s/%s", g->pack, icon);
            a->icon = dupstr(full);
        } else {
            a->icon = dupstr("");
        }
        a->hidden = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(it, "hidden"));
        const cJSON *goal = cJSON_GetObjectItemCaseSensitive(it, "goal");
        a->goal = cJSON_IsNumber(goal) && goal->valueint > 0 ? goal->valueint : 0;
    }
    cJSON_Delete(doc);
}

static struct ach *find(LGame *g, const char *id)
{
    for (int i = 0; g && id && i < g->n; i++)
        if (!strcmp(g->a[i].id, id)) return &g->a[i];
    return NULL;
}

/* The user's progress, over the pack's list (ids no longer in the pack
   are dropped at the next save). What is there already stays when it is
   more: another copy of the game may not know of it yet. */
static void load_progress(LGame *g)
{
    char path[PATH_MAX_ + 32];
    snprintf(path, sizeof path, "%s/achievements", g->dir);
    char *text = read_file(path);
    for (char *line = text ? strtok(text, "\n") : NULL; line; line = strtok(NULL, "\n")) {
        char id[STAT_NAME + 1];
        long long when = 0;
        int progress = 0;
        if (sscanf(line, "%64s %lld %d", id, &when, &progress) < 2) continue;
        struct ach *a = find(g, id);
        if (a) {
            if (when && (!a->unlocked || when < a->unlocked)) a->unlocked = when;
            if (progress > a->progress) a->progress = progress;
        }
    }
    free(text);
}

static int save_progress(LGame *g)
{
    size_t size = 64 + (size_t)g->n * (STAT_NAME + 48);
    char *text = malloc(size), path[PATH_MAX_ + 32];
    if (!text) return -1;
    size_t o = 0;
    text[0] = '\0';
    for (int i = 0; i < g->n; i++)
        if (g->a[i].unlocked || g->a[i].progress)
            o += (size_t)snprintf(text + o, size - o, "%s %lld %d\n", g->a[i].id,
                                  g->a[i].unlocked, g->a[i].progress);
    mkdirs(g->dir);
    snprintf(path, sizeof path, "%s/achievements", g->dir);
    int r = write_whole(path, text);
    free(text);
    return r;
}

LGame *lgame_open(const char *name)
{
    if (!valid_name(name, NAME_MAX_)) return NULL;
    LGame *g = calloc(1, sizeof *g);
    if (!g) return NULL;
    snprintf(g->name, sizeof g->name, "%s", name);
    const char *app = getenv("LEPT_APP"), *dir = getenv("LEPT_APP_DIR");
    if (app && dir && !strcmp(app, name))
        snprintf(g->pack, sizeof g->pack, "%s", dir);
    else
        snprintf(g->pack, sizeof g->pack, "/apps/%s", name);
    struct stat st;
    if (stat(g->pack, &st) != 0) {
        free(g);
        return NULL;
    }
    char home[PATH_MAX_ / 2];
    home_dir(home, sizeof home);
    snprintf(g->dir, sizeof g->dir, "%s/.local/share/games/%s", home, name);
    load_pack(g);
    load_progress(g);
    return g;
}

void lgame_close(LGame *g)
{
    if (!g) return;
    if (g == current) current = NULL;
    free_achievements(g);
    free(g->stats);
    free(g);
}

LGame *lgame_current(void) { return current; }

const char *lgame_title(LGame *g) { return g ? g->title : ""; }
int lgame_count(LGame *g) { return g ? g->n : 0; }

int lgame_unlocked_count(LGame *g)
{
    int k = 0;
    for (int i = 0; g && i < g->n; i++)
        if (g->a[i].unlocked) k++;
    return k;
}

int lgame_get(LGame *g, int i, LGameAchievement *out)
{
    if (!g || i < 0 || i >= g->n || !out) return -1;
    const struct ach *a = &g->a[i];
    out->id = a->id;
    out->title = a->title;
    out->description = a->description;
    out->icon = a->icon;
    out->hidden = a->hidden;
    out->goal = a->goal;
    out->progress = a->progress;
    out->unlocked = a->unlocked;
    return 0;
}

/* ---- Time played --------------------------------------------------------- */

static void sessions(LGame *g, long long *total, int *count, long long *last)
{
    *total = 0, *count = 0, *last = 0;
    if (!g) return;
    char path[PATH_MAX_ + 32];
    snprintf(path, sizeof path, "%s/sessions", g->dir);
    char *text = read_file(path);
    for (char *line = text ? strtok(text, "\n") : NULL; line; line = strtok(NULL, "\n")) {
        long long a, b;
        if (sscanf(line, "%lld %lld", &a, &b) != 2 || b < a) continue;
        *total += b - a;
        (*count)++;
        if (b > *last) *last = b;
    }
    free(text);
}

long long lgame_time_played(LGame *g) { long long t, l; int c; sessions(g, &t, &c, &l); return t; }
int lgame_times_played(LGame *g) { long long t, l; int c; sessions(g, &t, &c, &l); return c; }
long long lgame_last_played(LGame *g) { long long t, l; int c; sessions(g, &t, &c, &l); return l; }

int lgame_running(LGame *g, long long *since)
{
    if (since) *since = 0;
    if (!g) return 0;
    char path[PATH_MAX_ + 32];
    snprintf(path, sizeof path, "%s/running", g->dir);
    char *text = read_file(path);
    long long start = 0, pid = 0;
    int ok = text && sscanf(text, "%lld %lld", &start, &pid) == 2 && pid > 0 &&
             sys_parent((uint64_t)pid) >= 0;    /* a process by that number lives */
    free(text);
    if (ok && since) *since = start;
    return ok;
}

/* ---- The running game ------------------------------------------------------ */

static struct stat_ *stat_put(const char *name, long long value);

static void load_stats(LGame *g)
{
    char path[PATH_MAX_ + 32];
    snprintf(path, sizeof path, "%s/stats", g->dir);
    char *text = read_file(path);
    for (char *line = text ? strtok(text, "\n") : NULL; line; line = strtok(NULL, "\n")) {
        char name[STAT_NAME + 1];
        long long v;
        if (sscanf(line, "%64s %lld", name, &v) == 2)
            stat_put(name, v);                  /* (checks the name) */
    }
    free(text);
}

int lgame_init(const char *name)
{
    if (current) return 0;
    if (!name || !*name) name = getenv("LEPT_APP");
    LGame *g = lgame_open(name);
    if (!g) return -1;
    current = g;                        /* (stat_put works on current) */
    load_stats(g);
    return 0;
}

const char *lgame_name(void) { return current ? current->name : ""; }

/* A toast for a newly unlocked achievement. */
static void announce(const struct ach *a)
{
    char body[512];
    snprintf(body, sizeof body, "%s%s%s", a->title, a->description[0] ? "\n" : "", a->description);
    gfx_notify_full(current->title, _("Achievement unlocked"), body, a->icon[0] ? a->icon : NULL, 6000);
}

static int unlock(struct ach *a)
{
    if (a->unlocked) return 0;
    int lock = record_lock(current);
    load_progress(current);
    if (a->unlocked) {                  /* by another copy, which told the user */
        record_unlock(lock);
        return 0;
    }
    a->unlocked = (long long)time(NULL);
    if (a->unlocked <= 0) a->unlocked = 1;
    if (a->goal) a->progress = a->goal;
    save_progress(current);
    record_unlock(lock);
    announce(a);
    return 1;
}

int lgame_unlock(const char *id)
{
    struct ach *a = find(current, id);
    return a ? unlock(a) : -1;
}

int lgame_progress(const char *id, int value)
{
    struct ach *a = find(current, id);
    if (!a) return -1;
    if (a->unlocked) return 0;
    if (!a->goal) return value > 0 ? unlock(a) : 0;
    if (value >= a->goal) return unlock(a);
    if (value > a->progress) {
        int lock = record_lock(current);
        a->progress = value;
        load_progress(current);
        save_progress(current);
        record_unlock(lock);
    }
    return 0;
}

int lgame_unlocked(const char *id)
{
    struct ach *a = find(current, id);
    return a ? a->unlocked != 0 : -1;
}

int lgame_reset(const char *id)
{
    if (!current) return -1;
    int found = 0, lock = record_lock(current);
    load_progress(current);
    for (int i = 0; i < current->n; i++)
        if (!id || !strcmp(current->a[i].id, id)) {
            current->a[i].unlocked = 0;
            current->a[i].progress = 0;
            found = 1;
        }
    int r = found ? save_progress(current) : -1;
    record_unlock(lock);
    return r;
}

/* ---- Stats ------------------------------------------------------------------ */

static struct stat_ *stat_find(const char *name)
{
    for (int i = 0; current && i < current->nstats; i++)
        if (!strcmp(current->stats[i].name, name)) return &current->stats[i];
    return NULL;
}

static void save_stats(void)
{
    size_t size = 64 + (size_t)current->nstats * (STAT_NAME + 24);
    char *text = malloc(size), path[PATH_MAX_ + 32];
    if (!text) return;
    size_t o = 0;
    text[0] = '\0';
    for (int i = 0; i < current->nstats; i++)
        o += (size_t)snprintf(text + o, size - o, "%s %lld\n", current->stats[i].name,
                              current->stats[i].value);
    mkdirs(current->dir);
    snprintf(path, sizeof path, "%s/stats", current->dir);
    write_whole(path, text);
    free(text);
}

long long lgame_stat(const char *name)
{
    struct stat_ *s = stat_find(name);
    return s ? s->value : 0;
}

/* Set without saving (loading), or with: the public calls save. */
static struct stat_ *stat_put(const char *name, long long value)
{
    if (!current || !valid_name(name, STAT_NAME)) return NULL;
    struct stat_ *s = stat_find(name);
    if (!s) {
        if (current->nstats == current->stats_cap) {
            int cap = current->stats_cap ? current->stats_cap * 2 : 16;
            struct stat_ *n = realloc(current->stats, (size_t)cap * sizeof *n);
            if (!n) return NULL;
            current->stats = n;
            current->stats_cap = cap;
        }
        s = &current->stats[current->nstats++];
        snprintf(s->name, sizeof s->name, "%s", name);
    }
    s->value = value;
    return s;
}

int lgame_stat_set(const char *name, long long value)
{
    if (!current) return -1;
    int lock = record_lock(current), ok;
    load_stats(current);                /* the others as the file has them */
    ok = stat_put(name, value) != NULL;
    if (ok) save_stats();
    record_unlock(lock);
    return ok ? 0 : -1;
}

long long lgame_stat_add(const char *name, long long delta)
{
    if (!current) return delta;
    int lock = record_lock(current);
    load_stats(current);
    long long v = lgame_stat(name) + delta;
    if (stat_put(name, v)) save_stats();
    record_unlock(lock);
    return v;
}

/* The largest (way 1) or smallest (-1) value there was: 1 if this is it. */
static int stat_best(const char *name, long long value, int way)
{
    struct stat_ *s = stat_find(name);
    if (!current || (s && (way > 0 ? s->value >= value : s->value <= value))) return 0;
    int lock = record_lock(current), better;
    load_stats(current);
    s = stat_find(name);
    better = (!s || (way > 0 ? s->value < value : s->value > value)) && stat_put(name, value);
    if (better) save_stats();
    record_unlock(lock);
    return better;
}

int lgame_stat_max(const char *name, long long value)
{
    return stat_best(name, value, 1);
}

int lgame_stat_min(const char *name, long long value)
{
    return stat_best(name, value, -1);
}

/* ---- Post-processing ----------------------------------------------------------- */

/* Where game `name`'s chain is kept (NULL: the default's). 0, or -1. */
static int post_file(const char *name, char *out, size_t size)
{
    char home[PATH_MAX_];
    home_dir(home, sizeof home);
    if (!name)
        snprintf(out, size, "%s/.config/games/post", home);
    else if (valid_name(name, NAME_MAX_))
        snprintf(out, size, "%s/.local/share/games/%s/post", home, name);
    else
        return -1;
    return 0;
}

/* The first line of a chain file into out; 0, or -1 if there is none. */
static int read_chain(const char *path, char *out, size_t size)
{
    char *text = read_file(path);
    if (!text)
        return -1;
    text[strcspn(text, "\r\n")] = '\0';
    snprintf(out, size, "%s", text);
    free(text);
    return 0;
}

int lgame_post(const char *name, char *out, size_t size)
{
    char path[PATH_MAX_ + 64];
    if (!out || !size)
        return -1;
    out[0] = '\0';
    if (name && post_file(name, path, sizeof path) == 0 && read_chain(path, out, size) == 0)
        return 1;
    if (post_file(NULL, path, sizeof path) == 0 && read_chain(path, out, size) < 0)
        out[0] = '\0';
    return 0;
}

int lgame_set_post(const char *name, const char *chain)
{
    char path[PATH_MAX_ + 64], line[1024];
    if (post_file(name, path, sizeof path) < 0)
        return -1;
    if (name && !chain)
        return remove(path) == 0 || errno == ENOENT ? 0 : -1;
    if (!chain)
        chain = "";
    if (strchr(chain, '\n') || strlen(chain) >= sizeof line - 1)
        return -1;
    char *slash = strrchr(path, '/');
    *slash = '\0';
    mkdirs(path);
    *slash = '/';
    snprintf(line, sizeof line, "%s\n", chain);
    return write_whole(path, line);
}

/* ---- The machine ---------------------------------------------------------------- */

/* A hex digit's value, or -1. */
static int hex_value(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/*
 * /etc/machine-id's text as a UUID (written by Claude at the user's "do
 * it"): 32 hex digits (either case, a newline after them allowed) into
 * out as 8-4-4-4-12, lowercase, read as a version-4 UUID whatever the file
 * holds: digit 12 is '4', digit 16 keeps its two low bits with 8 added
 * (8, 9, a or b). 0, or -1 with out "" if hex is not 32 hex digits.
 */
static int format_uuid(const char *hex, char out[37])
{
    static const char digits[] = "0123456789abcdef";
    int o = 0;
    out[0] = '\0';
    for (int i = 0; i < 32; i++) {
        int v = hex_value(hex[i]);      /* stops at the 0 of a short one too */
        if (v < 0) {
            out[0] = '\0';             /* nothing half-made */
            return -1;
        }
        if (i == 12)
            v = 4;                      /* version 4: random */
        else if (i == 16)
            v = (v & 3) | 8;            /* variant: RFC 4122, 10xx */
        if (i == 8 || i == 12 || i == 16 || i == 20)
            out[o++] = '-';
        out[o++] = digits[v];
    }
    if (hex[32] != '\0' && hex[32] != '\n' && hex[32] != '\r') {
        out[0] = '\0';                 /* more than 32 digits, or something after them */
        return -1;
    }
    out[o] = '\0';
    return 0;
}

const char *lgame_machine_id(void)
{
    static char uuid[37];
    if (uuid[0])
        return uuid;                    /* it does not change while we run */
    char *text = read_file("/etc/machine-id");
    if (!text)
        return "";
    if (format_uuid(text, uuid) < 0)
        uuid[0] = '\0';
    free(text);
    return uuid;
}

/* ---- Saves --------------------------------------------------------------------- */

const char *lgame_save_dir(void)
{
    if (!current) return "";
    snprintf(save_dir, sizeof save_dir, "%s/save", current->dir);
    mkdirs(save_dir);
    return save_dir;
}

const char *lgame_save_path(const char *file)
{
    const char *d = lgame_save_dir();
    if (!*d || !file) return "";
    snprintf(save_buf, sizeof save_buf, "%s/%s", d, file);
    return save_buf;
}
