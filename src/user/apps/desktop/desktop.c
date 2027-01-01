/*
 * desktop - the desktop surface.
 *
 * A borderless window pinned to the back of the screen (WIN_STYLE_DESKTOP)
 * that shows the logged-in user's ~/Desktop folder as a grid of icons.
 *
 * Each entry is either a ".desktop" launcher (a small INI file with Name=,
 * Exec=, Type=, Path=) or a plain file/folder. Double-click, or select and
 * press Enter, to open it: Type=Application runs its Exec; a Link/Directory
 * (or a real folder) opens in the file browser; a plain file goes to
 * /bin/open, which opens it in the app made for it. A launcher for a pack
 * ("Exec=applaunch <name>") is shown only while that pack is installed.
 * More icons than fit on the screen scroll, a row at a time.
 *
 * Nothing here waits for the user to answer: a question is a msgbox beside
 * us, and the menu passes on what is not for it. So minimised windows, the
 * shortcuts (Super+L locks) and the idle lock go on all the time.
 *
 * Its own words are in the user's language (domain "desktop"), and so is a
 * launcher's name when the file has one for it: Name[hu_HU]=, else
 * Name[hu]=, else Name= (as freedesktop.org's .desktop files do).
 */

#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <dirent.h>
#include <errno.h>
#include <pwd.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include <libintl.h>

#include "gfx.h"
#include "utf8.h"
#include "namecmp.h"
#include "rat.h"

#define _(s)  gettext(s)
#define N_(s) (s)                 /* marked; translated where shown */
#include "appearance.h"
#include "padcfg.h"
#include "inputcfg.h"             /* the keyboard layout and the mouse */
#include "displaycfg.h"           /* the screen mode */
#include "theme.h"               /* the user's theme file */
#include <rat/abi.h>
#include <rat/power.h>
#include <rat/greeter.h>
#include <rat/usb.h>
#include "fs.h"

extern char **environ;

#define MAX_ITEMS   256
#define LABEL_MAX   48
#define ARG_MAX     256

enum { K_APP, K_FOLDER, K_FILE, K_WINDOW };

struct item {
    char label[LABEL_MAX];
    int disc_only;                  /* X-LeptOS-DiscOnly: shown when started from the disc */
    int kind;
    int launcher;               /* from a .desktop file */
    char arg[ARG_MAX];          /* K_APP: the Exec command; else: a path */
    char dir[ARG_MAX];          /* K_APP: the folder to start it in (Path=), or "" */
    char icon[ARG_MAX];         /* a .bmp icon path, or "" for the drawn tile */
    uint32_t window;            /* K_WINDOW: the minimised window */
};

/* The minimised windows: the display server tells us (WIN_EVENT_MINIMISED);
   each shows as an icon after the folder's items, and opening it brings
   the window back. */
#define MAX_MINS 32
static struct { uint32_t window; char title[WINDOW_TITLE_MAX]; } mins[MAX_MINS];
static int nmins;

static struct gfx_window win;
static struct appearance look;      /* the user's look; wallpaper comes from it */

/* Right-click menu. Settings opens the panels (also Super+I); Lock covers
   the screen (password to return), Logout ends the session (the greeter
   then shows the login screen). */
static const struct { const char *label; int enabled; } menu[] = {
    { N_("New desktop file"),    1 },
    { N_("Terminal"),            1 },
    { N_("Settings"),            1 },
    { N_("Lock"),                1 },
    { N_("Logout"),              1 },
    { N_("Restart"),             1 },
    { N_("Shutdown"),            1 },
};
#define MENU_N   (int)(sizeof menu / sizeof menu[0])
static int menu_width(void);
#define MENU_W   menu_width()     /* 220, or wider for a longer label */
#define MENU_IH   26
#define MENU_PAD   4
static struct item items[MAX_ITEMS];
static int nitems, sel;
static char deskdir[256];

/* Layout */
#define CELL_W 104
#define CELL_H 96
#define ICON   48
#define PAD    20
#define BAR_W  10               /* the scroll bar, when not all rows fit */
#define CHARW  8                /* a scale-2 glyph is 8 px wide, 16 tall */

/* The right-click menu's width: its longest label (in the user's language)
   and room around it, at least 220. */
static int menu_width(void)
{
    int w = 220;
    for (int i = 0; i < MENU_N; i++) {
        int t = gfx_text_width(&win, _(menu[i].label), 2) + 24;
        if (t > w) w = t;
    }
    return w;
}

static int cols(void)
{
    int c = (win.width - PAD) / CELL_W;
    return c < 1 ? 1 : c;
}

/* The rows of icons on the screen, of all rows; `top` is the first shown. */
static int top;

static int rows_shown(void)
{
    int n = (win.height - PAD) / CELL_H;
    return n < 1 ? 1 : n;
}

static int rows(void)
{
    return (nitems + cols() - 1) / cols();
}

static void scroll_to(int row)
{
    int last = rows() - rows_shown();
    top = row > last ? last : row;
    if (top < 0) top = 0;
}

/* Scroll as little as needed to have the selected icon on the screen. */
static void show_selected(void)
{
    int row = sel < 0 ? top : sel / cols();
    if (row < top)
        scroll_to(row);
    else if (row >= top + rows_shown())
        scroll_to(row - rows_shown() + 1);
}

/* Copy a name, whole characters only (it is UTF-8). */
static void copy_label(char out[LABEL_MAX], const char *s)
{
    size_t len = strlen(s), n = 0;
    while (n < len && utf8_next(s, len, n) < LABEL_MAX)
        n = utf8_next(s, len, n);
    memcpy(out, s, n);
    out[n] = '\0';
}

/* A folder a launcher names: file:///foo is /foo, ~ the user's home. */
static void launcher_path(char out[ARG_MAX], const char *p)
{
    const char *home = getenv("HOME");
    if (!strncmp(p, "file://", 7)) p += 7;
    if (p[0] == '~' && (!p[1] || p[1] == '/') && home)
        snprintf(out, ARG_MAX, "%s%s", home, p + 1);
    else
        snprintf(out, ARG_MAX, "%s", p);
}

/* ------------------------------------------------------------------------ */
/* Reading the Desktop folder                                               */
/* ------------------------------------------------------------------------ */
static void rstrip(char *s)
{
    int n = (int)strlen(s);
    while (n > 0 && (s[n - 1] == '\n' || s[n - 1] == '\r' || s[n - 1] == ' '))
        s[--n] = '\0';
}

