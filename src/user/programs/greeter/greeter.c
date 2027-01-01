/*
 * greeter - the login screen.
 *
 * init starts this (as root) in place of a hard-coded session. It draws a
 * full-screen backdrop, lists the real users from /etc/passwd, and asks for a
 * password. On a match (lib/auth, the same check sudo uses) it starts that
 * user's session -- the programs in their ~/.session, or /etc/session if they
 * have none -- as that user, with RAT_SPAWN_AS, and gets out of the way.
 *
 * It stays running afterwards so it can show the login screen again at logout
 * (wired up in a later step); for now it simply waits once a session is up.
 *
 * Its words are in the language of the user picked in the list (their
 * ~/.config/locale, as Appearance keeps it), English until one is picked;
 * the lock screen's in the session user's (domain "greeter").
 *
 * The first start of an installed system (USERS_FIRSTRUN, lib/users.h): there
 * is no account to log in to yet, so it asks for one: language, keyboard,
 * name and password (docs/install.md, "The first start").
 *
 * It types with the keyboard layout of the user picked (~/.config/input):
 * the one their password was chosen with.
 *
 * Native, not POSIX: it needs RAT_SPAWN_AS and reads files directly, so it
 * cannot use newlib. Root, because only root may read /etc/shadow (through
 * auth_check) and spawn a program as another user.
 */

#include <rat/abi.h>
#include <rat/input.h>
#include <rat/window.h>
#include <rat/greeter.h>

#include "rat.h"
#include "libintl.h"
#include "fs.h"
#include "gfx.h"
#include "utf8.h"
#include "auth.h"
#include "users.h"
#include "inputcfg.h"
#include "keymap.h"
#include "userdir.h"                    /* the user's language */
#include "displaycfg.h"                 /* the login screen's mode: /etc/display */
#include "tz.h"                         /* the lock screen's clock */
#include "hostname.h"

#define FILE_MAX   4096
#define MAX_USERS  16
#define PW_MAX     128
#define IMAGE_MAX  (1024 * 1024)        /* biggest session program we load */

struct user {
    char name[32];
    char home[128];
    char shell[48];
    uint32_t uid, gid;
};

#define _(s) gettext(s)

static struct gfx_window win;
static struct user users[MAX_USERS];
static int nusers;
static int sel = -1;                    /* chosen user, or -1 */
static char password[PW_MAX];
static char status[96];
static char hint[96];                   /* under it: the disc user's password */

static char passwd_buf[FILE_MAX + 1];
static char session_buf[FILE_MAX + 1];
static char conf_buf[FILE_MAX + 1];
static uint8_t image[IMAGE_MAX];

/* The keys follow u's layout (the display server goes back to US when a
   session ends); NULL: the defaults. */
static void follow_keyboard(const struct user *u)
{
    struct input_settings in;
    char path[300];
    input_settings_defaults(&in);
    if (u) {
        rat_snprintf(path, sizeof path, "%s/.config/input", u->home);
        input_settings_load(path, &in);
    }
    if (input_settings_push(&in) < 0) {         /* no such layout: the usual one */
        input_settings_defaults(&in);
        input_settings_push(&in);
    }
}

/* The programs we started for the current session, so we can stop the rest
   when its leader (the desktop) exits -- a logout. */
#define SESS_MAX 16
static uint64_t sess_pids[SESS_MAX];
static int sess_n;
static int sess_leader;                 /* index of the desktop, or -1 */
static struct user cur_user;            /* who the running session belongs to */
static int done;                        /* set in the login UI on success */

/* ------------------------------------------------------------------------ */
/* Reading users                                                            */
/* ------------------------------------------------------------------------ */

static int64_t read_file(const char *path, char *buf, size_t max)
{
    struct fs_stat st;
    int64_t h = fs_open(path, FS_READ_ACCESS, 0, &st);
    if (h < 0)
        return h;
    int64_t n = (uint64_t)st.size < max ? fs_read((uint32_t)h, 0, buf, st.size) : RAT_ENOSPC;
    fs_close((uint32_t)h);
    if (n >= 0)
        buf[n] = '\0';
    return n;
}

/* Copy field `index` (':'-separated) of a line into out; 0 if it is absent. */
static int field(const char *line, int index, char *out, size_t size)
{
    for (; index > 0; index--) {
        while (*line && *line != ':' && *line != '\n')
            line++;
        if (*line != ':')
            return 0;
        line++;
    }
    size_t n = 0;
    while (line[n] && line[n] != ':' && line[n] != '\n' && n + 1 < size) {
        out[n] = line[n];
        n++;
    }
    out[n] = '\0';
    return 1;
}

static uint32_t to_u32(const char *s, int *ok)
{
    uint32_t v = 0;
    *ok = *s != '\0';
    for (; *s; s++) {
        if (*s < '0' || *s > '9')
            *ok = 0;
        else
            v = v * 10 + (uint32_t)(*s - '0');
    }
    return v;
}

/* Load the real users (uid >= 1000) from /etc/passwd. */
static void load_users(void)
{
    nusers = 0;
    if (read_file("/etc/passwd", passwd_buf, sizeof passwd_buf) < 0)
        return;
    for (const char *l = passwd_buf; l && *l; ) {
        char uid[16], gid[16];
        struct user u = {0};
        int ok_u, ok_g;
        if (field(l, 0, u.name, sizeof u.name) && u.name[0] &&
            field(l, 2, uid, sizeof uid) && field(l, 3, gid, sizeof gid) &&
            field(l, 5, u.home, sizeof u.home)) {
            field(l, 6, u.shell, sizeof u.shell);       /* may be empty */
            u.uid = to_u32(uid, &ok_u);
            u.gid = to_u32(gid, &ok_g);
            /* Real users only, and only ones that can actually log in: a locked
               account (root, guest) would just reject every password. */
            if (ok_u && ok_g && u.uid >= 1000 && nusers < MAX_USERS &&
                auth_has_password(u.name))
                users[nusers++] = u;
        }
        while (*l && *l != '\n')
            l++;
        if (*l == '\n')
            l++;
    }
}

/* ------------------------------------------------------------------------ */
/* Layout and drawing                                                       */
/* ------------------------------------------------------------------------ */

static void follow_language(const struct user *u);

/* What helps u in, if their password is still the disc's: else "". */
static void disc_hint(const struct user *u, char *out, size_t size)
{
    out[0] = '\0';
    if (u && users_disc_password(u->name))
        rat_snprintf(out, size, _("On the installer disc the password is \"%s\"."), u->name);
}

