/*
 * sysupdate - the "System Update" window: system patches (.lpatch, see
 * docs/patching.md) for people who would rather click. /sbin/lpatch does
 * the work and checks everything; the window decides nothing by itself.
 *
 * Three tabs:
 *   Update   open a patch (the file dialog, or the file given on the
 *            command line: Files opens .lpatch files here). lpatch info,
 *            run as the user (no password: checking needs no root), says
 *            what it is: title, versions, signer, files, whether a restart
 *            is needed, the description in the user's language. Apply asks
 *            first, then runs lpatch apply as root, its lines shown as it
 *            works; at the end, "Restart now?" if the patch needs it.
 *   History  /var/lib/patch/history, newest first; Undo last patch runs
 *            lpatch rollback.
 *   Keys     the keys patches may be signed with (/etc/patch/keys): Add
 *            (a .pub file) and Remove (asks first) run lpatch keys.
 *
 * Root's commands go through the sudo service on a pseudo-terminal of the
 * window's own (SUDO_ON_PTY), as the Install window runs leptinstall: the
 * service asks for the user's password on the trusted prompt, and what
 * lpatch prints comes out of the pty, which the window shows. The window's
 * words are in the user's language (domain "sysupdate"); lpatch's own lines
 * (a command-line tool) stay English.
 */

#include "rat.h"
#include "fs.h"
#include "libintl.h"
#include "gfx.h"
#include "pty_client.h"
#include "uitheme.h"
#include <rat/power.h>
#include <rat/sudo.h>

#define WIDTH     640
#define HEIGHT    520
#define LOG_LINES 64
#define LINE_LEN  160
#define MAX_KEYS  16
#define PATH_LEN  512
#define LPATCH    "/sbin/lpatch"

#define _(s) gettext(s)

enum tab { T_UPDATE, T_HISTORY, T_KEYS };
enum job { J_NONE, J_INFO, J_APPLY, J_UNDO, J_KEYS };

static struct gfx_window win;
static struct ui_theme T;
static int scale, line_h;
static enum tab tab = T_UPDATE;

/* What the command running (or the last one) printed. */
static char log_text[LOG_LINES][LINE_LEN];
static int nlog;
static char partial[LINE_LEN];
static int partial_len;
static char status[LINE_LEN] = "";
static int status_bad;
static enum job job = J_NONE, shown = J_NONE;   /* running; whose lines the log holds */

/* The patch opened: lpatch info's fields. */
static char patch_path[PATH_LEN];
static struct {
    int ok;                         /* lpatch info said yes */
    char title[96], from[32], to[32], system[64], signer[24];
    long files, boot;
    unsigned long long bytes;
    int restart, applies;           /* applies: the system is its "from" */
    char desc[LOG_LINES][LINE_LEN]; /* the description, a line each */
    int ndesc;
} info;

/* History lines, newest first; keys. */
#define MAX_HIST 32
static char hist[MAX_HIST][LINE_LEN];
static int nhist;
static struct key {
    char file[64];                  /* in /etc/patch/keys */
    char comment[96];               /* its "untrusted comment" */
} keys[MAX_KEYS];
static int nkeys, key_sel = -1;

/* Buttons, as drawn last: x, y, w, h. tabs[3]; b1..b4 at the bottom. */
static int tabs[3][4], b1[4], b2[4], b3[4], b4[4];

/* The DevKit's Software Center finds updates online, from sources the user
   chose: it is offered here when it is installed. */
#define CENTER "/apps/software/bin/software"
static int list_top, list_row_h;

static void draw(void);

/* ------------------------------------------------------------------------ */
/* Text                                                                     */
/* ------------------------------------------------------------------------ */

static int starts(const char *s, const char *p)
{
    return memcmp(s, p, strlen(p)) == 0;
}

static int contains(const char *s, const char *p)
{
    uint64_t n = strlen(p);
    for (; *s; s++)
        if (memcmp(s, p, n) == 0)
            return 1;
    return 0;
}

static void add_line(const char *s)
{
    if (nlog == LOG_LINES && job == J_INFO) {   /* its fields come first: the end */
        rat_snprintf(log_text[nlog - 1], LINE_LEN, "...");  /* of a long description goes */
        return;
    }
    if (nlog == LOG_LINES) {
        for (int i = 0; i < LOG_LINES - 1; i++)
            memcpy(log_text[i], log_text[i + 1], sizeof log_text[i]);
        nlog--;
    }
    rat_snprintf(log_text[nlog++], LINE_LEN, "%s", s);
}

