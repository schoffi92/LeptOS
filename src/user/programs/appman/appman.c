/*
 * appman - the App Manager.
 *
 * Shows the installed application packs (what regd manages) with how much
 * disk each one uses, and lets a user launch, install or remove them. It is
 * a view of regd's data: regd owns the registry, this only reads it (REG_LIST)
 * and, for changes, drives the pkg tool.
 *
 * The window is the standard form dialog (formdlg), like every other dialog:
 * appman.ui, filled with the apps -- each list item carries its details
 * (version, size, type, description, company from the pack's manifest),
 * which the form's labels show for the selected one, and a search box
 * filters the list. The result says which app and which button were chosen.
 * After Install or Remove it shows the form again with the new list; Launch
 * starts the app and closes the manager, so the app comes up in front.
 *
 * Who may do what follows the system's rules, not this program's: reading the
 * registry is open to anyone, so any user may browse and launch; installing
 * and removing are root-only, enforced inside pkg. So a user's pkg runs
 * through the sudo service, which asks an administrator for their password on
 * the trusted prompt and refuses everyone else.
 *
 *   appman            show the App Manager (also how the desktop launches it)
 *   appman --list     print the apps (with sizes) and exit -- no window. It
 *                     shares load_apps() with the window, so a boot self-test
 *                     can exercise the data path headlessly.
 */

#include <rat/reg.h>
#include "rat.h"
#include "gfx.h"
#include "fs.h"
#include "uiform.h"
#include "libintl.h"
#include "pty_client.h"
#include "userdir.h"
#include <rat/sudo.h>

#define _(s)  gettext(s)

static int64_t regd = -1;

struct app {
    struct reg_entry e;
    uint64_t size;                      /* the .lapp file's size, bytes */
    char title[64];                     /* from its manifest; else its name */
    char description[256];              /* from its manifest, or "" */
    char company[96];
};
static struct app apps[REG_MAX];
static int count;                       /* apps installed */

/* The apps by name: indices into apps[]. sel indexes view[]. */
static int view[REG_MAX];
static int nview, sel;

/* ------------------------------------------------------------------------ */
/* Talking to regd                                                          */
/* ------------------------------------------------------------------------ */
static int connect_regd(void)
{
    for (int i = 0; i < 300 && regd < 0; i++) {
        regd = sys_lookup("regd");
        if (regd < 0)
            sys_sleep(10);
    }
    return regd >= 0 ? 0 : -1;
}

/* "Doom" before "edit": compare ignoring case. */
static int cmp_ci(const char *a, const char *b)
{
    for (;; a++, b++) {
        int x = *a >= 'A' && *a <= 'Z' ? *a + 32 : *a, y = *b >= 'A' && *b <= 'Z' ? *b + 32 : *b;
        if (x != y || !x) return x - y;
    }
}

/* A "key": "string" of a (small) manifest.json, with \" \\ \n \t \/ undone.
   Returns 1 if found. */
static int json_str(const char *js, const char *key, char *out, size_t cap)
{
    size_t kl = strlen(key);
    for (const char *p = js; *p; p++) {
        if (p[0] != '"')
            continue;
        size_t m = 0;                       /* "key" here? */
        while (m < kl && p[1 + m] == key[m]) m++;
        if (m < kl || p[1 + kl] != '"')
            continue;
        const char *v = p + 2 + kl;
        while (*v == ' ' || *v == '\t' || *v == '\r' || *v == '\n') v++;
        if (*v++ != ':') continue;
        while (*v == ' ' || *v == '\t' || *v == '\r' || *v == '\n') v++;
        if (*v++ != '"') continue;
        size_t o = 0;
        for (; *v && *v != '"' && o + 1 < cap; v++) {
            char c = *v;
            if (c == '\\' && v[1]) {
                c = *++v;
                c = c == 'n' ? '\n' : c == 't' ? ' ' : c == 'u' ? '?' : c;
                if (*v == 'u') for (int k = 0; k < 4 && v[1]; k++) v++;
            }
            out[o++] = c;
        }
        out[o] = '\0';
        return 1;
    }
    return 0;
}

/* key's value in the user's language: "key[hu_HU]", else "key[hu]", else
   "key" (as a .desktop file's Name[hu]). */