#define TITLE_SCALE 4
#define ROW_H   38
#define ROW_W   300
#define FIELD_H 30
#define FIELD_W 300
#define BTN_W   160
#define BTN_H   38
#define GAP     14

/* Where the block of controls begins, so it sits a little below centre. */
static int block_top(void)
{
    int rows = nusers * (ROW_H + 6);
    int h = rows + GAP + FIELD_H + GAP + BTN_H;
    int top = win.height / 2 - h / 2 + 40;
    return top;
}

static int row_y(int i)    { return block_top() + i * (ROW_H + 6); }
static int field_y(void)   { return row_y(nusers - 1) + ROW_H + 6 + GAP; }
static int button_y(void)  { return field_y() + FIELD_H + GAP; }
static int left(int w)     { return win.width / 2 - w / 2; }

/* The width of s at scale (the built-in font; a UTF-8 letter is one cell). */
static int tw(const char *s, int scale) { return gfx_text_width(&win, s, scale); }

static void ctext(int y, const char *s, uint32_t color, int scale)
{
    gfx_text(&win, win.width / 2 - tw(s, scale) / 2, y, s, color, scale);
}

static void draw(void)
{
    gfx_fill(&win, 0, 0, win.width, win.height, 0x12161E);        /* backdrop */

    int title_y = block_top() - 110;
    if (title_y < 40)
        title_y = 40;
    ctext(title_y, "LeptOS", 0xF2F5F8, TITLE_SCALE);
    ctext(title_y + 8 + 8 * TITLE_SCALE, _("Sign in"), 0x8FA0B4, 2);

    for (int i = 0; i < nusers; i++) {
        int y = row_y(i), x = left(ROW_W);
        int on = i == sel;
        gfx_fill(&win, x, y, ROW_W, ROW_H, on ? 0x2A6FB0 : 0x1E2630);
        gfx_fill(&win, x, y, 3, ROW_H, on ? 0x5AA0E0 : 0x1E2630);
        gfx_text(&win, x + 16, y + (ROW_H - 16) / 2, users[i].name,
                 on ? 0xFFFFFF : 0xC6D0DA, 2);
    }

    /* Password field, text shown as dots. */
    int fy = field_y(), fx = left(FIELD_W);
    int ready = sel >= 0;
    gfx_fill(&win, fx, fy, FIELD_W, FIELD_H, ready ? 0xFFFFFF : 0x2A313B);
    gfx_fill(&win, fx, fy, FIELD_W, 2, ready ? 0x3A74C0 : 0x3A424C);
    char dots[PW_MAX];
    int n = (int)utf8_count(password, strlen(password)); /* a star a character */
    if (n > PW_MAX - 1)
        n = PW_MAX - 1;
    for (int i = 0; i < n; i++)
        dots[i] = '*';
    dots[n] = '\0';
    gfx_text(&win, fx + 8, fy + (FIELD_H - 16) / 2, dots, 0x101418, 2);
    if (ready) {
        int cx = fx + 8 + n * 8;
        gfx_fill(&win, cx, fy + 6, 1, FIELD_H - 12, 0x3A74C0);
    } else {
        gfx_text(&win, fx + 8, fy + (FIELD_H - 16) / 2, _("Pick a user"), 0x6A7686, 2);
    }

    /* Log in button. */
    int by = button_y(), bx = left(BTN_W);
    gfx_fill(&win, bx, by, BTN_W, BTN_H, ready ? 0x3A74C0 : 0x2A313B);
    gfx_text(&win, bx + BTN_W / 2 - tw(_("Log in"), 2) / 2, by + (BTN_H - 16) / 2,
             _("Log in"), ready ? 0xFFFFFF : 0x6A7686, 2);

    if (status[0])
        ctext(by + BTN_H + GAP, status, 0xE08A7E, 2);
    if (hint[0])
        ctext(by + BTN_H + GAP + 24, hint, 0x8FA0B4, 2);

    gfx_show(&win);
}

/* The user at index i of the list is picked (-1: nobody). */
static void pick(int i)
{
    const struct user *u = i >= 0 ? &users[i] : NULL;
    sel = i;
    follow_language(u);
    follow_keyboard(u);
    memset(password, 0, sizeof password);
    disc_hint(u, hint, sizeof hint);
}

/* ------------------------------------------------------------------------ */
/* Starting the session                                                     */
/* ------------------------------------------------------------------------ */

/* Load `path` and start it as uid/gid, with `args_after` (argc_after strings,
   each ending in a NUL) after argv[0] and then the session environment. Returns the pid, or a negative error. */
static int64_t spawn_as(const char *path, uint32_t uid, uint32_t gid,
                        const char *args_after, size_t after_bytes, int argc_after,
                        const char *env, size_t env_bytes, int env_count)
{
    struct fs_stat st;
    int64_t h = fs_open(path, FS_READ_ACCESS, 0, &st);
    if (h < 0)
        return h;
    if (st.type != FS_TYPE_FILE || !(st.mode & 0111) || (uint64_t)st.size > IMAGE_MAX) {
        fs_close((uint32_t)h);
        return RAT_EACCES;
    }
    uint64_t done = 0;
    int64_t err = 0;
    while (done < st.size) {
        int64_t got = fs_read((uint32_t)h, done, image + done, st.size - done);
        if (got <= 0) { err = got < 0 ? got : RAT_EIO; break; }
        done += (uint64_t)got;
    }
    fs_close((uint32_t)h);
    if (err)
        return err;

    const char *base = path;
    for (const char *p = path; *p; p++)
        if (*p == '/')
            base = p + 1;
    char name[16];
    rat_snprintf(name, sizeof name, "%s", base);

    char args[1536];
    size_t alen = strlen(path) + 1;         /* argv[0] */
    if (alen + after_bytes + env_bytes > sizeof args)
        return RAT_ENOSPC;
    memcpy(args, path, alen);
    memcpy(args + alen, args_after, after_bytes);
    alen += after_bytes;
    memcpy(args + alen, env, env_bytes);    /* then the environment */

    struct rat_spawn s = {
        .image = (uint64_t)image, .image_size = done, .name = (uint64_t)name,
        .args = (uint64_t)args, .args_size = alen + env_bytes,
        .argc = (uint64_t)(1 + argc_after), .envc = (uint64_t)env_count,
        .flags = RAT_SPAWN_AS, .uid = uid, .gid = gid,
    };
    return sys_spawn_full(&s);
}

/* ------------------------------------------------------------------------ */
/* The session environment and its directories                              */
/* ------------------------------------------------------------------------ */

