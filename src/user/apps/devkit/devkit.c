/*
 * devkit - the DevKit's ports and examples, built and installed on LeptOS
 * itself (docs/devkit-ports.md).
 *
 *   devkit update              fetch the DevKit (git), at the version for
 *                              this LeptOS, into ~/devkit
 *   devkit list [-a]           what builds here (-a: and what does not, why)
 *   devkit build [-v] name...  build: the pack is left in the entry's folder
 *   devkit install [-v] name...  build if there is no pack yet, and install
 *   devkit install --system [-v] name...
 *                              ... its files into /usr/local, not as an app
 *   devkit remove name...      take those files out of /usr/local again
 *   devkit clean name...       remove what a build left
 *   devkit log name            the last build's output
 *   devkit key                 the key packs are signed with: made, trusted
 *
 * The work is LeptOS's own tools': git, curl, tar, patch, minisign, the
 * entry's build command, pkg. Installing, and trusting the key, are root's:
 * they go through sudo, which asks.
 *
 * --system: the port is built a second time, with PREFIX=/usr/local in its
 * environment (its leptos.json says "prefix": true if it follows that), and
 * its pack kept as <pack>.local. Root's part, "devkit system-put", copies
 * the files in it and writes down each with its SHA-256 in
 * /var/lib/devkit/<name>; "devkit system-remove" goes by that list.
 *
 * DEVKIT_HOME: another folder than ~/devkit. ~/.cache/devkit has the
 * downloaded sources (src/<sha256>) and the logs (log/<name>.log).
 * The window over this command is devkit.lapp (apps/devkitwin); it reads
 * "devkit list --tab" (print_tab).
 */

#include <cJSON.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pwd.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <unistd.h>

#include "sha256.h"
#include "tool.h"

#define DEFAULT_URL "https://github.com/schoffi92/LeptOS-DevKit.git"
#define FORMAT      1                   /* of leptos.json, that we know */
#define WORDS       32                  /* in "build", "needs", "patches" */
#define ROOM_MIB    100                 /* less free space than this: a warning */
#ifndef KEYS_DIR
#define KEYS_DIR    "/etc/pkg/keys"
#define PACKS_DIR   "/var/lib/pkg"
#define APPS_DIR    "/apps"
#define OS_RELEASE  "/etc/os-release"
#define PREFIX      "/usr/local"
#define LISTS_DIR   "/var/lib/devkit"
#endif

extern char **environ;

static char dir[256], cache[256];       /* ~/devkit, ~/.cache/devkit */
static int verbose, as_root, to_system;

struct entry {
    char folder[80];                    /* "ports/make" */
    const char *name;                   /* "make": the end of folder */
    const char *title, *description, *why, *url, *sha256, *pack;
    int here;                           /* on_leptos */
    int prefix;                         /* can be built for PREFIX */
    const char *needs[WORDS + 1], *patches[WORDS + 1], *build[WORDS + 1];
    char app[64], version[32];          /* of its manifest; without one the pack's name, and "" */
    int visiting;                       /* being built: a circle of needs */
};
static struct entry entries[128];
static int nentries;

static int say(const char *name, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static int say(const char *name, const char *fmt, ...)
{
    va_list ap;
    fflush(stdout);
    fprintf(stderr, "devkit: %s%s", name ? name : "", name ? ": " : "");
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    return 1;
}

static void step(const char *name, const char *what)
{
    printf("%s: %s\n", name, what);
    fflush(stdout);
}

/* ---- Files ------------------------------------------------------------- */

/* A path in one of a few buffers, used in turn. */
static const char *path(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static const char *path(const char *fmt, ...)
{
    static char buf[8][512];
    static int at;
    at = (at + 1) % 8;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf[at], sizeof buf[at], fmt, ap);
    va_end(ap);
    if (n < 0 || n >= (int)sizeof buf[at]) {
        say(NULL, "a path is too long");
        exit(1);
    }
    return buf[at];
}

/* A whole file, 0-terminated; NULL if it cannot be read. */
static char *read_file(const char *p, size_t *size)
{
    struct stat st;
    FILE *f = fopen(p, "rb");
    if (!f)
        return NULL;
    char *d = NULL;
    if (fstat(fileno(f), &st) == 0 && S_ISREG(st.st_mode) && st.st_size < 64 << 20) {
        d = tool_alloc((size_t)st.st_size + 1);
        size_t n = fread(d, 1, (size_t)st.st_size, f);
        d[n] = '\0';
        if (size)
            *size = n;
    }
    fclose(f);
    return d;
}

static int make_dirs(const char *p, mode_t mode)
{
    char part[512];
    struct stat st;
    snprintf(part, sizeof part, "%s", p);
    for (char *s = part + 1;; s++)
        if (!*s || *s == '/') {
            char c = *s;
            *s = '\0';
            /* Looked at first: mkdir on a mounted disk is not EEXIST. */
            if ((stat(part, &st) != 0 || !S_ISDIR(st.st_mode)) && mkdir(part, mode) != 0)
                return say(part, "%s", strerror(errno));
            *s = c;
            if (!c)
                return 0;
        }
}

/* A folder and all in it (links are removed, not followed). */
static int remove_tree(const char *p)
{
    struct stat st;
    if (lstat(p, &st) != 0)
        return errno == ENOENT ? 0 : say(p, "%s", strerror(errno));
    if (S_ISDIR(st.st_mode)) {
        DIR *d = opendir(p);
        struct dirent *e;
        int bad = !d;
        while (d && (e = readdir(d))) {
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
                continue;
            size_t n = strlen(p) + strlen(e->d_name) + 2;
            char *sub = tool_alloc(n);
            snprintf(sub, n, "%s/%s", p, e->d_name);
            bad |= remove_tree(sub);
            free(sub);
        }
        if (d)
            closedir(d);
        if (bad)
            return 1;
    }
    return remove(p) == 0 ? 0 : say(p, "%s", strerror(errno));
}

/* ---- Running programs -------------------------------------------------- */

/* Run args in folder `in` (NULL: here). log: where its output goes (-1:
   where ours does); with -v it is copied to our output as well. Returns
   its exit status, 128 + a signal, 127 if it is not there. */
static int run(char *const args[], const char *in, int log)
{
    int p[2] = { -1, -1 }, tee = log >= 0 && verbose, st;
    fflush(stdout);
    if (tee && pipe(p) != 0)
        return say(args[0], "%s", strerror(errno));
    pid_t pid = fork();
    if (pid < 0)
        return say(args[0], "%s", strerror(errno));
    if (pid == 0) {
        if (log >= 0) {
            int null = open("/dev/null", O_RDONLY);
            if (null >= 0)
                dup2(null, 0);
            dup2(tee ? p[1] : log, 1);
            dup2(1, 2);
            if (tee) {
                close(p[0]);
                close(p[1]);
            }
        }
        if (in && chdir(in) != 0) {
            fprintf(stderr, "%s: %s\n", in, strerror(errno));
            _exit(126);
        }
        execvp(args[0], args);
        fprintf(stderr, "%s: %s\n", args[0], errno == ENOENT ? "command not found" : strerror(errno));
        _exit(127);
    }
    if (tee) {
        char buf[4096];
        ssize_t n;
        close(p[1]);
        while ((n = read(p[0], buf, sizeof buf)) > 0 || (n < 0 && errno == EINTR))
            if (n > 0) {
                write(log, buf, (size_t)n);
                write(1, buf, (size_t)n);
            }
        close(p[0]);
    }
    while (waitpid(pid, &st, 0) < 0)
        if (errno != EINTR)
            return 1;
    return WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
}

#define RUN(in, log, ...) run((char *const[]){ __VA_ARGS__, NULL }, in, log)

/* A command as root: through sudo, unless we are root. sudo does not know
   how the command ended: the caller looks at what it was to do. */
#define ROOT_RUN(...) (geteuid() == 0 ? run((char *const[]){ __VA_ARGS__, NULL }, NULL, -1) \
                       : run((char *const[]){ "/bin/sudo", __VA_ARGS__, NULL }, NULL, -1))