/* Output from the pty: whole lines into the log. */
static void take(const char *buf, int64_t n)
{
    for (int64_t i = 0; i < n; i++) {
        char c = buf[i];
        if (c == '\r')
            continue;
        if (c == '\n' || partial_len == LINE_LEN - 1) {
            partial[partial_len] = '\0';
            add_line(partial);
            partial_len = 0;
            if (c == '\n')
                continue;
        }
        partial[partial_len++] = c;
    }
}

static void set_status(int bad, const char *s)
{
    rat_snprintf(status, sizeof status, "%s", s);
    status_bad = bad;
}

/* A size for people: "45 KiB", "12.1 MiB". */
static void size_text(char *out, uint64_t cap, unsigned long long bytes)
{
    unsigned long long kib = (bytes + 1023) / 1024;
    if (kib < 1024)
        rat_snprintf(out, cap, "%lu KiB", (unsigned long)kib);
    else
        rat_snprintf(out, cap, "%lu.%lu MiB", (unsigned long)(kib / 1024),
                     (unsigned long)(kib % 1024 * 10 / 1024));
}

/* A whole small file into buf (0-terminated): its length, or -1. */
static int64_t read_small(const char *path, char *buf, uint64_t cap)
{
    struct fs_stat st;
    int64_t h = fs_open(path, FS_READ_ACCESS, 0, &st);
    if (h < 0)
        return -1;
    uint64_t got = 0;
    while (got < cap - 1) {
        int64_t n = fs_read((uint32_t)h, got, buf + got, cap - 1 - got);
        if (n <= 0)
            break;
        got += (uint64_t)n;
    }
    fs_close((uint32_t)h);
    buf[got] = '\0';
    return (int64_t)got;
}

/* ------------------------------------------------------------------------ */
/* What is on this system: the history, the keys                            */
/* ------------------------------------------------------------------------ */

static void load_history(void)
{
    static char text[16384];
    nhist = 0;
    int64_t n = read_small("/var/lib/patch/history", text, sizeof text);
    if (n <= 0)
        return;
    /* Newest first: walk the lines from the end. */
    char *end = text + n;
    while (end > text && nhist < MAX_HIST) {
        if (end[-1] == '\n')
            end--;
        char *start = end;
        while (start > text && start[-1] != '\n')
            start--;
        if (end > start) {
            uint64_t len = (uint64_t)(end - start);
            if (len > LINE_LEN - 1)
                len = LINE_LEN - 1;
            memcpy(hist[nhist], start, len);
            hist[nhist][len] = '\0';
            /* "2027-12-17T04:48:09Z ..." -> "2027-12-17 04:48 ..." */
            if (len > 20 && hist[nhist][10] == 'T' && hist[nhist][19] == 'Z') {
                hist[nhist][10] = ' ';
                for (uint64_t k = 20; k <= len; k++)      /* (no memmove here) */
                    hist[nhist][k - 4] = hist[nhist][k];
            }
            nhist++;
        }
        end = start;
    }
}

static void load_keys(void)
{
    nkeys = 0;
    int64_t h = fs_open("/etc/patch/keys", FS_READ_ACCESS, 0, NULL);
    if (h < 0)
        return;
    static char name[FS_NAME_MAX];
    for (int64_t i = 0; nkeys < MAX_KEYS && (i = fs_list((uint32_t)h, (uint64_t)i, name, NULL)) >= 0; i++) {
        uint64_t l = strlen(name);
        if (l < 5 || strcmp(name + l - 4, ".pub") != 0)
            continue;
        struct key *k = &keys[nkeys++];
        rat_snprintf(k->file, sizeof k->file, "%s", name);
        k->comment[0] = '\0';
        char path[128], text[512];
        rat_snprintf(path, sizeof path, "/etc/patch/keys/%s", name);
        if (read_small(path, text, sizeof text) > 0 && starts(text, "untrusted comment: ")) {
            char *c = text + 19, *e = c;
            while (*e && *e != '\n')
                e++;
            *e = '\0';
            rat_snprintf(k->comment, sizeof k->comment, "%s", c);
        }
    }
    fs_close((uint32_t)h);
    if (key_sel >= nkeys)
        key_sel = -1;
}

/* ------------------------------------------------------------------------ */
/* Running lpatch                                                           */
/* ------------------------------------------------------------------------ */

static int64_t pty_master = -1, pty_slave = -1;
static uint64_t child;
static int child_ours;                  /* spawned by us (info): we may wait for its code */