static char env_block[1024];            /* NAME=value strings, back to back */
static size_t env_bytes;
static int env_count;

/* Build the login environment for `u` into env_block. */
/* Speak u's language (the one they chose in Appearance), and count the
   clock's hours their way (Date and Time), or with NULL the defaults, until
   the next call. */
static void follow_language(const struct user *u)
{
    char appdata[300], lang[LANG_CODE_MAX], hours[8] = "";
    if (u) {
        rat_snprintf(appdata, sizeof appdata, "%s/.config", u->home);
        user_lang(appdata, NULL, lang, sizeof lang);
        user_locale_get(appdata, "HOURS", hours, sizeof hours);
        intl_set_language(lang);
    } else {
        intl_set_language(LANG_DEFAULT);
    }
    intl_set_hours(strcmp(hours, "12") == 0 ? 12 : strcmp(hours, "24") == 0 ? 24 : 0);
}

static void build_env(const struct user *u)
{
    char *p = env_block;
    env_bytes = 0;
    env_count = 0;
    #define PUT(...) do { \
        int n = rat_snprintf(p, sizeof env_block - env_bytes, __VA_ARGS__); \
        if (n > 0 && (size_t)n < sizeof env_block - env_bytes) { \
            p += n + 1; env_bytes += (size_t)n + 1; env_count++; \
        } \
    } while (0)
    PUT("HOME=%s", u->home);
    PUT("USERPROFILE=%s", u->home);
    PUT("USER=%s", u->name);
    PUT("LOGNAME=%s", u->name);
    PUT("SHELL=%s", u->shell[0] ? u->shell : "/bin/sh");
    PUT("PATH=/bin:/usr/local/bin");
    PUT("LOCALAPPDATA=%s/.config", u->home);
    PUT("USERTEMP=%s/.tmp", u->home);
    PUT("TMPDIR=%s/.tmp", u->home);
    PUT("TEMP=%s/.tmp", u->home);
    PUT("TMP=%s/.tmp", u->home);
    PUT("GLOBALTMP=/tmp");
    PUT("GLOBALTEMP=/tmp");
    char host[HOSTNAME_LEN + 1];
    hostname_read(host);
    PUT("HOSTNAME=%s", host);
    /* The language the user chose in Appearance (userdir.h), else C. */
    char appdata[300], lang[LANG_CODE_MAX];
    rat_snprintf(appdata, sizeof appdata, "%s/.config", u->home);
    if (user_lang(appdata, NULL, lang, sizeof lang))
        PUT("LANG=%s.UTF-8", lang);
    else
        PUT("LANG=C");
    /* The system's time zone (/etc/timezone) as its POSIX rule, which is
       what the C library takes: "CET-1CEST,M3.5.0,M10.5.0/3". */
    char zone[TZ_NAME_MAX], rule[TZ_RULE_MAX], libc_rule[TZ_RULE_MAX];
    tz_system(zone, sizeof zone, rule, sizeof rule);
    tz_libc_rule(rule, libc_rule, sizeof libc_rule);
    PUT("TZ=%s", libc_rule);
    #undef PUT
}

/* Empty a directory (its files, and any sub-directories) without removing it.
   Re-opens on each pass so a deleted entry never confuses the listing. A
   link in its place is left alone. */
static void clear_dir(const char *path)
{
    for (;;) {
        struct fs_stat st;
        if (fs_lstat(path, &st) < 0 || st.type != FS_TYPE_DIR)
            return;
        int64_t h = fs_open(path, FS_READ_ACCESS, 0, &st);
        if (h < 0)
            return;
        char name[FS_NAME_MAX];
        int64_t r = fs_list((uint32_t)h, 0, name, &st);
        fs_close((uint32_t)h);
        if (r < 0)
            return;                         /* empty */
        char child[256];
        rat_snprintf(child, sizeof child, "%s/%s", path, name);
        if (st.type == FS_TYPE_DIR)
            clear_dir(child);
        if (fs_delete(child) < 0)
            return;                         /* cannot remove it: do not loop */
    }
}

/* Make sure the user's home, app-data (~/.config) and temp (~/.tmp) exist and
   belong to them. ~/.tmp is protected (0700) and emptied for a fresh session.
   What is in the home is the user's to arrange -- .config may be a link to
   /etc -- so all of it is done with the user's rights, never with root's. */
static void prepare_user_dirs(const struct user *u)
{
    char path[160];

    if (fs_mkdir(u->home, 0755) == 0)       /* first login: provision the home */
        fs_chown(u->home, u->uid, u->gid);

    if (sys_setids(RAT_SET_EGID, u->gid) < 0 || sys_setids(RAT_SET_EUID, u->uid) < 0) {
        sys_setids(RAT_SET_EGID, 0);
        return;
    }
    rat_snprintf(path, sizeof path, "%s/.config", u->home);
    fs_mkdir(path, 0755);                   /* LOCALAPPDATA */

    rat_snprintf(path, sizeof path, "%s/.tmp", u->home);
    if (fs_mkdir(path, 0700) < 0) {         /* USERTEMP: already there -> clear */
        clear_dir(path);
        fs_chmod(path, 0700);
    }
    sys_setids(RAT_SET_EUID, RAT_ROOT_UID);
    sys_setids(RAT_SET_EGID, 0);
}

/* Start the chosen user's session. Returns 0, or a negative error if nothing
   could be started at all. */
