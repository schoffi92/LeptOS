/*
 * devkitwin - the DevKit app (devkit.lapp): a window over the devkit
 * command (apps/devkit, docs/devkit-ports.md). It lists the DevKit's ports
 * and examples, and updates, builds and installs with a button, the
 * command's output below.
 *
 * The command runs on a pseudo-terminal, not a pipe: its sudo (to install)
 * hands that terminal to the program it starts, and asks for the password
 * on the display server's prompt, never here. It has a process group of
 * its own, so Stop ends the whole build.
 */

#include <errno.h>
#include <fcntl.h>
#include <libintl.h>
#include <mgf.h>
#include <pty.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define _(s) gettext(s)
#define DEVKIT "/bin/devkit"
#define LOG_LINES 1000                  /* kept in the window; the file has all */

struct item {
    char *line;                         /* what the fields point into */
    char *folder, *title, *version, *have, *about, *why;
    char *system;                       /* its version in /usr/local; "" */
    int built, here, prefix;
};
static struct item items[128];
static int nitems;
static char at[64];                     /* the DevKit's version; "" if there is none */

static MgfWidget *win, *where, *list, *about, *all, *output, *status;
static MgfWidget *update, *build, *install, *stop, *into, *take_away;

static pid_t child;                     /* the devkit command; 0: none */
static int master = -1;
static const char *doing;               /* what it does, for the status line */
static char line[400];                  /* the line it is writing */
static int len, open_line, back;        /* open_line: the last row is this line */
static int stopped;

/* ---- The list ---------------------------------------------------------- */

static void read_items(void)
{
    char buf[1024];
    for (int i = 0; i < nitems; i++)
        free(items[i].line);
    nitems = 0;
    at[0] = '\0';
    FILE *f = popen(DEVKIT " list --tab 2>/dev/null", "r");
    while (f && fgets(buf, sizeof buf, f)) {
        buf[strcspn(buf, "\n")] = '\0';
        if (buf[0] == '@') {
            snprintf(at, sizeof at, "%s", buf[1] ? buf + 1 : "?");
            continue;
        }
        char *p = strdup(buf), *field[10];
        int n = 0;
        for (char *s = p; s && n < 10; n++) {
            field[n] = s;
            s = strchr(s, '\t');
            if (s)
                *s++ = '\0';
        }
        if (n < 10 || nitems == (int)(sizeof items / sizeof *items)) {
            free(p);
            continue;
        }
        items[nitems++] = (struct item){ .line = p, .folder = field[0], .title = field[1], .version = field[2],
                                         .built = field[3][0] == '1', .have = field[4],
                                         .here = field[5][0] == '1', .about = field[6], .why = field[7],
                                         .prefix = field[8][0] == '1', .system = field[9] };
    }
    if (f)
        pclose(f);
}

static struct item *current(void)
{
    int row = mgf_list_current(list);
    return row >= 0 ? mgf_list_data(list, row) : NULL;     /* rows move: sorting */
}

static void refresh(void)
{
    struct item *it = current();
    int can = it && it->here && !child;
    mgf_set_enabled(build, can);
    mgf_set_enabled(install, can);
    mgf_set_enabled(into, can && it->prefix);
    mgf_set_enabled(take_away, it && it->system[0] && !child);
    mgf_set_enabled(update, !child);
    mgf_set_enabled(stop, child != 0);
    char buf[600] = "";
    if (it)
        snprintf(buf, sizeof buf, "%s%s%s", it->about, it->here ? "" : " ", it->here ? "" : it->why);
    mgf_set_text(about, buf);
}

