/*
 * libgfx: the client side of the window protocol (see gfx.h, rat/window.h).
 *
 * A program draws into its own memory; the display server only reads it.
 * Drawing collects one "dirty" bounding rectangle, and gfx_show sends it as
 * a single damage message, however many things were drawn.
 */

#include "gfx.h"
#include "utf8.h"
#include "rat.h"
#include "fs.h"
#include <rat/font4x8.h>
#include <rat/notify.h>

int gfx_open(struct gfx_window *w, int width, int height, const char *title)
{
    return gfx_open_at(w, WINDOW_ANYWHERE, WINDOW_ANYWHERE, width, height, title);
}

static int gfx_open_styled(struct gfx_window *w, int x, int y, int width, int height,
                           const char *title, uint32_t style)
{
    memset(w, 0, sizeof(*w));
    if (width < WINDOW_MIN_SIZE || height < WINDOW_MIN_SIZE)
        return RAT_EINVAL;

    int64_t display = sys_lookup("display");
    for (int tries = 0; display < 0 && tries < 200; tries++) {
        sys_sleep(10);
        display = sys_lookup("display");
    }
    if (display < 0)
        return (int)display;

    /* The pixels: ours to write, the display server's to read. */
    struct rat_shm shm;
    int64_t r = sys_shm_create((uint64_t)width * height * 4, &shm);
    if (r < 0)
        return (int)r;
    r = sys_shm_grant(shm.id, (uint64_t)display, 1);
    if (r < 0) {
        sys_shm_unmap(shm.address);
        return (int)r;
    }

    w->display = (uint64_t)display;
    w->pixels = (uint32_t *)shm.address;
    w->shm_address = shm.address;
    w->shm_id = shm.id;
    w->width = width;
    w->height = height;
    w->dirty_x0 = w->dirty_y0 = 0;
    w->dirty_x1 = w->dirty_y1 = 0;

    struct win_create_request req = {
        .op = WIN_CREATE, .width = width, .height = height, .x = x, .y = y,
        .shm_id = shm.id, .style = style,
    };
    size_t n = strlen(title);
    if (n >= WINDOW_TITLE_MAX)
        n = WINDOW_TITLE_MAX - 1;
    memcpy(req.title, title, n);

    struct win_create_reply reply;
    r = sys_call(w->display, &req, sizeof(req), &reply, sizeof(reply));
    if (r < 0 || reply.status < 0) {
        sys_shm_unmap(shm.address);
        return r < 0 ? (int)r : (int)reply.status;
    }
    w->id = reply.window;
    w->x = reply.x;
    w->y = reply.y;
    return 0;
}

int gfx_open_at(struct gfx_window *w, int x, int y, int width, int height, const char *title)
{
    return gfx_open_styled(w, x, y, width, height, title, WIN_STYLE_NORMAL);
}

/* A window the user can maximise and restore (gfx.h). */
int gfx_open_resizable(struct gfx_window *w, int width, int height, const char *title)
{
    return gfx_open_styled(w, WINDOW_ANYWHERE, WINDOW_ANYWHERE, width, height, title,
                           WIN_STYLE_NORMAL | WIN_STYLE_RESIZABLE);
}

int gfx_open_resizable_at(struct gfx_window *w, int x, int y, int width, int height,
                          const char *title)
{
    return gfx_open_styled(w, x, y, width, height, title, WIN_STYLE_NORMAL | WIN_STYLE_RESIZABLE);
}

/* A fixed-size dialog window: a normal title bar, but only a close box (no
   minimise or maximise). For message boxes, pickers and other transient
   dialogs. Placed by the server, like gfx_open. */
int gfx_open_dialog(struct gfx_window *w, int width, int height, const char *title)
{
    return gfx_open_styled(w, WINDOW_ANYWHERE, WINDOW_ANYWHERE, width, height,
                           title, WIN_STYLE_DIALOG);
}

/* A dialog for the program that started us and waits (gfx.h). */
int gfx_open_modal(struct gfx_window *w, int width, int height, const char *title)
{
    return gfx_open_styled(w, WINDOW_ANYWHERE, WINDOW_ANYWHERE, width, height,
                           title, WIN_STYLE_DIALOG | WIN_STYLE_MODAL);
}

/* A borderless overlay (a menu, a tooltip) that stacks on top like a normal
   window. Placed at (x,y); dismiss it when it loses focus. */
int gfx_open_plain(struct gfx_window *w, int x, int y, int width, int height, const char *title)
{
    return gfx_open_styled(w, x, y, width, height, title, WIN_STYLE_PLAIN);
}

/* A notification's window (gfx.h): borderless, above all, never focused. */
int gfx_open_toast(struct gfx_window *w, int x, int y, int width, int height, const char *title)
{
    return gfx_open_styled(w, x, y, width, height, title, WIN_STYLE_TOAST);
}

/* A notification: a call to the session's notification service (notifyd,
   rat/notify.h), which shows it. Texts too long are cut (at a UTF-8
   character's start). */
static void put_text(char *dst, size_t size, const char *src)
{
    size_t n = src ? strlen(src) : 0;
    if (n >= size) {
        n = size - 1;
        while (n > 0 && ((unsigned char)src[n] & 0xC0) == 0x80)
            n--;                            /* not inside a character */
    }
    if (n) memcpy(dst, src, n);
    dst[n] = '\0';
}

int gfx_notify_full(const char *app, const char *title, const char *body, const char *icon,
                    int ms)
{
    int64_t notify = sys_lookup(NOTIFY_NAME);
    if (notify < 0)
        return (int)notify;                 /* no service in this session */
    struct notify_request req;
    memset(&req, 0, sizeof req);
    req.op = NOTIFY_SHOW;
    req.ms = ms > 0 ? (uint32_t)ms : 0;
    put_text(req.app, sizeof req.app, app);
    put_text(req.title, sizeof req.title, title);
    put_text(req.body, sizeof req.body, body);
    put_text(req.icon, sizeof req.icon, icon);
    struct notify_reply rep;
    int64_t r = sys_call((uint64_t)notify, &req, sizeof req, &rep, sizeof rep);
    return r < 0 ? (int)r : rep.status;
}

int gfx_notify(const char *title, const char *body, const char *icon)
{
    return gfx_notify_full(NULL, title, body, icon, 0);
}

/* A borderless window pinned to the back, filling the area below the strip:
   the surface a desktop draws on. The server sets its size and position; we
   ask WIN_SCREEN how big that is, then make pixels to match. */
/* The usable screen (below the strip), as the display reports it. Waits for
   the display to come up, like the open functions do. */
int gfx_screen_size(int *width, int *height)
{
    int64_t display = sys_lookup("display");
    for (int tries = 0; display < 0 && tries < 200; tries++) {
        sys_sleep(10);
        display = sys_lookup("display");
    }
    if (display < 0)
        return (int)display;

    struct win_screen_request q = { .op = WIN_SCREEN };
    struct win_screen_reply sr;
    int64_t r = sys_call((uint64_t)display, &q, sizeof(q), &sr, sizeof(sr));
    if (r < 0)
        return (int)r;
    if (sr.status < 0)
        return (int)sr.status;
    *width = sr.width;
    *height = sr.height;
    return 0;
}