static int open_pty(void)
{
    uint32_t m, s;
    if (pty_create(&m, &s) < 0)
        return -1;
    pty_master = m;
    pty_slave = s;
    struct pty_attr a;                  /* lines as they are: no \r added */
    if (pty_getattr(s, &a) == 0) {
        a.oflag = 0;
        pty_setattr(s, &a);
    }
    return 0;
}

static void close_pty(void)
{
    if (pty_master >= 0)
        pty_close((uint32_t)pty_master);
    if (pty_slave >= 0)
        pty_close((uint32_t)pty_slave);
    pty_master = pty_slave = -1;
}

static void begin(enum job j)
{
    job = shown = j;
    nlog = 0;
    partial_len = 0;
}

/* lpatch with args (argc strings in a row), as root, through sudo. */
static void run_root(enum job j, const char *args, uint64_t size, int argc)
{
    static struct sudo_request rq;
    memset(&rq, 0, sizeof rq);
    static const char prog[] = LPATCH;
    memcpy(rq.args, prog, sizeof prog);
    memcpy(rq.args + sizeof prog, args, size);
    rq.op = SUDO_RUN;
    rq.argc = (uint32_t)argc + 1;
    rq.flags = SUDO_ON_PTY;

    int64_t sudo = sys_lookup("sudo");
    if (sudo < 0 || open_pty() < 0) {
        set_status(1, _("No sudo service or terminal service."));
        draw();
        return;
    }
    rq.pty = (uint32_t)pty_slave;
    begin(j);
    set_status(0, _("Asking for your password..."));
    draw();

    struct sudo_reply rp;
    int64_t n = sys_call((uint64_t)sudo, &rq, sizeof rq - SUDO_ARGS_MAX + sizeof prog + size,
                         &rp, sizeof rp);
    if (n != sizeof rp || rp.result != SUDO_STARTED) {
        const char *why = n != sizeof rp ? _("The sudo service failed.")
                        : rp.result == SUDO_NOT_ALLOWED ? _("Only members of wheel may change the system.")
                        : rp.result == SUDO_WRONG_PASSWORD ? _("Wrong password.")
                        : rp.result == SUDO_CANCELLED ? _("Cancelled.")
                        : _("lpatch could not be started.");
        close_pty();
        job = J_NONE;
        set_status(1, why);
        draw();
        return;
    }
    child = rp.pid;
    child_ours = 0;
    sys_watch(child);
    pty_grant((uint32_t)pty_slave, child);
    struct sudo_request resume;
    memset(&resume, 0, sizeof resume);
    resume.op = SUDO_RESUME;
    resume.pid = child;
    sys_call((uint64_t)sudo, &resume, sizeof resume - SUDO_ARGS_MAX, &rp, sizeof rp);
    set_status(0, j == J_APPLY ? _("Applying the patch. Do not switch the computer off.")
                  : j == J_UNDO ? _("Undoing the last patch. Do not switch the computer off.")
                  : _("Working..."));
    draw();
}

/* A program's file in memory (fs_read's or sys_mmap's error if negative);
   *size and *room: for spawning it and for sys_munmap. */
static int64_t load_program(const char *path, uint64_t *size, uint64_t *room)
{
    struct fs_stat st;
    int64_t h = fs_open(path, FS_READ_ACCESS, 0, &st);
    if (h < 0)
        return h;
    *size = st.size;
    *room = (st.size + 4095) & ~4095ull;
    int64_t image = sys_mmap(0, *room), err = image < 0 ? image : 0;
    for (uint64_t done = 0; !err && done < st.size; ) {
        int64_t n = fs_read((uint32_t)h, done, (char *)image + done, st.size - done);
        if (n <= 0)
            err = RAT_EIO;
        done += n > 0 ? (uint64_t)n : 0;
    }
    fs_close((uint32_t)h);
    if (err && image > 0)
        sys_munmap((uint64_t)image, *room);
    return err ? err : image;
}

static int have_center(void)
{
    struct fs_stat st;
    int64_t h = fs_open(CENTER, FS_READ_ACCESS, 0, &st);
    if (h >= 0)
        fs_close((uint32_t)h);
    return h >= 0;
}

/* Open the Software Center (applaunch starts it and ends). */
static void open_center(void)
{
    static char block[8192];
    uint64_t size, room;
    int64_t image = load_program("/bin/applaunch", &size, &room), pid = image;
    if (image > 0) {
        int len = rat_snprintf(block, sizeof block, "applaunch%csoftware", 0) + 1, envc = 0;
        for (char **e = rat_environ(); e && *e; e++) {
            uint64_t n = strlen(*e) + 1;
            if (starts(*e, "RAT_FDS=") || (uint64_t)len + n > sizeof block)
                continue;
            memcpy(block + len, *e, n);
            len += (int)n;
            envc++;
        }
        pid = sys_spawn_env((void *)image, size, "applaunch", block, (size_t)len, 2, (uint64_t)envc, 0);
        sys_munmap((uint64_t)image, room);
    }
    if (pid < 0)
        set_status(1, _("The Software Center could not be started."));
    else
        sys_detach((uint64_t)pid);
    draw();
}