/* ---- Which version ----------------------------------------------------- */

/* A release tag, "[v]2027.1[a][-2]", in numbers: v[0..2] the release, v[3]
   its patch (0 none, 1 "a", ...), v[4] the devkit's own number (1 if there
   is none). */
#define TAG 5
static int parse_tag(const char *s, long v[TAG])
{
    int n = 0;
    v[0] = v[1] = v[2] = v[3] = 0;
    v[4] = 1;
    if (*s == 'v')
        s++;
    for (;;) {
        char *end;
        if (*s < '0' || *s > '9' || n == 3)
            return 0;
        errno = 0;
        v[n++] = strtol(s, &end, 10);
        if (errno)
            return 0;
        s = end;
        if (*s != '.')
            break;
        s++;
    }
    if (n >= 2 && *s >= 'a' && *s <= 'z')
        v[3] = *s++ - 'a' + 1;
    if (*s == '-') {
        char *end;
        if (s[1] < '1' || s[1] > '9')
            return 0;
        errno = 0;
        v[4] = strtol(s + 1, &end, 10);
        s = end;
        if (errno)
            return 0;
    }
    return n >= 2 && !*s;
}

static int compare(const long *a, const long *b, int n)
{
    for (int i = 0; i < n; i++)
        if (a[i] != b[i])
            return a[i] < b[i] ? -1 : 1;
    return 0;
}

/* The tag for LeptOS `version` among the lines of f; "" if none will do. */
static void choose(FILE *f, const char *version, char *out, size_t size)
{
    char line[256];
    long os[TAG], v[TAG], best[TAG] = { -1, 0, 0, 0, 0 };
    out[0] = '\0';
    if (!parse_tag(version, os))
        return;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = '\0';
        if (parse_tag(line, v) && compare(v, os, 4) <= 0 && compare(v, best, TAG) > 0) {
            memcpy(best, v, sizeof best);
            snprintf(out, size, "%s", line);
        }
    }
}

static void os_version(char *out, size_t size)
{
    char *text = read_file(OS_RELEASE, NULL), *p = text;
    out[0] = '\0';
    while (p && *p) {
        if (!strncmp(p, "VERSION_ID=", 11)) {
            p += 11;
            p += *p == '"';
            snprintf(out, size, "%.*s", (int)strcspn(p, "\"\r\n"), p);
            break;
        }
        p = strchr(p, '\n');
        p += p != NULL;
    }
    free(text);
}