static int start_session(const struct user *u)
{
    char path[160];
    rat_snprintf(path, sizeof path, "%s/.session", u->home);
    if (read_file(path, session_buf, sizeof session_buf) < 0 &&
        read_file("/etc/session", session_buf, sizeof session_buf) < 0)
        return RAT_ENOENT;

    prepare_user_dirs(u);
    gfx_login_user(u->uid);             /* only they may open the desktop */
    build_env(u);
    cur_user = *u;                      /* remembered for the lock screen */

    sess_n = 0;
    sess_leader = -1;
    char *line = session_buf;
    while (line && *line) {
        char *end = line;
        while (*end && *end != '\n')
            end++;
        char *next = *end ? end + 1 : NULL;
        *end = '\0';

        while (*line == ' ' || *line == '\t')
            line++;
        if (*line == '/') {                 /* a program path, not a comment */
            int64_t pid;
            if (!strcmp(line, "/bin/clipd")) {
                /* The clipboard's name is a system one: clipd takes it as
                   root and then becomes the user we name (clipd.c). */
                char ids[32];
                int n = rat_snprintf(ids, sizeof ids, "%u", u->uid) + 1;
                n += rat_snprintf(ids + n, sizeof ids - (size_t)n, "%u", u->gid) + 1;
                pid = spawn_as(line, 0, 0, ids, (size_t)n, 2, env_block, env_bytes, env_count);
            } else {
                pid = spawn_as(line, u->uid, u->gid, "", 0, 0, env_block, env_bytes, env_count);
            }
            if (pid >= 0) {
                /* We learn of its end by watching, never by waiting: detach
                   it, or every session program that ends by itself would
                   keep one of our 16 child slots, login after login. */
                sys_watch((uint64_t)pid);
                sys_detach((uint64_t)pid);
                if (sess_n < SESS_MAX) {
                    const char *base = line;
                    for (const char *p = line; *p; p++)
                        if (*p == '/')
                            base = p + 1;
                    if (!strcmp(base, "desktop"))
                        sess_leader = sess_n;
                    sess_pids[sess_n++] = (uint64_t)pid;
                }
            } else {
                rat_printf("greeter: could not start %s (%ld)\n", line, (long)pid);
            }
        }
        line = next;
    }
    if (sess_leader < 0 && sess_n > 0)
        sess_leader = 0;                    /* no desktop named: the first wins */
    return sess_n ? 0 : RAT_ENOENT;
}

static int open_screen(void);           /* defined below, in Events */
static int in_rect(int x, int y, int rx, int ry, int rw, int rh);

/* ------------------------------------------------------------------------ */
/* Lock screen                                                              */
/* ------------------------------------------------------------------------ */

#define LK_FIELD_W 300
#define LK_FIELD_H  30
static int lk_btn_w(void);
#define LK_BTN_W   lk_btn_w()           /* 150, or wider for a longer word */
#define LK_BTN_H    38

static char lk_pw[PW_MAX];
static char lk_status[96];
static char lk_hint[96];

static int lk_field_y(void)  { return win.height / 2 - 6; }
static int lk_btn_y(void)    { return lk_field_y() + LK_FIELD_H + 20; }
static int lk_btn_w(void)
{
    int w = 150, a = tw(_("Unlock"), 2) + 24, b = tw(_("Switch user"), 2) + 24;
    if (a > w) w = a;
    if (b > w) w = b;
    return w;
}
static int lk_unlock_x(void) { return win.width / 2 - LK_BTN_W - 8; }
static int lk_switch_x(void) { return win.width / 2 + 8; }

/* The local time now (lib/tzclock.c): 0, or -1 if there is no clock. The
   language is the locked user's (intl_set_language at the lock). */
static int now_time(struct intl_time *it)
{
    return tz_clock_now(it, 0);
}

#define CLOCK_SCALE 6

static void draw_lock(void)
{
    gfx_fill(&win, 0, 0, win.width, win.height, 0x12161E);
    /* A big clock and the date in the user's language (lib/intlfmt.c), where
       the login screen has its title. */
    struct intl_time it;
    if (now_time(&it) == 0) {
        char t[32], d[96];
        intl_strftime(t, sizeof t, "%R", &it);
        intl_strftime(d, sizeof d, "%L", &it);
        ctext(win.height / 2 - 150 - 8 * CLOCK_SCALE, t, 0xF2F5F8, CLOCK_SCALE);
        ctext(win.height / 2 - 140, d, 0x8FA0B4, 2);
    } else {
        ctext(win.height / 2 - 150, "LeptOS", 0xF2F5F8, TITLE_SCALE);
    }
    ctext(win.height / 2 - 100, _("Screen locked"), 0xC6D0DA, 2);
    ctext(win.height / 2 - 58, cur_user.name, 0xC6D0DA, 2);

    int fx = left(LK_FIELD_W), fy = lk_field_y();
    gfx_fill(&win, fx, fy, LK_FIELD_W, LK_FIELD_H, 0xFFFFFF);
    gfx_fill(&win, fx, fy, LK_FIELD_W, 2, 0x3A74C0);
    char dots[PW_MAX];
    int n = (int)utf8_count(lk_pw, strlen(lk_pw));      /* a star a character */
    if (n > PW_MAX - 1)
        n = PW_MAX - 1;
    for (int i = 0; i < n; i++)
        dots[i] = '*';
    dots[n] = '\0';
    gfx_text(&win, fx + 8, fy + (LK_FIELD_H - 16) / 2, dots, 0x101418, 2);
    gfx_fill(&win, fx + 8 + n * 8, fy + 6, 1, LK_FIELD_H - 12, 0x3A74C0);

    int by = lk_btn_y();
    gfx_fill(&win, lk_unlock_x(), by, LK_BTN_W, LK_BTN_H, 0x3A74C0);
    gfx_text(&win, lk_unlock_x() + LK_BTN_W / 2 - tw(_("Unlock"), 2) / 2,
             by + (LK_BTN_H - 16) / 2, _("Unlock"), 0xFFFFFF, 2);
    gfx_fill(&win, lk_switch_x(), by, LK_BTN_W, LK_BTN_H, 0x2A313B);
    gfx_text(&win, lk_switch_x() + LK_BTN_W / 2 - tw(_("Switch user"), 2) / 2,
             by + (LK_BTN_H - 16) / 2, _("Switch user"), 0xC6D0DA, 2);

    if (lk_status[0])
        ctext(by + LK_BTN_H + 16, lk_status, 0xE08A7E, 2);
    if (lk_hint[0])
        ctext(by + LK_BTN_H + 40, lk_hint, 0x8FA0B4, 2);
    gfx_show(&win);
}

/* A program of the session has ended: 1 if it was the leader (the desktop). */
static int session_program_ended(const struct rat_message *msg)
{
    uint64_t pid;
    memcpy(&pid, msg->data, sizeof pid);
    int leader_gone = 0;
    for (int i = 0; i < sess_n; i++)
        if (sess_pids[i] == pid) {
            if (i == sess_leader)
                leader_gone = 1;
            sess_pids[i] = 0;               /* reaped; do not kill it again */
        }
    return leader_gone;
}

/* Does the key write its character? Not with Ctrl and the like: in a password
   nobody would see what Ctrl+A left there. */
static int types(const struct input_key *k)
{
    return utf8_printable(k->ch) && !(k->modifiers & (INPUT_MOD_CTRL | INPUT_MOD_ALT | INPUT_MOD_SUPER));
}

static void lk_try(int *done_lock, int *result)
{
    if (auth_check(cur_user.name, lk_pw)) {
        *result = 0;                        /* unlocked */
        *done_lock = 1;
    } else {
        rat_snprintf(lk_status, sizeof lk_status, "%s", _("Wrong password"));
        memset(lk_pw, 0, sizeof lk_pw);
    }
}

