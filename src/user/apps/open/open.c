/*
 * open - open a file in the app made for it.
 *
 *   open [-n] [--choose | --with <app>] <file>
 *     -n          print what would run (or which apps it would ask about),
 *                 but run nothing and show no dialog
 *     --choose    always ask, even if a choice is remembered ("Open with...")
 *     --with app  open it in that app
 *
 * Apps say which files they open in their pack's manifest, by extension:
 *   "file_types": [".html", ".htm"]
 * open asks regd for the installed packs (REG_LIST), reads each one's
 * <mount>/manifest.json, and collects the packs that list the file's
 * extension (letter case ignored). Installing a pack adds its types;
 * removing it takes them away. (Listing /apps would not do: the packs are
 * mounts, and a mount point does not appear in its parent's listing.)
 *
 * One app: it opens the file. Several: the user's remembered choice, if any
 * (~/.config/filetypes, lines ".html netsurf"), else an "Open with" dialog
 * (a form generated here, shown by /bin/formdlg) with an "Always use this
 * app" box that remembers the choice. None: a message says so.
 *
 * Files of the system itself open in a base program, not a pack: a table
 * here (base[]), tried first. A .lpatch (a system patch) opens in the
 * System Update window, /bin/sysupdate <path>.
 *
 * The app is started through applaunch (applaunch <app> <absolute path>),
 * so the manifest's entry, type and terminal setting apply as always. An app
 * that takes URLs rather than paths (NetSurf) says "file_arg": "url" and is
 * given file:///the/path, percent-encoded. A folder opens in Files instead.
 *
 * Exit status: what applaunch returned (0: started), 1 cancelled, 2 usage
 * or no such file, 3 no app opens this kind of file.
 */

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <pwd.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "cJSON.h"
#include "libintl.h"                    /* the dialog in the user's language */
#include "gfx.h"
#include "rat.h"
#include <rat/reg.h>

#define _(s)  gettext(s)
#define MAX_APPS 32
#define NAME_MAX_ 32
#define TITLE_MAX 64
#define EXT_MAX   16

extern char **environ;

struct app {
    char name[NAME_MAX_];       /* the pack's name: what applaunch takes */
    char title[TITLE_MAX + NAME_MAX_ + 4];  /* what the dialog shows: no two the same */
    int url;                    /* "file_arg": "url": give it a file:// URL */
};

static struct app cands[MAX_APPS];
static int ncands;

/* The system's own file types: a base program opens them (run as it is,
   not through applaunch: it is no pack). */
static const struct { const char *ext, *prog; } base[] = {
    { ".lpatch", "/bin/sysupdate" },
};

/* The file's extension, lower-cased, with its dot (".html"); "" if none. A
   leading dot alone (".profile") is a hidden file's name, not an extension. */
static void file_ext(const char *path, char *out, size_t cap)
{
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    const char *dot = strrchr(base, '.');
    out[0] = '\0';
    if (!dot || dot == base || strlen(dot) >= cap)
        return;
    size_t i = 0;
    for (; dot[i]; i++)
        out[i] = (char)tolower((unsigned char)dot[i]);
    out[i] = '\0';
}

/* A whole file into a malloc'd, NUL-terminated buffer (NULL on failure). */
static char *slurp(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    size_t cap = 4096, len = 0;
    char *buf = malloc(cap);
    size_t n;
    while (buf && (n = fread(buf + len, 1, cap - len - 1, f)) > 0) {
        len += n;
        if (cap - len - 1 == 0) {
            char *nb = realloc(buf, cap * 2);
            if (!nb) { free(buf); buf = NULL; break; }
            buf = nb;
            cap *= 2;
        }
    }
    fclose(f);
    if (buf)
        buf[len] = '\0';
    return buf;
}