/* lpatch with args, as the user: spawned here on the pty (as the Terminal
   starts its shell), suspended until the pty is granted. */
static void run_user(enum job j, const char *args, uint64_t size, int argc)
{
    uint64_t image_size = 0, room = 0;
    int64_t image = load_program(LPATCH, &image_size, &room);
    int64_t err = image < 0 ? image : 0;
    if (!err && open_pty() < 0)
        err = RAT_EIO;
    if (!err) {
        char block[2048];
        int len = rat_snprintf(block, sizeof block, "lpatch") + 1;
        if (size > sizeof block - 512)
            size = sizeof block - 512;
        memcpy(block + len, args, size);
        len += (int)size;
        len += rat_snprintf(block + len, sizeof block - (uint64_t)len, "RAT_FDS=0p%u,2,0;1=0;2=0",
                            (unsigned)pty_slave) + 1;
        int64_t pid = sys_spawn_env((void *)image, image_size, "lpatch", block, (size_t)len,
                                    (uint64_t)argc + 1, 1, RAT_SPAWN_SUSPENDED);
        if (pid < 0) {
            err = pid;
        } else {
            begin(j);
            child = (uint64_t)pid;
            child_ours = 1;
            sys_watch(child);
            pty_grant((uint32_t)pty_slave, child);
            sys_resume(child);
        }
    }
    if (image > 0)
        sys_munmap((uint64_t)image, room);
    if (err) {
        close_pty();
        set_status(1, _("lpatch could not be started."));
    } else {
        set_status(0, _("Checking the patch..."));
    }
    draw();
}

/* ------------------------------------------------------------------------ */
/* What came back                                                           */
/* ------------------------------------------------------------------------ */

/* lpatch's last error line, without "lpatch: ", or NULL. */
static const char *last_error(void)
{
    for (int i = nlog - 1; i >= 0; i--)
        if (starts(log_text[i], "lpatch: "))
            return log_text[i] + 8;
    return NULL;
}

/* What an exit code of lpatch's means, for people. */
static const char *code_text(int code)
{
    switch (code) {
    case 2:  return _("The patch is damaged: its contents do not match its checksums.");
    case 3:  return _("The patch is not signed.");
    case 4:  return _("The patch is signed by a key this system does not trust (see Keys).");
    case 5:  return _("The patch's signature does not match: it was changed after signing.");
    case 6:  return _("The signature is for another patch.");
    case 7:  return _("This patch is for another version of LeptOS.");
    case 8:  return _("Files it would change were changed on this system.");
    case 9:  return _("Only root may do that.");
    case 10: return _("There is not enough room on the disk.");
    case 11: return _("This system cannot take it: it does not start from an installed disk.");
    default: return _("lpatch could not do it (see above).");
    }
}

static long num(const char *s)
{
    long v = 0;
    while (*s >= '0' && *s <= '9')
        v = v * 10 + (*s++ - '0');
    return v;
}

static void parse_info(int code)
{
    memset(&info, 0, sizeof info);
    if (code != 0) {
        set_status(1, code_text(code));
        return;
    }
    int in_desc = 0;
    for (int i = 0; i < nlog; i++) {
        const char *s = log_text[i];
        if (in_desc) {
            if (info.ndesc < LOG_LINES)
                rat_snprintf(info.desc[info.ndesc++], LINE_LEN, "%s", s);
            continue;
        }
        if (starts(s, "title: "))        rat_snprintf(info.title, sizeof info.title, "%s", s + 7);
        else if (starts(s, "from: "))    rat_snprintf(info.from, sizeof info.from, "%s", s + 6);
        else if (starts(s, "to: "))      rat_snprintf(info.to, sizeof info.to, "%s", s + 4);
        else if (starts(s, "system: "))  rat_snprintf(info.system, sizeof info.system, "%s", s + 8);
        else if (starts(s, "signer: "))  rat_snprintf(info.signer, sizeof info.signer, "%s", s + 8);
        else if (starts(s, "files: "))   info.files = num(s + 7);
        else if (starts(s, "boot: "))    info.boot = num(s + 6);
        else if (starts(s, "bytes: "))   info.bytes = (unsigned long long)num(s + 7);
        else if (starts(s, "restart: ")) info.restart = !strcmp(s + 9, "yes");
        else if (!strcmp(s, "description:")) in_desc = 1;
    }
    while (info.ndesc > 0 && !info.desc[info.ndesc - 1][0])
        info.ndesc--;
    info.ok = info.title[0] && info.to[0];
    info.applies = info.ok && !strcmp(info.system, info.from);
    if (!info.ok)
        set_status(1, _("lpatch did not say what the patch is."));
    else if (!info.applies)
        set_status(1, _("This patch is for another version of LeptOS."));
    else
        set_status(0, _("Signed by a trusted key. Apply it when you are ready."));
}