static int json_str_lang(const char *js, const char *key, char *out, size_t cap)
{
    const char *lang = intl_language();
    int full = 0, base;                     /* "hu_HU" and "hu" of "hu_HU.UTF-8" */
    while (lang[full] && lang[full] != '.') full++;
    for (base = 0; base < full && lang[base] != '_'; base++) {}
    for (int pass = 0; pass < 2; pass++) {
        int n = pass ? base : full;
        char k[64];
        size_t kl = strlen(key);
        if (n < 1 || kl + (size_t)n + 3 > sizeof k) continue;
        memcpy(k, key, kl);                 /* key[<n bytes of lang>] */
        k[kl] = '[';
        memcpy(k + kl + 1, lang, (size_t)n);
        k[kl + 1 + n] = ']';
        k[kl + 2 + n] = '\0';
        if (json_str(js, k, out, cap) && out[0]) return 1;
    }
    return json_str(js, key, out, cap);
}

/* Title, description and company, from the mounted pack's manifest.json. */
static void load_meta(struct app *a)
{
    static char js[4096];
    char path[REG_PATH_MAX + 16];
    rat_snprintf(path, sizeof path, "%s/manifest.json", a->e.mount);
    js[0] = '\0';
    struct fs_stat st;
    int64_t h = fs_open(path, FS_READ_ACCESS, 0, &st);
    if (h >= 0) {
        int64_t n = fs_read((uint32_t)h, 0, js, sizeof js - 1);
        js[n > 0 ? n : 0] = '\0';
        fs_close((uint32_t)h);
    }
    if (!json_str_lang(js, "title", a->title, 48) || !a->title[0])
        rat_snprintf(a->title, sizeof a->title, "%s", a->e.name);
    if (!json_str_lang(js, "description", a->description, sizeof a->description))
        a->description[0] = '\0';
    if (!json_str(js, "company", a->company, sizeof a->company))
        a->company[0] = '\0';
}

/* Sort the apps by title into view[]. */
static void rebuild_view(void)
{
    nview = 0;
    for (int i = 0; i < count; i++)
        view[nview++] = i;
    for (int a = 0; a < nview; a++)         /* small N: a plain selection sort */
        for (int b = a + 1; b < nview; b++)
            if (cmp_ci(apps[view[a]].title, apps[view[b]].title) > 0) {
                int t = view[a]; view[a] = view[b]; view[b] = t;
            }
    if (sel >= nview) sel = nview ? nview - 1 : 0;
    if (sel < 0) sel = 0;
}

/* Fill apps[]/count from regd, with each pack's size, then rebuild the view. */
static int load_apps(void)
{
    count = 0;
    if (regd < 0 && connect_regd() < 0)
        return -1;
    for (uint32_t i = 0; count < REG_MAX; i++) {
        struct reg_request rq;
        struct reg_reply rp;
        memset(&rq, 0, sizeof(rq));
        rq.op = REG_LIST;
        rq.index = i;
        if (sys_call((uint64_t)regd, &rq, sizeof(rq), &rp, sizeof(rp)) < 0 || rp.status < 0)
            break;
        apps[count].e = rp.entry;
        struct fs_stat st;
        apps[count].size = fs_stat(rp.entry.pack, &st) >= 0 ? st.size : 0;
        load_meta(&apps[count]);
        count++;
    }
    /* The window gives a title back, so two apps may not share one. */
    static uint8_t twice[REG_MAX];
    for (int i = 0; i < count; i++) {
        twice[i] = 0;
        for (int j = 0; j < count; j++)
            twice[i] |= j != i && !strcmp(apps[i].title, apps[j].title);
    }
    for (int i = 0; i < count; i++)
        if (twice[i]) {
            uint64_t n = strlen(apps[i].title);
            rat_snprintf(apps[i].title + n, sizeof apps[i].title - n, " (%s)", apps[i].e.name);
        }
    rebuild_view();
    return count;
}

static struct app *cur(void) { return nview ? &apps[view[sel]] : 0; }