static void fill(void)
{
    char keep[128] = "", buf[200];
    struct item *it = current();
    if (it)
        snprintf(keep, sizeof keep, "%s", it->folder);
    read_items();
    mgf_list_clear(list);
    int row = 0;
    for (int i = 0; i < nitems; i++) {
        it = &items[i];
        if (!it->here && !mgf_checked(all))
            continue;
        if (!strcmp(it->folder, keep))
            row = mgf_list_count(list);
        int r = mgf_list_add(list, it->title);
        mgf_list_set_data(list, r, it);
        mgf_list_set_cell(list, r, 1, it->version);
        mgf_list_set_cell(list, r, 2, strncmp(it->folder, "ports/", 6) ? _("Example") : _("Port"));
        mgf_list_set_cell(list, r, 3, !it->here     ? _("Not on LeptOS")
                                           : it->have[0] ? _("Installed")
                                           : it->system[0] ? _("In /usr/local")
                                           : it->built   ? _("Built")
                                                         : "");
    }
    if (mgf_list_count(list))
        mgf_list_set_current(list, row);
    if (at[0])
        snprintf(buf, sizeof buf, _("The DevKit's ports and examples, version %s"), at);
    else
        snprintf(buf, sizeof buf, "%s", _("The DevKit is not on this computer yet: press Update to download it."));
    mgf_set_text(where, buf);
    refresh();
}

/* ---- The command ------------------------------------------------------- */

static void show_line(void)
{
    line[len] = '\0';
    int n = mgf_list_count(output);
    if (open_line && n) {
        mgf_list_set_cell(output, n - 1, 0, line);
    } else {
        if (n >= LOG_LINES)
            mgf_list_remove(output, 0);
        n = mgf_list_add(output, line) + 1;
        open_line = 1;
    }
    mgf_list_set_current(output, n - 1);
}

/* Its output, a line a row: \r starts the line again (git's progress),
   escape sequences are left out. */
static void take(const char *s, ssize_t n)
{
    static int escape;
    for (; n-- > 0; s++) {
        unsigned char c = (unsigned char)*s;
        if (escape) {
            if (escape == 1 && c == '[')
                escape = 2;
            else if (escape == 1 || (c >= '@' && c <= '~'))
                escape = 0;
        } else if (c == 27) {
            escape = 1;
        } else if (c == '\n') {
            show_line();
            len = open_line = back = 0;
        } else if (c == '\r') {
            back = 1;
        } else if (c >= ' ' || c == '\t') {
            if (back)
                show_line(), len = back = 0;
            if (len < (int)sizeof line - 1)
                line[len++] = c == '\t' ? ' ' : (char)c;
        }
    }
    if (len)
        show_line();
}

static void ended(int st)
{
    char buf[200];
    child = 0;
    close(master);
    master = -1;
    len = open_line = back = 0;
    snprintf(buf, sizeof buf,
             stopped                                    ? _("%s: stopped.")
             : WIFEXITED(st) && WEXITSTATUS(st) == 0 ? _("%s: done.")
                                                     : _("%s: failed. The lines above say why."),
             doing);
    mgf_set_text(status, buf);
    fill();
}

static void poll_child(void *data)
{
    (void)data;
    char buf[2048];
    ssize_t n;
    int st;
    if (!child)
        return;
    pid_t w = waitpid(child, &st, WNOHANG);     /* first: then what is left is all */
    for (int i = 0; i < 32 && (n = read(master, buf, sizeof buf)) > 0; i++)
        take(buf, n);
    if (w == child)
        ended(st);
}

static void start(const char *what, const char *command, const char *name, int local)
{
    int slave;
    if (child || openpty(&master, &slave, NULL, NULL, NULL) != 0)
        return;
    fcntl(master, F_SETFD, FD_CLOEXEC);
    fcntl(master, F_SETFL, fcntl(master, F_GETFL) | O_NONBLOCK);
    child = fork();
    if (child == 0) {
        setpgid(0, 0);
        dup2(slave, 0);
        dup2(slave, 1);
        dup2(slave, 2);
        if (slave > 2)
            close(slave);
        if (name && local)
            execl(DEVKIT, "devkit", command, "-v", "--system", name, (char *)NULL);
        else if (name)
            execl(DEVKIT, "devkit", command, "-v", name, (char *)NULL);
        else
            execl(DEVKIT, "devkit", command, (char *)NULL);
        _exit(127);
    }
    close(slave);
    if (child < 0) {
        child = 0;
        close(master);
        master = -1;
        mgf_set_text(status, strerror(errno));
        return;
    }
    char buf[200];
    doing = what;
    stopped = 0;
    mgf_list_clear(output);
    len = open_line = back = 0;
    snprintf(buf, sizeof buf, _("%s: working..."), what);
    mgf_set_text(status, buf);
    refresh();
}