/* Does this pack's manifest list `ext` in "file_types"? Fills in the app. */
static int pack_opens(const char *name, const char *mount, const char *ext, struct app *a)
{
    char path[PATH_MAX];
    snprintf(path, sizeof path, "%s/manifest.json", mount);
    char *text = slurp(path);
    if (!text)
        return 0;
    int found = 0;
    cJSON *m = cJSON_Parse(text);
    cJSON *types = cJSON_GetObjectItemCaseSensitive(m, "file_types");
    cJSON *t;
    cJSON_ArrayForEach(t, types) {
        if (cJSON_IsString(t) && strcasecmp(t->valuestring, ext) == 0) {
            found = 1;
            break;
        }
    }
    if (found) {
        cJSON *jn = cJSON_GetObjectItemCaseSensitive(m, "name");
        /* The title in the user's language: "title[hu_HU]", "title[hu]", "title". */
        char key[48];
        const char *lang = intl_language();
        snprintf(key, sizeof key, "title[%.*s]", (int)strcspn(lang, "."), lang);
        cJSON *jt = cJSON_GetObjectItemCaseSensitive(m, key);
        if (!cJSON_IsString(jt)) {
            snprintf(key, sizeof key, "title[%.*s]", (int)strcspn(lang, "_."), lang);
            jt = cJSON_GetObjectItemCaseSensitive(m, key);
        }
        if (!cJSON_IsString(jt))
            jt = cJSON_GetObjectItemCaseSensitive(m, "title");
        snprintf(a->name, sizeof a->name, "%s", cJSON_IsString(jn) ? jn->valuestring : name);
        snprintf(a->title, TITLE_MAX, "%s", cJSON_IsString(jt) ? jt->valuestring : a->name);
        cJSON *ja = cJSON_GetObjectItemCaseSensitive(m, "file_arg");
        a->url = cJSON_IsString(ja) && strcmp(ja->valuestring, "url") == 0;
    }
    cJSON_Delete(m);
    free(text);
    return found;
}

static int by_title(const void *x, const void *y)
{
    return strcasecmp(((const struct app *)x)->title, ((const struct app *)y)->title);
}

/* Every installed pack that opens `ext`, sorted by title (a stable order
   for the dialog). */
static void find_apps(const char *ext)
{
    int64_t regd = sys_lookup("regd");
    if (regd < 0)
        return;
    static struct reg_request rq;
    static struct reg_reply rp;
    for (uint32_t i = 0; ncands < MAX_APPS; i++) {
        memset(&rq, 0, sizeof rq);
        rq.op = REG_LIST;
        rq.index = i;
        if (sys_call((uint64_t)regd, &rq, sizeof rq, &rp, sizeof rp) < 0 || rp.status < 0)
            break;                                  /* past the last pack */
        if (pack_opens(rp.entry.name, rp.entry.mount, ext, &cands[ncands]))
            ncands++;
    }
    int twice[MAX_APPS] = { 0 };
    for (int i = 0; i < ncands; i++)
        for (int j = 0; j < ncands; j++)
            twice[i] |= j != i && strcmp(cands[i].title, cands[j].title) == 0;
    for (int i = 0; i < ncands; i++)
        if (twice[i]) {
            size_t n = strlen(cands[i].title);
            snprintf(cands[i].title + n, sizeof cands[i].title - n, " (%s)", cands[i].name);
        }
    qsort(cands, (size_t)ncands, sizeof cands[0], by_title);
}

static int find_cand(const char *name)
{
    for (int i = 0; i < ncands; i++)
        if (strcmp(cands[i].name, name) == 0)
            return i;
    return -1;
}

/* ~/.config/filetypes, for the user running us. */
static int prefs_path(char *out, size_t cap, int make_dir)
{
    struct passwd *pw = getpwuid(getuid());
    if (!pw || !pw->pw_dir || !pw->pw_dir[0])
        return -1;
    if (make_dir) {
        char dir[PATH_MAX];
        snprintf(dir, sizeof dir, "%s/.config", pw->pw_dir);
        mkdir(dir, 0755);                       /* fine if it is there already */
    }
    snprintf(out, cap, "%s/.config/filetypes", pw->pw_dir);
    return 0;
}

/* The remembered app for `ext`, or "" if there is none. */
static void pref_get(const char *ext, char *app, size_t cap)
{
    char path[PATH_MAX], line[128], e[EXT_MAX], a[NAME_MAX_];
    app[0] = '\0';
    if (prefs_path(path, sizeof path, 0) < 0)
        return;
    FILE *f = fopen(path, "r");
    if (!f)
        return;
    while (fgets(line, sizeof line, f))
        if (line[0] != '#' && sscanf(line, "%15s %31s", e, a) == 2 && strcasecmp(e, ext) == 0)
            snprintf(app, cap, "%s", a);
    fclose(f);
}

/* Remember `app` for `ext`: the file is rewritten with that line replaced
   (or added) and every other line kept. */