/* Cover the running session with a locked screen until the session user types
   their password (returns 0 = unlocked) or picks "Switch user" (returns 1;
   also when the desktop ended meanwhile: there is nothing to go back to).
   Grabs all input, so nothing reaches the session underneath. */
static int lock_screen(void)
{
    follow_language(&cur_user);         /* the session user's words */
    if (open_screen() < 0)
        return 0;                           /* cannot draw it: leave the session */
    gfx_grab(&win, 1);
    memset(lk_pw, 0, sizeof lk_pw);
    lk_status[0] = '\0';
    disc_hint(&cur_user, lk_hint, sizeof lk_hint);
    draw_lock();

    int result = 0, done_lock = 0;
    while (!done_lock) {
        struct gfx_event ev;
        /* Wake at the next minute, for the clock. */
        struct intl_time it;
        uint64_t wait_ms = now_time(&it) == 0 ? (uint64_t)(60 - it.second) * 1000 + 50 : 60000;
        gfx_wait_timeout(&win, &ev, wait_ms);
        if (ev.type == GFX_EVENT_MESSAGE) {
            if (ev.from == RAT_KERNEL_PID && ev.message.type == RAT_MSG_EXITED &&
                session_program_ended(&ev.message)) {
                result = 1;
                done_lock = 1;
            }
        } else if (ev.type == GFX_EVENT_TIMEOUT) {
            draw_lock();
        } else if (ev.type == WIN_EVENT_KEY && ev.key.pressed) {
            int len = (int)strlen(lk_pw);
            if (ev.key.scancode == 0x0E) {              /* Backspace */
                utf8_pop(lk_pw, &len);
            } else if (ev.key.scancode == 0x1C) {       /* Enter */
                lk_try(&done_lock, &result);
            } else if (ev.key.scancode == 0x01) {       /* Esc: clear */
                memset(lk_pw, 0, sizeof lk_pw);
                lk_status[0] = '\0';
            } else if (types(&ev.key)) {
                utf8_append(lk_pw, PW_MAX, &len, ev.key.ch);
            }
            draw_lock();
        } else if (ev.type == WIN_EVENT_RESIZE) {   /* a new screen mode */
            draw_lock();
        } else if (ev.type == WIN_EVENT_MOUSE && ev.kind == WIN_MOUSE_PRESS &&
                   (ev.buttons & INPUT_BUTTON_LEFT)) {
            int by = lk_btn_y();
            if (in_rect(ev.x, ev.y, lk_unlock_x(), by, LK_BTN_W, LK_BTN_H)) {
                lk_try(&done_lock, &result);
                draw_lock();
            } else if (in_rect(ev.x, ev.y, lk_switch_x(), by, LK_BTN_W, LK_BTN_H)) {
                result = 1;                 /* switch user */
                done_lock = 1;
            }
        }
    }
    memset(lk_pw, 0, sizeof lk_pw);
    gfx_grab(&win, 0);
    gfx_close(&win);
    return result;
}

/* Kill whatever session programs are still running. */
static void teardown_session(void)
{
    for (int i = 0; i < sess_n; i++)
        if (sess_pids[i])
            sys_kill(sess_pids[i]);
}

/* Run the session until it ends. The leader (the desktop) exiting is a logout:
   stop the rest and return. A LOCK message from the session puts up the lock
   screen; its "Switch user" also ends the session. Other programs ending on
   their own (a window closed) do not log out. */
static void wait_for_logout(void)
{
    for (;;) {
        struct rat_message msg;
        if (sys_receive(&msg) < 0)
            continue;

        if (msg.sender == RAT_KERNEL_PID && msg.type == RAT_MSG_EXITED) {
            if (session_program_ended(&msg)) {
                teardown_session();
                return;
            }
        } else if (msg.type == GREETER_MSG_LOCK) {
            int from_session = 0;           /* only our own session may lock us */
            for (int i = 0; i < sess_n; i++)
                if (sess_pids[i] == msg.sender)
                    from_session = 1;
            if (from_session && lock_screen() == 1) {   /* chose Switch user */
                teardown_session();
                return;
            }
        }
    }
}

/* ------------------------------------------------------------------------ */
/* Autologin                                                                */
/* ------------------------------------------------------------------------ */

/* Does `s` begin with `key`? */
static int starts_with(const char *s, const char *key)
{
    while (*key)
        if (*s++ != *key++)
            return 0;
    return 1;
}

/* The value of `key` from a key=value line in conf_buf, into out; 1 if found. */
static int conf_value(const char *key, char *out, size_t size)
{
    for (const char *l = conf_buf; l && *l; ) {
        while (*l == ' ' || *l == '\t')
            l++;
        if (*l != '#' && starts_with(l, key)) {
            const char *p = l + strlen(key);
            while (*p == ' ' || *p == '\t')
                p++;
            if (*p == '=') {
                p++;
                while (*p == ' ' || *p == '\t')
                    p++;
                size_t n = 0;
                while (p[n] && p[n] != '\n' && p[n] != ' ' && p[n] != '\t' &&
                       p[n] != '#' && n + 1 < size) {
                    out[n] = p[n];
                    n++;
                }
                out[n] = '\0';
                return 1;
            }
        }
        while (*l && *l != '\n')
            l++;
        if (*l == '\n')
            l++;
    }
    return 0;
}

/* The autologin user's index, or -1. Honoured only when root alone can write
   /etc/login.conf: otherwise another user could log in as anyone without a
   password. An unknown or disabled user means -1 (fall back to the prompt). */
static int autologin_index(void)
{
    struct fs_stat st;
    if (fs_stat("/etc/login.conf", &st) < 0)
        return -1;
    if (st.uid != RAT_ROOT_UID || (st.mode & 022)) {
        rat_printf("greeter: ignoring /etc/login.conf (not root-only writable)\n");
        return -1;
    }
    if (read_file("/etc/login.conf", conf_buf, sizeof conf_buf) < 0)
        return -1;
    char name[32];
    if (!conf_value("autologin", name, sizeof name) || !name[0])
        return -1;
    for (int i = 0; i < nusers; i++)
        if (!strcmp(users[i].name, name))
            return i;
    rat_printf("greeter: autologin user '%s' is unknown\n", name);
    return -1;
}

/* ------------------------------------------------------------------------ */
/* Events                                                                   */
/* ------------------------------------------------------------------------ */