/* WIN_SHOT, once: shm_id 0 asks for the size only. */
static int shot_call(int64_t display, int what, uint64_t shm_id, struct win_shot_reply *sr)
{
    struct win_shot_request q = { .op = WIN_SHOT, .what = (uint32_t)what, .shm_id = shm_id };
    int64_t r = sys_call((uint64_t)display, &q, sizeof(q), sr, sizeof(*sr));
    if (r < 0)
        return (int)r;
    return (int)sr->status;
}

int gfx_screenshot_size(int what, int *width, int *height)
{
    int64_t display = sys_lookup("display");
    if (display < 0)
        return (int)display;
    struct win_shot_reply sr;
    int r = shot_call(display, what, 0, &sr);
    if (r < 0)
        return r;
    *width = sr.width;
    *height = sr.height;
    return 0;
}

/* The server writes into shared memory we lend it (granted writable), and
   we copy from there into the caller's buffer. */
int gfx_screenshot(int what, uint32_t *pixels, size_t max_pixels, int *width, int *height)
{
    int64_t display = sys_lookup("display");
    if (display < 0)
        return (int)display;
    struct win_shot_reply sr;
    int r = shot_call(display, what, 0, &sr);
    if (r < 0)
        return r;
    uint64_t need = (uint64_t)sr.width * (uint64_t)sr.height;
    if (need == 0 || need > max_pixels)
        return RAT_EINVAL;

    struct rat_shm shm;
    int64_t c = sys_shm_create(need * 4, &shm);
    if (c < 0)
        return (int)c;
    c = sys_shm_grant(shm.id, (uint64_t)display, 0);
    if (c >= 0)
        c = shot_call(display, what, shm.id, &sr);
    if (c >= 0 && (uint64_t)sr.width * (uint64_t)sr.height > max_pixels)
        c = RAT_EINVAL;
    if (c >= 0) {
        memcpy(pixels, (const void *)shm.address, (size_t)sr.width * (size_t)sr.height * 4);
        *width = sr.width;
        *height = sr.height;
    }
    sys_shm_unmap(shm.address);
    return c < 0 ? (int)c : 0;
}

int gfx_idle_ms(uint64_t *ms)
{
    int64_t display = sys_lookup("display");
    if (display < 0)
        return (int)display;
    struct win_idle_request q = { .op = WIN_IDLE };
    struct win_idle_reply ir = { .status = RAT_EINVAL };
    int64_t r = sys_call((uint64_t)display, &q, sizeof(q), &ir, sizeof(ir));
    if (r < 0)
        return (int)r;
    if (ir.status < 0)
        return (int)ir.status;
    *ms = ir.idle_ms;
    return 0;
}

int gfx_screen_modes(struct win_modes_reply *out)
{
    int64_t display = sys_lookup("display");
    if (display < 0)
        return (int)display;
    struct win_modes_request q = { .op = WIN_MODES };
    int64_t r = sys_call((uint64_t)display, &q, sizeof(q), out, sizeof(*out));
    if (r < 0)
        return (int)r;
    if (out->count > WIN_MODES_MAX)
        out->count = WIN_MODES_MAX;
    return (int)out->status;
}

int gfx_set_screen_mode(int width, int height)
{
    int64_t display = sys_lookup("display");
    if (display < 0)
        return (int)display;
    struct win_set_mode_request q = { .op = WIN_SET_MODE, .width = width, .height = height };
    struct win_set_mode_reply sr;
    int64_t r = sys_call((uint64_t)display, &q, sizeof(q), &sr, sizeof(sr));
    if (r < 0)
        return (int)r;
    return (int)sr.status;
}

int gfx_open_desktop(struct gfx_window *w, const char *title)
{
    memset(w, 0, sizeof(*w));

    int64_t display = sys_lookup("display");
    for (int tries = 0; display < 0 && tries < 200; tries++) {
        sys_sleep(10);
        display = sys_lookup("display");
    }
    if (display < 0)
        return (int)display;

    struct win_screen_request q = { .op = WIN_SCREEN };
    struct win_screen_reply sr;
    int64_t r = sys_call((uint64_t)display, &q, sizeof(q), &sr, sizeof(sr));
    if (r < 0)
        return (int)r;
    if (sr.status < 0)
        return (int)sr.status;
    int width = sr.width, height = sr.height;

    struct rat_shm shm;
    r = sys_shm_create((uint64_t)width * height * 4, &shm);
    if (r < 0)
        return (int)r;
    r = sys_shm_grant(shm.id, (uint64_t)display, 1);
    if (r < 0) {
        sys_shm_unmap(shm.address);
        return (int)r;
    }

    w->display = (uint64_t)display;
    w->pixels = (uint32_t *)shm.address;
    w->shm_address = shm.address;
    w->shm_id = shm.id;
    w->width = width;
    w->height = height;
    w->dirty_x0 = w->dirty_y0 = w->dirty_x1 = w->dirty_y1 = 0;

    struct win_create_request req = {
        .op = WIN_CREATE, .width = width, .height = height, .x = 0, .y = 0,
        .style = WIN_STYLE_DESKTOP, .shm_id = shm.id,
    };
    size_t n = strlen(title);
    if (n >= WINDOW_TITLE_MAX)
        n = WINDOW_TITLE_MAX - 1;
    memcpy(req.title, title, n);

    struct win_create_reply reply;
    r = sys_call(w->display, &req, sizeof(req), &reply, sizeof(reply));
    if (r < 0 || reply.status < 0) {
        sys_shm_unmap(shm.address);
        return r < 0 ? (int)r : (int)reply.status;
    }
    w->id = reply.window;
    w->x = reply.x;
    w->y = reply.y;
    return 0;
}

void gfx_close(struct gfx_window *w)
{
    struct rat_message msg = { .type = WIN_MSG_DESTROY };
    memcpy(msg.data, &w->id, sizeof(w->id));
    sys_send(w->display, &msg);
    /* Our mapping goes; the server keeps its own until it has let go. */
    sys_shm_unmap(w->shm_address);
    w->pixels = NULL;
}

int gfx_request_focus(struct gfx_window *w)
{
    struct win_focus_request req = { .op = WIN_FOCUS, .window = w->id };
    struct win_focus_reply rep = { .status = RAT_EINVAL };
    int64_t r = sys_call(w->display, &req, sizeof(req), &rep, sizeof(rep));
    return r < 0 ? (int)r : (int)rep.status;
}

/* Who may open the desktop window from now on (WIN_LOGIN). Root only. */
int gfx_login_user(uint32_t uid)
{
    struct win_login_request req = { .op = WIN_LOGIN, .uid = uid };
    struct win_login_reply rep = { .status = RAT_EINVAL };
    int64_t display = sys_lookup("display");
    if (display < 0)
        return (int)display;
    int64_t r = sys_call((uint64_t)display, &req, sizeof(req), &rep, sizeof(rep));
    return r < 0 ? (int)r : (int)rep.status;
}