static void ask_restart(const char *done)
{
    char q[LINE_LEN + 40];
    rat_snprintf(q, sizeof q, "%s\n%s", done, _("Restart now?"));
    if (gfx_confirm(q)) {
        int64_t pd = sys_lookup(POWERD_NAME);
        if (pd >= 0) {
            struct powerd_request rq = { .op = RAT_POWER_REBOOT };
            struct powerd_reply rp;
            sys_call((uint64_t)pd, &rq, sizeof rq, &rp, sizeof rp);
        }
        set_status(1, _("The restart was refused. Restart from the desktop's menu."));
    }
}

static void finish(void)
{
    char buf[512];
    int64_t n;
    while (pty_master >= 0 && (n = pty_read((uint32_t)pty_master, buf, sizeof buf)) > 0)
        take(buf, n);
    if (partial_len)
        take("\n", 1);
    close_pty();
    int code = child_ours ? (int)sys_wait(child) : -1;
    enum job j = job;
    child = 0;
    job = J_NONE;
    load_history();
    load_keys();

    if (j == J_INFO) {
        parse_info(code);
        if (!info.ok) {
            const char *e = last_error();
            if (e)
                set_status(1, e);
        }
    } else if (j == J_APPLY || j == J_UNDO) {
        int ok = 0, again = 0;
        for (int i = 0; i < nlog; i++) {
            ok |= starts(log_text[i], "lpatch: LeptOS is now ") || starts(log_text[i], "lpatch: LeptOS is ");
            again |= contains(log_text[i], "restart");
        }
        if (!ok) {
            const char *e = last_error();
            set_status(1, e ? e : _("It did not finish (see above)."));
        } else {
            const char *msg = j == J_APPLY ? _("The patch is applied.") : _("The last patch is undone.");
            set_status(0, msg);
            if (j == J_APPLY)
                info.applies = 0;               /* the system is its "to" now */
            draw();
            if (again)
                ask_restart(msg);
        }
    } else if (j == J_KEYS) {
        const char *e = last_error();
        set_status(e && (contains(e, "cannot") || contains(e, "not ") || contains(e, "no ")), e ? e : "");
    }
    draw();
}

/* ------------------------------------------------------------------------ */
/* Actions                                                                  */
/* ------------------------------------------------------------------------ */

static void open_patch(const char *path)
{
    rat_snprintf(patch_path, sizeof patch_path, "%s", path);
    memset(&info, 0, sizeof info);
    tab = T_UPDATE;
    char args[PATH_LEN + 64];
    uint64_t size = (uint64_t)rat_snprintf(args, sizeof args, "info%c%s%c--lang%c%s", 0, patch_path, 0, 0,
                                           intl_language()) + 1;
    run_user(J_INFO, args, size, 4);
}

static void choose_patch(void)
{
    char path[PATH_LEN];
    if (gfx_open_file(".lpatch", NULL, path, sizeof path) == 0)
        open_patch(path);
}

static void apply(void)
{
    if (!info.ok || !info.applies)
        return;
    char q[LINE_LEN * 2];
    rat_snprintf(q, sizeof q, _("Apply %s? LeptOS %s becomes %s. It can be undone later (History)."),
                 info.title, info.from, info.to);
    if (!gfx_confirm(q))
        return;
    char args[PATH_LEN + 16];
    uint64_t size = (uint64_t)rat_snprintf(args, sizeof args, "apply%c%s", 0, patch_path) + 1;
    run_root(J_APPLY, args, size, 2);
}

static void undo(void)
{
    if (!nhist || starts(hist[0] + 17, "undo "))
        return;
    if (!gfx_confirm(_("Undo the last patch? Its files are put back as they were before it.")))
        return;
    run_root(J_UNDO, "rollback", 9, 1);
}

static void add_key(void)
{
    char path[PATH_LEN];
    if (gfx_open_file(".pub", NULL, path, sizeof path) != 0)
        return;
    char args[PATH_LEN + 16];
    uint64_t size = (uint64_t)rat_snprintf(args, sizeof args, "keys%cadd%c%s", 0, 0, path) + 1;
    run_root(J_KEYS, args, size, 3);
}