static void on_update(MgfWidget *w, void *data)
{
    (void)w, (void)data;
    start(_("Update"), "update", NULL, 0);
}

static void on_build(MgfWidget *w, void *data)
{
    (void)w, (void)data;
    struct item *it = current();
    if (it && it->here)
        start(it->title, "build", it->folder, 0);
}

static void on_install(MgfWidget *w, void *data)
{
    (void)w, (void)data;
    struct item *it = current();
    if (!it || !it->here)
        return;
    start(it->title, "install", it->folder, it->prefix && mgf_checked(into));
}

static void on_remove(MgfWidget *w, void *data)
{
    (void)w, (void)data;
    struct item *it = current();
    if (it && it->system[0])
        start(it->title, "remove", it->folder, 0);
}

static void on_stop(MgfWidget *w, void *data)
{
    (void)w, (void)data;
    if (child) {
        stopped = 1;
        kill(-child, SIGTERM);
    }
}

static void on_row(MgfWidget *w, void *data)
{
    (void)w, (void)data;
    refresh();
}

static void on_all(MgfWidget *w, void *data)
{
    (void)w, (void)data;
    fill();
}

/* Closing the window during a build ends the build: ask. */
static void on_close(MgfWidget *w, void *data)
{
    (void)data;
    if (!child)
        return;
    if (mgf_message(w, "warning", "yesno", _("Stop what is running and close?")) != 0) {
        mgf_cancel(w);
        return;
    }
    if (child)
        kill(-child, SIGTERM);
}

int main(int argc, char **argv)
{
    bindtextdomain("devkit", "/apps/devkit/locale");
    textdomain("devkit");
    mgf_init(argc, argv);
    win = mgf_window(_("DevKit"), 700, 520, MGF_RESIZABLE);
    if (!win) {
        fprintf(stderr, "devkitwin: no window\n");
        return 1;
    }
    MgfWidget *col = mgf_vbox(win);
    MgfWidget *top = mgf_hbox(col);
    where = mgf_label(top, "");
    mgf_set_stretch(where, 1);
    update = mgf_button(top, _("&Update"));

    list = mgf_listview(col);
    mgf_set_stretch(list, 3);
    mgf_list_add_column(list, _("Name"), -1);
    mgf_list_add_column(list, _("Version"), 90);
    mgf_list_add_column(list, _("Kind"), 90);
    mgf_list_add_column(list, _("State"), 130);
    about = mgf_label(col, "");
    mgf_label_set_wrap(about, 2);

    MgfWidget *row = mgf_hbox(col);
    all = mgf_checkbox(row, _("&Also those that do not build on LeptOS"), 0);
    mgf_spacer(row);
    stop = mgf_button(row, _("&Stop"));
    build = mgf_button(row, _("&Build"));
    take_away = mgf_button(row, _("Re&move"));
    install = mgf_button(row, _("&Install"));
    mgf_button_set_default(install, 1);

    into = mgf_checkbox(col, _("Install into the &system (/usr/local), not as an app"), 0);

    output = mgf_listbox(col);
    mgf_set_stretch(output, 2);
    status = mgf_label(col, "");

    mgf_on(update, MGF_CLICKED, on_update, NULL);
    mgf_on(build, MGF_CLICKED, on_build, NULL);
    mgf_on(install, MGF_CLICKED, on_install, NULL);
    mgf_on(take_away, MGF_CLICKED, on_remove, NULL);
    mgf_on(stop, MGF_CLICKED, on_stop, NULL);
    mgf_on(list, MGF_CHANGED, on_row, NULL);
    mgf_on(all, MGF_CHANGED, on_all, NULL);
    mgf_on(win, MGF_CLOSE, on_close, NULL);
    mgf_timer(100, 1, poll_child, NULL);
    fill();
    mgf_set_focus(list);
    return mgf_run();
}