/* Take (on != 0) or release the input grab -- a screen lock. Root only. */
int gfx_grab(struct gfx_window *w, int on)
{
    struct win_grab_request req = { .op = WIN_GRAB, .window = w->id, .grab = on ? 1 : 0 };
    struct win_grab_reply rep = { .status = RAT_EINVAL };
    int64_t r = sys_call(w->display, &req, sizeof(req), &rep, sizeof(rep));
    return r < 0 ? (int)r : (int)rep.status;
}

int gfx_capture_pointer(struct gfx_window *w, int mode)
{
    struct win_capture_request req = { .op = WIN_CAPTURE, .window = w->id, .mode = (uint32_t)mode };
    struct win_capture_reply rep = { .status = RAT_EINVAL };
    int64_t r = sys_call(w->display, &req, sizeof(req), &rep, sizeof(rep));
    return r < 0 ? (int)r : (int)rep.status;
}

int gfx_warp_pointer(struct gfx_window *w, int x, int y)
{
    struct win_warp_request req = { .op = WIN_WARP, .window = w->id, .x = x, .y = y };
    struct win_warp_reply rep = { .status = RAT_EINVAL };
    int64_t r = sys_call(w->display, &req, sizeof(req), &rep, sizeof(rep));
    return r < 0 ? (int)r : (int)rep.status;
}

int gfx_set_title(struct gfx_window *w, const char *title)
{
    struct win_title_request req = { .op = WIN_TITLE, .window = w->id };
    struct win_title_reply rep = { .status = RAT_EINVAL };
    size_t n = strlen(title);
    if (n > sizeof(req.title) - 1) {
        n = sizeof(req.title) - 1;
        while (n > 0 && ((unsigned char)title[n] & 0xC0) == 0x80)
            n--;                    /* not in the middle of a character */
    }
    memcpy(req.title, title, n);
    int64_t r = sys_call(w->display, &req, sizeof(req), &rep, sizeof(rep));
    return r < 0 ? (int)r : (int)rep.status;
}

int gfx_set_appearance(struct gfx_window *w, const struct appearance *look,
                       const struct appearance_chrome *chrome)
{
    struct win_appearance_request req = { .op = WIN_APPEARANCE };
    req.look = *look;
    if (chrome) req.chrome = *chrome;
    struct win_appearance_reply rep = { .status = RAT_EINVAL };
    int64_t r = sys_call(w->display, &req, sizeof(req), &rep, sizeof(rep));
    return r < 0 ? (int)r : (int)rep.status;
}

/* ------------------------------------------------------------------------ */
/* Common dialogs: spawn a dialog program, wait, read its result            */
/* ------------------------------------------------------------------------ */

/* Only in the image of a program that actually opens a dialog; --gc-sections
   drops it (and this code) from everything else. */
/* Holds the whole dialog program image before spawn. Must exceed the largest
   dialog in /bin; formdlg (which is also the colour and font dialog) pulls in
   the TrueType rasterizer for font previews, so keep generous headroom.
   (The simulator's Windows build, whose dialogs carry the C runtime
   statically, sets a bigger GFX_DLG_IMAGE_MAX.) */
#ifndef GFX_DLG_IMAGE_MAX
#define GFX_DLG_IMAGE_MAX (192 * 1024)
#endif
static uint8_t gfx_dlg_image[GFX_DLG_IMAGE_MAX];

/* Our environment behind the arguments already in block: a dialog starts in
   the user's folder ($HOME) and speaks the program's language. The variables
   it needs come first, as long as there is room; not RAT_..., which were for
   our own start. Returns the new length. */
static size_t gfx_dlg_env(char *block, size_t len, size_t cap, uint64_t *envc)
{
    static const char *const first[] = { "HOME=", "LANG=", "LOCALAPPDATA=" };
    char **envp = rat_environ();
    *envc = 0;
    for (int pass = 0; envp && pass < 2; pass++)
        for (int i = 0; envp[i] && *envc < RAT_ENVC_MAX - 1; i++) {
            const char *v = envp[i];
            size_t t = strlen(v) + 1;
            int needed = 0;
            for (size_t k = 0; k < sizeof first / sizeof first[0]; k++) {
                size_t n = strlen(first[k]);
                if (t > n && !memcmp(v, first[k], n)) needed = 1;
            }
            if (needed != (pass == 0) || (t > 4 && !memcmp(v, "RAT_", 4)) || t > cap - len)
                continue;
            memcpy(block + len, v, t);
            len += t;
            (*envc)++;
        }
    return len;
}

/* Read /bin/<prog>, spawn it with argv[0..argc), wait, and return its exit
   code (negative on a load/spawn failure). The dialog is modal: the caller
   blocks here until the user is done. */
static int64_t gfx_spawn_wait(const char *prog, const char *const *argv, int argc)
{
    struct fs_stat st;
    int64_t f = fs_open(prog, FS_READ_ACCESS, 0, &st);
    if (f < 0)
        return f;
    if (st.size > sizeof gfx_dlg_image) { fs_close((uint32_t)f); return -1; }
    uint64_t done = 0;
    while (done < st.size) {
        int64_t n = fs_read((uint32_t)f, done, gfx_dlg_image + done, st.size - done);
        if (n <= 0)
            break;
        done += (uint64_t)n;
    }
    fs_close((uint32_t)f);

    char block[RAT_ARGS_MAX];               /* argv as a run of 0-terminated strings */
    size_t len = 0;
    for (int i = 0; i < argc; i++) {
        size_t l = strlen(argv[i]) + 1;
        /* Refuse rather than drop an argument that does not fit: the child is
           told argc strings, and would read past the ones it really got. */
        if (len + l > sizeof block) return -1;
        memcpy(block + len, argv[i], l);
        len += l;
    }
    const char *base = prog;
    for (const char *p = prog; *p; p++)
        if (*p == '/') base = p + 1;
    uint64_t envc;
    len = gfx_dlg_env(block, len, sizeof block, &envc);
    int64_t pid = sys_spawn_env(gfx_dlg_image, (size_t)st.size, base,
                                block, len, (uint64_t)argc, envc, 0);
    if (pid < 0)
        return pid;
    return sys_wait((uint64_t)pid);
}

/* A unique result-file path under /tmp. */
static void gfx_resfile(char *buf, size_t sz)
{
    rat_snprintf(buf, sz, "/tmp/.dlg-%lu", (unsigned long)(sys_clock() & 0xffffffffu));
}

/* Read a dialog's result file into out; returns 0 if it held anything. */
static int gfx_read_result(const char *resfile, char *out, size_t outsz)
{
    int ret = 1;
    struct fs_stat rs;
    int64_t rf = fs_open(resfile, FS_READ_ACCESS, 0, &rs);
    if (rf >= 0) {
        uint64_t room = outsz ? outsz - 1 : 0;
        uint64_t want = rs.size < room ? rs.size : room, got = 0;
        while (out && got < want) {
            int64_t m = fs_read((uint32_t)rf, got, out + got, want - got);
            if (m <= 0)
                break;
            got += (uint64_t)m;
        }
        if (out && outsz) out[got] = '\0';
        if (got > 0) ret = 0;
        fs_close((uint32_t)rf);
    }
    return ret;
}