static void remove_key(void)
{
    if (key_sel < 0)
        return;
    char q[LINE_LEN];
    rat_snprintf(q, sizeof q, _("Stop trusting %s? Patches signed with it will be refused."),
                 keys[key_sel].file);
    if (!gfx_confirm(q))
        return;
    char args[96];
    uint64_t size = (uint64_t)rat_snprintf(args, sizeof args, "keys%cremove%c%s", 0, 0, keys[key_sel].file) + 1;
    run_root(J_KEYS, args, size, 3);
}

/* ------------------------------------------------------------------------ */
/* Drawing                                                                  */
/* ------------------------------------------------------------------------ */

static void text(int x, int y, const char *s, uint32_t c)
{
    gfx_text(&win, x, y, s, c, scale);
}

static void button(int *b, int right, int y, const char *label, int primary)
{
    int w = gfx_text_width(&win, label, scale) + 24, h = line_h + 12;
    b[0] = right - w;
    b[1] = y;
    b[2] = w;
    b[3] = h;
    ui_button(&win, &T, b[0], b[1], w, h, label, primary, scale);
}

/* Words of s, wrapped to width, from y down: the y after the last line.
   (rat_snprintf has no %.*s: the words are copied by hand.) */
static int wrapped(int x, int y, int width, const char *s, uint32_t c)
{
    char line[LINE_LEN], trial[LINE_LEN];
    int len = 0;
    const char *p = s;
    while (*p) {
        const char *w = p;
        while (*w == ' ')
            w++;
        const char *e = w;
        while (*e && *e != ' ')
            e++;
        int wl = (int)(e - w), tl = len;
        if (!wl)
            break;
        memcpy(trial, line, (uint64_t)len);
        if (len && tl < LINE_LEN - 1)
            trial[tl++] = ' ';
        if (tl + wl > LINE_LEN - 1)
            wl = LINE_LEN - 1 - tl;
        memcpy(trial + tl, w, (uint64_t)wl);
        tl += wl;
        trial[tl] = '\0';
        if (len && gfx_text_width(&win, trial, scale) > width) {
            line[len] = '\0';
            text(x, y, line, c);
            y += line_h;
            len = (int)(e - w) < LINE_LEN - 1 ? (int)(e - w) : LINE_LEN - 1;
            memcpy(line, w, (uint64_t)len);
        } else {
            memcpy(line, trial, (uint64_t)tl);
            len = tl;
        }
        p = e;
    }
    if (len) {
        line[len] = '\0';
        text(x, y, line, c);
        y += line_h;
    }
    return y;
}

/* Label in dim, value after it. */
static int field(int pad, int y, const char *label, const char *value, uint32_t c)
{
    text(pad, y, label, T.dim);
    text(pad + 150 * scale / 2, y, value, c);
    return y + line_h + 2;
}

static void draw_log(int pad, int top, int bottom)
{
    int rows = (bottom - top - 8) / line_h;
    ui_field(&win, &T, pad, top, WIDTH - 2 * pad, rows * line_h + 8);
    int first = nlog > rows ? nlog - rows : 0;
    for (int i = first; i < nlog; i++) {
        const char *l = log_text[i];
        if (starts(l, "lpatch: "))
            l += 8;
        text(pad + 6, top + 4 + (i - first) * line_h, l, T.text);
    }
}

static void draw_update(int pad, int y, int bottom)
{
    if (shown == J_APPLY && (job == J_APPLY || !info.applies || status_bad)) {
        draw_log(pad, y, bottom);
        return;
    }
    if (!patch_path[0]) {
        text(pad, y, _("Open a patch (.lpatch) to see what it changes."), T.text);
        text(pad, y + line_h, _("Patches come signed: only those signed with a trusted key are taken."), T.dim);
        text(pad, y + 3 * line_h, _("Files opens .lpatch files here too."), T.dim);
        return;
    }
    if (!info.ok) {
        text(pad, y, patch_path, T.dim);
        if (job != J_INFO && shown == J_INFO)
            draw_log(pad, y + line_h + 6, bottom);
        return;
    }
    char v[LINE_LEN], sz[32];
    text(pad, y, info.title, T.text);
    y += line_h + 8;
    rat_snprintf(v, sizeof v, "%s -> %s", info.from, info.to);
    y = field(pad, y, _("Version:"), v, T.text);
    y = field(pad, y, _("This system:"), info.system, info.applies ? T.text : T.error);
    y = field(pad, y, _("Signed by key:"), info.signer, T.text);
    size_text(sz, sizeof sz, info.bytes);
    if (info.boot)
        rat_snprintf(v, sizeof v, _("%ld files (%s), %ld boot modules"), info.files, sz, info.boot);
    else
        rat_snprintf(v, sizeof v, _("%ld files (%s)"), info.files, sz);
    y = field(pad, y, _("Changes:"), v, T.text);
    y = field(pad, y, _("Restart:"), info.restart ? _("needed afterwards") : _("not needed"), T.text);
    y += 6;
    ui_field(&win, &T, pad, y, WIDTH - 2 * pad, bottom - y);
    int ty = y + 4;
    for (int i = 0; i < info.ndesc && ty < bottom - line_h; i++)
        ty = info.desc[i][0] ? wrapped(pad + 6, ty, WIDTH - 2 * pad - 12, info.desc[i], T.text) : ty + line_h / 2;
}