static int in_rect(int x, int y, int rx, int ry, int rw, int rh)
{
    return x >= rx && x < rx + rw && y >= ry && y < ry + rh;
}

/* Open the login screen: a borderless window filling everything below the
   strip. Plain (not desktop) so it stacks on top of any boot window, such as
   the kernel journal, and does not claim the session for root. */
static int open_screen(void)
{
    struct display_settings ds;         /* the login screen's mode, if set */
    if (display_settings_load("/etc/display", &ds) == 0 && display_settings_apply(&ds) < 0)
        rat_printf("greeter: the display cannot show %dx%d (/etc/display)\n", ds.width, ds.height);
    int sw, sh;
    int r = gfx_screen_size(&sw, &sh);
    if (r < 0)
        return r;
    return gfx_open_plain(&win, 0, 0, sw, sh, "greeter");
}

/* Try to authenticate the chosen user with the typed password. On success,
   flags the login UI to return; on failure, shows a message. */
static void attempt(void)
{
    if (sel < 0)
        return;
    if (!auth_check(users[sel].name, password)) {
        rat_snprintf(status, sizeof status, "%s", _("Wrong password"));
        memset(password, 0, sizeof password);
        draw();
        return;
    }
    memset(password, 0, sizeof password);
    done = 1;                           /* run_login_ui returns users[sel] */
}

static void key(struct input_key *k)
{
    if (sel < 0)
        return;
    int len = (int)strlen(password);
    if (k->scancode == 0x0E) {                      /* Backspace */
        utf8_pop(password, &len);
    } else if (k->scancode == 0x1C) {               /* Enter */
        attempt();
        return;
    } else if (k->scancode == 0x0F) {               /* Tab: next user */
        pick((sel + 1) % nusers);
        status[0] = '\0';
    } else if (types(k)) {
        utf8_append(password, PW_MAX, &len, k->ch);
    }
    draw();
}

static void click(int x, int y)
{
    for (int i = 0; i < nusers; i++)
        if (in_rect(x, y, left(ROW_W), row_y(i), ROW_W, ROW_H)) {
            pick(i);
            status[0] = '\0';
            draw();
            return;
        }
    if (in_rect(x, y, left(BTN_W), button_y(), BTN_W, BTN_H)) {
        attempt();
        return;
    }
}

static int boot_word(const char *word);

/* The login screen's window. A password is typed here: nothing a user left
   running may cover it or take the keys, nor pass for a desktop. (Not when
   the boot tests run: they open windows of their own over it.) */
static int open_login(void)
{
    gfx_login_user(WIN_NO_SESSION);
    int r = open_screen();
    if (r >= 0 && !boot_word("tests"))
        gfx_grab(&win, 1);
    return r;
}

/* Show the login screen and run it until a user authenticates; return that
   user's index. The window is closed before returning. */
static int run_login_ui(const char *message)
{
    load_users();                       /* one may have been added since */
    int last = nusers ? 0 : -1;         /* who was here last, else the first */
    for (int i = 0; i < nusers; i++)
        if (!strcmp(users[i].name, cur_user.name))
            last = i;
    pick(last);
    rat_snprintf(status, sizeof status, "%s", message ? message : "");
    done = 0;
    if (open_login() < 0)
        return -1;
    draw();

    while (!done) {
        struct gfx_event ev;
        gfx_wait(&win, &ev);
        if (ev.type == WIN_EVENT_KEY && ev.key.pressed)
            key(&ev.key);
        else if (ev.type == WIN_EVENT_RESIZE)       /* a new screen mode */
            draw();
        else if (ev.type == WIN_EVENT_MOUSE && ev.kind == WIN_MOUSE_PRESS &&
                 (ev.buttons & INPUT_BUTTON_LEFT))
            click(ev.x, ev.y);
    }
    gfx_close(&win);
    return sel;
}

/* ------------------------------------------------------------------------ */
/* The first start: an account                                              */
/* ------------------------------------------------------------------------ */

enum { F_LANG, F_KEYS, F_FULL, F_NAME, F_PW, F_AGAIN, F_COUNT };
#define F_W      360                    /* a field; its label is left of it */
#define F_LABEL  220
#define F_STEP   (FIELD_H + 12)
#define LANGS_MAX 16

static char f_text[F_COUNT][PW_MAX];
static int f_at;                        /* the field being filled in */
static int f_name_typed;                /* the user name is theirs, not made from the full one */
static struct { char code[LANG_CODE_MAX], name[LANG_NAME_MAX]; } langs[LANGS_MAX];
static int nlangs, f_lang, f_keys;

static void add_lang(const char *code, const char *name, void *arg)
{
    (void)arg;
    if (nlangs == LANGS_MAX)
        return;
    int i = nlangs++;                   /* in the order of their codes */
    for (; i > 0 && strcmp(langs[i - 1].code, code) > 0; i--)
        langs[i] = langs[i - 1];
    rat_snprintf(langs[i].code, sizeof langs[i].code, "%s", code);
    rat_snprintf(langs[i].name, sizeof langs[i].name, "%s", name);
}

static int f_x(void)    { return (win.width - F_LABEL - F_W) / 2 + F_LABEL; }
static int f_y(int i)   { return win.height / 2 - (F_COUNT * F_STEP) / 2 + i * F_STEP; }
static int f_btn_y(void) { return f_y(F_COUNT) + 8; }
static int f_btn_w(void)
{
    int w = tw(_("Create the account"), 2) + 32;
    return w < BTN_W ? BTN_W : w;
}