int gfx_file_dialog(const char *mode, const char *filter, const char *startdir,
                    char *out, size_t outsz)
{
    if (out && outsz) out[0] = '\0';
    char resfile[48];
    gfx_resfile(resfile, sizeof resfile);
    fs_delete(resfile);
    const char *argv[5];
    int argc = 0;
    argv[argc++] = "filedlg";
    argv[argc++] = mode;
    argv[argc++] = filter && filter[0] ? filter : "*";
    argv[argc++] = resfile;
    if (startdir && startdir[0] == '/')
        argv[argc++] = startdir;
    int64_t code = gfx_spawn_wait("/bin/filedlg", argv, argc);
    if (code < 0) return (int)code;
    if (code != 0) { fs_delete(resfile); return 1; }
    int ret = gfx_read_result(resfile, out, outsz);
    fs_delete(resfile);
    return ret;
}

int gfx_open_file(const char *filter, const char *startdir, char *out, size_t sz)
{ return gfx_file_dialog("open", filter, startdir, out, sz); }

int gfx_save_file(const char *filter, const char *startdir, char *out, size_t sz)
{ return gfx_file_dialog("save", filter, startdir, out, sz); }

int gfx_pick_folder(const char *startdir, char *out, size_t sz)
{ return gfx_file_dialog("folder", "*", startdir, out, sz); }

/* Message box. level: info/warning/error; buttons: ok/okcancel/yesno.
   Returns the button pressed: 0 = OK/Yes, 1 = Cancel/No. */
int gfx_message(const char *level, const char *buttons, const char *msg)
{
    /* Longer than the box can show: its beginning, rather than no box at all
       (whose error would look like Cancel). */
    char part[2048];
    size_t n = msg ? strlen(msg) : 0;
    if (n >= sizeof part) {
        n = sizeof part - 4;
        while (n && ((unsigned char)msg[n] & 0xC0) == 0x80)
            n--;                        /* not in the middle of a character */
        memcpy(part, msg, n);
        memcpy(part + n, "...", 4);
        msg = part;
    }
    const char *argv[4] = { "msgbox", level, buttons, msg ? msg : "" };
    return (int)gfx_spawn_wait("/bin/msgbox", argv, 4);
}
void gfx_info(const char *msg)    { gfx_message("info", "ok", msg); }
void gfx_warning(const char *msg) { gfx_message("warning", "ok", msg); }
void gfx_error(const char *msg)   { gfx_message("error", "ok", msg); }
int  gfx_confirm(const char *msg) { return gfx_message("warning", "yesno", msg) == 0; }

/* One-line text input. Returns 0 and fills out, or 1 if cancelled. */
int gfx_input(const char *prompt, const char *initial, char *out, size_t sz)
{
    if (out && sz) out[0] = '\0';
    char resfile[48];
    gfx_resfile(resfile, sizeof resfile);
    fs_delete(resfile);
    const char *argv[4] = { "inputbox", prompt ? prompt : "", initial ? initial : "", resfile };
    int64_t code = gfx_spawn_wait("/bin/inputbox", argv, 4);
    if (code < 0) return (int)code;
    if (code != 0) { fs_delete(resfile); return 1; }
    int ret = gfx_read_result(resfile, out, sz);
    fs_delete(resfile);
    return ret;
}

static uint32_t gfx_hex6(const char *s)
{
    uint32_t v = 0;
    for (int i = 0; s[i] && i < 6; i++) {
        char c = s[i];
        int d = (c >= '0' && c <= '9') ? c - '0'
              : (c >= 'a' && c <= 'f') ? c - 'a' + 10
              : (c >= 'A' && c <= 'F') ? c - 'A' + 10 : 0;
        v = v * 16 + (uint32_t)d;
    }
    return v;
}

static int gfx_kv(const char *buf, const char *key, char *out, size_t outsz);

/* The system dialogs that are forms (Qt Designer .ui files shown by
   /bin/formdlg; src/forms/ in the tree). */
#define GFX_COLORPICK_UI "/usr/share/forms/colorpick.ui"
#define GFX_FONTPICK_UI  "/usr/share/forms/fontpick.ui"
#define GFX_FONTSTYLE_UI "/usr/share/forms/fontstyle.ui"

/* Write `data` to a new /tmp/.<tag>-<clock> file (mode 0600): a values file
   that seeds a form. Fills `path`. 0, or a negative error. */
static int gfx_temp_file(const char *tag, const char *data, size_t len, char *path, size_t psz)
{
    rat_snprintf(path, psz, "/tmp/.%s-%lu", tag, (unsigned long)(sys_clock() & 0xffffffffu));
    int64_t h = fs_open(path, FS_CREATE | FS_WRITE_ACCESS, 0600, NULL);
    if (h < 0) return (int)h;
    fs_truncate((uint32_t)h);
    size_t done = 0;                    /* one write moves at most FS_DATA_MAX bytes */
    while (done < len) {
        size_t n = len - done > FS_DATA_MAX ? FS_DATA_MAX : len - done;
        int64_t w = fs_write((uint32_t)h, done, data + done, n);
        if (w <= 0) break;
        done += (size_t)w;
    }
    fs_close((uint32_t)h);
    if (done != len) { fs_delete(path); return -1; }
    return 0;
}

static uint64_t event_ms;               /* gfx_event_ms: the last mouse event's time */

static int gfx_atoi(const char *v)
{
    int n = 0;
    for (int i = 0; v[i] >= '0' && v[i] <= '9'; i++) n = n * 10 + (v[i] - '0');
    return n;
}

/* Colour picker (the colorpick form: palette, R/G/B sliders, preview).
   Returns 0 and sets *out (0xRRGGBB), 1 if cancelled, or <0. */
int gfx_pick_color(uint32_t initial, uint32_t *out)
{
    char vals[48], vpath[48];
    int n = rat_snprintf(vals, sizeof vals, "r=%d\ng=%d\nb=%d\n",
                         (int)((initial >> 16) & 0xFF), (int)((initial >> 8) & 0xFF), (int)(initial & 0xFF));
    int ret = gfx_temp_file("color", vals, (size_t)n, vpath, sizeof vpath);
    if (ret < 0) return ret;
    char buf[64];
    ret = gfx_form(GFX_COLORPICK_UI, vpath, buf, sizeof buf);
    fs_delete(vpath);
    if (ret != 0) return ret;
    char v[16];
    uint32_t c = 0;
    static const char *const keys[3] = { "r", "g", "b" };
    for (int k = 0; k < 3; k++) {
        int x = gfx_kv(buf, keys[k], v, sizeof v) ? gfx_atoi(v) : 0;
        c = (c << 8) | (uint32_t)(x > 255 ? 255 : x);
    }
    if (out) *out = c;
    return 0;
}

/* The font form: 0 and the chosen font's path (a .rfn or .ttf), 1 if
   cancelled, or <0. A `filter` (".ttf") limits the list: the form's list
   field is "font", so a values file line font.filter=<filter> does it. */