static int cmd_update(const char *url)
{
    struct stat st;
    char version[32], tag[256] = "", target[300];
    if (lstat(path("%s/.git", dir), &st) != 0) {
        if (rmdir(dir) != 0 && errno != ENOENT)
            return say(dir, "is there, and is not the DevKit's git repository");
        step("devkit", path("cloning %s", url ? url : DEFAULT_URL));
        if (RUN(NULL, -1, "git", "clone", (char *)(url ? url : DEFAULT_URL), dir) != 0)
            return say(NULL, "the DevKit could not be fetched");
    } else {
        step("devkit", "fetching what is new");
        if (url && RUN(dir, -1, "git", "remote", "set-url", "origin", (char *)url) != 0)
            return 1;
        if (RUN(dir, -1, "git", "fetch", "origin", "+refs/heads/*:refs/remotes/origin/*",
                "+refs/tags/*:refs/tags/*") != 0)
            return say(NULL, "the DevKit could not be fetched");
    }
    os_version(version, sizeof version);
    int p[2];
    if (pipe(p) != 0)
        return say("git", "%s", strerror(errno));
    fcntl(p[0], F_SETFD, FD_CLOEXEC);
    fflush(stdout);
    pid_t pid = fork();
    if (pid == 0) {
        dup2(p[1], 1);
        close(p[1]);
        if (chdir(dir) == 0)
            execlp("git", "git", "tag", (char *)NULL);
        _exit(127);
    }
    close(p[1]);
    FILE *f = fdopen(p[0], "r");
    if (f) {
        choose(f, version, tag, sizeof tag);
        fclose(f);
    }
    int code;
    waitpid(pid, &code, 0);
    if (tag[0])
        snprintf(target, sizeof target, "refs/tags/%s", tag);
    else
        snprintf(target, sizeof target, "refs/remotes/origin/main");
    /* Detached, and only if it loses no change of the user's. */
    int log = open(path("%s/log/update.log", cache), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    int bad = RUN(dir, log, "git", "checkout", "-q", target) != 0;
    if (log >= 0)
        close(log);
    if (bad) {
        char *why = read_file(path("%s/log/update.log", cache), NULL);
        if (why)
            fputs(why, stderr);
        free(why);
        return say(NULL, "%s could not be checked out", tag[0] ? tag : "main");
    }
    f = fopen(path("%s/.git/leptos-version", dir), "w");
    if (f) {
        fprintf(f, "%s\n", tag[0] ? tag : "main");
        fclose(f);
    }
    printf("devkit: %s is at %s, for LeptOS %s\n", dir, tag[0] ? tag : "main", version);
    return 0;
}

/* ---- The entries ------------------------------------------------------- */

/* A file or folder name from leptos.json: nothing that leaves the folder. */
static int plain_name(const char *s)
{
    if (!s || !*s || *s == '.' || *s == '-' || strlen(s) > 60)
        return 0;
    for (; *s; s++)
        if (!strchr("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._+-", *s))
            return 0;
    return 1;
}

/* One line of text for a person: no control characters. */
static const char *text(const cJSON *j, const char *key)
{
    char *s = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(j, key));
    for (char *p = s; p && *p; p++)
        if ((unsigned char)*p < ' ' || *p == 0x7f)
            *p = ' ';
    return s ? s : "";
}

static int words(const cJSON *j, const char *key, const char **out, int names)
{
    const cJSON *a = cJSON_GetObjectItemCaseSensitive(j, key), *w;
    int n = 0;
    if (!a)
        return 1;
    if (!cJSON_IsArray(a))
        return 0;
    cJSON_ArrayForEach(w, a) {
        const char *s = cJSON_GetStringValue(w);
        if (!s || n == WORDS || (names && !plain_name(s)))
            return 0;
        out[n++] = s;
    }
    return 1;
}

/* What is wrong with an entry, or NULL. */
static const char *parse_entry(struct entry *e, const cJSON *j)
{
    e->title = text(j, "title");
    e->description = text(j, "description");
    e->why = text(j, "why");
    e->here = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(j, "on_leptos"));
    e->prefix = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(j, "prefix"));
    if (!e->title[0])
        e->title = e->name;
    if (!e->here)
        return NULL;
    if (!words(j, "needs", e->needs, 1) || !words(j, "patches", e->patches, 1) ||
        !words(j, "build", e->build, 0) || !e->build[0])
        return "needs, patches or build";
    e->pack = text(j, "pack");
    size_t n = strlen(e->pack);
    if (!plain_name(e->pack) || n < 6 || strcmp(e->pack + n - 5, ".lapp"))
        return "pack";
    const cJSON *source = cJSON_GetObjectItemCaseSensitive(j, "source");
    if (source) {
        e->url = text(source, "url");
        e->sha256 = text(source, "sha256");
        if (strncmp(e->url, "https://", 8) || strlen(e->sha256) != 64 ||
            strspn(e->sha256, "0123456789abcdef") != 64)
            return "source";
    } else if (e->patches[0]) {
        return "patches without a source";
    }
    return NULL;
}

/* What the entry installs: the name and version in its manifest. Not every
   port calls that manifest.json, and one folder may make several packs: a
   manifest with the pack's name comes first, then any with a name. Without
   one here: the pack's file name. */
static void find_app(struct entry *e)
{
    char own[80];
    snprintf(own, sizeof own, "%.*s.json", (int)(strlen(e->pack) - strlen(".lapp")), e->pack);
    const char *const places[] = { "manifest.json", "manifest-leptos.json", "app/manifest.json", own };
    size_t len = strlen(own) - strlen(".json");
    for (int i = 0; i < 8 && !e->app[0]; i++) {
        char *json = read_file(path("%s/%s/%s", dir, e->folder, places[i % 4]), NULL);
        cJSON *m = json ? cJSON_Parse(json) : NULL;
        free(json);
        const char *name = text(m, "name");
        if (plain_name(name) && (i >= 4 || (strlen(name) == len && !strncmp(name, own, len)))) {
            snprintf(e->app, sizeof e->app, "%s", name);
            snprintf(e->version, sizeof e->version, "%s", text(m, "version"));
        }
        cJSON_Delete(m);
    }
    if (!e->app[0])
        snprintf(e->app, sizeof e->app, "%.*s", (int)len, own);
}

static void add_entry(const char *kind, const char *name)
{
    if (nentries == (int)(sizeof entries / sizeof *entries) || !plain_name(name))
        return;
    struct entry *e = &entries[nentries];
    memset(e, 0, sizeof *e);
    snprintf(e->folder, sizeof e->folder, "%s/%s", kind, name);
    e->name = e->folder + strlen(kind) + 1;
    char *json = read_file(path("%s/%s/leptos.json", dir, e->folder), NULL);
    if (!json)
        return;
    cJSON *j = cJSON_Parse(json);       /* kept: the entry points into it */
    free(json);
    const cJSON *format = cJSON_GetObjectItemCaseSensitive(j, "format");
    if (cJSON_IsNumber(format) && format->valueint > FORMAT) {
        cJSON_Delete(j);
        return;                         /* for a newer LeptOS */
    }
    const char *bad = !cJSON_IsObject(j) || !cJSON_IsNumber(format) ? "not an entry" : parse_entry(e, j);
    if (bad) {
        say(e->folder, "its leptos.json is wrong (%s)", bad);
        cJSON_Delete(j);
        return;
    }
    if (e->here)
        find_app(e);
    nentries++;
}

