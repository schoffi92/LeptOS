/*
 * settings - the Settings window: one place that leads to every settings
 * panel of the system.
 *
 *   settings           the window
 *   settings --list    print the panels whose programs are here, and exit
 *                      (no window: the boot self-test)
 *
 * Each panel is a program of its own (Appearance is /bin/appearance, Sound
 * the volume mixer, ...); this window only lists them and starts the one
 * chosen. A panel whose program is not on this system is not listed, so a
 * panel added later (Network, Date and Time, Users, Disks) shows up once
 * its program is installed.
 *
 * The window is a form (settings.ui, compiled in), the panels its list:
 * every item carries its description and icon, which the form's labels and
 * picture show for the selected one. Open (or Enter in the list)
 * closes the window, runs the panel and waits for it; when the panel
 * closes, Settings comes back with that panel selected, ready for the next.
 *
 * A POSIX program, so the panels it starts get the session's environment
 * (the language, the home folder) through posix_spawn.
 */
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "gfx.h"
#include "libintl.h"
#include "uiform.h"

#define _(s)  gettext(s)
#define N_(s) (s)

extern char **environ;

/* The panels, in the window's order. The icon is /usr/share/icons/<icon>.bmp
   (mk/assets.mk). */
static const struct panel {
    const char *icon;
    const char *program;
    const char *title;
    const char *description;
} panels[] = {
    { "appearance", "/bin/appearance", N_("Appearance"),
      N_("The theme, colours and font of the desktop, and the language.") },
    { "display", "/bin/displayset", N_("Display"),
      N_("The screen's resolution, and how soon the screen locks when you are away.") },
    { "input", "/bin/inputset", N_("Keyboard and Mouse"),
      N_("The keyboard layout, the mouse's speed and its primary button.") },
    { "gamepad", "/bin/padset", N_("Game Controllers"),
      N_("Game pads: a live test, dead zones, calibration, the buttons' layout, rumble.") },
    { "sound", "/bin/volumemixerdlg", N_("Sound"),
      N_("The volume of the whole system and of each app.") },
    { "sound", "/bin/patchbay", N_("Sound Links"),
      N_("Which sound goes where: programs, effects, the microphone and the speakers.") },
    { "network", "/bin/netset", N_("Network"),
      N_("The network connection: its address, and DHCP or a fixed address.") },
    { "datetime", "/bin/timeset", N_("Date and Time"),
      N_("The time zone, the clock's format, and setting the time.") },
    { "printers", "/bin/printset", N_("Printers"),
      N_("The printers on your network, the usual one, a test page, and the jobs.") },
    { "users", "/bin/userset", N_("Users"),
      N_("The people who use this computer: their accounts and passwords.") },
    { "disks", "/bin/diskset", N_("Disks"),
      N_("Disks and partitions: new partitions, formatting, mounting.") },
    { "daemons", "/bin/svcset", N_("Daemons"),
      N_("The system's daemons: start, stop, pause them, whether they start at boot, their logs.") },
    { "firewall", "/bin/fwset", N_("Firewall"),
      N_("Which connections may come in and go out: on or off, the rules, recent blocks.") },
    { "appman", "/bin/appman", N_("Apps"),
      N_("The installed apps: start, install and remove them.") },
    { "update", "/bin/sysupdate", N_("System Update"),
      N_("System patches: apply one, undo the last, and the keys they are signed with.") },
    { "hwreport", "/bin/hwreportdlg", N_("Hardware Report"),
      N_("A report on this computer's hardware, onto a USB stick: for when LeptOS does not work well on it.") },
};
#define NPANELS ((int)(sizeof panels / sizeof panels[0]))

static int present(const struct panel *p)
{
    struct stat st;
    return stat(p->program, &st) == 0 && S_ISREG(st.st_mode) && (st.st_mode & 0111);
}