static void parse_desktop(const char *path, const char *fname, struct item *it)
{
    char type[32] = "Application", name[ARG_MAX] = "";
    char exec[ARG_MAX] = "", loc[ARG_MAX] = "", icon[ARG_MAX] = "";
    /* The name in the user's language: Name[hu_HU]= (2) beats Name[hu]= (1)
       beats Name= (0). */
    char name_tr[ARG_MAX] = "", key_full[40], key_base[40];
    int name_rank = 0;
    const char *lang = intl_language();
    size_t base = strcspn(lang, "_");
    snprintf(key_full, sizeof key_full, "Name[%s]=", lang);
    snprintf(key_base, sizeof key_base, "Name[%.*s]=", (int)base, lang);

    FILE *f = fopen(path, "r");
    if (f) {
        char line[320];
        while (fgets(line, sizeof(line), f)) {
            rstrip(line);
            if (!strncmp(line, "Type=", 5))      snprintf(type, sizeof(type), "%s", line + 5);
            else if (!strncmp(line, "Name=", 5)) snprintf(name, sizeof(name), "%s", line + 5);
            else if (!strncmp(line, key_full, strlen(key_full)) && name_rank < 2) {
                snprintf(name_tr, sizeof(name_tr), "%s", line + strlen(key_full));
                name_rank = 2;
            } else if (!strncmp(line, key_base, strlen(key_base)) && name_rank < 1) {
                snprintf(name_tr, sizeof(name_tr), "%s", line + strlen(key_base));
                name_rank = 1;
            }
            else if (!strncmp(line, "Exec=", 5)) snprintf(exec, sizeof(exec), "%s", line + 5);
            else if (!strncmp(line, "Path=", 5)) snprintf(loc, sizeof(loc), "%s", line + 5);
            else if (!strncmp(line, "URL=", 4))  snprintf(loc, sizeof(loc), "%s", line + 4);
            else if (!strncmp(line, "Icon=", 5)) snprintf(icon, sizeof(icon), "%s", line + 5);
            else if (!strcmp(line, "X-LeptOS-DiscOnly=true")) it->disc_only = 1;
        }
        fclose(f);
    }

    /* Icon=/abs/path.bmp is taken as-is; a bare "Icon=doom" names
       /usr/share/icons/doom.bmp. Empty leaves the drawn fallback tile. */
    if (icon[0] == '/')
        snprintf(it->icon, sizeof(it->icon), "%s", icon);
    else if (icon[0]) {
        strlcpy(it->icon, "/usr/share/icons/", sizeof(it->icon));
        strlcat(it->icon, icon, sizeof(it->icon));
        strlcat(it->icon, ".bmp", sizeof(it->icon));
    } else {
        it->icon[0] = '\0';
    }

    if (name_rank && name_tr[0]) {
        copy_label(it->label, name_tr);
    } else if (name[0]) {
        copy_label(it->label, name);
    } else {                                    /* fall back to the file name without .desktop */
        snprintf(name, sizeof(name), "%.*s", (int)(strlen(fname) - 8), fname);
        copy_label(it->label, name);
    }

    if (!strcmp(type, "Link") || !strcmp(type, "Directory")) {
        it->kind = K_FOLDER;
        launcher_path(it->arg, loc);
    } else {
        it->kind = K_APP;
        snprintf(it->arg, sizeof(it->arg), "%s", exec);
        launcher_path(it->dir, loc);
    }
    it->launcher = 1;
}

/* A launcher for a pack ("applaunch [-n] [-w] <name> ...") shows only while
   the pack is installed: regd mounts each pack at /apps/<name>, so the path
   is there exactly when the pack is. That hides the launchers of packs an
   install left out (docs/install.md), or `pkg remove` took away; the icon
   comes back with `pkg install`, at the next reload (focus, a click, F1).
   Any other Exec counts as present. */
static int launcher_present(const char *exec)
{
    const char *p = exec;
    while (*p == ' ')
        p++;
    size_t w = strcspn(p, " ");
    if (!((w == 9 && !strncmp(p, "applaunch", 9)) ||
          (w > 10 && !strncmp(p + w - 10, "/applaunch", 10))))
        return 1;
    p += w;
    for (;;) {                                  /* skip -n, -w */
        while (*p == ' ')
            p++;
        if (*p != '-')
            break;
        p += strcspn(p, " ");
    }
    size_t n = strcspn(p, " ");
    if (n == 0 || n > 32)
        return 1;
    char path[48];
    snprintf(path, sizeof path, "/apps/%.*s", (int)n, p);
    struct stat st;
    return stat(path, &st) == 0;
}

/* Add the entries of one Desktop folder. Called for the user's own
   ~/Desktop and then the shared one (/usr/share/Desktop, root-managed, shown
   on every desktop): a launcher there is skipped if the user has one of the
   same name. Files of the same name are both shown, as are two whose labels
   only look the same, cut off. */
static void load_dir(const char *dir, int shared)
{
    int own = nitems;
    DIR *d = opendir(dir);
    if (!d)
        return;
    struct dirent *de;
    while ((de = readdir(d)) && nitems < MAX_ITEMS) {
        if (de->d_name[0] == '.')               /* skip ".", "..", hidden */
            continue;
        struct item *it = &items[nitems];
        memset(it, 0, sizeof(*it));             /* clears icon for non-.desktop items */
        char full[512];
        snprintf(full, sizeof(full), "%s/%s", dir, de->d_name);

        size_t len = strlen(de->d_name);
        if (len > 8 && !strcmp(de->d_name + len - 8, ".desktop")) {
            parse_desktop(full, de->d_name, it);
            if (it->kind == K_APP && !launcher_present(it->arg))
                continue;                       /* its pack is not installed */
            if (it->disc_only && sys_lookup("drive") < 0)
                continue;                       /* no RAM drive: started from a disk */
        } else {
            copy_label(it->label, de->d_name);
            struct stat st;
            if (stat(full, &st) == 0 && S_ISDIR(st.st_mode)) {
                it->kind = K_FOLDER;
                strlcpy(it->arg, full, sizeof(it->arg));
            } else {
                it->kind = K_FILE;
                strlcpy(it->arg, full, sizeof(it->arg));   /* /bin/open takes the file */
            }
        }
        int dup = 0;
        for (int k = 0; k < own && shared && it->launcher; k++)
            if (items[k].launcher && !strcmp(items[k].label, it->label)) { dup = 1; break; }
        if (dup)
            continue;
        nitems++;
    }
    closedir(d);
}

/* Is there anything in /trash? Then the Trash shows the theme's full can.
   Checked whenever the items are read again (focus, a click, F1). */
static int trash_full;

static int trash_has_items(void)
{
    DIR *d = opendir("/trash");
    if (!d) return 0;
    struct dirent *e;
    int any = 0;
    while (!any && (e = readdir(d)))
        any = strcmp(e->d_name, ".") && strcmp(e->d_name, "..");
    closedir(d);
    return any;
}

static void forget_missing_pictures(void);

/* The selection stays on its item, wherever that goes. */
static void load_items(void)
{
    static struct item was;
    int had = sel >= 0 && sel < nitems;
    if (had)
        was = items[sel];
    nitems = 0;
    trash_full = trash_has_items();
    forget_missing_pictures();

    const char *home = getenv("HOME");
    if (!home || !home[0]) {
        struct passwd *pw = getpwuid(getuid());
        home = pw && pw->pw_dir ? pw->pw_dir : "/home";
    }
    snprintf(deskdir, sizeof(deskdir), "%s/Desktop", home);

    load_dir(deskdir, 0);                       /* the user's own items */
    load_dir("/usr/share/Desktop", 1);          /* shared, on every desktop */

    for (int i = 1; i < nitems; i++) {          /* tidy, stable order: by label */
        struct item tmp = items[i];
        int j = i - 1;
        while (j >= 0 && name_compare(items[j].label, tmp.label) > 0) {
            items[j + 1] = items[j];
            j--;
        }
        items[j + 1] = tmp;
    }
    for (int i = 0; i < nmins && nitems < MAX_ITEMS; i++) {   /* then the windows */
        struct item *it = &items[nitems++];
        memset(it, 0, sizeof(*it));
        copy_label(it->label, mins[i].title);
        it->kind = K_WINDOW;
        it->window = mins[i].window;
    }
    if (had) {
        sel = -1;
        for (int i = 0; i < nitems && sel < 0; i++)
            if (items[i].kind == was.kind && items[i].window == was.window &&
                !strcmp(items[i].label, was.label) && !strcmp(items[i].arg, was.arg))
                sel = i;
    }
    scroll_to(top);
}