static void draw_history(int pad, int y, int bottom)
{
    if (shown == J_UNDO) {
        draw_log(pad, y, bottom);
        return;
    }
    text(pad, y, _("Patches applied on this system, newest first:"), T.text);
    y += line_h + 6;
    int rows = (bottom - y - 8) / line_h;
    ui_field(&win, &T, pad, y, WIDTH - 2 * pad, rows * line_h + 8);
    if (!nhist)
        text(pad + 6, y + 4, _("None yet."), T.dim);
    for (int i = 0; i < nhist && i < rows; i++) {
        /* "<date> <time> <id> <from> <to> <title>", or "... undo <id> <to> <from>" */
        int undo_line = starts(hist[i] + 17, "undo ");
        text(pad + 6, y + 4 + i * line_h, hist[i], undo_line ? T.dim : T.text);
    }
}

static void draw_keys(int pad, int y, int bottom)
{
    text(pad, y, _("Patches must be signed with one of these keys:"), T.text);
    y += line_h + 6;
    list_row_h = line_h + 8;
    list_top = y;
    int rows = (bottom - y - 4) / list_row_h;
    ui_field(&win, &T, pad, y, WIDTH - 2 * pad, rows * list_row_h + 4);
    if (!nkeys)
        text(pad + 6, y + 6, _("None: no patch can be applied."), T.error);
    for (int i = 0; i < nkeys && i < rows; i++) {
        int ry = y + 2 + i * list_row_h, sel = i == key_sel;
        if (sel)
            gfx_fill(&win, pad + 2, ry, WIDTH - 2 * pad - 4, list_row_h, T.sel);
        char line[LINE_LEN];
        rat_snprintf(line, sizeof line, "%s  %s", keys[i].file, keys[i].comment);
        text(pad + 6, ry + 4, line, sel ? T.onsel : T.text);
    }
    if (shown == J_KEYS && nlog && status[0] == '\0') {
        const char *e = last_error();
        if (e)
            text(pad, bottom - line_h, e, T.dim);
    }
}

static void draw(void)
{
    int pad = 12;
    gfx_fill(&win, 0, 0, WIDTH, HEIGHT, T.bg);
    ui_strip(&win, &T, 0, 0, WIDTH, line_h * 2 + 8, 0);
    text(pad, 6, _("System Update"), T.text);
    text(pad, 6 + line_h, _("Signed patches take LeptOS from one version to the next."), T.dim);

    /* Tabs. */
    static const char *names[3];
    names[0] = _("Update");
    names[1] = _("History");
    names[2] = _("Keys");
    int x = pad, ty = line_h * 2 + 16;
    for (int i = 0; i < 3; i++) {
        int w = gfx_text_width(&win, names[i], scale) + 28, h = line_h + 12;
        tabs[i][0] = x;
        tabs[i][1] = ty;
        tabs[i][2] = w;
        tabs[i][3] = h;
        ui_button(&win, &T, x, ty, w, h, names[i], (int)tab == i, scale);
        x += w + 6;
    }

    int y = ty + line_h + 24, by = HEIGHT - line_h - 24, bottom = by - line_h - 26;
    b1[2] = b2[2] = b3[2] = b4[2] = 0;
    if (tab == T_UPDATE)
        draw_update(pad, y, bottom);
    else if (tab == T_HISTORY)
        draw_history(pad, y, bottom);
    else
        draw_keys(pad, y, bottom);

    ui_strip(&win, &T, 0, by - 10, WIDTH, HEIGHT - by + 10, 1);
    text(pad, by - line_h - 16, status, status_bad ? T.error : T.text);
    int right = WIDTH - pad;
    if (!job) {
        button(b3, right, by, _("Close"), 0);
        right = b3[0] - 8;
        if (tab == T_UPDATE) {
            if (info.ok && info.applies) {
                button(b1, right, by, _("Apply"), 1);
                right = b1[0] - 8;
            }
            button(b2, right, by, _("Open patch..."), !(info.ok && info.applies));
            if (have_center())
                button(b4, b2[0] - 8, by, _("Software Center"), 0);
        } else if (tab == T_HISTORY) {
            if (nhist && !starts(hist[0] + 17, "undo "))
                button(b1, right, by, _("Undo last patch"), 0);
        } else {
            if (key_sel >= 0) {
                button(b1, right, by, _("Remove"), 0);
                right = b1[0] - 8;
            }
            button(b2, right, by, _("Add key..."), 0);
        }
    }
    gfx_show(&win);
}