int gfx_pick_font_src_filter(const char *filter, char *out, size_t sz)
{
    if (out && sz) out[0] = '\0';
    char vpath[48] = "";
    if (filter && filter[0]) {
        char vals[96];
        int n = rat_snprintf(vals, sizeof vals, "font.filter=%s\n", filter);
        if (n < 0 || n >= (int)sizeof vals) return -1;
        int r = gfx_temp_file("fontf", vals, (size_t)n, vpath, sizeof vpath);
        if (r < 0) return r;
    }
    char buf[320];
    int ret = gfx_form(GFX_FONTPICK_UI, vpath[0] ? vpath : NULL, buf, sizeof buf);
    if (vpath[0]) fs_delete(vpath);
    if (ret != 0) return ret;
    if (out && sz && !gfx_kv(buf, "font", out, sz)) out[0] = '\0';
    return 0;
}

int gfx_pick_font_src(char *out, size_t sz)
{
    return gfx_pick_font_src_filter(NULL, out, sz);
}

/* Font picker for programs that cannot rasterize TrueType (the native
   terminal): a chosen .ttf is baked by /bin/fontbake into an RFN2 file sized
   for an 8x16 terminal cell, and that file's path is returned. 0 and fills
   `out`, 1 if cancelled, or <0 (also if baking failed). */
#define GFX_BAKED_FONT "/tmp/.fontpick.rfn2"

int gfx_bake_font(const char *ttf, const char *out, int mono_w)
{
    char adv[8];
    rat_snprintf(adv, sizeof adv, "%d", mono_w);
    const char *argv[5] = { "fontbake", ttf, "16", adv, out };
    int64_t code = gfx_spawn_wait("/bin/fontbake", argv, 5);
    return code == 0 ? 0 : code < 0 ? (int)code : -1;
}

int gfx_pick_font(char *out, size_t sz)
{
    char src[160];
    int ret = gfx_pick_font_src(src, sizeof src);
    if (out && sz) out[0] = '\0';
    if (ret != 0) return ret;
    size_t n = strlen(src);
    if (n > 4 && !strcmp(src + n - 4, ".ttf")) {
        int r = gfx_bake_font(src, GFX_BAKED_FONT, 8);     /* a terminal cell */
        if (r != 0) return r;
        rat_snprintf(src, sizeof src, "%s", GFX_BAKED_FONT);
    }
    if (out && sz) rat_snprintf(out, sz, "%s", src);
    return 0;
}


int gfx_form_get(const char *result, const char *name, char *out, size_t sz)
{
    if (!result || !name || !out || !sz) return 0;
    return gfx_kv(result, name, out, sz);
}

int gfx_form(const char *ui, const char *values, char *out, size_t sz)
{
    if (out && sz) out[0] = '\0';
    if (!ui || !ui[0]) return -1;

    /* XML text instead of a path: hand it to the dialog as a temporary file. */
    char tmpui[48] = "";
    if (ui[0] == '<') {
        int r = gfx_temp_file("form", ui, strlen(ui), tmpui, sizeof tmpui);
        if (r < 0) return r;
        ui = tmpui;
    }

    char resfile[48];
    gfx_resfile(resfile, sizeof resfile);
    fs_delete(resfile);
    const char *argv[4] = { "formdlg", ui, resfile, values && values[0] ? values : "" };
    int64_t code = gfx_spawn_wait("/bin/formdlg", argv, 4);
    if (tmpui[0]) fs_delete(tmpui);
    if (code < 0) return (int)code;
    if (code == 2) { fs_delete(resfile); return -2; }   /* the form could not be read */
    if (code != 0) { fs_delete(resfile); return 1; }
    int ret = gfx_read_result(resfile, out, sz);
    fs_delete(resfile);
    return ret;
}

int gfx_show_properties(const char *path)
{
    if (!path || path[0] != '/') return -1;
    const char *argv[2] = { "props", path };
    return (int)gfx_spawn_wait("/bin/props", argv, 2);
}

/* Copy the value of a "key=value" line from `buf` into out[outsz]. Returns 1
   if the key was found, else 0 (and out is left untouched). */
static int gfx_kv(const char *buf, const char *key, char *out, size_t outsz)
{
    size_t kl = 0; while (key[kl]) kl++;
    for (const char *p = buf; *p; ) {
        const char *bol = p;
        int match = 1;
        for (size_t i = 0; i < kl; i++) if (bol[i] != key[i]) { match = 0; break; }
        if (match && bol[kl] == '=') {
            const char *v = bol + kl + 1;
            size_t o = 0;
            while (*v && *v != '\n' && *v != '\r' && o < outsz - 1) out[o++] = *v++;
            out[o] = '\0';
            return 1;
        }
        while (*p && *p != '\n') p++;
        if (*p == '\n') p++;
    }
    return 0;
}

/* Font-style picker: edits *io. Returns 0 on OK, 1 if cancelled, or <0.
   The dialog is a form (/usr/share/forms/fontstyle.ui, shown by formdlg):
   the current style goes in as a temporary values file. */
int gfx_pick_font_style(struct gfx_font_style *io)
{
    return gfx_pick_font_style_filter(io, NULL);
}

/* The font field is "family": family.filter=<filter> limits its dialog. */
int gfx_pick_font_style_filter(struct gfx_font_style *io, const char *filter)
{
    if (!io) return -1;
    static const char hx[] = "0123456789abcdef";
    char colstr[7];
    uint32_t c = io->color & 0xFFFFFFu;
    for (int i = 5; i >= 0; i--) { colstr[i] = hx[c & 0xF]; c >>= 4; }
    colstr[6] = '\0';

    char vals[400];
    int n = rat_snprintf(vals, sizeof vals,
                         "coloron=%d\ncolor=%s\nsize=%d\nbold=%d\nitalic=%d\nfamily=%s\n"
                         "family.filter=%s\n",
                         io->color_on ? 1 : 0, colstr, io->size, io->bold ? 1 : 0,
                         io->italic ? 1 : 0, io->family, filter ? filter : "");
    if (n < 0 || n >= (int)sizeof vals) return -1;

    char vpath[48];
    int r = gfx_temp_file("fstyle", vals, (size_t)n, vpath, sizeof vpath);
    if (r < 0) return r;

    char buf[512];
    int ret = gfx_form(GFX_FONTSTYLE_UI, vpath, buf, sizeof buf);
    fs_delete(vpath);
    if (ret != 0) return ret;

    char v[160];
    if (gfx_kv(buf, "coloron", v, sizeof v)) io->color_on = (v[0] == '1');
    if (gfx_kv(buf, "color",   v, sizeof v)) io->color = gfx_hex6(v);
    if (gfx_kv(buf, "size",    v, sizeof v)) io->size = gfx_atoi(v);
    if (gfx_kv(buf, "bold",    v, sizeof v)) io->bold = (v[0] == '1');
    if (gfx_kv(buf, "italic",  v, sizeof v)) io->italic = (v[0] == '1');
    if (gfx_kv(buf, "family",  v, sizeof v)) { size_t i = 0; for (; v[i] && i < sizeof io->family - 1; i++) io->family[i] = v[i]; io->family[i] = '\0'; }
    return 0;
}

static void mark_dirty(struct gfx_window *w, int x0, int y0, int x1, int y1)
{
    if (w->dirty_x1 <= w->dirty_x0 || w->dirty_y1 <= w->dirty_y0) {
        w->dirty_x0 = x0, w->dirty_y0 = y0, w->dirty_x1 = x1, w->dirty_y1 = y1;
        return;
    }
    if (x0 < w->dirty_x0) w->dirty_x0 = x0;
    if (y0 < w->dirty_y0) w->dirty_y0 = y0;
    if (x1 > w->dirty_x1) w->dirty_x1 = x1;
    if (y1 > w->dirty_y1) w->dirty_y1 = y1;
}