/* ------------------------------------------------------------------------ */
/* Changing the registry -- by spawning pkg or applaunch                    */
/* ------------------------------------------------------------------------ */
static int64_t spawn_elf(const char *prog, const char *spawn_name,
                         const char *args, size_t len, uint64_t argc)
{
    struct fs_stat st;
    int64_t h = fs_open(prog, FS_READ_ACCESS, 0, &st);
    if (h < 0)
        return h;
    if (!(st.mode & 0111) || st.type != FS_TYPE_FILE) {
        fs_close((uint32_t)h);
        return RAT_EACCES;
    }
    uint64_t size = (st.size + 4095) & ~4095ull;
    if (!size)
        size = 4096;
    int64_t image = sys_mmap(0, size);
    if (image < 0) {
        fs_close((uint32_t)h);
        return image;
    }
    int64_t err = 0;
    uint64_t done = 0;
    while (done < st.size) {
        int64_t r = fs_read((uint32_t)h, done, (char *)image + done, st.size - done);
        if (r <= 0) { err = r < 0 ? r : RAT_EIO; break; }
        done += (uint64_t)r;
    }
    fs_close((uint32_t)h);

    int64_t pid = err;
    if (!err) {
        char name[16];
        rat_snprintf(name, sizeof(name), "%s", spawn_name);
        struct rat_spawn s = {
            .image = (uint64_t)image, .image_size = st.size, .name = (uint64_t)name,
            .args = (uint64_t)args, .args_size = len, .argc = argc,
        };
        pid = sys_spawn_full(&s);       /* inherits our uid/gid */
    }
    sys_munmap((uint64_t)image, size);
    return pid;
}

static size_t build_args(char *buf, size_t cap, const char **toks, int n)
{
    size_t len = 0;
    for (int i = 0; i < n; i++) {
        size_t t = strlen(toks[i]) + 1;
        if (len + t > cap)
            return 0;
        memcpy(buf + len, toks[i], t);
        len += t;
    }
    return len;
}

/* What pkg says when it refuses, and the exit code it does so with: the sudo
   service's program is not our child, so its code never gets here. */
static const struct { const char *says; int code; } refusals[] = {
    { "checksum mismatch", 2 }, { "not in its SHA256SUMS", 2 }, { "not in the pack", 2 },
    { "not signed (", 3 }, { "which is not trusted", 4 }, { "was changed after signing", 5 },
    { "but for another pack", 6 }, { "(SHA256SUMS.minisig) is damaged", 6 },
    { "install its library pack first", 7 }, { "or later; the installed one is", 7 },
    { "remove the packs that need it first", 7 }, { "is already there (the system's", 8 },
};
enum { PKG_SAID = 100, PKG_STOPPED };   /* another reason: in said[]; no pkg ran */
static char said[4096];

static int starts(const char *s, const char *p)
{
    while (*p)
        if (*s++ != *p++)
            return 0;
    return 1;
}

static const char *find(const char *s, const char *p)
{
    for (; *s; s++)
        if (starts(s, p))
            return s;
    return 0;
}

/* pkg as root, through the sudo service, on a pseudo-terminal of ours: what
   it prints goes to said[]. 0, a code of refusals[], PKG_SAID (said[] is then
   its last line) or PKG_STOPPED (the user was told why, or cancelled). */