/* ------------------------------------------------------------------------ */
/* Opening                                                                  */
/* ------------------------------------------------------------------------ */
/* The screen lock: the greeter covers the session (its lock screen) until
   the user's password. The menu's Lock, Super+L and the idle lock ask it. */
static void lock_session(void)
{
    int64_t g = sys_lookup(GREETER_NAME);
    if (g >= 0) {
        struct rat_message m = { .type = GREETER_MSG_LOCK };
        sys_send((uint64_t)g, &m);
    }
}

/* ------------------------------------------------------------------------ */
/* Say something in a box of its own, and move on. */
static void tell(const char *msg)
{
    char *argv[] = { "msgbox", "error", "ok", (char *)msg, NULL };
    pid_t pid;
    if (posix_spawnp(&pid, "msgbox", NULL, NULL, argv, environ) == 0)
        sys_detach((uint64_t)pid);
}

/* Start a program and move on. We never wait for it, so we detach it: else
   each one, once closed, would keep one of the 16 child slots a process has,
   and after 16 launches nothing would start any more. */
static void launch(char *const argv[])
{
    pid_t pid;
    int err = posix_spawnp(&pid, argv[0], NULL, NULL, argv, environ);
    if (err == 0) {
        sys_detach((uint64_t)pid);
        return;
    }
    char msg[160];
    snprintf(msg, sizeof msg, _("Could not start %s: %s."), argv[0], strerror(err));
    tell(msg);
}

/* Split a launcher's Exec line into words, in place: spaces part them,
   except inside "..."; a backslash there takes the next character as it is.
   Field codes (%U, %f) are dropped, and %% is a percent sign. */
static int exec_words(char *p, char **argv, int max)
{
    int n = 0;
    while (n < max) {
        while (*p == ' ') p++;
        if (!*p)
            break;
        int code = p[0] == '%' && p[1] != '%', quoted = 0;
        char *out = p, *start = p;
        for (; *p && (quoted || *p != ' '); p++) {
            if (*p == '"') {
                quoted = !quoted;
                continue;
            }
            if ((quoted && *p == '\\' && p[1]) || (*p == '%' && p[1] == '%'))
                p++;
            *out++ = *p;
        }
        if (*p) p++;
        *out = '\0';
        if (!code)
            argv[n++] = start;
    }
    argv[n] = NULL;
    return n;
}

static void open_item(struct item *it)
{
    if (it->kind == K_WINDOW) {             /* a minimised window: ask it back */
        struct win_restore r = { .window = it->window };
        struct rat_message msg = { .type = WIN_MSG_RESTORE };
        memcpy(msg.data, &r, sizeof(r));
        sys_send(win.display, &msg);
        return;
    }
    if (it->kind == K_FILE) {
        char *argv[] = { "open", it->arg, NULL };
        launch(argv);
        return;
    }
    if (it->kind == K_FOLDER) {
        char *argv[] = { "filer", it->arg, NULL };
        launch(argv);
        return;
    }
    static char buf[ARG_MAX];
    snprintf(buf, sizeof(buf), "%s", it->arg);
    char *argv[32];
    if (exec_words(buf, argv, 31) == 0)
        return;
    if (it->dir[0] && chdir(it->dir) != 0) {
        char msg[400];
        snprintf(msg, sizeof msg, _("Could not open the folder %s: %s."), it->dir, strerror(errno));
        tell(msg);
        return;
    }
    launch(argv);
    const char *home = getenv("HOME");
    if (it->dir[0] && home)
        (void)!chdir(home);
}