/* Mark a rectangle changed when its pixels were written directly (not through
   gfx_fill/gfx_text), so the next gfx_show sends it to the server. */
void gfx_damage(struct gfx_window *w, int x, int y, int width, int height)
{
    int x0 = x < 0 ? 0 : x, y0 = y < 0 ? 0 : y;
    int x1 = x + width > w->width ? w->width : x + width;
    int y1 = y + height > w->height ? w->height : y + height;
    if (x1 > x0 && y1 > y0)
        mark_dirty(w, x0, y0, x1, y1);
}

void gfx_fill(struct gfx_window *w, int x, int y, int width, int height, uint32_t color)
{
    int x0 = x < 0 ? 0 : x, y0 = y < 0 ? 0 : y;
    int x1 = x + width > w->width ? w->width : x + width;
    int y1 = y + height > w->height ? w->height : y + height;
    if (x1 <= x0 || y1 <= y0)
        return;
    for (int row = y0; row < y1; row++) {
        uint32_t *line = w->pixels + (uint64_t)row * w->width;
        for (int col = x0; col < x1; col++)
            line[col] = color;
    }
    mark_dirty(w, x0, y0, x1, y1);
}

/*
 * Blit an RGBA source image into the window rectangle (dx, dy, dw, dh), scaling
 * with nearest-neighbour. `src` is `sw`*`sh` pixels, 4 bytes each in R,G,B,A
 * order (what stb_image produces with desired_channels = 4). Fully opaque
 * pixels are copied; partly transparent ones are blended over the destination,
 * so PNG alpha works even though the framebuffer itself is XRGB. The dest rect
 * is clipped to the window, like gfx_fill.
 */
void gfx_blit(struct gfx_window *w, int dx, int dy, int dw, int dh,
              const uint8_t *src, int sw, int sh)
{
    if (dw <= 0 || dh <= 0 || sw <= 0 || sh <= 0)
        return;
    int x0 = dx < 0 ? 0 : dx, y0 = dy < 0 ? 0 : dy;
    int x1 = dx + dw > w->width  ? w->width  : dx + dw;
    int y1 = dy + dh > w->height ? w->height : dy + dh;
    if (x1 <= x0 || y1 <= y0)
        return;
    for (int row = y0; row < y1; row++) {
        int sy = (int)((int64_t)(row - dy) * sh / dh);
        if (sy >= sh) sy = sh - 1;
        const uint8_t *srow = src + (uint64_t)sy * sw * 4;
        uint32_t *drow = w->pixels + (uint64_t)row * w->width;
        for (int col = x0; col < x1; col++) {
            int sx = (int)((int64_t)(col - dx) * sw / dw);
            if (sx >= sw) sx = sw - 1;
            const uint8_t *p = srow + (uint64_t)sx * 4;
            int a = p[3];
            if (a >= 255) {
                drow[col] = ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | p[2];
            } else if (a > 0) {
                uint32_t d = drow[col];
                int ia = 255 - a;
                uint32_t r = (p[0] * a + ((d >> 16) & 0xFF) * ia) / 255;
                uint32_t g = (p[1] * a + ((d >>  8) & 0xFF) * ia) / 255;
                uint32_t b = (p[2] * a + ((d      ) & 0xFF) * ia) / 255;
                drow[col] = (r << 16) | (g << 8) | b;
            }
        }
    }
    mark_dirty(w, x0, y0, x1, y1);
}

/* The glyph font f has for character cp: its index (rat/charset.h), or
   '?''s when the font lacks it (an old ASCII-only file, a character outside
   the set). -1 for a control character: it is not drawn at all. */
static int gfx_glyph_index(const struct gfx_font *f, uint32_t cp)
{
    if (cp < 32)
        return -1;
    int i = charset_index(cp);
    if (i < 0 || i >= f->count)
        i = '?' - 32;
    return i;
}

/* Row `fy` of character cp, as 8 bits with the leftmost pixel in bit 7. The
   built-in font4x8 keeps its pixels in the low nibble, so shift it up. */
static uint8_t gfx_glyph_row(const struct gfx_font *f, uint32_t cp, int fy)
{
    if (!f)
        return (uint8_t)(font4x8_row_cp(cp, fy) << 4);
    int i = gfx_glyph_index(f, cp);
    if (i < 0)
        return 0;
    int bpr = (f->width + 7) / 8;
    return f->bits[(i * f->height + fy) * bpr];
}

/* Blend `color` at coverage `a` (0..255) into pixel (px, py), if on-screen. */
static void gfx_blend(struct gfx_window *w, int px, int py, uint32_t color, int a)
{
    if (a <= 0 || px < 0 || py < 0 || px >= w->width || py >= w->height)
        return;
    uint32_t *p = &w->pixels[(uint64_t)py * w->width + px];
    if (a >= 255) { *p = color; return; }
    uint32_t d = *p;
    int ia = 255 - a;
    uint32_t r = ((((color >> 16) & 0xFF) * a + ((d >> 16) & 0xFF) * ia) / 255) & 0xFF;
    uint32_t g = ((((color >>  8) & 0xFF) * a + ((d >>  8) & 0xFF) * ia) / 255) & 0xFF;
    uint32_t b = ((((color      ) & 0xFF) * a + ((d      ) & 0xFF) * ia) / 255) & 0xFF;
    *p = (r << 16) | (g << 8) | b;
}

/* Draw a proportional, anti-aliased (gray) font. `y` is the top of the line. */
static void gfx_text_gray(struct gfx_window *w, int x, int y, const char *s,
                          uint32_t color, int scale)
{
    const struct gfx_font *f = w->font;
    int baseline = y + f->ascent * scale;
    int x0 = x, y0 = y, x1 = x, y1 = y + f->height * scale;
    uint32_t cp;
    while ((cp = utf8_decode(&s)) != 0) {
        int i = gfx_glyph_index(f, cp);
        if (i < 0)
            continue;
        const struct gfx_glyph *g = &f->glyph[i];
        const uint8_t *cov = &f->cov[g->off];
        int gx = x + g->xoff * scale;
        int gy = baseline + g->yoff * scale;
        for (int cy = 0; cy < g->h; cy++)
            for (int cx = 0; cx < g->w; cx++) {
                int a = cov[cy * g->w + cx];
                if (!a)
                    continue;
                for (int sy = 0; sy < scale; sy++)
                    for (int sx = 0; sx < scale; sx++)
                        gfx_blend(w, gx + cx * scale + sx, gy + cy * scale + sy, color, a);
            }
        x += g->advance * scale;
    }
    if (x > x1) x1 = x;
    mark_dirty(w, x0 < 0 ? 0 : x0, y0 < 0 ? 0 : y0,
               x1 > w->width ? w->width : x1, y1 > w->height ? w->height : y1);
}