static int run_pkg_sudo(const char *args, size_t len, const char *done)
{
    static struct sudo_request rq;
    struct sudo_reply rp;
    uint32_t m, s;
    int64_t sudo = sys_lookup("sudo");
    memset(&rq, 0, sizeof rq);
    if (len + 5 > sizeof rq.args || sudo < 0 || pty_create(&m, &s) < 0) {
        gfx_error(_("No sudo service or terminal service."));
        return PKG_STOPPED;
    }
    memcpy(rq.args, "/bin/", 5);
    memcpy(rq.args + 5, args, len);         /* "/bin/pkg", the verb, the pack */
    rq.op = SUDO_RUN;
    rq.argc = 3;
    rq.flags = SUDO_ON_PTY;
    rq.pty = s;
    int64_t n = sys_call((uint64_t)sudo, &rq, sizeof rq - SUDO_ARGS_MAX + len + 5, &rp, sizeof rp);
    if (n != sizeof rp || rp.result != SUDO_STARTED) {
        if (n != sizeof rp || rp.result != SUDO_CANCELLED)
            gfx_error(n != sizeof rp ? _("The sudo service failed.")
                      : rp.result == SUDO_NOT_ALLOWED
                          ? _("Only an administrator may install or remove apps\n(Settings, Users).")
                      : rp.result == SUDO_WRONG_PASSWORD ? _("Wrong password.")
                      : _("The sudo service could not start pkg."));
        pty_close(m);
        pty_close(s);
        return PKG_STOPPED;
    }
    sys_watch(rp.pid);
    pty_grant(s, rp.pid);
    uint64_t pid = rp.pid;
    memset(&rq, 0, sizeof rq);
    rq.op = SUDO_RESUME;
    rq.pid = pid;
    sys_call((uint64_t)sudo, &rq, sizeof rq - SUDO_ARGS_MAX, &rp, sizeof rp);

    size_t got = 0;
    for (int over = 0; ; ) {
        struct rat_message msg;
        char buf[512];
        while ((n = pty_read(m, buf, sizeof buf)) > 0)
            for (int64_t i = 0; i < n; i++)
                if (buf[i] != '\r' && got + 1 < sizeof said)
                    said[got++] = buf[i];
        if (over)
            break;
        if (sys_receive_timeout(&msg, 50) >= 0 && msg.sender == RAT_KERNEL_PID &&
            msg.type == RAT_MSG_EXITED && !memcmp(msg.data, &pid, sizeof pid))
            over = 1;                       /* and what it said last */
    }
    pty_close(m);
    pty_close(s);
    while (got && (said[got - 1] == '\n' || said[got - 1] == ' '))
        got--;
    said[got] = '\0';
    for (size_t i = 0; i < sizeof refusals / sizeof refusals[0]; i++)
        if (find(said, refusals[i].says))
            return refusals[i].code;
    size_t at = got;                        /* its last line */
    while (at && said[at - 1] != '\n')
        at--;
    if (find(said, done))
        return 0;
    if (starts(said + at, "pkg: "))
        at += 5;
    for (size_t i = 0; (said[i] = said[at + i]) != 0; i++)
        ;
    return PKG_SAID;
}

/* `text`, and below it what pkg said. */
static void error_said(const char *text)
{
    char all[600];
    rat_snprintf(all, sizeof all, "%s\n\n%s", text, said);
    gfx_error(all);
}

static int run_pkg(const char *verb, const char *arg)
{
    char args[FS_PATH_MAX + 32];
    const char *toks[3] = { "pkg", verb, arg };
    size_t len = build_args(args, sizeof(args), toks, 3);
    if (!len)
        return RAT_EINVAL;
    uint32_t uid, gid;
    sys_getcred(&uid, &gid);
    if (uid != RAT_ROOT_UID)
        return run_pkg_sudo(args, len, verb[0] == 'i' ? "installed " : "removed ");
    int64_t pid = spawn_elf("/bin/pkg", "pkg", args, len, 3);
    if (pid < 0)
        return (int)pid;
    return (int)sys_wait((uint64_t)pid);
}

static void do_install(void)
{
    char path[FS_PATH_MAX], home[FS_PATH_MAX];
    if (!user_home(home, sizeof home))
        rat_snprintf(home, sizeof home, "/");
    if (gfx_open_file(".lapp", home, path, sizeof(path)) != 0)
        return;
    /* pkg's exit code says why (programs/pkg/pkg.c). */
    switch (run_pkg("install", path)) {
    case 0:
        load_apps();
        break;
    case PKG_STOPPED:
        break;
    case PKG_SAID:
        error_said(_("Could not install that pack."));
        break;
    case 2:
        gfx_error(_("Could not install that pack: its files do not match its\n"
                  "checksums (SHA256SUMS). It is damaged or was changed."));
        break;
    case 3:
        gfx_error(_("Could not install that pack: it is not signed.\n"
                  "Only packs signed by a trusted key are installed\n"
                  "(as root: pkg install --allow-untrusted installs it anyway)."));
        break;
    case 4:
        gfx_error(_("Could not install that pack: it is signed by a key\n"
                  "this system does not trust (see pkg keys and /etc/pkg/keys)."));
        break;
    case 5:
    case 6:
        gfx_error(_("Could not install that pack: its signature does not match.\n"
                  "It was changed after it was signed."));
        break;
    case 7:
        gfx_error(_("Could not install that pack: it needs a library that is\n"
                  "not installed, or is too old. Install or update its\n"
                  "library pack first (the system log says which)."));
        break;
    case 8:
        gfx_error(_("Could not install that library pack: it would replace\n"
                  "a library of the system or of another pack."));
        break;
    default:
        gfx_error(_("Could not install that pack.\n"
                  "It may be invalid.\n"
                  "See the system log for why."));
    }
}

