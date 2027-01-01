/*
 * syspatcher - the window behind the installer disc's "System Patcher"
 * menu entry: the LeptOS systems on this computer's disks, and a button
 * that upgrades one to the LeptOS on the disc (docs/upgrading.md).
 *
 * The greeter starts it as root in place of the login screen (the disc's
 * kernel was given "patcher"; nobody has an account on a disc), and shows
 * the login screen once it ends. All the work is /sbin/sysupgrade's; this
 * shows its lines, and its "progress <done> <all>" as a bar.
 */

#include <errno.h>
#include <fcntl.h>
#include <libintl.h>
#include <mgf.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
#include <rat/power.h>
#include "rat.h"

#define _(s) gettext(s)
#define TOOL "/sbin/sysupgrade"

extern char **environ;

struct found {
    char disk[16], version[32], pretty[64], state[16];
    unsigned ratfs;
};
static struct found sys_[16];
static int nsys;

static MgfWidget *win, *list, *about, *bar, *output, *upgrade, *restart, *off, *login, *lang;
static char here[64];                   /* the disc's own name */
static char text[16384];                /* the output so far */
static char line[512];
static size_t len;
static pid_t child;
static int again;                       /* another language was chosen */
static int from = -1;                   /* its output */

static const struct { const char *code, *name; } langs[] = {
    { "en", "English" }, { "hu", "Magyar" }, { "de", "Deutsch" }, { "fr", "Français" },
};

/* ---- the systems -------------------------------------------------------- */

static void read_systems(void)
{
    char buf[256];
    nsys = 0;
    FILE *f = popen(TOOL " list", "r");
    while (f && nsys < 16 && fgets(buf, sizeof buf, f)) {
        struct found *s = &sys_[nsys];
        if (sscanf(buf, "system\t%15[^\t]\t%31[^\t]\t%63[^\t]\t%u\t%15[^\t\n]", s->disk, s->version, s->pretty,
                   &s->ratfs, s->state) == 5)
            nsys++;
    }
    if (f)
        pclose(f);
}

static const char *state_text(const struct found *s)
{
    if (!strcmp(s->state, "ok"))
        return _("can be upgraded");
    if (!strcmp(s->state, "unfinished"))
        return _("an upgrade was cut off: start it again");
    if (!strcmp(s->state, "newer"))
        return _("newer than this disc");
    if (!strcmp(s->state, "no-boot"))
        return _("has no boot partition: install it anew");
    return _("in use");
}

static int can(int i)
{
    return i >= 0 && i < nsys && (!strcmp(sys_[i].state, "ok") || !strcmp(sys_[i].state, "unfinished"));
}

static void refresh(void)
{
    mgf_set_enabled(upgrade, !child && can(mgf_list_current(list)));
    mgf_set_enabled(restart, !child);
    mgf_set_enabled(off, !child);
    mgf_set_enabled(login, !child);
    mgf_set_enabled(list, !child);
    mgf_set_enabled(lang, !child);
}

static void show_systems(void)
{
    mgf_list_clear(list);
    for (int i = 0; i < nsys; i++) {
        mgf_list_add(list, sys_[i].disk);
        mgf_list_set_cell(list, i, 1, sys_[i].pretty);
        mgf_list_set_cell(list, i, 2, state_text(&sys_[i]));
    }
    for (int i = nsys - 1; i >= 0; i--)
        if (can(i))
            mgf_list_set_current(list, i);
    char what[400];
    snprintf(what, sizeof what, _("Choose the system to upgrade to %s. Its programs, kernel and apps are replaced; "
                                  "users, their files and changed settings stay."), here);
    mgf_set_text(about, nsys ? what : _("No LeptOS was found on this computer's disks."));
    refresh();
}

/* ---- the upgrade --------------------------------------------------------- */

static void add_line(const char *s)
{
    int done, all;
    if (sscanf(s, "progress %d %d", &done, &all) == 2) {
        if (all > 0)
            mgf_set_value(bar, (int)((long long)done * 100 / all));
        return;
    }
    size_t n = strlen(text), k = strlen(s);
    if (n + k + 2 > sizeof text) {              /* the oldest half goes */
        char *half = strchr(text + sizeof text / 2, '\n');
        memmove(text, half ? half + 1 : text + n, half ? strlen(half + 1) + 1 : 1);
        n = strlen(text);
    }
    snprintf(text + n, sizeof text - n, "%s\n", s);
    /* The last lines that fit are shown. */
    const char *p = text + strlen(text);
    for (int lines = 0; p > text && lines < 9; p--)
        lines += p[-1] == '\n';
    mgf_set_text(output, p == text ? p : p + 1);
}

static void finished(int code)
{
    child = 0;
    close(from);
    from = -1;
    if (code == 0) {
        mgf_set_value(bar, 100);
        mgf_message(win, "info", "ok", _("The upgrade is done. Take the disc or stick out, then restart."));
    } else
        mgf_message(win, "error", "ok", _("The upgrade did not finish. The window says why. Your files are "
                                          "as they were; start the upgrade again when it is put right."));
    read_systems();
    show_systems();
    mgf_set_focus(restart);
}

static void tick(void *data)
{
    (void)data;
    if (!child)
        return;
    char buf[1024];
    ssize_t n;
    while ((n = read(from, buf, sizeof buf)) > 0)
        for (ssize_t i = 0; i < n; i++) {
            if (buf[i] == '\n' || len == sizeof line - 1) {
                line[len] = '\0';
                len = 0;
                add_line(line);
            }
            if (buf[i] != '\n')
                line[len++] = buf[i];
        }
    int st;
    if (n == 0 && waitpid(child, &st, 0) == child)
        finished(WIFEXITED(st) ? WEXITSTATUS(st) : -1);
}