/* ------------------------------------------------------------------------ */
/* Drawing                                                                  */
/* ------------------------------------------------------------------------ */
static uint32_t rd32(const unsigned char *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint16_t rd16(const unsigned char *p) { return (uint16_t)(p[0] | (p[1] << 8)); }

/* Read a BMP (24- or 32-bit, uncompressed) scaled to ICON x ICON, as
   0xAARRGGBB, or NULL: missing, or not a BMP we handle. */
static uint32_t *read_picture(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    unsigned char h[54];
    if (fread(h, 1, 54, f) != 54 || h[0] != 'B' || h[1] != 'M') { fclose(f); return NULL; }
    uint32_t off = rd32(h + 10), comp = rd32(h + 30);
    int32_t w = (int32_t)rd32(h + 18), ih = (int32_t)rd32(h + 22);
    uint16_t bpp = rd16(h + 28);
    int top_down = ih < 0;
    if (comp != 0 || (bpp != 24 && bpp != 32) || w <= 0 || w > 1024 ||
        ih == 0 || ih > 1024 || ih < -1024) {
        fclose(f);
        return NULL;
    }
    int H = top_down ? -ih : ih;
    int bytespp = bpp / 8;
    int rowsz = ((bpp * w + 31) / 32) * 4;
    size_t total = (size_t)rowsz * H;
    unsigned char *data = malloc(total);
    uint32_t *px = malloc(ICON * ICON * sizeof *px);
    size_t got = 0;
    if (data && px && fseek(f, (long)off, SEEK_SET) == 0)
        got = fread(data, 1, total, f);
    fclose(f);
    if (got != total) { free(data); free(px); return NULL; }

    /* A 32-bit picture with an alpha channel (the Retro icons) is blended
       over the wallpaper; one whose alpha bytes are all 0 is opaque. */
    int alpha = 0;
    if (bytespp == 4)
        for (size_t k = 3; k < total && !alpha; k += 4)
            alpha = data[k] != 0;
    for (int y = 0; y < ICON; y++) {
        int sy = y * H / ICON;
        const unsigned char *row = data + (size_t)(top_down ? sy : H - 1 - sy) * rowsz;
        for (int x = 0; x < ICON; x++) {
            const unsigned char *s = row + (size_t)(x * w / ICON) * bytespp;
            px[y * ICON + x] = (alpha ? (uint32_t)s[3] : 255u) << 24 |
                               (uint32_t)s[2] << 16 | (uint32_t)s[1] << 8 | s[0];
        }
    }
    free(data);
    return px;
}

/* The pictures read so far: a redraw must not wait for the disk. F1 and a
   new look read them again; one that was missing is tried again whenever
   the items are read. */
static struct { char path[ARG_MAX]; uint32_t *px; } pictures[MAX_ITEMS];
static int npictures;

static void forget_pictures(void)
{
    while (npictures > 0)
        free(pictures[--npictures].px);
}

static void forget_missing_pictures(void)
{
    int n = 0;
    for (int i = 0; i < npictures; i++)
        if (pictures[i].px)
            pictures[n++] = pictures[i];
    npictures = n;
}

/* Draw the picture at `path` at (x,y). Returns 1 if it drew, 0 if there is
   none; the caller then falls back to the drawn tile. draw() repaints the
   whole wallpaper first, so writing straight into win.pixels is picked up
   by its closing gfx_show. */
static int draw_image_icon(int x, int y, const char *path)
{
    int i = 0;
    while (i < npictures && strcmp(pictures[i].path, path))
        i++;
    if (i == npictures) {
        if (npictures == MAX_ITEMS)
            forget_pictures();
        i = npictures++;
        snprintf(pictures[i].path, sizeof pictures[i].path, "%s", path);
        pictures[i].px = read_picture(path);
    }
    const uint32_t *px = pictures[i].px;
    if (!px)
        return 0;
    for (int dy = 0; dy < ICON; dy++) {
        int py = y + dy;
        if (py < 0 || py >= win.height)
            continue;
        for (int dx = 0; dx < ICON; dx++) {
            int at = x + dx;
            if (at < 0 || at >= win.width)
                continue;
            uint32_t s = px[dy * ICON + dx], a = s >> 24;
            uint32_t *d = &win.pixels[(size_t)py * win.width + at];
            if (a == 255) {
                *d = s & 0xFFFFFF;
            } else if (a) {
                uint32_t o = *d, r = 0;
                for (int sh = 0; sh <= 16; sh += 8)
                    r |= (((s >> sh) & 0xFF) * a + ((o >> sh) & 0xFF) * (255 - a)) / 255 << sh;
                *d = r;
            }
        }
    }
    return 1;
}

/* The theme named in the user's settings (see push_appearance): colours,
   drawing numbers, and the pictures for folders, files and the Trash.
   Static: a struct theme holds its icon memory. */
static struct theme theme;
static int outlined;                    /* thick outlines and hard shadows */
static int LINE = 1;                    /* the outline's width */
static int SHADOW;                      /* a hard shadow's offset; 0 none */
#define TC(id) theme_color(&theme, THEME_C_##id)

static void load_theme(void)
{
    theme_open(&theme, look.theme_name);        /* failing: the built-in Light */
    int line = theme_metric(&theme, THEME_M_OUTLINE);
    outlined = line >= 2;
    LINE = line < 1 ? 1 : line;
    SHADOW = theme_metric(&theme, THEME_M_SHADOW);
}

/* A theme picture, scaled to the icon size and blended by its alpha over
   what is already drawn (the wallpaper). */
static void draw_theme_image(int x, int y, const struct theme_image *im)
{
    for (int dy = 0; dy < ICON; dy++) {
        int py = y + dy;
        if (py < 0 || py >= win.height) continue;
        const uint8_t *row = im->rgba + (size_t)(dy * im->height / ICON) * im->width * 4;
        for (int dx = 0; dx < ICON; dx++) {
            int px = x + dx;
            if (px < 0 || px >= win.width) continue;
            const uint8_t *s = row + (size_t)(dx * im->width / ICON) * 4;
            uint32_t *d = &win.pixels[(size_t)py * win.width + px];
            int a = s[3];
            if (a >= 255) {
                *d = (uint32_t)s[0] << 16 | (uint32_t)s[1] << 8 | s[2];
            } else if (a > 0) {
                uint32_t o = *d;
                uint32_t r = (s[0] * a + ((o >> 16) & 0xFF) * (255 - a)) / 255;
                uint32_t g = (s[1] * a + ((o >> 8) & 0xFF) * (255 - a)) / 255;
                uint32_t b = (s[2] * a + (o & 0xFF) * (255 - a)) / 255;
                *d = r << 16 | g << 8 | b;
            }
        }
    }
}

/* A frame `t` pixels thick, inside x, y, w, h. */
static void ink_frame(struct gfx_window *w, int x, int y, int wd, int h, int t, uint32_t c)
{
    for (int k = 0; k < t; k++, x++, y++, wd -= 2, h -= 2) {
        gfx_fill(w, x, y, wd, 1, c);
        gfx_fill(w, x, y + h - 1, wd, 1, c);
        gfx_fill(w, x, y, 1, h, c);
        gfx_fill(w, x + wd - 1, y, 1, h, c);
    }
}

/* The theme's picture for a desktop item, if the theme has one: its own
   picture for a bare Icon= name ("Icon=appman", "Icon=trash"), a folder,
   a file by its kind (PDF, image, archive, program, plain), or the
   "executable" gear for an app with no picture of its own. NULL: the item
   draws its own picture, or a tile. */
static const struct theme_image *theme_picture(const struct item *it)
{
    static const char share[] = "/usr/share/icons/";
    size_t n = strlen(it->icon), s = sizeof(share) - 1;
    if (n > s + 4 && !strncmp(it->icon, share, s) && !strcmp(it->icon + n - 4, ".bmp")) {
        char name[THEME_CODENAME_MAX];
        snprintf(name, sizeof(name), "%.*s", (int)(n - s - 4), it->icon + s);
        int id = theme_icon_id(name);
        if (id == THEME_I_TRASH && trash_full)
            id = THEME_I_TRASH_FULL;    /* falls back to trash if the theme lacks it */
        const struct theme_image *im = id >= 0 ? theme_icon(&theme, id, ICON) : NULL;
        if (im)
            return im;
    }
    if (it->kind == K_FOLDER)
        return theme_icon(&theme, THEME_I_FOLDER, ICON);
    if (it->kind == K_APP)
        return it->icon[0] ? NULL : theme_icon(&theme, THEME_I_EXECUTABLE, ICON);
    if (it->kind != K_FILE)
        return NULL;
    struct stat st;
    int exec = stat(it->arg, &st) == 0 && (st.st_mode & 0111);
    return theme_file_icon(&theme, it->label, 0, exec, ICON);
}

/* An icon: the theme's picture (it has its own outlines), else the item's
   own picture or a drawn tile. In an outlined theme (Retro) those get a
   thick outline and a hard shadow, in the theme's colours. */
static void draw_icon(int x, int y, const struct item *it)
{
    const struct theme_image *pic = theme_picture(it);
    if (pic) { draw_theme_image(x, y, pic); return; }
    uint32_t ink = TC(OUTLINE);
    if (it->kind == K_WINDOW) {             /* a little window: title bar, body */
        int wx = x + 2, wy = y + 6, ww = ICON - 4, wh = ICON - 12;
        if (outlined && SHADOW > 0)
            gfx_fill(&win, wx + SHADOW, wy + SHADOW, ww, wh, TC(SHADOW));
        gfx_fill(&win, wx, wy, ww, wh, outlined ? TC(FILE) : 0xECEFF2);
        gfx_fill(&win, wx, wy, ww, 9, outlined ? TC(SELECTION) : 0x4A7FBF);
        if (outlined) {
            ink_frame(&win, wx, wy, ww, wh, LINE, ink);
            gfx_fill(&win, wx, wy + 9, ww, LINE, ink);
        }
        return;
    }
    if (it->icon[0] || it->kind == K_APP) {
        if (outlined && SHADOW > 0)
            gfx_fill(&win, x + SHADOW, y + SHADOW, ICON, ICON, TC(SHADOW));
        if (!(it->icon[0] && draw_image_icon(x, y, it->icon))) {
            gfx_fill(&win, x, y, ICON, ICON, outlined ? TC(DEFAULT_BUTTON) : 0x4A7FBF);
            char c = it->label[0];
            if (c >= 'a' && c <= 'z') c -= 32;
            char ini[2] = { c ? c : '?', '\0' };
            gfx_text(&win, x + ICON / 2 - CHARW / 2, y + ICON / 2 - 8, ini,
                     outlined ? TC(DEFAULT_BUTTON_TEXT) : 0xFFFFFF, 2);
        }
        if (outlined) ink_frame(&win, x, y, ICON, ICON, LINE, ink);
        return;
    }
    if (it->kind == K_FOLDER) {
        if (outlined) {
            gfx_fill(&win, x, y + 2, ICON / 2, 10, TC(FOLDER));         /* tab */
            ink_frame(&win, x, y + 2, ICON / 2, 10, LINE, ink);
            gfx_fill(&win, x, y + 8, ICON, ICON - 12, TC(FOLDER));      /* body */
            ink_frame(&win, x, y + 8, ICON, ICON - 12, LINE, ink);
        } else {
            gfx_fill(&win, x, y + 2, ICON / 2, 8, 0xC89A30);            /* tab */
            gfx_fill(&win, x, y + 8, ICON, ICON - 12, TC(FOLDER));      /* body */
        }
        return;
    }
    if (outlined) {
        gfx_fill(&win, x + 6, y, ICON - 12, ICON, TC(FILE));            /* a page */
        ink_frame(&win, x + 6, y, ICON - 12, ICON, LINE, ink);
        for (int k = 0; k < 4; k++)                                     /* its lines */
            gfx_fill(&win, x + 13, y + 12 + k * 8, ICON - 26, 2, ink);
    } else {
        gfx_fill(&win, x + 6, y, ICON - 12, ICON, 0xECEFF2);            /* a page */
        gfx_fill(&win, x + 6, y, ICON - 12, 5, 0xAEB6BE);
    }
}

/* How many bytes of s fit in one line of a label: whole characters (UTF-8
   takes 1-4 bytes each), and *all says whether that is all of it. */
static size_t label_fit(const char *s, size_t room, int *all)
{
    int maxc = (CELL_W - 8) / CHARW;
    size_t len = strlen(s), n = 0;
    for (int chars = 0; n < len && chars < maxc; chars++) {
        size_t next = utf8_next(s, len, n);
        if (next >= room)
            break;
        n = next;
    }
    *all = n == len;
    return n;
}

static void draw_label_line(int cell_x, int y, const char *buf, int selected);

static int is_vowel(uint32_t c)
{
    return c < 0x80 ? c && strchr("aeiouAEIOU", (int)c) != NULL
                    : (c >= 0xC0 && c != 0xC7 && c != 0xD1 && c != 0xDF && c != 0xE7 && c != 0xF1);
}

/* Where to break a word none of whose spaces or hyphens fits in the first n
   bytes: before the last consonant with a vowel after it, as syllables go in
   most languages (Videoleját-szó). At least 3 characters go on each line, and
   there is room for the hyphen. 0: nowhere. */
static size_t syllable(const char *s, size_t n)
{
    static const char pairs[][3] = { "sz", "zs", "cs", "gy", "ly", "ny", "ty", "ch", "ph", "th" };
    size_t len = strlen(s), best = 0, prev = 0;
    for (size_t i = 0; i < n; i = utf8_next(s, len, i)) {
        const char *p = s + i, *q = s + utf8_next(s, len, i);
        if (!is_vowel(utf8_decode(&p)) && *q && is_vowel(utf8_decode(&q))) {
            size_t at = i;
            for (size_t k = 0; i > 0 && k < sizeof pairs / sizeof pairs[0]; k++)
                if (!strncmp(s + prev, pairs[k], 2))
                    at = prev;
            if (at < n && utf8_count(s, at) >= 3 && utf8_count(s + at, len - at) >= 3)
                best = at;
        }
        prev = i;
    }
    return best;
}

/* A label too long for its cell goes on in a second line: from its last
   space or hyphen that fits, else from a syllable; what does not fit there
   either ends in "..". */
static void draw_label(int cell_x, int y, const char *s, int selected)
{
    char buf[64];
    int all;
    size_t n = label_fit(s, sizeof buf - 1, &all), cut = n;
    const char *hyphen = "";
    if (!all && s[n] != ' ') {
        for (cut = n; cut > 0 && s[cut - 1] != ' ' && s[cut - 1] != '-'; cut--)
            ;
        if (!cut && (cut = syllable(s, n)) != 0)
            hyphen = "-";
        if (!cut)
            cut = n;
    }
    snprintf(buf, sizeof buf, "%.*s%s", (int)cut, s, hyphen);
    rstrip(buf);
    draw_label_line(cell_x, y, buf, selected);
    if (all)
        return;
    for (s += cut; *s == ' '; s++)
        ;
    n = label_fit(s, sizeof buf - 2, &all);
    if (!all)                       /* two characters make room for the dots */
        for (int i = 0; i < 2; i++)
            while (n > 0 && ((unsigned char)s[--n] & 0xC0) == 0x80)
                ;
    snprintf(buf, sizeof buf, "%.*s%s", (int)n, s, all ? "" : "..");
    draw_label_line(cell_x, y + 17, buf, selected);
}

static void draw_label_line(int cell_x, int y, const char *buf, int selected)
{
    int tw = gfx_text_width(&win, buf, 2);
    /* The theme says what reads on its wallpaper. A selected label sits on
       the blue tile (white reads on it) -- or, outlined, on a tab in the
       selection colour. */
    uint32_t col = selected ? 0xFFFFFF : TC(DESKTOP_TEXT);
    int lx = cell_x + (CELL_W - tw) / 2;
    if (outlined && selected) {
        gfx_fill(&win, lx - 5, y - 4, tw + 10, 24, TC(SELECTION));
        ink_frame(&win, lx - 5, y - 4, tw + 10, 24, LINE, TC(OUTLINE));
        col = TC(SELECTION_TEXT);
    }
    gfx_text(&win, lx, y, buf, col, 2);
}

/* Ask powerd (which runs as root) to reboot or shut down. On success the
   machine goes down, so this returns only if powerd refused or is absent. */
static void power_request(uint32_t op)
{
    int64_t pd = sys_lookup(POWERD_NAME);
    if (pd < 0)
        return;
    struct powerd_request req = { .op = op };
    struct powerd_reply rp;
    sys_call((uint64_t)pd, &req, sizeof req, &rp, sizeof rp);
}

/* The questions on the screen: each a msgbox beside us, which ends with 0
   for Yes. Anything else is a No, so a power action never happens without a
   clear yes. */
enum { ASK_LOGOUT, ASK_RESTART, ASK_POWEROFF, ASK_OPEN };
static struct question {
    pid_t pid;                      /* 0: a free place */
    int what;
    char at[RAT_MESSAGE_DATA + 1];  /* ASK_OPEN: this folder */
} questions[4];

static void check_answers(void)
{
    for (int i = 0; i < (int)(sizeof questions / sizeof questions[0]); i++) {
        struct question *q = &questions[i];
        int status;
        if (!q->pid || waitpid(q->pid, &status, WNOHANG) == 0)
            continue;
        q->pid = 0;
        if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
            continue;
        if (q->what == ASK_LOGOUT)
            exit(0);                /* the greeter tears down the rest */
        else if (q->what == ASK_RESTART)
            power_request(RAT_POWER_REBOOT);
        else if (q->what == ASK_POWEROFF)
            power_request(RAT_POWER_OFF);
        else
            launch((char *[]){ "filer", q->at, NULL });
    }
}

static void ask(int what, const char *msg, const char *at)
{
    struct question *q = NULL;
    for (int i = 0; i < (int)(sizeof questions / sizeof questions[0]); i++) {
        if (!questions[i].pid)
            q = &questions[i];
        else if (what != ASK_OPEN && questions[i].what != ASK_OPEN)
            return;                 /* one about the session is there already */
    }
    if (!q)
        return;
    char *argv[] = { "msgbox", "warning", "yesno", (char *)msg, NULL };
    pid_t pid;
    if (posix_spawnp(&pid, "msgbox", NULL, NULL, argv, environ) != 0)
        return;
    q->pid = pid;
    q->what = what;
    snprintf(q->at, sizeof q->at, "%s", at);
    sys_watch((uint64_t)pid);       /* RAT_MSG_EXITED when it is answered */
}

static void menu_action(int idx)
{
    if (idx == 0) {                     /* New desktop file */
        char *argv[] = { "deskedit", NULL };
        launch(argv);
    } else if (idx == 1) {              /* Terminal: a shell in a window */
        char *argv[] = { "terminal", NULL };
        launch(argv);
    } else if (idx == 2) {              /* Settings: every settings panel */
        char *argv[] = { "settings", NULL };
        launch(argv);
    } else if (idx == 3) {              /* Lock */
        lock_session();
    } else if (idx == 4) {              /* Logout: end the session leader */
        ask(ASK_LOGOUT, _("Log out now? Open programs are closed: save your work first."), "");
    } else if (idx == 5) {              /* Restart */
        ask(ASK_RESTART, _("Restart the computer now?"), "");
    } else if (idx == 6) {              /* Shutdown */
        ask(ASK_POWEROFF, _("Shut down the computer now?"), "");
    }
}

/* Paint the menu items into the popup, highlighting the hovered one. */
static void menu_paint(struct gfx_window *pop, int h, int hover)
{
    gfx_fill(pop, 0, 0, MENU_W, h, TC(MENU));
    for (int i = 0; i < MENU_N; i++) {
        int iy = MENU_PAD + i * MENU_IH;
        int hot = (i == hover) && menu[i].enabled;
        if (hot)
            gfx_fill(pop, 1, iy, MENU_W - 2, MENU_IH, TC(MENU_HOVER));
        gfx_text(pop, 12, iy + 6, _(menu[i].label),
                 menu[i].enabled ? (hot ? TC(SELECTION_TEXT) : TC(MENU_TEXT)) : TC(TEXT_DIM), 2);
    }
    if (outlined) {                     /* a thick frame */
        ink_frame(pop, 0, 0, MENU_W, h, LINE, TC(OUTLINE));
        gfx_show(pop);
        return;
    }
    gfx_fill(pop, 0, 0, MENU_W, 1, 0x20262E);           /* a thin frame */
    gfx_fill(pop, 0, h - 1, MENU_W, 1, 0x20262E);
    gfx_fill(pop, 0, 0, 1, h, 0x20262E);
    gfx_fill(pop, MENU_W - 1, 0, 1, h, 0x20262E);
    gfx_show(pop);
}

/* What came for the desktop while the menu was open: next_event hands it
   out first. */
static struct gfx_event later[32];
static int nlater;
#define LATER_MAX (int)(sizeof later / sizeof later[0])
#define IDLE_CHECK_MS 10000
static void idle_check(void);

static void next_event(struct gfx_event *ev)
{
    if (nlater > 0) {
        *ev = later[0];
        memmove(later, later + 1, (size_t)--nlater * sizeof later[0]);
        return;
    }
    gfx_wait_timeout(&win, ev, IDLE_CHECK_MS);
}

/* The menu's next event. A shortcut, a new screen size or a message is the
   desktop's: kept for it (its clicks and keys are not: they only close the
   menu). -1: the menu is to close, for a shortcut (Super+L must lock now) or
   as there is no more room. */
static int menu_event(struct gfx_window *pop, struct gfx_event *ev)
{
    for (;;) {
        struct rat_message msg;
        idle_check();
        int64_t from = sys_receive_timeout(&msg, IDLE_CHECK_MS);
        if (from < 0)
            continue;
        int r = gfx_handle_message(pop, from, &msg, ev);
        if (r == GFX_MSG_EVENT && ev->type != GFX_EVENT_MESSAGE)
            return 0;
        if (r == GFX_MSG_OTHER_WINDOW)
            r = gfx_handle_message(&win, from, &msg, ev);
        if (r != GFX_MSG_EVENT)
            continue;
        if (ev->type == WIN_EVENT_HOTKEY && ev->hotkey == WIN_HOTKEY_MENU)
            return -1;              /* the system's name again: only close */
        if (ev->type == WIN_EVENT_HOTKEY || ev->type == WIN_EVENT_RESIZE ||
            ev->type == GFX_EVENT_MESSAGE)
            later[nlater++] = *ev;
        if (ev->type == WIN_EVENT_HOTKEY || nlater == LATER_MAX)
            return -1;
    }
}

/* Open the right-click menu at a screen position and run it: a click on an
   enabled item acts, a click elsewhere or a lost focus dismisses it. It is a
   borderless plain window, so it floats above every other window. */
static void show_menu(int screen_x, int screen_y)
{
    int h = MENU_N * MENU_IH + 2 * MENU_PAD;
    struct gfx_window pop;
    if (gfx_open_plain(&pop, screen_x, screen_y, MENU_W, h, "menu") < 0)
        return;
    int hover = -1, chosen = -1;
    menu_paint(&pop, h, hover);
    gfx_request_focus(&pop);

    for (;;) {
        struct gfx_event ev;
        if (menu_event(&pop, &ev) < 0 || ev.type == WIN_EVENT_CLOSE)
            break;
        if (ev.type == WIN_EVENT_FOCUS && !ev.focused)     /* clicked away */
            break;
        if (ev.type == WIN_EVENT_KEY && ev.key.pressed && ev.key.scancode == 0x01)
            break;                                          /* Esc */
        if (ev.type == WIN_EVENT_MOUSE) {
            int i = (ev.y - MENU_PAD) / MENU_IH;
            if (ev.x < 0 || ev.x >= MENU_W || i < 0 || i >= MENU_N)
                i = -1;
            if (ev.kind == WIN_MOUSE_MOVE && i != hover) {
                hover = i;
                menu_paint(&pop, h, hover);
            } else if (ev.kind == WIN_MOUSE_PRESS && (ev.buttons & INPUT_BUTTON_LEFT)) {
                if (i >= 0 && menu[i].enabled)
                    chosen = i;
                break;                                      /* any click closes it */
            }
        }
    }
    gfx_close(&pop);
    if (chosen >= 0)
        menu_action(chosen);
}

static void draw(void)
{
    gfx_fill(&win, 0, 0, win.width, win.height, look.desktop_bg);   /* wallpaper */
    if (nitems == 0)
        gfx_text(&win, PAD, PAD, _("No items on the Desktop."), TC(DESKTOP_TEXT), 2);

    int c = cols();
    for (int i = 0; i < nitems; i++) {
        int col = i % c, row = i / c;
        int x = PAD + col * CELL_W;
        int y = PAD + (row - top) * CELL_H;
        if (row < top || row >= top + rows_shown())
            continue;
        if (i == sel && !outlined)       /* outlined: the label's tab instead */
            gfx_fill(&win, x, y - 4, CELL_W, CELL_H, 0x33629C);
        draw_icon(x + (CELL_W - ICON) / 2, y, &items[i]);
        draw_label(x, y + ICON + 8, items[i].label, i == sel);
    }
    int all = rows(), shown = rows_shown();
    if (all > shown) {              /* there is more: a scroll bar */
        int len = win.height * shown / all;
        gfx_fill(&win, win.width - BAR_W, 0, BAR_W, win.height, TC(PANEL));
        gfx_fill(&win, win.width - BAR_W, (win.height - len) * top / (all - shown), BAR_W, len,
                 TC(SELECTION));
    }
    gfx_show(&win);
}

/*
 * The display server says a window was minimised (e->minimised = 1: show
 * an icon for it) or is back or closed (0: take its icon away). e->target
 * is the window, e->title its icon's label.
 *
 * A minimised window goes to the end of mins[], once; when mins[] is full
 * it just has no icon. Its title is copied with its size limit: the
 * display server ends it, but it is another program's data. One that is
 * back leaves mins[], the ones after it moving down a place (the icons
 * keep their order). Then the icons are rebuilt (load_items: the folder's,
 * then mins[]) and drawn.
 */
static void minimised_event(const struct win_minimised_event *e)
{
    if (e->minimised) {
        // first search for the window
        for (int i=0; i < MAX_MINS; i++) {
            // do we have the window in the minimized windows?
            if (mins[i].window == e->target)
                return;
        }

        if (nmins >= MAX_MINS)
            return;

        int i = nmins++;            /* the first free slot, then count it */
        mins[i].window = e->target;
        snprintf(mins[i].title, sizeof(mins[i].title), "%s", e->title);
    } else {
        int pos = -1;

        for (int i=0; i < MAX_MINS; i++) {
            // do we have the window in the minimized windows?
            if (mins[i].window == e->target) {
                mins[i].window = 0;
                mins[i].title[0] = 0;
                pos = i;
                break;
            }
        }

        if (pos < 0)
            return;

        for (int i=pos+1; i < MAX_MINS; i++) {
            memcpy(&mins[i-1], &mins[i], sizeof(mins[i]));
        }

        // Clear last minimized slot
        mins[MAX_MINS - 1].window = 0;
        mins[MAX_MINS - 1].title[0] = 0;

        nmins--;
    }

    load_items();
    draw();
}

/* ------------------------------------------------------------------------ */
/* The display server draws the desktop background and title bars but starts
   before any filesystem, so it cannot read the user's settings itself. We
   read ~/.config/appearance and hand it over -- the server trusts it because
   we own the desktop window. Absent file: appearance_load leaves the defaults,
   which we push anyway (a harmless no-op). */
/* A settings file: LOCALAPPDATA/<name> when the session set it, else
   ~/.config/<name>. */
static void settings_path(char *path, size_t n, const char *name)
{
    const char *la = getenv("LOCALAPPDATA");
    if (la && la[0]) {
        snprintf(path, n, "%s/%s", la, name);
    } else {
        struct passwd *pw = getpwuid(getuid());
        snprintf(path, n, "%s/.config/%s", pw && pw->pw_dir ? pw->pw_dir : "/home", name);
    }
}

static void appearance_path(char *path, size_t n)
{
    settings_path(path, n, "appearance");
}

/* The user's keyboard layout and mouse, to the display server: from now on
   every key is translated with that layout. */
static void push_input(void)
{
    char path[256];
    struct input_settings in;
    settings_path(path, sizeof path, "input");
    input_settings_load(path, &in);     /* the defaults if absent */
    input_settings_push(&in);
}

/* The user's game controller settings, to inputd: dead zones, calibration
   and mappings apply to every pad from now on (and the last user's go). */
static void push_pads(void)
{
    char path[256];
    static struct padcfg_set pads;
    settings_path(path, sizeof path, "gamepads");
    padcfg_load(path, &pads);           /* none if absent */
    padcfg_push(&pads);
}

/* The user's screen mode, if they chose one: the display goes back to the
   login screen's when the session ends. */
static void push_display(void)
{
    char path[256];
    struct display_settings ds;
    settings_path(path, sizeof path, "display");
    if (display_settings_load(path, &ds) == 0 && display_settings_apply(&ds) < 0)
        fprintf(stderr, "desktop: the display cannot show %dx%d\n", ds.width, ds.height);
}

/* The idle lock: every IDLE_CHECK_MS, how long since the last key or mouse
   movement (WIN_IDLE), against the minutes the user chose in the Display
   settings (~/.config/display, lock_after; read each time, so a new choice
   counts at once). Locks once per absence: after the password the user has
   typed, the idle time is small again, and only then is it armed again. */
static uint64_t idle_checked_ms;
static int idle_locked;

static void idle_check(void)
{
    uint64_t now = (uint64_t)sys_clock() / 1000000;
    if (now - idle_checked_ms < IDLE_CHECK_MS)
        return;
    idle_checked_ms = now;
    char path[256];
    struct display_settings ds;
    settings_path(path, sizeof path, "display");
    uint64_t idle;
    if (display_settings_load(path, &ds) != 0 || ds.lock_after <= 0 || gfx_idle_ms(&idle) != 0)
        return;
    uint64_t limit = (uint64_t)ds.lock_after * 60000;
    if (idle < limit) {
        idle_locked = 0;                    /* someone is here: arm it again */
    } else if (!idle_locked) {
        idle_locked = 1;
        lock_session();
    }
}

static void push_appearance(void)
{
    char path[256];
    appearance_path(path, sizeof path);
    appearance_defaults(&look);
    appearance_load(path, &look);       /* leaves the defaults if absent */
    load_theme();
    struct appearance_chrome ch = {
        .set = 1,
        .panel = TC(PANEL), .panel_text = TC(PANEL_TEXT), .border = TC(BORDER),
        .title = TC(TITLE), .title_inactive = TC(TITLE_INACTIVE), .title_text = TC(TITLE_TEXT),
        .close = TC(CLOSE), .maximise = TC(MAXIMISE), .minimise = TC(MINIMISE),
        .border_width = theme_metric(&theme, THEME_M_BORDER),
        .title_buttons = theme_metric(&theme, THEME_M_TITLE_BUTTONS),
        .title_rule = theme_metric(&theme, THEME_M_TITLE_RULE),
    };
    gfx_set_appearance(&win, &look, &ch);
}

/* Read the settings again, and push them only if they changed. Appearance
   asks for this after saving (APPEARANCE_MSG_CHANGED): the new theme then
   shows at once on the desktop and every window's title bar, with no
   logging out. */
static void reload_appearance(void)
{
    char path[256];
    struct appearance now;
    appearance_path(path, sizeof path);
    appearance_defaults(&now);
    appearance_load(path, &now);
    if (memcmp(&now, &look, sizeof now)) {
        push_appearance();
        forget_pictures();
    }
}

/* disks automount mounted a USB stick's volume, or a disc, at `at`: offer
   to open it.
   Anyone can send a message, so only a mount point under /mnt whose
   filesystem says it is on a USB device counts. */
static void usb_mounted(const char *data)
{
    char at[RAT_MESSAGE_DATA + 1];
    memcpy(at, data, RAT_MESSAGE_DATA);
    at[RAT_MESSAGE_DATA] = '\0';
    struct fs_statfs sf;
    if (strncmp(at, "/mnt/", 5) || strchr(at + 5, '/') || fs_statfs(at, &sf) < 0 ||
        (strncmp(sf.device, "usb", 3) && strncmp(sf.device, "cd", 2)))
        return;
    char msg[200];
    snprintf(msg, sizeof msg, !strncmp(sf.device, "cd", 2)
                              ? _("A disc is at %s. Open it in Files?")
                              : _("A USB stick is at %s. Open it in Files?"), at);
    ask(ASK_OPEN, msg, at);
}

int main(void)
{
    textdomain("desktop");
    int r = gfx_open_desktop(&win, "desktop");
    if (r < 0) {
        fprintf(stderr, "desktop: no window: %d\n", r);
        return 1;
    }
    /* What is started from here starts in the user's home, not in "/", where
       they may not write. */
    const char *home = getenv("HOME");
    if (home && home[0])
        (void)!chdir(home);
    push_appearance();
    push_input();
    push_pads();
    push_display();
    sys_register(APPEARANCE_DESKTOP_NAME);      /* so Appearance can tell us */
    load_items();
    draw();

    uint64_t last_click_ms = 0;
    int last_click_item = -1;

    idle_checked_ms = (uint64_t)sys_clock() / 1000000;
    for (;;) {
        struct gfx_event ev;
        next_event(&ev);
        idle_check();                       /* on every event too: they may never pause */
        if (ev.type == GFX_EVENT_TIMEOUT)
            check_answers();                /* should its end not have been told */
        switch (ev.type) {
        case WIN_EVENT_KEY: {
            if (!ev.key.pressed)
                break;
            int c = cols(), page = rows_shown() * c;
            if (ev.key.extended && sel < 0 && nitems) {
                sel = top * c;                               /* nothing selected yet */
            } else if (ev.key.extended) {
                if (ev.key.scancode == 0x4B && sel > 0) sel--;             /* left */
                else if (ev.key.scancode == 0x4D && sel < nitems - 1) sel++; /* right */
                else if (ev.key.scancode == 0x48 && sel - c >= 0) sel -= c; /* up */
                else if (ev.key.scancode == 0x50 && sel + c < nitems) sel += c; /* down */
                else if (ev.key.scancode == 0x47) sel = 0;                  /* Home */
                else if (ev.key.scancode == 0x4F) sel = nitems - 1;         /* End */
                else if (ev.key.scancode == 0x49) sel = sel >= page ? sel - page : 0;   /* PgUp */
                else if (ev.key.scancode == 0x51) sel = sel + page < nitems ? sel + page : nitems - 1;
                else break;
            } else if (ev.key.scancode == 0x1C) {            /* Enter */
                if (sel >= 0 && sel < nitems) open_item(&items[sel]);
                break;
            } else if (ev.key.scancode == 0x3B) {            /* F1: refresh */
                forget_pictures();
                load_items();
            } else {
                break;
            }
            show_selected();
            draw();
            break;
        }
        case WIN_EVENT_MOUSE:
            if (ev.kind == WIN_MOUSE_WHEEL) {
                int was = top;
                scroll_to(top + ev.wheel);
                if (top != was)
                    draw();
                break;
            }
            if (ev.kind == WIN_MOUSE_PRESS && rows() > rows_shown() && ev.x >= win.width - BAR_W) {
                scroll_to(ev.y * rows() / win.height - rows_shown() / 2);
                draw();
                break;
            }
            if (ev.kind == WIN_MOUSE_PRESS && (ev.buttons & INPUT_BUTTON_RIGHT)) {
                show_menu(win.x + ev.x, win.y + ev.y);  /* local -> screen */
                draw();
                break;
            }
            if (ev.kind == WIN_MOUSE_PRESS && (ev.buttons & INPUT_BUTTON_LEFT)) {
                int c = cols();
                int col = (ev.x - PAD) / CELL_W;
                int row = (ev.y - PAD) / CELL_H;
                int idx = (ev.x >= PAD && col < c && row < rows_shown()) ? (top + row) * c + col : -1;
                if (idx >= 0 && idx < nitems) {
                    uint64_t now = gfx_event_ms();
                    int same = (idx == last_click_item) && (now - last_click_ms < 400);
                    sel = idx;
                    if (same)
                        open_item(&items[idx]);
                    last_click_ms = now;
                    last_click_item = same ? -1 : idx;       /* a third click opens nothing */
                    draw();
                } else {
                    /* A click on empty desktop: deselect and re-read the folder,
                       so launchers added since (e.g. by the file editor) show up. */
                    load_items();
                    sel = -1;
                    last_click_item = -1;
                    draw();
                }
            }
            break;
        case WIN_EVENT_RESIZE:      /* a new screen mode: the desktop's new size */
            scroll_to(top);
            show_selected();
            draw();
            break;
        case WIN_EVENT_HOTKEY:
            if (ev.hotkey == WIN_HOTKEY_FILES) {    /* Super-E */
                char *argv[] = { "filer", NULL };
                launch(argv);
            } else if (ev.hotkey == WIN_HOTKEY_SHOT_SCREEN) {   /* PrtSc */
                char *argv[] = { "screenshot", NULL };
                launch(argv);
            } else if (ev.hotkey == WIN_HOTKEY_SHOT_WINDOW) {   /* Alt+PrtSc */
                char *argv[] = { "screenshot", "-w", NULL };
                launch(argv);
            } else if (ev.hotkey == WIN_HOTKEY_SHOT_ASK) {      /* Shift+PrtSc */
                char *argv[] = { "screenshot", "-a", NULL };
                launch(argv);
            } else if (ev.hotkey == WIN_HOTKEY_COPY_SCREEN) {   /* Ctrl+PrtSc */
                char *argv[] = { "screenshot", "-c", NULL };
                launch(argv);
            } else if (ev.hotkey == WIN_HOTKEY_COPY_WINDOW) {   /* Ctrl+Alt+PrtSc */
                char *argv[] = { "screenshot", "-c", "-w", NULL };
                launch(argv);
            } else if (ev.hotkey == WIN_HOTKEY_SETTINGS) {      /* Super+I */
                char *argv[] = { "settings", NULL };
                launch(argv);
            } else if (ev.hotkey == WIN_HOTKEY_GAMES) {         /* Super+G */
                char *argv[] = { "games", "--overlay", NULL };
                launch(argv);
            } else if (ev.hotkey == WIN_HOTKEY_LOCK) {          /* Super+L */
                lock_session();
            } else if (ev.hotkey == WIN_HOTKEY_MENU) {          /* the name in the strip */
                show_menu(0, win.y);
                draw();
            }
            break;
        case WIN_EVENT_FOCUS:
            if (ev.focused) {           /* back from a child (e.g. the file editor) */
                load_items();
                draw();
            }
            break;
        case GFX_EVENT_MESSAGE:
            if (ev.from == (int64_t)win.display && ev.message.type == WIN_EVENT_MINIMISED) {
                struct win_minimised_event e;
                memcpy(&e, ev.message.data, sizeof(e));
                minimised_event(&e);
                break;
            }
            if (ev.from == RAT_KERNEL_PID && ev.message.type == RAT_MSG_EXITED) {
                check_answers();
                break;
            }
            if (ev.message.type == APPEARANCE_MSG_CHANGED) {
                reload_appearance();
                load_items();               /* the theme's icons */
                draw();
            }
            if (ev.message.type == USB_MSG_MOUNTED)
                usb_mounted((const char *)ev.message.data);
            break;
        case WIN_EVENT_CLOSE:                                /* a desktop has no close box,
                                                                but be tidy if it ever comes */
            gfx_close(&win);
            return 0;
        }
    }
}