static int list_mode(void)
{
    for (int i = 0; i < NPANELS; i++)
        if (present(&panels[i]))
            printf("%-12s %-22s %s\n", panels[i].icon, panels[i].program, panels[i].title);
    return 0;
}

/* ---- the form ----------------------------------------------------------- */

/* The window: settings.ui, a Qt Designer form compiled in as the C string
   settings_ui (tools/ui2c.sh; src/user/Makefile). Its {{items}} is the text
   of the list's one <item>: every panel goes there, each with its icon and
   description as item properties, which the labels' {icon} and
   {description} show. Keep the names panel and open: run_window reads them. */
#include "settings_ui.c"
static char ui[24 * 1024];
static char items[8 * 1024];

/* s, XML-escaped, appended at o; the new end. */
static size_t add(char *out, size_t o, size_t cap, const char *s, int escape)
{
    for (; *s; s++) {
        const char *e = !escape ? 0 : *s == '&' ? "&amp;" : *s == '<' ? "&lt;" : *s == '>' ? "&gt;"
                      : *s == '"' ? "&quot;" : 0;
        char one[2] = { *s, 0 };
        for (const char *t = e ? e : one; *t; t++)
            if (o + 1 < cap)
                out[o++] = *t;
    }
    out[o < cap ? o : cap - 1] = '\0';
    return o;
}

static int build_form(void)
{
    size_t o = 0, cap = sizeof items;
    int first = 1;
    items[0] = '\0';
    for (int i = 0; i < NPANELS; i++) {
        const struct panel *p = &panels[i];
        if (!present(p))
            continue;
        if (!first)
            o = add(items, o, cap, "</string></property></item><item><property name=\"text\"><string>", 0);
        first = 0;
        o = add(items, o, cap, _(p->title), 1);
        o = add(items, o, cap, "</string></property><property name=\"icon\"><string>", 0);
        o = add(items, o, cap, p->icon, 1);
        o = add(items, o, cap, "</string></property><property name=\"description\"><string>", 0);
        o = add(items, o, cap, _(p->description), 1);
    }
    if (first)
        add(items, 0, cap, _("(no settings panels)"), 1);
    const char *kv[] = { "items", items, 0 };
    return uf_fill(ui, sizeof ui, settings_ui, kv);
}

/* Run a panel's program and wait for it to close. */
static void run_panel(const struct panel *p)
{
    char *argv[] = { (char *)p->program, NULL };
    pid_t pid;
    int err = posix_spawn(&pid, p->program, NULL, NULL, argv, environ);
    if (err != 0) {
        char msg[200];
        snprintf(msg, sizeof msg, _("Could not start %s: %s."), _(p->title), strerror(err));
        gfx_error(msg);
        return;
    }
    int status;
    while (waitpid(pid, &status, 0) < 0)
        ;
}

static int run_window(void)
{
    char values[48];
    snprintf(values, sizeof values, "/tmp/.settings-%d", (int)getpid());
    const char *last = "";
    for (;;) {
        if (build_form() < 0) {
            gfx_error(_("Settings: too many panels for its window."));
            return 1;
        }
        FILE *f = fopen(values, "w");
        if (f) {
            fprintf(f, "panel=%s\n", last);
            fclose(f);
        }
        static char result[2048];
        int r = gfx_form(ui, f ? values : NULL, result, sizeof result);
        unlink(values);
        if (r != 0)
            return r == 1 ? 0 : 1;          /* Close, or the form could not be shown */

        char chosen[128];
        if (!gfx_form_get(result, "panel", chosen, sizeof chosen))
            continue;
        for (int i = 0; i < NPANELS; i++)
            if (present(&panels[i]) && !strcmp(_(panels[i].title), chosen)) {
                last = _(panels[i].title);
                run_panel(&panels[i]);
                break;
            }
    }
}

int main(int argc, char **argv)
{
    textdomain("settings");
    if (argc >= 2 && !strcmp(argv[1], "--list"))
        return list_mode();
    return run_window();
}