void gfx_text(struct gfx_window *w, int x, int y, const char *s, uint32_t color, int scale)
{
    const struct gfx_font *f = w->font;
    if (f && f->mode == GFX_FONT_GRAY) {
        gfx_text_gray(w, x, y, s, color, scale);
        return;
    }
    int fw = f ? f->width : FONT_WIDTH;
    int fh = f ? f->height : FONT_HEIGHT;
    uint32_t cp;
    for (; (cp = utf8_decode(&s)) != 0; x += fw * scale)
        for (int fy = 0; fy < fh; fy++) {
            uint8_t bits = gfx_glyph_row(f, cp, fy);
            for (int fx = 0; fx < fw; fx++)
                if (bits & (0x80 >> fx))
                    gfx_fill(w, x + fx * scale, y + fy * scale, scale, scale, color);
        }
}

/* The pixel width gfx_text would use for `s` at `scale`, in the window's
   current font -- so callers can place carets and right-align under a
   proportional font, not just the fixed-width built-in. */
int gfx_text_width(struct gfx_window *w, const char *s, int scale)
{
    const struct gfx_font *f = w->font;
    uint32_t cp;
    if (f && f->mode == GFX_FONT_GRAY) {
        int width = 0;
        while ((cp = utf8_decode(&s)) != 0) {
            int i = gfx_glyph_index(f, cp);
            if (i >= 0)
                width += f->glyph[i].advance * scale;
        }
        return width;
    }
    int fw = f ? f->width : FONT_WIDTH;
    int n = 0;                          /* characters, not bytes: one cell each */
    while ((cp = utf8_decode(&s)) != 0)
        n++;
    return n * fw * scale;
}

/* The scale gfx_text should use for ordinary UI text: the built-in and other
   bitmap fonts are drawn at 2x (their 4x8 cell -> 8x16); a grayscale font is
   pre-rasterized, so it is drawn at its native size (1x). */
int gfx_font_scale(struct gfx_window *w)
{
    return (w->font && w->font->mode == GFX_FONT_GRAY) ? 1 : 2;
}

/* Read `len` bytes at `off` into buf; 0 on success. */
static int gfx_read_all(uint32_t h, uint64_t off, void *buf, uint64_t len)
{
    uint64_t got = 0;
    uint8_t *p = buf;
    while (got < len) {
        int64_t m = fs_read(h, off + got, p + got, len - got);
        if (m <= 0)
            break;
        got += (uint64_t)m;
    }
    return got == len ? 0 : -1;
}

static int gfx_load_mono(uint32_t h, const struct rfn_header *hdr, struct gfx_font *f)
{
    if (hdr->width < 1 || hdr->width > RFN_MAX_WIDTH ||
        hdr->height < 1 || hdr->height > RFN_MAX_HEIGHT ||
        hdr->count < 1 || hdr->count > RFN_MAX_GLYPHS)
        return RAT_EINVAL;
    int bpr = (hdr->width + 7) / 8;
    uint64_t need = (uint64_t)hdr->count * hdr->height * bpr;
    if (need > sizeof f->bits || gfx_read_all(h, sizeof *hdr, f->bits, need) != 0)
        return RAT_EINVAL;
    f->mode = GFX_FONT_MONO;
    f->width = hdr->width;  f->height = hdr->height;
    f->first = hdr->first;  f->count = hdr->count;
    return 0;
}

static int gfx_load_gray(uint32_t h, struct gfx_font *f)
{
    struct rfn2_header hdr;
    if (gfx_read_all(h, 0, &hdr, sizeof hdr) != 0)
        return RAT_EINVAL;
    if (hdr.count < 1 || hdr.count > GFX_GLYPHS || hdr.cov_bytes > sizeof f->cov)
        return RAT_EINVAL;
    uint64_t gtab = (uint64_t)hdr.count * sizeof(struct rfn2_glyph);
    struct rfn2_glyph table[GFX_GLYPHS];
    if (gfx_read_all(h, sizeof hdr, table, gtab) != 0 ||
        gfx_read_all(h, sizeof hdr + gtab, f->cov, hdr.cov_bytes) != 0)
        return RAT_EINVAL;
    for (int i = 0; i < hdr.count; i++) {
        f->glyph[i].off = table[i].off;  f->glyph[i].w = table[i].w;
        f->glyph[i].h = table[i].h;      f->glyph[i].xoff = table[i].xoff;
        f->glyph[i].yoff = table[i].yoff; f->glyph[i].advance = table[i].advance;
    }
    f->mode = GFX_FONT_GRAY;
    f->first = hdr.first;  f->count = hdr.count;
    f->ascent = hdr.ascent;  f->height = hdr.line_height;
    return 0;
}

int gfx_load_font(const char *path, struct gfx_font *f)
{
    struct fs_stat st;
    int64_t h = fs_open(path, FS_READ_ACCESS, 0, &st);
    if (h < 0)
        return (int)h;

    struct rfn_header hdr;
    int ret = RAT_EINVAL;
    if (gfx_read_all((uint32_t)h, 0, &hdr, sizeof hdr) == 0 &&
        hdr.magic[0] == RFN_MAGIC0 && hdr.magic[1] == RFN_MAGIC1 &&
        hdr.magic[2] == RFN_MAGIC2) {
        if (hdr.magic[3] == RFN_MAGIC3)
            ret = gfx_load_mono((uint32_t)h, &hdr, f);
        else if (hdr.magic[3] == RFN2_MAGIC3)
            ret = gfx_load_gray((uint32_t)h, f);
    }
    fs_close((uint32_t)h);
    return ret;
}

void gfx_set_font(struct gfx_window *w, struct gfx_font *f)
{
    w->font = f;
}

void gfx_show(struct gfx_window *w)
{
    if (w->dirty_x1 <= w->dirty_x0 || w->dirty_y1 <= w->dirty_y0)
        return;
    struct win_damage d = {
        .window = w->id,
        .x = (int16_t)w->dirty_x0, .y = (int16_t)w->dirty_y0,
        .w = (int16_t)(w->dirty_x1 - w->dirty_x0), .h = (int16_t)(w->dirty_y1 - w->dirty_y0),
    };
    struct rat_message msg = { .type = WIN_MSG_DAMAGE };
    memcpy(msg.data, &d, sizeof(d));
    sys_send(w->display, &msg);
    w->dirty_x0 = w->dirty_y0 = w->dirty_x1 = w->dirty_y1 = 0;
}

/* ---- Resizing ---------------------------------------------------------- */

/*
 * Give window w a new pixel buffer of width x height pixels, holding the
 * old picture. The display server asked for that size (WIN_EVENT_RESIZE);
 * gfx_wait then sends it the new buffer's id (WIN_MSG_RESIZE).
 *
 * The new buffer is a shared memory object granted read-only to the
 * display server, as in gfx_open_styled. It starts black; the part of the
 * old picture both sizes share is copied in at the top left, row by row
 * (an old row is w->width pixels long, a new one `width`). The old buffer
 * is unmapped (the server keeps its own mapping until it has switched:
 * the pages stay until the last mapping goes).
 *
 * 0, or a negative RAT_E* code with w as it was: gfx_wait then answers
 * with the old buffer, and the window keeps its size.
 */