static void pref_set(const char *ext, const char *app)
{
    char path[PATH_MAX], tmp[PATH_MAX + 8];
    if (prefs_path(path, sizeof path, 1) < 0)
        return;
    snprintf(tmp, sizeof tmp, "%s.new", path);
    FILE *out = fopen(tmp, "w");
    if (!out)
        return;
    FILE *in = fopen(path, "r");
    char line[128], e[EXT_MAX];
    if (in) {
        while (fgets(line, sizeof line, in)) {
            if (sscanf(line, "%15s", e) == 1 && strcasecmp(e, ext) == 0)
                continue;                       /* the old choice: replaced */
            fputs(line, out);
            if (!strchr(line, '\n'))
                fputc('\n', out);
        }
        fclose(in);
    } else {
        fputs("# The app each kind of file opens in (set by \"Always use this app\").\n", out);
    }
    fprintf(out, "%s %s\n", ext, app);
    fclose(out);
    rename(tmp, path);
}

/* Text for XML: & < > " escaped. */
static void xml_escape(char *out, size_t cap, const char *s)
{
    size_t o = 0;
    for (; *s && o + 7 < cap; s++) {
        const char *r = *s == '&' ? "&amp;" : *s == '<' ? "&lt;" : *s == '>' ? "&gt;"
                      : *s == '"' ? "&quot;" : NULL;
        if (r) { memcpy(out + o, r, strlen(r)); o += strlen(r); }
        else out[o++] = *s;
    }
    out[o] = '\0';
}

/* The "Open with" dialog: returns the chosen candidate's index, or -1 if
   cancelled. *always is set if "Always use this app" was ticked. */
static int ask(const char *file, const char *ext, int current, int *always)
{
    static char ui[8192], out[1024];
    char t[3 * sizeof cands[0].title + 1];
    const char *b = strrchr(file, '/');
    /* The words, in the user's language, made XML. */
    char what[600], always_text[400], title_x[200], tmp[400];
    snprintf(tmp, sizeof tmp, _("Open %s with:"), b ? b + 1 : file);
    xml_escape(what, sizeof what, tmp);
    snprintf(tmp, sizeof tmp, _("Always use this app for %s files"), ext);
    xml_escape(always_text, sizeof always_text, tmp);
    xml_escape(title_x, sizeof title_x, _("Open With"));

    int n = snprintf(ui, sizeof ui,
        "<ui version=\"4.0\"><widget class=\"QDialog\" name=\"OpenWith\">"
        "<property name=\"windowTitle\"><string>%s</string></property>"
        "<layout class=\"QVBoxLayout\" name=\"v\">"
        "<item><widget class=\"QLabel\" name=\"what\"><property name=\"text\">"
        "<string>%s</string></property></widget></item>"
        "<item><widget class=\"QListWidget\" name=\"app\">"
        "<property name=\"minimumSize\"><size><width>260</width><height>0</height></size></property>"
        "<property name=\"currentRow\"><number>%d</number></property>",
        title_x, what, current);
    for (int i = 0; i < ncands && n < (int)sizeof ui - 256; i++) {
        xml_escape(t, sizeof t, cands[i].title);
        n += snprintf(ui + n, sizeof ui - (size_t)n,
            "<item><property name=\"text\"><string>%s</string></property></item>", t);
    }
    snprintf(ui + n, sizeof ui - (size_t)n,
        "</widget></item>"
        "<item><widget class=\"QCheckBox\" name=\"always\"><property name=\"text\">"
        "<string>%s</string></property></widget></item>"
        "<item><widget class=\"QDialogButtonBox\" name=\"buttons\">"
        "<property name=\"standardButtons\"><set>QDialogButtonBox::Cancel|QDialogButtonBox::Ok</set></property>"
        "</widget></item></layout></widget></ui>", always_text);

    if (gfx_form(ui, NULL, out, sizeof out) != 0)
        return -1;
    char title[sizeof cands[0].title], tick[4] = "0";
    if (!gfx_form_get(out, "app", title, sizeof title))
        return -1;
    gfx_form_get(out, "always", tick, sizeof tick);
    *always = tick[0] == '1';
    for (int i = 0; i < ncands; i++)
        if (strcmp(cands[i].title, title) == 0)
            return i;
    return -1;
}

/* file:// plus the path, with every byte but A-Z a-z 0-9 - . _ ~ / written
   as %XX (RFC 3986), so a space or a '#' in a name stays part of the path. */
static void file_url(const char *path, char *out, size_t cap)
{
    static const char hex[] = "0123456789ABCDEF";
    size_t o = (size_t)snprintf(out, cap, "file://");
    for (const unsigned char *p = (const unsigned char *)path; *p && o + 4 < cap; p++) {
        if (isalnum(*p) || strchr("-._~/", *p)) {
            out[o++] = (char)*p;
        } else {
            out[o++] = '%';
            out[o++] = hex[*p >> 4];
            out[o++] = hex[*p & 15];
        }
    }
    out[o] = '\0';
}