static int by_name(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

static int load(void)
{
    static const char *const kinds[] = { "ports", "examples" };
    if (access(path("%s/.git", dir), F_OK) != 0)
        return say(NULL, "there is no DevKit in %s yet: devkit update", dir);
    for (int k = 0; k < 2; k++) {
        char *names[256];
        int n = 0;
        DIR *d = opendir(path("%s/%s", dir, kinds[k]));
        struct dirent *e;
        while (d && n < 256 && (e = readdir(d)))
            if (e->d_name[0] != '.')
                names[n++] = strdup(e->d_name);
        if (d)
            closedir(d);
        qsort(names, (size_t)n, sizeof *names, by_name);
        for (int i = 0; i < n; i++) {
            add_entry(kinds[k], names[i]);
            free(names[i]);
        }
    }
    if (!nentries)
        return say(NULL, "this version of the DevKit has nothing that says how to build on LeptOS");
    return 0;
}

/* "make" or "ports/make". */
static struct entry *find(const char *name)
{
    for (int i = 0; i < nentries; i++)
        if (!strcmp(entries[i].name, name) || !strcmp(entries[i].folder, name))
            return &entries[i];
    say(name, "no port or example is called that: devkit list -a");
    return NULL;
}

/* The version of the entry's app that is installed; "" if none is. */
static void installed(const struct entry *e, char *out, size_t size)
{
    out[0] = '\0';
    char *json = e->app[0] ? read_file(path("%s/%s/manifest.json", APPS_DIR, e->app), NULL) : NULL;
    cJSON *m = json ? cJSON_Parse(json) : NULL;
    if (m)
        snprintf(out, size, "%s", text(m, "version")[0] ? text(m, "version") : "?");
    cJSON_Delete(m);
    free(json);
}

/* The version of it that is in PREFIX; "" if none is: the first line of its
   list is "devkit-files 1 <version> <the pack's SHA-256>". */
static void in_system(const char *name, char *out, size_t size, char sha[65])
{
    char *t = read_file(path("%s/%s", LISTS_DIR, name), NULL), v[32] = "", h[65] = "";
    if (t)
        sscanf(t, "devkit-files 1 %31s %64s", v, h);
    snprintf(out, size, "%s", v);
    if (sha)
        memcpy(sha, h, sizeof h);
    free(t);
}

/* Its pack: the app's, or with --system the one made for PREFIX. */
static const char *pack_path(const struct entry *e)
{
    return path("%s/%s/%s%s", dir, e->folder, e->pack, to_system ? ".local" : "");
}

static int built(const struct entry *e)
{
    return e->here && access(pack_path(e), F_OK) == 0;
}

static void at_version(char *out, size_t size)
{
    char *v = read_file(path("%s/.git/leptos-version", dir), NULL);
    snprintf(out, size, "%.*s", v ? (int)strcspn(v, "\r\n") : 0, v ? v : "");
    free(v);
}

/* For the window: "@<version>", then folder, title, version, built (0 or
   1), installed version, on_leptos (0 or 1), description, why, prefix (0 or
   1), the version in PREFIX; tabs between. */
static void print_tab(void)
{
    char v[64], have[32], sys[32];
    at_version(v, sizeof v);
    printf("@%s\n", v);
    for (int i = 0; i < nentries; i++) {
        const struct entry *e = &entries[i];
        installed(e, have, sizeof have);
        in_system(e->name, sys, sizeof sys, NULL);
        printf("%s\t%s\t%s\t%d\t%s\t%d\t%s\t%s\t%d\t%s\n", e->folder, e->title, e->version, built(e), have, e->here,
               e->description, e->why, e->prefix, sys);
    }
}

static void print_list(int all)
{
    char v[64], have[32], sys[32];
    at_version(v, sizeof v);
    printf("The DevKit in %s, at %s\n", dir, v[0] ? v : "a version of your own");
    for (int i = 0; i < nentries; i++) {
        const struct entry *e = &entries[i];
        if (!e->here)
            continue;
        installed(e, have, sizeof have);
        in_system(e->name, sys, sizeof sys, NULL);
        printf("  %-14s %-9s %-13s %s\n", e->name, e->version,
               have[0] ? "installed" : sys[0] ? "in " PREFIX : built(e) ? "built" : "", e->description);
    }
    if (!all)
        return;
    printf("Not on LeptOS:\n");
    for (int i = 0; i < nentries; i++)
        if (!entries[i].here)
            printf("  %-14s %s\n", entries[i].name, entries[i].why);
}

/* ---- The key ----------------------------------------------------------- */

static const char *key_path(void)
{
    return path("%s/.config/leptos/pack.key", getenv("HOME"));
}

/* The key itself in a .pub file's text: its second line. */
static int same_key(const char *a, const char *b)
{
    a = a ? strchr(a, '\n') : NULL;
    b = b ? strchr(b, '\n') : NULL;
    if (!a || !b)
        return 0;
    size_t n = strcspn(a + 1, "\r\n");
    return n > 40 && strcspn(b + 1, "\r\n") == n && !memcmp(a + 1, b + 1, n);
}

static int trusted(const char *pub)
{
    int yes = 0;
    DIR *d = opendir(KEYS_DIR);
    struct dirent *e;
    while (!yes && d && (e = readdir(d))) {
        size_t n = strlen(e->d_name);
        if (n < 5 || strcmp(e->d_name + n - 4, ".pub"))
            continue;
        char *other = read_file(path("%s/%s", KEYS_DIR, e->d_name), NULL);
        yes = same_key(pub, other);
        free(other);
    }
    if (d)
        closedir(d);
    return yes;
}

/* The key packs are signed with: made the first time. */
static int make_key(void)
{
    char key[512], pub[512];
    snprintf(key, sizeof key, "%s", key_path());
    snprintf(pub, sizeof pub, "%.500s.pub", key);
    if (access(key, F_OK) != 0) {
        if (make_dirs(path("%s/.config/leptos", getenv("HOME")), 0700))
            return 1;
        step("devkit", path("making a key to sign packs with: %s", key));
        int log = open("/dev/null", O_WRONLY), was = verbose;
        verbose = 0;
        int bad = RUN(NULL, log, "minisign", "-G", "-W", "-s", key, "-p", pub) != 0;
        verbose = was;
        close(log);
        if (bad || chmod(key, 0600) != 0)
            return say(NULL, "the key could not be made");
    } else if (access(pub, F_OK) != 0 && RUN(NULL, -1, "minisign", "-R", "-s", key, "-p", pub) != 0) {
        return say(key, "its public key could not be made");
    }
    return 0;
}

/* pkg trusts it: root copies the public key to /etc/pkg/keys. */
static int trust_key(void)
{
    char pub[512], to[512];
    snprintf(pub, sizeof pub, "%.500s.pub", key_path());
    char *text = read_file(pub, NULL);
    int ok = trusted(text);
    if (!ok && text) {
        struct passwd *u = getpwuid(getuid());
        snprintf(to, sizeof to, "%s/local-%.32s.pub", KEYS_DIR, u ? u->pw_name : "user");
        step("devkit", path("LeptOS is to trust your key: %s (as root)", to));
        ROOT_RUN("/bin/install", "-m", "644", pub, to);
        ok = trusted(text);
    }
    free(text);
    return ok ? 0 : say(NULL, "LeptOS does not trust your key, so it will not install what you build");
}

/* ---- Building ---------------------------------------------------------- */

static int install_entry(struct entry *e);

static int hash_ok(const char *p, const char *sha)
{
    static uint8_t buf[65536];
    struct sha256 s;
    uint8_t h[SHA256_SIZE];
    char hex[65];
    size_t n;
    FILE *f = fopen(p, "rb");
    if (!f)
        return 0;
    sha256_init(&s);
    while ((n = fread(buf, 1, sizeof buf, f)) > 0)
        sha256_update(&s, buf, n);
    int bad = ferror(f);
    fclose(f);
    sha256_final(&s, h);
    for (int i = 0; i < SHA256_SIZE; i++)
        snprintf(hex + i * 2, 3, "%02x", h[i]);
    return !bad && !strcmp(hex, sha);
}

/* The source, from the cache or the net, checked: its path, or NULL. */
static const char *fetch(const struct entry *e)
{
    static char have[512], part[520];
    snprintf(have, sizeof have, "%.256s/src/%s", cache, e->sha256);
    if (hash_ok(have, e->sha256))
        return have;
    snprintf(part, sizeof part, "%s.part", have);
    step(e->name, path("downloading %.400s", e->url));
    if (RUN(NULL, -1, "curl", "-f", "-L", "-sS", "-o", part, (char *)e->url) != 0) {
        unlink(part);
        say(e->name, "the source could not be downloaded");
        return NULL;
    }
    if (!hash_ok(part, e->sha256)) {
        unlink(part);
        say(e->name, "what was downloaded is not the source the DevKit names (its SHA-256 differs): not used");
        return NULL;
    }
    if (rename(part, have) != 0) {
        say(have, "%s", strerror(errno));
        return NULL;
    }
    return have;
}

static int unpack(struct entry *e, const char *at, int log)
{
    const char *source = fetch(e);
    char up[512];
    snprintf(up, sizeof up, "%.500s/upstream", at);
    if (!source || remove_tree(up) || make_dirs(up, 0755))
        return 1;
    step(e->name, "unpacking");
    if (RUN(NULL, log, "tar", "xf", (char *)source, "-C", up, "--strip-components=1") != 0)
        return 1;
    for (int i = 0; e->patches[i]; i++)
        if (RUN(up, log, "patch", "-p1", "-i", (char *)path("../%s", e->patches[i])) != 0)
            return say(e->name, "%s does not apply", e->patches[i]);
    return 0;
}

static void tail(const char *file)
{
    char *t = read_file(file, NULL);
    size_t n = t ? strlen(t) : 0;
    int lines = 0;
    while (n && lines < 15)
        if (t[--n] == '\n' && t[n + 1])
            lines++;
    if (t)
        fprintf(stderr, "%s", t + n + (t[n] == '\n'));
    free(t);
}

static int build_entry(struct entry *e)
{
    char at[400], logfile[400];
    struct statvfs fs;
    if (!e->here)
        return say(e->name, "does not build on LeptOS. %s", e->why);
    if (to_system && !e->prefix)
        return say(e->name, "can only be installed as an app (without --system)");
    if (e->visiting)
        return say(e->name, "needs itself");
    snprintf(at, sizeof at, "%.256s/%s", dir, e->folder);
    snprintf(logfile, sizeof logfile, "%.256s/log/%s.log", cache, e->name);

    /* What it needs, installed, and on PATH. */
    char bins[1024] = "";
    e->visiting = 1;
    for (int i = 0; e->needs[i]; i++) {
        struct entry *n = find(e->needs[i]);
        char have[32] = "";
        if (n)
            installed(n, have, sizeof have);
        if (n && !have[0])
            in_system(n->name, have, sizeof have, NULL);
        if (!n || (!have[0] && install_entry(n)))
            return say(e->name, "needs %s", e->needs[i]);
        size_t len = strlen(bins);
        snprintf(bins + len, sizeof bins - len, "%s/%s/bin:", APPS_DIR, n->app);
    }
    e->visiting = 0;

    if (statvfs(dir, &fs) == 0) {
        unsigned long long mib = (unsigned long long)fs.f_bavail * fs.f_frsize >> 20;
        if (mib < ROOM_MIB)
            say(NULL, "only %llu MiB are free in %s, which may be too little. LeptOS started from its ISO "
                      "keeps files in memory: install it, or set DEVKIT_HOME to a folder on a disk", mib, dir);
    }
    if (!to_system && make_key())
        return 1;
    int log = open(logfile, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (log < 0)
        return say(logfile, "%s", strerror(errno));
    fcntl(log, F_SETFD, FD_CLOEXEC);
    unlink(pack_path(e));
    /* A build leaves <pack>: with --system it is moved away afterwards, and
       the app's own, if there is one, comes back. */
    char pack[512], keep[520];
    snprintf(pack, sizeof pack, "%.400s/%s", at, e->pack);
    snprintf(keep, sizeof keep, "%.510s.app", pack);
    if (to_system)
        rename(pack, keep);

    int bad = e->url ? unpack(e, at, log) : 0;
    if (!bad) {
        char *was = strdup(getenv("PATH") ? getenv("PATH") : "/bin");
        char *now = tool_alloc(strlen(bins) + strlen(was) + 1);
        sprintf(now, "%s%s", bins, was);
        setenv("PATH", now, 1);
        if (to_system) {
            unsetenv("PACK_KEY");               /* it is no pack for pkg */
            setenv("PREFIX", PREFIX, 1);
        } else {
            setenv("PACK_KEY", key_path(), 1);
            unsetenv("PREFIX");
        }
        step(e->name, "building");
        bad = run((char *const *)e->build, at, log);
        setenv("PATH", was, 1);
        free(now);
        free(was);
        if (to_system && !bad)
            rename(pack, pack_path(e));
        if (!bad && !built(e))
            bad = say(e->name, "the build made no %s", e->pack);
    }
    close(log);
    if (to_system) {
        unlink(pack);
        rename(keep, pack);
    }
    if (bad) {
        if (!verbose)
            tail(logfile);
        return say(e->name, "not built; the whole output is in %s", logfile);
    }
    step(e->name, path("built: %s", pack_path(e)));
    return 0;
}

/* ---- Into /usr/local ---------------------------------------------------- */

struct file {
    char *name, sha[65];                /* below PREFIX */
    unsigned mode;
};
struct files {
    struct file v[512];                 /* (a pack holds no more) */
    int n;
};

static int hash_of(const char *p, char hex[65])
{
    size_t n;
    char *d = read_file(p, &n);
    uint8_t h[SHA256_SIZE];
    if (!d)
        return 1;
    sha256(d, n, h);
    for (int i = 0; i < SHA256_SIZE; i++)
        snprintf(hex + i * 2, 3, "%02x", h[i]);
    free(d);
    return 0;
}

/* A path a port may bring: plain names, in one of these folders. */
static int prefix_path(const char *s)
{
    static const char *const tops[] = { "bin/", "sbin/", "lib/", "include/", "share/", "etc/" };
    char part[256];
    int ok = 0;
    for (size_t i = 0; i < sizeof tops / sizeof *tops; i++)
        ok |= !strncmp(s, tops[i], strlen(tops[i]));
    if (!ok || strlen(s) >= sizeof part)
        return 0;
    for (;;) {
        size_t n = strcspn(s, "/");
        snprintf(part, sizeof part, "%.*s", (int)n, s);
        if (!plain_name(part))
            return 0;
        if (!s[n])
            return 1;
        s += n + 1;
    }
}

static struct file *file_in(struct files *l, const char *name)
{
    for (int i = 0; i < l->n; i++)
        if (!strcmp(l->v[i].name, name))
            return &l->v[i];
    return NULL;
}

/* Its list ("<sha256> <mode> <path>" a line); none: an empty one. */
static void read_list(const char *name, struct files *l)
{
    char *t = read_file(path("%s/%s", LISTS_DIR, name), NULL), sha[65], file[256];
    unsigned mode;
    l->n = 0;
    for (char *s = t; s && (s = strchr(s, '\n')) && *++s;)
        if (l->n < 512 && sscanf(s, "%64s %o %255s", sha, &mode, file) == 3 && prefix_path(file)) {
            struct file *f = &l->v[l->n++];
            f->name = strdup(file);
            f->mode = mode;
            memcpy(f->sha, sha, sizeof sha);
        }
    free(t);
}

static int write_list(const char *name, const char *version, const char *sha, const struct files *a,
                      struct files *b)
{
    char to[512], tmp[520];
    snprintf(to, sizeof to, "%s/%.200s", LISTS_DIR, name);
    snprintf(tmp, sizeof tmp, "%s/.%.200s", LISTS_DIR, name);
    FILE *f = make_dirs(LISTS_DIR, 0755) ? NULL : fopen(tmp, "w");
    if (!f)
        return say(tmp, "%s", strerror(errno));
    fprintf(f, "devkit-files 1 %s %s\n", version, sha);
    for (int i = 0; i < a->n; i++)
        fprintf(f, "%s %04o %s\n", a->v[i].sha, a->v[i].mode, a->v[i].name);
    for (int i = 0; b && i < b->n; i++)
        if (!file_in((struct files *)a, b->v[i].name))
            fprintf(f, "%s %04o %s\n", b->v[i].sha, b->v[i].mode, b->v[i].name);
    int bad = fflush(f) || fsync(fileno(f)) || ferror(f);
    bad |= fclose(f) != 0;
    if (bad || chmod(tmp, 0644) != 0 || rename(tmp, to) != 0) {
        say(to, "%s", strerror(errno));
        unlink(tmp);
        return 1;
    }
    return 0;
}

/* Take one file of a list out of PREFIX, and the folders it leaves empty.
   A changed one in etc/ is the user's, and stays. */
static void take_out(const struct file *f)
{
    char p[512], now[65];
    snprintf(p, sizeof p, PREFIX "/%s", f->name);
    if (!strncmp(f->name, "etc/", 4))
        unlink(path("%s.new", p));
    if (!strncmp(f->name, "etc/", 4) && !hash_of(p, now) && strcmp(now, f->sha)) {
        say(p, "was changed, and stays");
        return;
    }
    if (unlink(p) != 0 && errno != ENOENT) {
        say(p, "%s", strerror(errno));
        return;
    }
    for (char *s; (s = strrchr(p, '/')) && s > p + strlen(PREFIX);) {
        *s = '\0';
        if (rmdir(p) != 0)
            break;
    }
}

/* Copy from below `stage`: beside its place first, then renamed. */
static int put_file(const char *stage, const struct file *f, const char *suffix)
{
    char to[512], tmp[520], at[512];
    size_t n;
    char *d = read_file(path("%s/%s", stage, f->name), &n);
    snprintf(to, sizeof to, PREFIX "/%s%s", f->name, suffix);
    snprintf(tmp, sizeof tmp, "%.500s.new-file", to);
    snprintf(at, sizeof at, "%s", to);
    *strrchr(at, '/') = '\0';
    int fd = !d || make_dirs(at, 0755) ? -1 : open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    int bad = fd < 0;
    for (size_t i = 0; !bad && i < n;) {
        ssize_t k = write(fd, d + i, n - i);
        bad = k <= 0;
        i += bad ? 0 : (size_t)k;
    }
    bad = bad || fsync(fd) != 0;
    if (fd >= 0)
        bad |= close(fd) != 0;
    bad = bad || chmod(tmp, f->mode) != 0 || rename(tmp, to) != 0;
    if (bad) {
        say(to, "%s", strerror(errno));
        unlink(tmp);
    }
    free(d);
    return bad;
}

/* Root's part of install --system. The pack is the user's file: unpacked
   first where only root writes, and read from there. */
static int system_put(const char *name, const char *pack)
{
    static struct files new, old;
    char stage[300], copy[320], sha[65], version[32];
    int bad = 0;
    if (!plain_name(name) || make_dirs(LISTS_DIR, 0755))
        return 1;
    snprintf(stage, sizeof stage, LISTS_DIR "/.stage-%s", name);
    snprintf(copy, sizeof copy, LISTS_DIR "/.stage-%s.zip", name);
    if (remove_tree(stage) || make_dirs(stage, 0700) || RUN(NULL, -1, "/bin/cp", (char *)pack, copy) != 0 ||
        hash_of(copy, sha) || RUN(NULL, -1, "/bin/unzip", "-q", copy, "-d", stage) != 0)
        bad = say(pack, "cannot be unpacked");
    unlink(copy);
    char *json = bad ? NULL : read_file(path("%s/manifest.json", stage), NULL);
    cJSON *m = json ? cJSON_Parse(json) : NULL;
    free(json);
    snprintf(version, sizeof version, "%s", text(m, "version"));
    if (!bad && !plain_name(version))
        bad = say(pack, "has no manifest.json with a version");
    const cJSON *f, *list = cJSON_GetObjectItemCaseSensitive(m, "files");
    read_list(name, &old);
    cJSON_ArrayForEach(f, list) {
        const char *p = text(f, "path");
        struct file *n = &new.v[new.n];
        struct stat st;
        if (bad)
            break;
        if (lstat(path("%s/%s", stage, p), &st) != 0) {
            bad = say(p, "is in the pack's manifest.json, but not in the pack");
            break;
        }
        if (new.n == 512 || !prefix_path(p) || !S_ISREG(st.st_mode) ||
            hash_of(path("%s/%s", stage, p), n->sha)) {
            bad = say(p, "is no file a port may put in " PREFIX);
            break;
        }
        n->name = strdup(p);
        n->mode = strtol(text(f, "mode"), NULL, 8) & 0111 ? 0755 : 0644;
        new.n++;
        /* Somebody else's file is not written over. */
        if (!file_in(&old, p) && lstat(path(PREFIX "/%s", p), &st) == 0)
            bad = say(path(PREFIX "/%s", p), "is there already, and not from this port: nothing was installed");
    }
    cJSON_Delete(m);
    if (!bad && !new.n)
        bad = say(pack, "has no files");
    /* Both lists' files while copying: cut off, it can still be removed. */
    if (!bad)
        bad = write_list(name, version, "unfinished", &new, &old);
    for (int i = 0; !bad && i < new.n; i++) {
        struct file *n = &new.v[i], *o = file_in(&old, n->name);
        char now[65];
        int mine = !strncmp(n->name, "etc/", 4) && o && !hash_of(path(PREFIX "/%s", n->name), now) &&
                   strcmp(now, o->sha) && strcmp(now, n->sha);
        if (mine)
            say(path(PREFIX "/%s", n->name), "was changed, and stays: the new one is beside it (.new)");
        bad = put_file(stage, n, mine ? ".new" : "");
    }
    for (int i = 0; !bad && i < old.n; i++)
        if (!file_in(&new, old.v[i].name))
            take_out(&old.v[i]);
    if (!bad)
        bad = write_list(name, version, sha, &new, NULL);
    remove_tree(stage);
    return bad;
}

static int system_remove(const char *name)
{
    static struct files l;
    if (!plain_name(name))
        return 1;
    read_list(name, &l);
    for (int i = 0; i < l.n; i++)
        take_out(&l.v[i]);
    return unlink(path("%s/%s", LISTS_DIR, name)) != 0;
}

/* remove NAME: also when the DevKit no longer has it. */
static int remove_name(const char *name)
{
    char have[32];
    const char *s = strrchr(name, '/');
    name = s ? s + 1 : name;
    if (plain_name(name))
        in_system(name, have, sizeof have, NULL);
    if (!plain_name(name) || !have[0])
        return say(name, "is not in " PREFIX " (an app is removed with the App Manager, or sudo pkg remove)");
    step(name, "removing from " PREFIX " (as root)");
    ROOT_RUN("/bin/devkit", "system-remove", (char *)name);
    in_system(name, have, sizeof have, NULL);
    if (have[0])
        return say(name, "not removed");
    step(name, "removed");
    return 0;
}

static int install_system(struct entry *e)
{
    char pack[512], want[65], sha[65], have[32];
    snprintf(pack, sizeof pack, "%s", pack_path(e));
    step(e->name, "installing into " PREFIX " (as root)");
    ROOT_RUN("/bin/devkit", "system-put", (char *)e->name, pack);
    in_system(e->name, have, sizeof have, sha);
    if (hash_of(pack, want) || strcmp(want, sha))
        return say(e->name, "not installed");
    step(e->name, "installed in " PREFIX "; devkit remove takes it out again");
    return 0;
}

static int install_entry(struct entry *e)
{
    char pack[512], now[512];
    if (!built(e) && build_entry(e))
        return 1;
    if (to_system)
        return install_system(e);
    if (make_key() || trust_key())
        return 1;
    snprintf(pack, sizeof pack, "%.256s/%s/%s", dir, e->folder, e->pack);
    snprintf(now, sizeof now, "%s/%s.lapp", PACKS_DIR, e->app);
    step(e->name, "installing (as root)");
    ROOT_RUN("/bin/pkg", "install", pack);
    /* Installed is what is where pkg puts it. */
    size_t a = 0, b = 1;
    char *ours = read_file(pack, &a), *theirs = read_file(now, &b);
    int same = ours && theirs && a == b && !memcmp(ours, theirs, a);
    free(ours);
    free(theirs);
    if (!same)
        return say(e->name, "not installed");
    step(e->name, path("installed: %s/%s", APPS_DIR, e->app));
    return 0;
}

static int clean_entry(struct entry *e)
{
    int bad = remove_tree(path("%s/%s/upstream", dir, e->folder)) |
              remove_tree(path("%s/%s/build", dir, e->folder));
    for (to_system = 0; to_system < 2; to_system++)
        if (built(e))
            bad |= unlink(pack_path(e)) != 0;
    to_system = 0;
    return bad;
}

static int show_log(struct entry *e)
{
    char *t = read_file(path("%s/log/%s.log", cache, e->name), NULL);
    if (!t)
        return say(e->name, "has not been built yet");
    fputs(t, stdout);
    free(t);
    return 0;
}

/* ---- main -------------------------------------------------------------- */

static int usage(void)
{
    fprintf(stderr, "usage: devkit update [url]\n"
                    "       devkit list [-a]\n"
                    "       devkit build [-v] name...\n"
                    "       devkit install [-v] [--system] name...   (--system: into " PREFIX ", not as an app)\n"
                    "       devkit remove name...                    (from " PREFIX ")\n"
                    "       devkit clean name... | log name | key\n");
    return 2;
}

int main(int argc, char **argv)
{
    const char *home = getenv("HOME"), *other = getenv("DEVKIT_HOME"), *cmd = NULL;
    int n = 0, all = 0, tab = 0, status = 0;
    tool_name = "devkit";
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "-v"))
            verbose = 1;
        else if (!strcmp(a, "-a"))
            all = 1;
        else if (!strcmp(a, "--system"))
            to_system = 1;
        else if (!strcmp(a, "--tab"))
            tab = 1;
        else if (!strcmp(a, "--as-root"))
            as_root = 1;                /* the boot test */
        else if (a[0] == '-')
            return usage();
        else if (!cmd)
            cmd = a;
        else
            argv[n++] = argv[i];
    }
    if (!cmd)
        return usage();
    if (!strcmp(cmd, "choose") && n == 1) {     /* the tag rule alone: tags on standard input */
        char tag[256];
        choose(stdin, argv[0], tag, sizeof tag);
        puts(tag[0] ? tag : "main");
        return 0;
    }
    if ((!strcmp(cmd, "system-put") && n == 2) || (!strcmp(cmd, "system-remove") && n == 1)) {
        if (geteuid() != 0)
            return say(cmd, "is root's part of devkit install --system and devkit remove");
        umask(022);
        return n == 2 ? system_put(argv[0], argv[1]) : system_remove(argv[0]);
    }
    if (to_system && strcmp(cmd, "install") && strcmp(cmd, "build"))
        return usage();
    if (!home || home[0] != '/' || strlen(home) > 200 || (other && (other[0] != '/' || strlen(other) > 250)))
        return say(NULL, "HOME (or DEVKIT_HOME) is not the full path of a folder");
    if (other)
        snprintf(dir, sizeof dir, "%s", other);
    else
        snprintf(dir, sizeof dir, "%s/devkit", home);
    snprintf(cache, sizeof cache, "%s/.cache/devkit", home);

    int does = !strcmp(cmd, "update") || !strcmp(cmd, "build") || !strcmp(cmd, "install") ||
               !strcmp(cmd, "clean") || !strcmp(cmd, "key");
    if (does && geteuid() == 0 && !as_root)
        return say(NULL, "not as root: it runs other people's build scripts. Installing asks for root by itself");
    if (does && (make_dirs(path("%s/src", cache), 0755) || make_dirs(path("%s/log", cache), 0755)))
        return 1;

    if (!strcmp(cmd, "update") && n <= 1)
        return cmd_update(n ? argv[0] : NULL);
    if (!strcmp(cmd, "key") && !n)
        return make_key() || trust_key();
    if (!strcmp(cmd, "remove") && n) {
        for (int i = 0; i < n; i++)
            status |= remove_name(argv[i]);
        return status;
    }
    if (!strcmp(cmd, "list") && !n) {
        if (load())
            return 1;
        if (tab)
            print_tab();
        else
            print_list(all);
        return 0;
    }
    int (*one)(struct entry *) = !strcmp(cmd, "build")     ? build_entry
                                 : !strcmp(cmd, "install") ? install_entry
                                 : !strcmp(cmd, "clean")   ? clean_entry
                                 : !strcmp(cmd, "log")     ? show_log
                                                           : NULL;
    if (!one || !n)
        return usage();
    if (load())
        return 1;
    for (int i = 0; i < n; i++) {
        struct entry *e = find(argv[i]);
        status |= !e || one(e);
    }
    return status;
}