static void do_remove(void)
{
    struct app *a = cur();
    if (!a)
        return;
    char msg[160];
    rat_snprintf(msg, sizeof(msg),
                 _("Remove the app \"%s\"? Its files will be deleted."), a->title);
    if (!gfx_confirm(msg))
        return;
    int r = run_pkg("remove", a->e.name);
    if (r == 0)
        load_apps();
    else if (r == 7)                    /* a library pack other apps need */
        gfx_error(_("Could not remove that pack: other apps need its libraries.\n"
                  "Remove them first (the system log says which)."));
    else if (r == PKG_SAID)
        error_said(_("Could not remove that app."));
    else if (r != PKG_STOPPED)
        gfx_error(_("Could not remove that app.\n"
                  "See the system log for why."));
}

/* Launch the selected app through the per-type runner. applaunch spawns the
   app and exits, so the app outlives both it and us; we wait only to reap the
   short-lived applaunch, not the app. */
static void do_launch(void)
{
    struct app *a = cur();
    if (!a)
        return;
    char args[REG_NAME_MAX + 16];
    const char *toks[2] = { "applaunch", a->e.name };
    size_t len = build_args(args, sizeof(args), toks, 2);
    if (!len)
        return;
    int64_t pid = spawn_elf("/bin/applaunch", "applaunch", args, len, 2);
    if (pid < 0)
        gfx_error(_("Could not start the app. See the system log for why."));
    else
        sys_wait((uint64_t)pid);
}

/* ------------------------------------------------------------------------ */
/* Formatting                                                               */
/* ------------------------------------------------------------------------ */
static void fmt_size(uint64_t b, char *out, size_t cap)
{
    if (b < 1024)
        rat_snprintf(out, cap, "%lu B", b);
    else if (b < 1024 * 1024)
        rat_snprintf(out, cap, "%lu KB", (b + 512) / 1024);
    else {
        uint64_t whole = b / (1024 * 1024);
        uint64_t tenths = ((b % (1024 * 1024)) * 10) / (1024 * 1024);
        rat_snprintf(out, cap, "%lu.%lu MB", whole, tenths);
    }
}

/* ------------------------------------------------------------------------ */
/* The form                                                                 */
/* ------------------------------------------------------------------------ */

static size_t add(char *out, size_t o, size_t cap, const char *s)
{
    while (*s && o + 1 < cap)
        out[o++] = *s++;
    out[o] = '\0';
    return o;
}

/* Text for XML: & < > " escaped. */
static size_t add_xml(char *out, size_t o, size_t cap, const char *s)
{
    for (; *s; s++) {
        const char *e = *s == '&' ? "&amp;" : *s == '<' ? "&lt;" : *s == '>' ? "&gt;"
                      : *s == '"' ? "&quot;" : 0;
        char one[2] = { *s, 0 };
        o = add(out, o, cap, e ? e : one);
    }
    return o;
}

/* The window: appman.ui, a Qt Designer form, compiled in as the C string
   appman_ui (tools/ui2c.sh; see src/user/Makefile). Edit the .ui, in
   Designer or by hand. appman fills its {{key}}s by name (uf_fill), so their
   order in the file does not matter:
     {{summary}} "13 apps installed. ..." (in the user's language)
     {{items}}   the text of the list's one <item>: every app goes there
   The labels' single-brace {key}s are not ours: the form dialog fills them
   from the selected item's properties, which add_item writes -- name,
   version, size, type, description, company. Keep the names app, search,
   launch, install and remove: run_window reads them. */
#include "appman_ui.c"
static char ui[32 * 1024];
static char items[24 * 1024];

/* One app as list item(s) text. {{items}} sits inside <string>...</string>
   of the template's one item, so each step closes what is open and opens
   the next: the title, then each detail as a property of the same item,
   and between apps "close this <item>, open the next". */
static size_t add_item(size_t o, int first, const struct app *a)
{
    static const char next_prop[] = "</string></property><property name=\"";
    char sz[24];
    fmt_size(a->size, sz, sizeof sz);
    const char *kv[] = { "name", a->e.name, "version", a->e.version, "size", sz,
                         "type", a->e.type, "description", a->description,
                         "company", a->company, 0 };
    size_t cap = sizeof items;
    if (!first)
        o = add(items, o, cap, "</string></property></item><item><property name=\"text\"><string>");
    o = add_xml(items, o, cap, a->title);
    for (int i = 0; kv[i]; i += 2) {
        o = add(items, o, cap, next_prop);
        o = add(items, o, cap, kv[i]);
        o = add(items, o, cap, "\"><string>");
        o = add_xml(items, o, cap, kv[i + 1]);
    }
    return o;
}