static void on_upgrade(MgfWidget *w, void *data)
{
    (void)w, (void)data;
    int i = mgf_list_current(list), pf[2];
    if (child || !can(i))
        return;
    char q[400];
    snprintf(q, sizeof q, _("Upgrade %s on %s to %s?\n\nThere is no way back but a copy of the disk. Do not turn "
                            "the computer off until it is done."), sys_[i].pretty, sys_[i].disk, here);
    if (mgf_message(win, "warning", "yesno", q) != 0)
        return;
    if (pipe(pf) < 0)
        return;
    fcntl(pf[0], F_SETFD, FD_CLOEXEC);
    char *argv[] = { TOOL, "run", sys_[i].disk, "--yes", NULL };
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, pf[1], 1);
    posix_spawn_file_actions_adddup2(&fa, pf[1], 2);
    posix_spawn_file_actions_addclose(&fa, pf[1]);
    int err = posix_spawn(&child, TOOL, &fa, NULL, argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    close(pf[1]);
    if (err) {
        child = 0;
        close(pf[0]);
        mgf_message(win, "error", "ok", strerror(err));
        return;
    }
    from = pf[0];
    fcntl(from, F_SETFL, O_NONBLOCK);
    text[0] = '\0';
    mgf_set_text(output, "");
    mgf_set_value(bar, 0);
    refresh();
}

/* ---- the rest ------------------------------------------------------------ */

static void on_select(MgfWidget *w, void *data)
{
    (void)w, (void)data;
    refresh();
}

static void power(uint32_t op)
{
    int64_t pd = sys_lookup(POWERD_NAME);
    struct powerd_request rq = { .op = op };
    struct powerd_reply rp;
    if (pd >= 0)
        sys_call((uint64_t)pd, &rq, sizeof rq, &rp, sizeof rp);
}

static void on_restart(MgfWidget *w, void *data)
{
    (void)w, (void)data;
    power(RAT_POWER_REBOOT);
}

static void on_off(MgfWidget *w, void *data)
{
    (void)w, (void)data;
    power(RAT_POWER_OFF);
}

static void on_login(MgfWidget *w, void *data)
{
    (void)w, (void)data;
    if (!child)
        mgf_quit(0);
}

/* The close box is Log in; not while it works. */
static void on_close(MgfWidget *w, void *data)
{
    (void)data;
    if (child)
        mgf_cancel(w);
}

/* Another language: the window once more, in it. */
static void on_lang(MgfWidget *w, void *data)
{
    (void)data;
    int i = mgf_combo_current(w);
    const char *now = getenv("LANGUAGE");
    if (child || i < 0 || !strcmp(langs[i].code, now ? now : "en"))
        return;
    setenv("LANGUAGE", langs[i].code, 1);
    again = 1;                          /* main starts it, the window gone */
    mgf_quit(0);
}

int main(int argc, char **argv)
{
    textdomain("syspatcher");
    mgf_init(argc, argv);

    FILE *f = fopen("/etc/os-release", "r");
    char buf[128];
    snprintf(here, sizeof here, "LeptOS");
    while (f && fgets(buf, sizeof buf, f))
        sscanf(buf, "PRETTY_NAME=\"%63[^\"]", here);
    if (f)
        fclose(f);

    win = mgf_window(_("System Patcher"), 660, 480, 0);
    if (!win)
        return 1;
    MgfWidget *col = mgf_vbox(win);
    about = mgf_label(col, "");
    mgf_label_set_wrap(about, 3);
    list = mgf_listview(col);
    mgf_list_add_column(list, _("Disk"), 80);
    mgf_list_add_column(list, _("System"), 230);
    mgf_list_add_column(list, _("State"), -1);
    mgf_set_stretch(list, 1);
    mgf_set_size_hint(list, -1, 90);
    bar = mgf_progress(col, 100);
    output = mgf_textedit(col, "");
    mgf_textedit_set_readonly(output, 1);
    mgf_set_size_hint(output, -1, 170);
    MgfWidget *row = mgf_hbox(col);
    lang = mgf_combobox(row);
    const char *now = getenv("LANGUAGE");
    for (size_t i = 0; i < sizeof langs / sizeof langs[0]; i++) {
        mgf_combo_add(lang, langs[i].name);
        if (!strcmp(langs[i].code, now ? now : "en"))
            mgf_combo_set_current(lang, (int)i);
    }
    mgf_spacer(row);
    login = mgf_button(row, _("&Log in"));
    off = mgf_button(row, _("&Shut down"));
    restart = mgf_button(row, _("&Restart"));
    upgrade = mgf_button(row, _("&Upgrade"));
    mgf_button_set_default(upgrade, 1);

    read_systems();
    show_systems();
    mgf_on(list, MGF_CHANGED, on_select, NULL);
    mgf_on(lang, MGF_CHANGED, on_lang, NULL);
    mgf_on(login, MGF_CLICKED, on_login, NULL);
    mgf_on(off, MGF_CLICKED, on_off, NULL);
    mgf_on(restart, MGF_CLICKED, on_restart, NULL);
    mgf_on(upgrade, MGF_CLICKED, on_upgrade, NULL);
    mgf_on(win, MGF_CLOSE, on_close, NULL);
    mgf_timer(100, 1, tick, NULL);
    int code = mgf_run();
    if (again) {
        char *av[] = { "/sbin/syspatcher", NULL };
        mgf_close(win);
        execv(av[0], av);
    }
    return code;
}