/* Run a program by its full path and wait for it: its exit status, or 127.
   A full path, not a PATH search: Files starts us with no environment. A
   failure is shown in a message box, since whoever clicked sees no stderr. */
static int run(const char *prog, char *const argv[])
{
    pid_t pid;
    int err = posix_spawn(&pid, prog, NULL, NULL, argv, environ);
    if (err) {
        char msg[160];
        snprintf(msg, sizeof msg, _("Could not start %s: %s."), prog, strerror(err));
        fprintf(stderr, "open: %s\n", msg);
        gfx_error(msg);
        return 127;
    }
    int st = 0;
    if (waitpid(pid, &st, 0) < 0)
        return 127;
    return WIFEXITED(st) ? WEXITSTATUS(st) : 127;
}

static int usage(void)
{
    fprintf(stderr, "usage: open [-n] [--choose | --with <app>] <file>\n");
    return 2;
}

int main(int argc, char **argv)
{
    textdomain("open");
    int dry = 0, choose = 0, i = 1;
    const char *with = NULL;
    for (; i < argc && argv[i][0] == '-'; i++) {
        if (!strcmp(argv[i], "--")) { i++; break; }
        if (!strcmp(argv[i], "-n")) dry = 1;
        else if (!strcmp(argv[i], "--choose")) choose = 1;
        else if (!strcmp(argv[i], "--with") && i + 1 < argc) with = argv[++i];
        else return usage();
    }
    if (i != argc - 1)
        return usage();

    char file[PATH_MAX];
    if (!realpath(argv[i], file)) {
        fprintf(stderr, "open: %s: %s\n", argv[i], strerror(errno));
        return 2;
    }

    struct stat st;
    if (stat(file, &st) == 0 && S_ISDIR(st.st_mode)) {     /* a folder: Files */
        char *fa[] = { "filer", file, NULL };
        if (dry) { printf("open: would run: filer %s\n", file); return 0; }
        return run("/bin/filer", fa);
    }

    char ext[EXT_MAX];
    file_ext(file, ext, sizeof ext);
    for (size_t b = 0; !with && b < sizeof base / sizeof base[0]; b++)
        if (!strcmp(ext, base[b].ext)) {
            char *ba[] = { (char *)base[b].prog, file, NULL };
            if (dry) { printf("open: would run: %s %s\n", base[b].prog, file); return 0; }
            return run(base[b].prog, ba);
        }
    char app[NAME_MAX_] = "";
    int as_url = 0;

    if (with) {
        snprintf(app, sizeof app, "%s", with);
        if (ext[0]) {                       /* if it is a candidate, use its file_arg */
            find_apps(ext);
            int w = find_cand(with);
            as_url = w >= 0 && cands[w].url;
        }
    } else {
        if (ext[0])
            find_apps(ext);
        if (ncands == 0) {
            char msg[PATH_MAX + 96];
            if (ext[0])
                snprintf(msg, sizeof msg, _("No installed app opens %s files."), ext);
            else
                snprintf(msg, sizeof msg, _("%s has no extension, so there is no app to open it in."), file);
            if (dry) printf("open: %s\n", msg);
            else gfx_info(msg);
            return 3;
        }
        char pref[NAME_MAX_];
        pref_get(ext, pref, sizeof pref);
        int p = pref[0] ? find_cand(pref) : -1;          /* gone if its pack was removed */

        int k = -1;
        if (!choose && ncands == 1)
            k = 0;
        else if (!choose && p >= 0)
            k = p;
        if (k >= 0) {
            snprintf(app, sizeof app, "%s", cands[k].name);
            as_url = cands[k].url;
        } else if (dry) {
            printf("open: would ask, for %s:", ext);
            for (int k = 0; k < ncands; k++)
                printf(" %s", cands[k].name);
            printf("\n");
            return 0;
        } else {
            int always = 0;
            k = ask(file, ext, p >= 0 ? p : 0, &always);
            if (k < 0)
                return 1;
            snprintf(app, sizeof app, "%s", cands[k].name);
            as_url = cands[k].url;
            if (always)
                pref_set(ext, app);
        }
    }

    static char arg[3 * PATH_MAX + 8];
    if (as_url)
        file_url(file, arg, sizeof arg);
    else
        snprintf(arg, sizeof arg, "%s", file);
    if (dry) {
        printf("open: would run: applaunch %s %s\n", app, arg);
        return 0;
    }
    char *la[] = { "applaunch", app, arg, NULL };
    return run("/bin/applaunch", la);
}