static int inside(const int *b, int x, int y)
{
    return b[2] && x >= b[0] && x < b[0] + b[2] && y >= b[1] && y < b[1] + b[3];
}

static void show_tab(enum tab t)
{
    tab = t;
    if (tab != T_UPDATE || shown != J_INFO)
        status[0] = '\0';
    draw();
}

/* 1: close the window. */
static int click(int x, int y)
{
    if (child)
        return 0;
    for (int i = 0; i < 3; i++)
        if (inside(tabs[i], x, y)) {
            show_tab((enum tab)i);
            return 0;
        }
    if (inside(b3, x, y))
        return 1;
    if (tab == T_UPDATE) {
        if (inside(b1, x, y))
            apply();
        else if (inside(b2, x, y))
            choose_patch();
        else if (inside(b4, x, y))
            open_center();
    } else if (tab == T_HISTORY) {
        if (inside(b1, x, y))
            undo();
    } else {
        if (inside(b1, x, y))
            remove_key();
        else if (inside(b2, x, y))
            add_key();
        else if (list_row_h && y >= list_top + 2) {
            int i = (y - list_top - 2) / list_row_h;
            if (i < nkeys) {
                key_sel = i == key_sel ? -1 : i;
                draw();
            }
        }
    }
    return 0;
}

int main(int argc, char **argv)
{
    textdomain("sysupdate");
    ui_theme_load(&T);
    if (gfx_open(&win, WIDTH, HEIGHT, _("System Update")) < 0)
        return 2;
    scale = gfx_font_scale(&win);
    line_h = 9 * scale;
    load_history();
    load_keys();
    draw();
    if (argc > 1 && argv[1][0] == '/')          /* a patch to open (Files, /bin/open) */
        open_patch(argv[1]);

    for (;;) {
        struct gfx_event ev;
        gfx_wait_timeout(&win, &ev, child ? 100 : 1000);
        if (child && pty_master >= 0) {
            char buf[512];
            int64_t n;
            int any = 0;
            while ((n = pty_read((uint32_t)pty_master, buf, sizeof buf)) > 0) {
                take(buf, n);
                any = 1;
            }
            if (any && job != J_INFO)
                draw();
        }
        switch (ev.type) {
        case WIN_EVENT_CLOSE:
            if (!child) {
                gfx_close(&win);
                return 0;
            }
            break;
        case WIN_EVENT_LOOK:
            ui_theme_use(&T, ev.theme);
            draw();
            break;
        case WIN_EVENT_KEY:     /* Escape: Close; Tab: the next tab; Enter: Apply, or Undo on History */
            if (ev.key.pressed && !child && !ev.key.extended && ev.key.scancode == 0x01) {
                gfx_close(&win);
                return 0;
            }
            if (ev.key.pressed && !child && !ev.key.extended && ev.key.scancode == 0x0f)
                show_tab((enum tab)((tab + 1) % 3));
            if (ev.key.pressed && !child && !ev.key.extended && ev.key.scancode == 0x1c) {
                if (tab == T_UPDATE)
                    apply();
                else if (tab == T_HISTORY)
                    undo();
            }
            break;
        case WIN_EVENT_MOUSE:
            if ((ev.buttons & INPUT_BUTTON_LEFT) && ev.kind == WIN_MOUSE_PRESS && click(ev.x, ev.y)) {
                gfx_close(&win);
                return 0;
            }
            break;
        case GFX_EVENT_MESSAGE:
            if (child && ev.from == RAT_KERNEL_PID && ev.message.type == RAT_MSG_EXITED) {
                uint64_t pid;
                memcpy(&pid, ev.message.data, sizeof pid);
                if (pid == child)
                    finish();
            }
            break;
        default:
            break;
        }
    }
}
