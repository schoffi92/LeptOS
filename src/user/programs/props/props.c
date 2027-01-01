/*
 * props - a small file-properties window.
 *
 * Shows what the filesystem knows about one path: its name, kind, size,
 * permission bits, owner, links and modification time (where the
 * filesystem keeps them, as ext2 does). It is launched with the path as its argument;
 * the file browser's "Properties" item starts it this way.
 */

#include "rat.h"
#include "libintl.h"
#include "tz.h"
#include "gfx.h"
#include "fs.h"
#include "uitheme.h"

#define _(s)  gettext(s)

#define WIDTH  340
#define HEIGHT 210

static struct gfx_window win;

/* The last component of a path ("/a/b" -> "b", "/" -> "/"). */
static const char *base_name(const char *p)
{
    const char *b = p;
    for (const char *q = p; *q; q++)
        if (*q == '/')
            b = q + 1;
    return *b ? b : p;
}

/* "rwxr-xr-x" from the low nine permission bits. */
static void perm_string(uint32_t mode, char *out)
{
    static const char bits[] = "rwxrwxrwx";
    for (int i = 0; i < 9; i++)
        out[i] = (mode & (1u << (8 - i))) ? bits[i] : '-';
    out[9] = '\0';
}


static struct ui_theme T;
static const char *target;
static struct fs_stat st;
static int64_t r;                   /* fs_stat's result */

static void draw(void)
{
    gfx_fill(&win, 0, 0, WIDTH, HEIGHT, T.bg);
    ui_strip(&win, &T, 0, 0, WIDTH, 28, 0);              /* a little title strip */
    gfx_text(&win, 10, 7, base_name(target), T.text, 2);

    char line[96];
    int y = 44;
    if (r < 0) {
        rat_snprintf(line, sizeof line, _("cannot read it (error %ld)"), (long)r);
        gfx_text(&win, 14, y, line, T.error, 2);
    } else {
        int dir = st.type == FS_TYPE_DIR;
        ui_badge(&win, &T, 14, y, 40, 32, dir ? T.dir : T.file);   /* kind icon */

        char perm[10];
        perm_string(st.mode, perm);
        char oct[4];
        oct[0] = (char)('0' + ((st.mode >> 6) & 7));
        oct[1] = (char)('0' + ((st.mode >> 3) & 7));
        oct[2] = (char)('0' + (st.mode & 7));
        oct[3] = '\0';

        int ly = y;
#define ROW(...) do {                                   \
            rat_snprintf(line, sizeof line, __VA_ARGS__); \
            gfx_text(&win, 66, ly, line, T.text, 2);    \
            ly += 20;                                   \
        } while (0)
        ROW("%s", dir ? _("directory") : _("file"));
        char size[32], exact[32];
        if (st.size >= 1024)
            ROW(_("size: %s (%s bytes)"), intl_size(size, sizeof size, st.size),
                intl_number(exact, sizeof exact, (long long)st.size));
        else
            ROW(_("size: %s"), intl_size(size, sizeof size, st.size));
        ROW(_("perms: %s  %s"), perm, oct);
        ROW(_("owner: uid %lu  gid %lu"), (unsigned long)st.uid, (unsigned long)st.gid);
        if (st.nlink > 1 && !dir)
            ROW(_("inode: %lu  links: %lu"), (unsigned long)st.inode, (unsigned long)st.nlink);
        else
            ROW(_("inode: %lu"), (unsigned long)st.inode);
        if (st.mtime) {                 /* 0: not known */
            struct intl_time it;
            char when[64];
            intl_time_from_unix((unsigned long long)tz_local((int64_t)st.mtime), &it);
            ROW(_("modified: %s"), intl_strftime(when, sizeof when, "%x %R", &it));
        }
#undef ROW
        rat_snprintf(line, sizeof line, "%s", target);  /* full path, may clip */
        gfx_text(&win, 14, HEIGHT - 38, line, T.outlined ? T.text : 0x505860, 1);
    }
    gfx_text(&win, 14, HEIGHT - 20, _("Esc or close to dismiss"), T.dim, 1);
    gfx_show(&win);
}

int main(int argc, char **argv)
{
    textdomain("props");
    target = (argc > 1) ? argv[1] : "/";
    r = fs_stat(target, &st);

    if (gfx_open_dialog(&win, WIDTH, HEIGHT, _("Properties")) < 0)
        return 1;
    ui_theme_load(&T);
    draw();

    for (;;) {
        struct gfx_event ev;
        gfx_wait(&win, &ev);
        if (ev.type == WIN_EVENT_LOOK) {        /* the session's theme changed */
            ui_theme_use(&T, ev.theme);
            draw();
            continue;
        }
        if (ev.type == WIN_EVENT_CLOSE ||
            (ev.type == WIN_EVENT_KEY && ev.key.pressed && ev.key.scancode == 0x01)) {
            gfx_close(&win);
            return 0;
        }
    }
}