static void draw_first(void)
{
    const char *label[F_COUNT] = { _("Language"), _("Keyboard"), _("Your name"), _("User name"),
                                   _("Password"), _("Password again") };
    gfx_fill(&win, 0, 0, win.width, win.height, 0x12161E);
    int top = f_y(0) - 130;
    ctext(top < 10 ? 10 : top, _("Welcome to LeptOS"), 0xF2F5F8, 3);
    ctext(f_y(0) - 80, _("Make your account. It may change the system's settings."), 0x8FA0B4, 2);
    ctext(f_y(0) - 56, _("Tab: the next field. Click the language or the keyboard to change it."),
          0x8FA0B4, 2);
    for (int i = 0; i < F_COUNT; i++) {
        int x = f_x(), y = f_y(i), ty = y + (FIELD_H - 16) / 2, on = i == f_at;
        gfx_text(&win, x - 14 - tw(label[i], 2), ty, label[i], on ? 0xFFFFFF : 0xC6D0DA, 2);
        if (i <= F_KEYS) {              /* a choice: a click takes the next one */
            gfx_fill(&win, x, y, F_W, FIELD_H, on ? 0x2A6FB0 : 0x1E2630);
            gfx_text(&win, x + 8, ty, i == F_LANG ? (nlangs ? langs[f_lang].name : "English")
                                                  : keymap_at(f_keys)->title, 0xFFFFFF, 2);
            gfx_text(&win, x + F_W - 20, ty, ">", 0xFFFFFF, 2);
            continue;
        }
        char shown[PW_MAX];
        rat_snprintf(shown, sizeof shown, "%s", f_text[i]);
        if (i >= F_PW) {
            size_t n = utf8_count(f_text[i], strlen(f_text[i]));
            memset(shown, '*', n);
            shown[n] = '\0';
        }
        const char *s = shown;          /* a long one: its end */
        while (tw(s, 2) > F_W - 24)
            for (s++; ((unsigned char)*s & 0xC0) == 0x80; s++)
                ;
        gfx_fill(&win, x, y, F_W, FIELD_H, on ? 0xFFFFFF : 0xC6D0DA);
        if (on)
            gfx_fill(&win, x, y, F_W, 2, 0x3A74C0);
        gfx_text(&win, x + 8, ty, s, 0x101418, 2);
        if (on)
            gfx_fill(&win, x + 8 + tw(s, 2) + 1, y + 6, 1, FIELD_H - 12, 0x3A74C0);
    }
    int w = f_btn_w(), by = f_btn_y();
    gfx_fill(&win, left(w), by, w, BTN_H, 0x3A74C0);
    ctext(by + (BTN_H - 16) / 2, _("Create the account"), 0xFFFFFF, 2);
    if (status[0])
        ctext(by + BTN_H + GAP, status, 0xE08A7E, 2);
    gfx_show(&win);
}

/* A user name out of the full one's first word: "Anna Kovacs" is anna. A
   letter that cannot be in one (an accent) is left out. */
static void name_from_full(void)
{
    char *o = f_text[F_NAME];
    size_t n = 0;
    for (const char *p = f_text[F_FULL]; *p && *p != ' ' && n < USERS_NAME_MAX - 1; p++) {
        char c = *p >= 'A' && *p <= 'Z' ? (char)(*p + 32) : *p;
        if ((c >= 'a' && c <= 'z') || (n && ((c >= '0' && c <= '9') || c == '-')))
            o[n++] = c;
    }
    o[n] = '\0';
}

static void f_choose(int field, int step)
{
    if (field == F_LANG && nlangs) {
        f_lang = (f_lang + step + nlangs) % nlangs;
        intl_set_language(langs[f_lang].code);
    } else if (field == F_KEYS) {
        f_keys = (f_keys + step + keymap_count()) % keymap_count();
        struct input_settings in;
        input_settings_defaults(&in);
        rat_snprintf(in.layout, sizeof in.layout, "%s", keymap_at(f_keys)->name);
        input_settings_push(&in);
        memset(f_text[F_PW], 0, PW_MAX);        /* other letters now */
        memset(f_text[F_AGAIN], 0, PW_MAX);
    }
}

/* Make the account. 1 if it is there. */
static int f_create(void)
{
    const char *why = NULL;
    if (!users_name_ok(f_text[F_NAME])) {
        f_at = F_NAME;
        why = _("A user name has small letters a-z, digits, - and _, and starts with a letter.");
    } else if (!users_full_ok(f_text[F_FULL])) {
        f_at = F_FULL;
        why = _("The name is too long, or has a colon in it.");
    } else if (!f_text[F_PW][0]) {
        f_at = F_PW;
        why = _("Choose a password.");
    } else if (!users_password_ok(f_text[F_PW])) {
        f_at = F_PW;
        why = _("The password is too long.");
    } else if (strcmp(f_text[F_PW], f_text[F_AGAIN]) != 0) {
        f_at = F_AGAIN;
        memset(f_text[F_AGAIN], 0, PW_MAX);
        why = _("The two passwords are not the same.");
    } else {
        int64_t r = users_first(f_text[F_NAME], f_text[F_FULL], f_text[F_PW]);
        if (r >= 0)
            return 1;
        rat_printf("greeter: the first account: %s (%ld)\n", users_error(r), r);
        f_at = F_NAME;
        why = r == RAT_EEXIST ? _("The system uses that name itself. Choose another.")
                              : _("The account could not be made.");
    }
    rat_snprintf(status, sizeof status, "%s", why);
    return 0;
}

/* The language and the keyboard chosen, into u's own settings. */
static void f_save_in(const char *home, uint32_t uid, uint32_t gid)
{
    char path[300];
    rat_snprintf(path, sizeof path, "%s/.config", home);
    if (nlangs) {
        user_lang_save(path, langs[f_lang].code);
        rat_snprintf(path, sizeof path, "%s/.config/locale", home);
        fs_chown(path, uid, gid);
    }
    struct input_settings in;
    rat_snprintf(path, sizeof path, "%s/.config/input", home);
    input_settings_load(path, &in);
    rat_snprintf(in.layout, sizeof in.layout, "%s", keymap_at(f_keys)->name);
    input_settings_save(path, &in);
    fs_chown(path, uid, gid);
}

static void f_save(const struct user *u)
{
    prepare_user_dirs(u);
    f_save_in(u->home, u->uid, u->gid);
    fs_mkdir("/etc/skel/.config", 0755);        /* the people added later start with them */
    f_save_in("/etc/skel", RAT_ROOT_UID, 0);
}

/* The first start: ask until there is an account; its index in users, or -1
   if the screen cannot be drawn. */