static int gfx_resize_buffer(struct gfx_window *w, int width, int height)
{
    // Allocating shared memory
    struct rat_shm new_shm;
    int64_t r = sys_shm_create((uint64_t)width * (uint64_t)height * (uint64_t)4, &new_shm);

    if (r < 0)
        return (int)r;
    r = sys_shm_grant(new_shm.id, w->display, 1);
    if (r < 0) {
        sys_shm_unmap(new_shm.address);
        return (int)r;
    }

    // create pixel ptr
    uint32_t* pixels = (uint32_t*)new_shm.address;

    // fill with black
    memset(pixels, 0, new_shm.size);

    // copy the color datas
    for (int y = 0; y < (w->height > height ? height : w->height); y++) {
        int old_pos = y * w->width;
        int new_pos = y * width;

        for (int x = 0; x < (w->width > width ? width : w->width); x++) {
            pixels[new_pos + x] = w->pixels[old_pos + x];
        }
    }

    // replace the window addresses
    uint64_t old_shm_address = w->shm_address;
    w->shm_address = new_shm.address;
    w->pixels = pixels;
    w->shm_id = new_shm.id;
    w->width = width;
    w->height = height;

    // then unmap the old shared memory
    sys_shm_unmap(old_shm_address);

    return 0;
}

/* The server asked for a new size: make the buffer, then hand it over. On a
   failure the old buffer goes back, so the server is never left waiting. */
static void answer_resize(struct gfx_window *w, const struct win_resize_event *e)
{
    gfx_resize_buffer(w, e->width, e->height);  /* failing: w unchanged */
    struct win_resize r = { .window = w->id, .width = w->width, .height = w->height,
                            .shm_id = w->shm_id };
    struct rat_message msg = { .type = WIN_MSG_RESIZE };
    memcpy(msg.data, &r, sizeof(r));
    sys_send(w->display, &msg);
    w->dirty_x0 = w->dirty_y0 = w->dirty_x1 = w->dirty_y1 = 0;
}

int gfx_key_utf8(const struct input_key *k, char out[5])
{
    int n = k->pressed && k->ch ? utf8_encode(k->ch, out) : 0;
    out[n] = 0;
    return n;
}

void gfx_wait(struct gfx_window *w, struct gfx_event *ev)
{
    gfx_wait_timeout(w, ev, 0);
}

int gfx_handle_message(struct gfx_window *w, int64_t from, const struct rat_message *msg,
                       struct gfx_event *ev)
{
    memset(ev, 0, sizeof(*ev));
    uint32_t window;
    memcpy(&window, msg->data, sizeof(window));
    int display = from == (int64_t)w->display;
    if (display && msg->type == WIN_EVENT_MOVED) {
        struct win_moved_event m;           /* keep x, y true for popups */
        memcpy(&m, msg->data, sizeof(m));
        if (m.window != w->id)
            return GFX_MSG_OTHER_WINDOW;
        w->x = m.x;
        w->y = m.y;
        return GFX_MSG_TAKEN;
    }
    if (display && msg->type == WIN_EVENT_RESIZE) {
        struct win_resize_event e;
        memcpy(&e, msg->data, sizeof(e));
        if (e.window != w->id)
            return GFX_MSG_OTHER_WINDOW;
        answer_resize(w, &e);
        ev->type = WIN_EVENT_RESIZE;
        ev->width = w->width;
        ev->height = w->height;
        return GFX_MSG_EVENT;
    }
    if (display && msg->type == WIN_EVENT_SCREEN) {
        struct win_screen_event e;
        memcpy(&e, msg->data, sizeof(e));
        if (e.window != w->id)
            return GFX_MSG_OTHER_WINDOW;
        ev->type = WIN_EVENT_SCREEN;
        ev->width = e.width;
        ev->height = e.height;
        return GFX_MSG_EVENT;
    }
    if (display && msg->type == WIN_EVENT_LOOK) {
        struct win_look_event l;
        memcpy(&l, msg->data, sizeof(l));
        if (l.window != w->id)
            return GFX_MSG_OTHER_WINDOW;
        ev->type = WIN_EVENT_LOOK;
        memcpy(ev->theme, l.theme, sizeof(ev->theme));
        ev->theme[sizeof(ev->theme) - 1] = 0;
        return GFX_MSG_EVENT;
    }
    if (!display || ((msg->type < WIN_EVENT_KEY || msg->type > WIN_EVENT_HOTKEY) &&
                     msg->type != WIN_EVENT_CAPTURE)) {
        ev->type = GFX_EVENT_MESSAGE;       /* not ours to interpret */
        ev->from = from;
        ev->message = *msg;
        return GFX_MSG_EVENT;
    }
    if (window != w->id)
        return GFX_MSG_OTHER_WINDOW;        /* another window of this program */
    ev->type = (int)msg->type;
    switch (msg->type) {
    case WIN_EVENT_KEY: {
        struct win_key_event k;
        memcpy(&k, msg->data, sizeof(k));
        ev->key = k.key;
        break;
    }
    case WIN_EVENT_MOUSE: {
        struct win_mouse_event m;
        memcpy(&m, msg->data, sizeof(m));
        ev->x = m.x, ev->y = m.y, ev->buttons = m.buttons, ev->kind = m.kind;
        ev->wheel = m.kind == WIN_MOUSE_WHEEL ? m.wheel : 0;
        uint64_t now = (uint64_t)sys_clock() / 1000000;
        event_ms = m.ms ? now - (uint32_t)((uint32_t)now - m.ms) : now;
        if (m.kind == WIN_MOUSE_MOVE) {
            ev->dx = m.dx;
            ev->dy = m.dy;
        }
        break;
    }
    case WIN_EVENT_CAPTURE: {
        struct win_capture_event c;
        memcpy(&c, msg->data, sizeof(c));
        ev->captured = (int)c.captured;
        break;
    }
    case WIN_EVENT_FOCUS: {
        struct win_focus_event f;
        memcpy(&f, msg->data, sizeof(f));
        ev->focused = f.focused;
        break;
    }
    case WIN_EVENT_HOTKEY: {
        struct win_hotkey_event h;
        memcpy(&h, msg->data, sizeof(h));
        ev->hotkey = (int)h.id;
        break;
    }
    default:                                /* WIN_EVENT_CLOSE: nothing more */
        break;
    }
    return GFX_MSG_EVENT;
}

uint64_t gfx_event_ms(void)
{
    return event_ms ? event_ms : (uint64_t)sys_clock() / 1000000;
}

void gfx_wait_timeout(struct gfx_window *w, struct gfx_event *ev, uint64_t timeout_ms)
{
    uint64_t deadline = timeout_ms ? sys_clock() / 1000000 + timeout_ms : 0;
    for (;;) {
        struct rat_message msg;
        int64_t from;
        if (deadline) {
            uint64_t now = sys_clock() / 1000000;
            from = now >= deadline ? RAT_ETIMEOUT : sys_receive_timeout(&msg, deadline - now);
            if (from == RAT_ETIMEOUT) {
                memset(ev, 0, sizeof(*ev));
                ev->type = GFX_EVENT_TIMEOUT;
                return;
            }
        } else {
            from = sys_receive(&msg);
        }
        if (from < 0)
            continue;
        if (gfx_handle_message(w, from, &msg, ev) == GFX_MSG_EVENT)
            return;
    }
}
