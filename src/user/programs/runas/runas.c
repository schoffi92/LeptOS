/*
 * runas - "Run as root": the GUI way to ask the sudo service.
 *
 * Type a command ("id", "/apps/tests/bin/argecho a b") and press Enter. A name
 * without a slash is looked for in /bin. The sudo service then shows the
 * trusted password prompt (the strip at the top turns red), and starts the
 * program as root if the password is right.
 *
 * It runs as whoever init started it as (/kernel/launch.list: "as rat"),
 * so it really is a user asking.
 */

#include "rat.h"
#include "gfx.h"
#include "textfield.h"
#include <rat/sudo.h>
#include "uitheme.h"
#include "libintl.h"

#define _(s)  gettext(s)

#define WIDTH  420
#define HEIGHT 110
#define LINE_MAX   48

static struct gfx_window win;
static char line[LINE_MAX];
static struct textfield tf;         /* editing line, 5 bytes short: room for "/bin/" */
#define length ((int)tf.len)
static char status[128];
static struct ui_theme T;

static void draw(void)
{
    gfx_fill(&win, 0, 0, WIDTH, HEIGHT, T.outlined ? T.bg : 0xE8ECEF);
    gfx_text(&win, 12, 10, _("Command to run as root:"), T.text, 2);
    if (T.outlined) {
        ui_field(&win, &T, 12, 34, WIDTH - 24, 28);
    } else {
        gfx_fill(&win, 12, 34, WIDTH - 24, 28, 0x3A6EA5);
        gfx_fill(&win, 13, 35, WIDTH - 26, 26, 0xFFFFFF);
    }
    struct tf_style s = { T.text, T.sel, T.onsel, T.outlined ? T.caret : 0x3A6EA5,
                          T.outlined ? 2 : 1, 2 };
    tf_draw(&win, &tf, 18, 40, WIDTH - 36, 16, &s, 1);
    gfx_text(&win, 12, 76, status, T.text, 2);
    gfx_show(&win);
}

static void set_status(const char *s)
{
    rat_snprintf(status, sizeof(status), "%s", s);
    draw();
}

/* Split the line at spaces into the request; a bare name means /bin/name. */
static int build_request(struct sudo_request *rq, size_t *size)
{
    size_t pos = 0;
    rq->op = SUDO_RUN;
    rq->argc = 0;
    for (int i = 0; i < length;) {
        while (i < length && line[i] == ' ')
            i++;
        if (i == length)
            break;
        if (rq->argc == 0 && line[i] != '/') {
            memcpy(rq->args, "/bin/", 5);
            pos = 5;
        }
        while (i < length && line[i] != ' ')
            rq->args[pos++] = line[i++];
        rq->args[pos++] = '\0';
        rq->argc++;
    }
    *size = sizeof(*rq) - SUDO_ARGS_MAX + pos;
    return rq->argc > 0;
}

static void run(void)
{
    static struct sudo_request rq;
    size_t size;
    if (!build_request(&rq, &size))
        return;
    int64_t sudo = sys_lookup("sudo");
    if (sudo < 0) {
        set_status(_("No sudo service."));
        return;
    }
    set_status(_("Asking for your password..."));

    /* We wait here while the trusted prompt is shown. */
    struct sudo_reply rp;
    int64_t n = sys_call((uint64_t)sudo, &rq, size, &rp, sizeof(rp));
    char text[128];
    if (n != sizeof(rp))
        rat_snprintf(text, sizeof(text), _("The sudo service failed (%ld)."), n);
    else if (rp.result == SUDO_STARTED)
        rat_snprintf(text, sizeof(text), _("Started as root, pid %lu."), rp.pid);
    else if (rp.result == SUDO_NOT_ALLOWED)
        rat_snprintf(text, sizeof(text), "%s", _("Not allowed (not in wheel)."));
    else if (rp.result == SUDO_WRONG_PASSWORD)
        rat_snprintf(text, sizeof(text), "%s", _("Wrong password, 3 times."));
    else if (rp.result == SUDO_CANCELLED)
        rat_snprintf(text, sizeof(text), "%s", _("Cancelled."));
    else if (rp.result == SUDO_NO_PROGRAM)
        rat_snprintf(text, sizeof(text), _("Cannot run that (%d)."), rp.error);
    else
        rat_snprintf(text, sizeof(text), _("Failed (%d, %d)."), rp.result, rp.error);
    rat_printf("%s -> %s\n", line, text);
    tf_set(&tf, "");
    set_status(text);
}

int main(void)
{
    textdomain("runas");
    rat_snprintf(status, sizeof status, "%s", _("Type a command, then Enter."));
    ui_theme_load(&T);
    if (gfx_open_dialog(&win, WIDTH, HEIGHT, _("Run as root")) < 0)
        return 2;
    tf_init(&tf, line, sizeof line - 5);
    draw();

    for (;;) {
        struct gfx_event ev;
        gfx_wait(&win, &ev);
        if (ev.type == WIN_EVENT_CLOSE) {
            gfx_close(&win);
            return 0;
        }
        if (ev.type == WIN_EVENT_LOOK) {        /* the session's theme changed */
            ui_theme_use(&T, ev.theme);
            draw();
            continue;
        }
        if (ev.type == WIN_EVENT_MOUSE) {
            if (tf_mouse(&tf, &ev))
                draw();
            continue;
        }
        if (ev.type != WIN_EVENT_KEY || !ev.key.pressed)
            continue;
        if (ev.key.scancode == 0x1C)                    /* Enter */
            run();
        else if (tf_key(&tf, &ev.key))
            draw();
    }
}