static int run_first(void)
{
    /* What was chosen while running from the disc is what it starts with. */
    struct user *was = NULL;
    for (int i = 0; i < nusers; i++)
        if (!strcmp(users[i].name, USERS_DISC))
            was = &users[i];
    char path[300], code[LANG_CODE_MAX] = LANG_DEFAULT;
    struct input_settings in;
    input_settings_defaults(&in);
    if (was) {
        rat_snprintf(path, sizeof path, "%s/.config", was->home);
        user_lang(path, NULL, code, sizeof code);
        rat_snprintf(path, sizeof path, "%s/.config/input", was->home);
        input_settings_load(path, &in);
    }
    nlangs = f_lang = f_keys = 0;
    lang_list(add_lang, NULL);
    for (int i = 0; i < nlangs; i++)
        if (!strcmp(langs[i].code, code))
            f_lang = i;
    for (int i = 0; i < keymap_count(); i++)
        if (!strcmp(keymap_at(i)->name, in.layout))
            f_keys = i;
    f_choose(F_LANG, 0);
    f_choose(F_KEYS, 0);
    memset(f_text, 0, sizeof f_text);
    f_at = F_FULL;
    status[0] = '\0';
    if (open_login() < 0)
        return -1;

    int made = 0;
    draw_first();
    while (!made) {
        struct gfx_event ev;
        gfx_wait(&win, &ev);
        if (ev.type == WIN_EVENT_KEY && ev.key.pressed) {
            const struct input_key *k = &ev.key;
            int back = k->modifiers & INPUT_MOD_SHIFT;
            if (k->scancode == 0x0F || (k->extended && (k->scancode == 0x50 || k->scancode == 0x48))) {
                back = k->scancode == 0x0F ? back : k->scancode == 0x48;    /* Tab, Down, Up */
                f_at = (f_at + (back ? F_COUNT - 1 : 1)) % F_COUNT;
            } else if (k->scancode == 0x1C) {           /* Enter: on, and at the end: make it */
                if (f_at == F_AGAIN)
                    made = f_create();
                else
                    f_at++;
            } else if (f_at <= F_KEYS) {
                if (k->extended && k->scancode == 0x4B)
                    f_choose(f_at, -1);
                else if (k->ch == ' ' || (k->extended && k->scancode == 0x4D))
                    f_choose(f_at, 1);
            } else {
                int len = (int)strlen(f_text[f_at]);
                int max = f_at == F_FULL ? USERS_FULL_MAX : f_at == F_NAME ? USERS_NAME_MAX
                        : USERS_PASSWORD_MAX + 1;
                if (k->scancode == 0x0E)
                    utf8_pop(f_text[f_at], &len);
                else if (types(k))
                    utf8_append(f_text[f_at], max, &len, k->ch);
                if (f_at == F_NAME)
                    f_name_typed = f_text[F_NAME][0] != '\0';
                else if (f_at == F_FULL && !f_name_typed)
                    name_from_full();
                status[0] = '\0';
            }
        } else if (ev.type == WIN_EVENT_MOUSE && ev.kind == WIN_MOUSE_PRESS &&
                   (ev.buttons & INPUT_BUTTON_LEFT)) {
            for (int i = 0; i < F_COUNT; i++)
                if (in_rect(ev.x, ev.y, f_x(), f_y(i), F_W, FIELD_H)) {
                    f_at = i;
                    f_choose(i, 1);
                }
            if (in_rect(ev.x, ev.y, left(f_btn_w()), f_btn_y(), f_btn_w(), BTN_H))
                made = f_create();
        } else if (ev.type != WIN_EVENT_RESIZE) {
            continue;
        }
        draw_first();
    }
    load_users();
    int me = -1;
    for (int i = 0; i < nusers; i++)
        if (!strcmp(users[i].name, f_text[F_NAME]))
            me = i;
    if (me >= 0)
        f_save(&users[me]);
    memset(f_text, 0, sizeof f_text);
    status[0] = '\0';
    gfx_close(&win);
    return me;
}

/* Is `word` one of the words the kernel was started with? */
static int boot_word(const char *word)
{
    static char line[512];
    int64_t h = fs_open("/proc/boot/cmdline", FS_READ_ACCESS, 0, NULL);
    int64_t n = h < 0 ? h : fs_read((uint32_t)h, 0, line, sizeof line - 32);
    size_t k = strlen(word);
    if (h >= 0)
        fs_close((uint32_t)h);
    if (n <= 0)
        return 0;
    line[n] = '\0';
    for (const char *p = line; *p; p++)
        if ((p == line || p[-1] == ' ') && !memcmp(p, word, k) && (!p[k] || p[k] == ' ' || p[k] == '\n'))
            return 1;
    return 0;
}

/* The installer disc's "System Patcher" entry: its window first, as root
   (the disc's system is all in memory, and nobody has an account on it),
   and the login screen when it is closed. */
static void run_patcher(void)
{
    if (!boot_word("patcher") || !boot_word("root=ram"))
        return;
    static const char env[] = "PATH=/bin:/sbin\0HOME=/";
    int64_t pid = spawn_as("/sbin/syspatcher", 0, 0, "", 0, 0, env, sizeof env, 2);
    if (pid < 0) {
        rat_printf("greeter: cannot start the System Patcher (%ld)\n", pid);
        return;
    }
    sys_wait((uint64_t)pid);
}

/* On a disc started on a computer with an older LeptOS, whose disk was
   left alone (fs.c): a message on u's new desktop, why their files are not
   here. */
static void tell_older_disk(const struct user *u)
{
    struct fs_statfs st;
    if (sys_lookup("disk1") < 0 || boot_word("root=ram") || fs_statfs("/", &st) < 0 || strcmp(st.device, "drive"))
        return;
    char args[400];
    int n = rat_snprintf(args, sizeof args, "info%cok%c%s", 0, 0,
                         _("The LeptOS on this computer's disk is older than this disc, and was left alone. This "
                           "one runs from memory: what you save here is lost.\n\nTo upgrade the disk's, start "
                           "\"System Patcher\" from the disc's menu."));
    int64_t pid = spawn_as("/bin/msgbox", u->uid, u->gid, args, (size_t)n + 1, 3, env_block, env_bytes, env_count);
    if (pid >= 0)
        sys_detach((uint64_t)pid);
}

int main(void)
{
    textdomain("greeter");
    load_users();
    run_patcher();
    sys_register(GREETER_NAME);         /* so the session can ask us to lock */

    int first = 1;
    const char *message = NULL;
    int told = 0;
    for (;;) {
        struct user u;
        int have = 0;

        struct fs_stat mark;
        if (first && fs_stat(USERS_FIRSTRUN, &mark) >= 0) {
            int i = run_first();
            if (i < 0) {
                sys_sleep(500);
                continue;
            }
            u = users[i];
            have = 1;
        } else if (first) {                 /* autologin applies at boot only */
            int ai = autologin_index();
            if (ai >= 0) {
                u = users[ai];
                have = 1;
            }
        }
        first = 0;

        if (!have) {
            int idx = run_login_ui(message);
            message = NULL;
            if (idx < 0) {                  /* could not open the screen: retry */
                sys_sleep(500);
                continue;
            }
            u = users[idx];
        }

        if (start_session(&u) < 0) {
            message = _("Could not start the session");
            continue;                       /* back to the login screen */
        }
        if (!told++)
            tell_older_disk(&u);
        wait_for_logout();                  /* until the user logs out */
    }
}