static int build_form(void)
{
    size_t o = 0;
    items[0] = '\0';
    for (int i = 0; i < nview; i++)
        o = add_item(o, i == 0, &apps[view[i]]);
    if (!nview)                             /* a list needs an item */
        add_xml(items, 0, sizeof items, _("(no apps installed)"));
    char n[160];
    rat_snprintf(n, sizeof n, ngettext("%d app installed. Installing and removing ask for your password.",
                                       "%d apps installed. Installing and removing ask for your password.",
                                       (unsigned long)count), count);
    char nx[200] = "";
    add_xml(nx, 0, sizeof nx, n);
    const char *kv[] = { "summary", nx, "items", items, 0 };
    return uf_fill(ui, sizeof ui, appman_ui, kv);
}

/* The form's starting values: the selected app (by its title, as the list
   shows it) and what the search box held. */
static void write_values(const char *path, const char *search)
{
    char text[160];
    rat_snprintf(text, sizeof text, "app=%s\nsearch=%s\n", nview ? apps[view[sel]].title : "", search);
    int64_t h = fs_open(path, FS_CREATE | FS_WRITE_ACCESS, 0600, NULL);
    if (h < 0)
        return;
    fs_truncate((uint32_t)h);
    fs_write((uint32_t)h, 0, text, strlen(text));
    fs_close((uint32_t)h);
}

/* Which button of the result was pressed? */
static int pressed(const char *result, const char *name)
{
    char v[8];
    return gfx_form_get(result, name, v, sizeof v) && v[0] == '1';
}

static int run_window(void)
{
    char search[64] = "";
    for (;;) {
        load_apps();
        if (build_form() < 0) {
            gfx_error(_("App Manager: too many apps for its window."));
            return 1;
        }
        char values[48];
        rat_snprintf(values, sizeof values, "/tmp/.appman-%ld", (long)sys_getpid());
        write_values(values, search);
        static char result[4096];
        int r = gfx_form(ui, values, result, sizeof result);
        fs_delete(values);
        if (r != 0)
            return r == 1 ? 0 : 1;          /* Close, or the form could not be shown */

        gfx_form_get(result, "search", search, sizeof search);
        char chosen[sizeof apps[0].title];
        int found = 0;                      /* nothing, if the search hid every app */
        if (gfx_form_get(result, "app", chosen, sizeof chosen))
            for (int i = 0; i < nview && !found; i++)
                if (!strcmp(apps[view[i]].title, chosen)) {
                    sel = i;
                    found = 1;
                }

        if (pressed(result, "install")) {
            do_install();
        } else if (!found) {
            continue;                       /* Launch or Remove with no app: show it again */
        } else if (pressed(result, "remove")) {
            do_remove();
        } else {                            /* Launch, or Enter */
            do_launch();
            return 0;
        }
    }
}

/* ------------------------------------------------------------------------ */
/* --list                                                                   */
/* ------------------------------------------------------------------------ */
static int list_mode(void)
{
    if (load_apps() < 0) {
        print("appman: regd not found\n");
        return 1;
    }
    rat_printf("appman: %d app(s) installed\n", count);
    for (int i = 0; i < nview; i++) {
        struct app *a = &apps[view[i]];
        char sz[24];
        fmt_size(a->size, sz, sizeof(sz));
        rat_printf("  %s  %s  %s  %s  (%s)\n", a->e.name, a->e.version,
                   a->e.type, a->e.mount, sz);
    }
    return 0;
}

/* ------------------------------------------------------------------------ */
static int streq(const char *a, const char *b) { return strcmp(a, b) == 0; }

int main(uint64_t argc, uint64_t argv)
{
    textdomain("appman");
    char **av = (char **)argv;
    if ((int)argc >= 2 && streq(av[1], "--list"))
        return list_mode();
    if (connect_regd() < 0) {
        gfx_error(_("The App Manager cannot reach the registry (regd)."));
        return 1;
    }
    return run_window();
}
