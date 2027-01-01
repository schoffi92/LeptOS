/*
 * filedlg - an open / save / choose-folder dialog that returns a path.
 *
 * The kernel lets a child hand its parent only an exit code, so the chosen
 * path travels through a file: the caller passes an output path, the dialog
 * writes the choice there and exits 0 (a choice) or 1 (cancelled). The caller
 * waits, then reads the file. libgfx wraps this (gfx_open_file and friends).
 *
 *   filedlg <open|save|folder> <filter> <outpath> [startdir]
 *
 * Names that start with '.' are left out until Ctrl+H.
 *
 * Its words are in the user's language (domain "filedlg"); the buttons
 * widen for a longer one.
 *
 *   startdir  where to begin; the user's home if there is none. save: it may
 *             be a file, whose name is then offered
 *             The name may be a path too ("/tmp/a.txt", "../a.txt"), and a
 *             folder's opens that folder
 *   filter    comma-separated extensions, e.g. ".bmp,.png", or "*" for all
 *             (ignored for folder mode; folders are always shown to navigate)
 */

#include "rat.h"
#include "libintl.h"
#include "gfx.h"
#include "textfield.h"
#include "namecmp.h"
#include "fs.h"
#include "uifont.h"
#include "uitheme.h"

#define WIDTH   480
#define HEIGHT  360
#define HEADER  26
#define ROW     18
#define BOTTOM  64                      /* name field + button bar */
#define LIST_H  (HEIGHT - HEADER - BOTTOM)
#define ROWS    (LIST_H / ROW)
#define MAX_ENTRIES 4096
#define SBAR_W  12                      /* the right scrollbar */
#define SBAR_X  (WIDTH - SBAR_W)        /* its left edge */
#define LIST_X  0                       /* list content starts at the left */
#define LIST_W  (WIDTH - SBAR_W)        /* ...and stops short of the bar */

#define FIELD_Y   (HEIGHT - BOTTOM + 8)
#define FIELD_H   20
#define BTN_W     btn_w             /* 84, or wider for a longer label */
#define BTN_H     24
#define BTN_Y     (HEIGHT - BTN_H - 6)
#define OK_X      (WIDTH - BTN_W - 8)
#define CANCEL_X  (WIDTH - 2 * BTN_W - 16)

#define _(s) gettext(s)

static int btn_w = 84;
static const char *ok_label, *cancel_label;

enum { MODE_OPEN, MODE_SAVE, MODE_FOLDER };

struct entry {
    char name[FS_NAME_MAX];
    uint32_t type;
    uint64_t size;
};

static struct gfx_window win;
static struct gfx_font uifont;
static int mode = MODE_OPEN;
static char filter[64] = "*";
static char outpath[FS_PATH_MAX];
static char path[FS_PATH_MAX] = "/";
static char field[FS_PATH_MAX];         /* the name field (save), or selected file */
static struct textfield tf;             /* editing it (save) */

static struct entry entries[MAX_ENTRIES];
static int count, sel, top;
static int show_hidden;                 /* Ctrl+H: names that start with '.' too */
static uint64_t last_click_ms;
static struct ui_theme T;
static int last_click_row = -1;

static int finished, rc = 1;            /* rc 1 = cancelled until a choice is made */

/* ------------------------------------------------------------------------ */
/* Filter and listing                                                       */
/* ------------------------------------------------------------------------ */
static int small(int c) { return c >= 'A' && c <= 'Z' ? c + 'a' - 'A' : c; }

static int name_matches(const char *name)
{
    if (filter[0] == '*' || !filter[0])
        return 1;
    int nl = (int)strlen(name);
    const char *f = filter;
    while (*f) {
        const char *start = f;
        while (*f && *f != ',')
            f++;
        int el = (int)(f - start);
        int same = el > 0 && nl >= el;
        for (int i = 0; same && i < el; i++)    /* ".jpg" is .JPG too, as cameras write it */
            same = small(name[nl - el + i]) == small(start[i]);
        if (same)
            return 1;
        if (*f == ',')
            f++;
    }
    return 0;
}

static int is_dir_entry(const struct entry *e) { return e->type == FS_TYPE_DIR; }

static int before(const struct entry *a, const struct entry *b)
{
    if (!strcmp(a->name, "..")) return 1;
    if (!strcmp(b->name, "..")) return 0;
    int da = is_dir_entry(a), db = is_dir_entry(b);
    if (da != db) return da;
    return name_compare(a->name, b->name) < 0;
}

static void sort_entries(void)
{
    for (int gap = count / 2; gap > 0; gap /= 2)    /* Shell's sort: there may be thousands */
        for (int i = gap; i < count; i++) {
            struct entry e = entries[i];
            int j = i - gap;
            while (j >= 0 && before(&e, &entries[j])) {
                entries[j + gap] = entries[j];
                j -= gap;
            }
            entries[j + gap] = e;
        }
}

/* Full path of a name in the current folder. */
static void here(const char *name, char *out, size_t sz)
{
    if (!strcmp(path, "/"))
        rat_snprintf(out, sz, "/%s", name);
    else
        rat_snprintf(out, sz, "%s/%s", path, name);
}

static void load_dir(void)
{
    count = sel = top = 0;

    if (strcmp(path, "/") != 0) {
        memcpy(entries[count].name, "..", 3);
        entries[count].type = FS_TYPE_DIR;
        entries[count].size = 0;
        count++;
    }
    struct fs_stat st;
    int64_t h = fs_open(path, FS_READ_ACCESS, 0, &st);
    if (h >= 0) {
        uint64_t idx = 0;
        while (count < MAX_ENTRIES) {
            char nm[FS_NAME_MAX];
            struct fs_stat es;
            int64_t r = fs_list((uint32_t)h, idx, nm, &es);
            if (r < 0)
                break;
            idx = (uint64_t)r + 1;
            if (nm[0] == '.' && !show_hidden)
                continue;
            if (es.type == FS_TYPE_SYMLINK) {   /* shown as what it leads to */
                char full[FS_PATH_MAX];
                struct fs_stat to;
                if (strlen(path) + strlen(nm) + 2 <= sizeof full) {
                    here(nm, full, sizeof full);
                    if (fs_stat(full, &to) >= 0)
                        es = to;
                }
            }
            int dir = es.type == FS_TYPE_DIR;
            if (!dir && mode == MODE_FOLDER)
                continue;                   /* folder mode: directories only */
            if (!dir && !name_matches(nm))
                continue;                   /* filtered out */
            memcpy(entries[count].name, nm, FS_NAME_MAX);
            entries[count].type = es.type;
            entries[count].size = es.size;
            count++;
        }
        fs_close((uint32_t)h);
    }
    sort_entries();
}

/* ------------------------------------------------------------------------ */
/* Navigation and result                                                    */
/* ------------------------------------------------------------------------ */
static void go_up(void)
{
    if (!strcmp(path, "/"))
        return;
    int n = (int)strlen(path);
    if (n > 1 && path[n - 1] == '/') n--;
    while (n > 1 && path[n - 1] != '/') n--;
    char left[FS_NAME_MAX];                 /* the folder we leave: selected after */
    rat_snprintf(left, sizeof left, "%s", path + n);
    size_t ll = strlen(left);
    if (ll && left[ll - 1] == '/') left[ll - 1] = '\0';
    if (n > 1) n--;
    path[n ? n : 1] = '\0';
    if (!path[0]) { path[0] = '/'; path[1] = '\0'; }
    load_dir();
    for (int i = 0; i < count; i++)
        if (!strcmp(entries[i].name, left)) {
            sel = i;
            top = sel - ROWS / 2;           /* in view, near the middle */
            if (top > count - ROWS) top = count - ROWS;
            if (top < 0) top = 0;
            break;
        }
}

static void enter_dir(const char *name)
{
    int n = (int)strlen(path);
    if (n == 1)
        rat_snprintf(path, sizeof(path), "/%s", name);
    else
        rat_snprintf(path + n, sizeof(path) - (size_t)n, "/%s", name);
    load_dir();
}

static void set_field(const char *name)
{
    tf_set(&tf, name);
}

/* Write the chosen path to the output file and ask to close. */
static void choose(const char *chosen)
{
    if (outpath[0]) {
        int64_t h = fs_open(outpath, FS_CREATE | FS_WRITE_ACCESS, 0644, NULL);
        if (h >= 0) {
            fs_truncate((uint32_t)h);
            fs_write((uint32_t)h, 0, chosen, strlen(chosen));
            fs_close((uint32_t)h);
        }
    }
    rc = 0;
    finished = 1;
}

static int is_dir(const char *p)
{
    struct fs_stat st;
    return fs_stat(p, &st) >= 0 && st.type == FS_TYPE_DIR;
}

/* An absolute path without "//", "." and "..", in place. */
static void tidy(char *p)
{
    size_t o = 0;
    for (const char *s = p; *s;) {
        while (*s == '/') s++;
        size_t n = 0;
        while (s[n] && s[n] != '/') n++;
        if (n == 2 && s[0] == '.' && s[1] == '.') {
            while (o && p[--o] != '/') {}
        } else if (n && !(n == 1 && s[0] == '.')) {
            p[o++] = '/';                   /* never past s: it had one too */
            for (size_t i = 0; i < n; i++) p[o++] = s[i];
        }
        s += n;
    }
    if (!o) p[o++] = '/';
    p[o] = '\0';
}

/* Saving to a name that is taken: ask first. A folder of that name: no. */
static int may_write(const char *file, const char *name)
{
    struct fs_stat st;
    if (fs_stat(file, &st) < 0)
        return 1;
    char msg[FS_NAME_MAX + 128];
    if (st.type == FS_TYPE_DIR) {
        rat_snprintf(msg, sizeof msg, _("%s is a folder."), name);
        gfx_error(msg);
        return 0;
    }
    rat_snprintf(msg, sizeof msg, _("%s is there already. Replace it?"), name);
    return gfx_confirm(msg);
}

/* A path typed into the name field, from / or from the folder shown: a
   folder is opened, anything else is the file to save, in a folder that has
   to be there. */
static void accept_path(void)
{
    char full[FS_PATH_MAX], msg[FS_PATH_MAX + 128];
    int from_root = field[0] == '/', slash = field[tf.len - 1] == '/';
    if ((from_root ? 0 : strlen(path) + 1) + tf.len >= sizeof full) {
        gfx_error(_("The name is too long."));
        return;
    }
    if (from_root) rat_snprintf(full, sizeof full, "%s", field);
    else here(field, full, sizeof full);
    tidy(full);
    if (is_dir(full)) {
        rat_snprintf(path, sizeof path, "%s", full);
        tf_set(&tf, "");
        load_dir();
        return;
    }
    size_t at = strlen(full);               /* the name's start, past its '/' */
    while (at && full[at - 1] != '/') at--;
    char dir[FS_PATH_MAX];
    rat_snprintf(dir, sizeof dir, "%s", full);
    if (!slash) dir[at > 1 ? at - 1 : 1] = '\0';
    if (!is_dir(dir)) {
        rat_snprintf(msg, sizeof msg, _("There is no folder %s."), dir);
        gfx_error(msg);
    } else if (may_write(full, full + at)) {
        choose(full);
    }
}

/* The OK action, by mode. */
static void accept(void)
{
    char full[FS_PATH_MAX];
    if (mode == MODE_FOLDER) {
        choose(path);                       /* the current directory */
    } else if (mode == MODE_SAVE) {
        if (tf.len == 0)
            return;                         /* need a name */
        for (const char *p = field; *p; p++)
            if (*p == '/') {
                accept_path();
                return;
            }
        if (strlen(path) + 1 + tf.len >= sizeof full) {
            gfx_error(_("The name is too long."));
            return;
        }
        here(field, full, sizeof full);
        if (may_write(full, field))
            choose(full);
    } else {                                /* MODE_OPEN */
        if (sel < 0 || sel >= count || is_dir_entry(&entries[sel]))
            return;                         /* need a file selected */
        here(entries[sel].name, full, sizeof full);
        choose(full);
    }
}

/* Open or descend the selected row. */
static void activate_sel(void)
{
    if (sel < 0 || sel >= count)
        return;
    struct entry *e = &entries[sel];
    if (!strcmp(e->name, ".."))
        go_up();
    else if (is_dir_entry(e))
        enter_dir(e->name);
    else
        accept();                           /* a file: that is the choice */
}

/* ------------------------------------------------------------------------ */
/* Drawing                                                                  */
/* ------------------------------------------------------------------------ */
/* The right scrollbar's thumb: its top and height within the list track. */
static void sbar_thumb(int *ty, int *th)
{
    if (count <= ROWS) { *ty = HEADER; *th = LIST_H; return; }
    int h = LIST_H * ROWS / count;
    if (h < 16) h = 16;
    *th = h;
    *ty = HEADER + (LIST_H - h) * top / (count - ROWS);
}

static void draw(void)
{
    int sc = gfx_font_scale(&win);

    ui_strip(&win, &T, 0, 0, WIDTH, HEADER, 0);
    gfx_text(&win, 8, 6, path, T.text, sc);

    /* The list, left of the scrollbar. */
    if (sel < top) top = sel;
    if (sel >= top + ROWS) top = sel - ROWS + 1;
    gfx_fill(&win, LIST_X, HEADER, LIST_W, LIST_H, T.field);
    for (int r = 0; r < ROWS; r++) {
        int i = top + r;
        if (i >= count)
            break;
        int y = HEADER + r * ROW;
        struct entry *e = &entries[i];
        int dir = is_dir_entry(e);
        uint32_t fg = T.outlined ? T.text : 0x000000;
        if (i == sel) {
            gfx_fill(&win, LIST_X, y, LIST_W, ROW, T.sel);
            fg = T.onsel;
        }
        ui_badge(&win, &T, LIST_X + 8, y + 4, 12, 10, dir ? T.dir : T.file);
        gfx_text(&win, LIST_X + 28, y + 2, e->name,
                 dir ? (i == sel ? T.onsel : T.dir_text) : fg, sc);
    }

    /* The right scrollbar. */
    gfx_fill(&win, SBAR_X, HEADER, SBAR_W, LIST_H, T.sb_track);
    int ty, th;
    sbar_thumb(&ty, &th);
    if (T.outlined) {                      /* an inked edge, a cream thumb */
        gfx_fill(&win, SBAR_X, HEADER, T.line, LIST_H, T.ink);
        if (count > ROWS) {
            gfx_fill(&win, SBAR_X + T.line, ty, SBAR_W - T.line, th, T.sb_thumb);
            ui_outline(&win, SBAR_X, ty, SBAR_W, th, T.line, T.ink);
        }
    } else {
        gfx_fill(&win, SBAR_X + 2, ty, SBAR_W - 4, th, count > ROWS ? T.sb_thumb : 0xBFC6CE);
    }

    /* The bottom bar. */
    ui_strip(&win, &T, 0, HEIGHT - BOTTOM, WIDTH, BOTTOM, 1);

    if (mode == MODE_FOLDER) {
        char line[96];
        rat_snprintf(line, sizeof line, _("Folder: %s"), path);
        gfx_text(&win, 10, FIELD_Y + 2, line, T.text, sc);
    } else {
        const char *name = _("Name");
        int fx = 8 + gfx_text_width(&win, name, sc) + 8;
        if (fx < 44) fx = 44;
        gfx_text(&win, 8, FIELD_Y + 2, name, T.outlined ? T.text : 0x404850, sc);
        ui_textfield(&win, &T, &tf, fx, FIELD_Y, WIDTH - fx - 8, FIELD_H, sc,
                     mode == MODE_SAVE);    /* a caret where the name is typed */
    }

    /* Buttons. */
    ui_button(&win, &T, CANCEL_X, BTN_Y, BTN_W, BTN_H, cancel_label, 0, sc);
    ui_button(&win, &T, OK_X, BTN_Y, BTN_W, BTN_H, ok_label, 1, sc);

    gfx_show(&win);
}

/* ------------------------------------------------------------------------ */
/* Main                                                                     */
/* ------------------------------------------------------------------------ */
static void key(const struct input_key *k)
{
    if (k->scancode == 0x23 && (k->modifiers & INPUT_MOD_CTRL) && !k->extended) {   /* Ctrl+H */
        static struct entry was;
        int had = sel >= 0 && sel < count;
        if (had) was = entries[sel];
        show_hidden = !show_hidden;
        load_dir();
        for (int i = 0; had && i < count; i++)
            if (!strcmp(entries[i].name, was.name)) {
                sel = i;
                if (sel >= ROWS) top = sel - ROWS + 1;
                break;
            }
        return;
    }
    /* Saving: the name field takes the keys that edit text -- all but Up
       and Down (the list), Enter, Escape, and Backspace in an empty name
       (the folder above). */
    if (mode == MODE_SAVE && k->scancode != 0x1C && k->scancode != 0x01 &&
        !(k->extended && (k->scancode == 0x48 || k->scancode == 0x50)) &&
        !(k->scancode == 0x0E && tf.len == 0)) {
        if (tf_key(&tf, k))
            return;
    }
    if (k->extended) {
        if (k->scancode == 0x48 && sel > 0) sel--;                  /* up */
        else if (k->scancode == 0x50 && sel < count - 1) sel++;     /* down */
        else if (k->scancode == 0x47) sel = 0;                      /* home */
        else if (k->scancode == 0x4F) sel = count - 1;              /* end */
        else return;
        if (mode == MODE_OPEN && sel >= 0 && sel < count && !is_dir_entry(&entries[sel]))
            set_field(entries[sel].name);
        return;
    }
    if (k->scancode == 0x1C) {              /* Enter */
        if (mode == MODE_OPEN && sel >= 0 && sel < count && is_dir_entry(&entries[sel]))
            activate_sel();                 /* Enter on a folder descends */
        else
            accept();
    } else if (k->scancode == 0x01) {       /* Esc: cancel */
        finished = 1;
    } else if (k->scancode == 0x0E) {       /* Backspace (the name is empty) */
        go_up();
    }
}

static void click(int x, int y)
{
    if (y >= BTN_Y && y < BTN_Y + BTN_H) {              /* buttons */
        if (x >= OK_X && x < OK_X + BTN_W) accept();
        else if (x >= CANCEL_X && x < CANCEL_X + BTN_W) finished = 1;
        return;
    }
    if (y >= HEADER && y < HEADER + LIST_H) {           /* the list */
        if (x >= SBAR_X) {                              /* scrollbar: page */
            int ty, th;
            sbar_thumb(&ty, &th);
            if (y < ty) sel = sel - ROWS < 0 ? 0 : sel - ROWS;
            else if (y >= ty + th) sel = sel + ROWS >= count ? count - 1 : sel + ROWS;
            return;
        }
        int row = (y - HEADER) / ROW + top;
        if (row < 0 || row >= count)
            return;
        uint64_t now = gfx_event_ms();
        int same = (row == last_click_row) && (now - last_click_ms < 400);
        sel = row;
        if (mode != MODE_FOLDER && !is_dir_entry(&entries[sel]))
            set_field(entries[sel].name);
        if (same)
            activate_sel();                 /* double-click opens/descends */
        last_click_ms = now;
        last_click_row = row;
    }
}

int main(int argc, char **argv)
{
    if (argc > 1) {
        if (!strcmp(argv[1], "save")) mode = MODE_SAVE;
        else if (!strcmp(argv[1], "folder")) mode = MODE_FOLDER;
        else mode = MODE_OPEN;
    }
    if (argc > 2) rat_snprintf(filter, sizeof filter, "%s", argv[2]);
    if (argc > 3) rat_snprintf(outpath, sizeof outpath, "%s", argv[3]);
    const char *home = rat_getenv("HOME");
    if (argc > 4 && argv[4][0] == '/') rat_snprintf(path, sizeof path, "%s", argv[4]);
    else if (home && is_dir(home)) rat_snprintf(path, sizeof path, "%s", home);
    if (mode == MODE_SAVE && !is_dir(path)) {   /* a file: its folder, its name */
        char *slash = path;
        for (char *p = path; *p; p++)
            if (*p == '/')
                slash = p;
        rat_snprintf(field, sizeof field, "%s", slash + 1);
        slash[slash == path] = '\0';
    }

    textdomain("filedlg");
    const char *title = mode == MODE_SAVE ? _("Save File")
                      : mode == MODE_FOLDER ? _("Choose Folder") : _("Open File");
    ok_label = mode == MODE_SAVE ? _("Save") : (mode == MODE_FOLDER ? _("Choose") : _("Open"));
    cancel_label = _("Cancel");
    ui_theme_load(&T);
    if (gfx_open_modal(&win, WIDTH, HEIGHT, title) < 0)
        return 2;
    gfx_default_font(&win, &uifont);
    {
        int sc0 = gfx_font_scale(&win);
        int w = gfx_text_width(&win, ok_label, sc0) + 24, c = gfx_text_width(&win, cancel_label, sc0) + 24;
        if (w > btn_w) btn_w = w;
        if (c > btn_w) btn_w = c;
    }
    gfx_request_focus(&win);                /* so Save can be typed at once */
    tf_init(&tf, field, sizeof field);
    tf_select_all(&tf);                     /* the one offered: typing replaces it */
    load_dir();
    draw();

    while (!finished) {
        struct gfx_event ev;
        gfx_wait(&win, &ev);
        switch (ev.type) {
        case WIN_EVENT_KEY:
            if (ev.key.pressed) { key(&ev.key); draw(); }
            break;
        case WIN_EVENT_MOUSE:
            if (ev.kind == WIN_MOUSE_WHEEL) {       /* the list: 3 rows a notch */
                int max = count > ROWS ? count - ROWS : 0;
                top += ev.wheel * 3;
                if (top > max) top = max;
                if (top < 0) top = 0;
                if (sel < top) sel = top;
                if (sel >= top + ROWS) sel = top + ROWS - 1;
                if (sel >= count) sel = count > 0 ? count - 1 : 0;
                draw();
            } else if (mode == MODE_SAVE && tf_mouse(&tf, &ev)) {  /* in the name field */
                draw();
            } else if (ev.kind == WIN_MOUSE_PRESS && (ev.buttons & INPUT_BUTTON_LEFT)) {
                click(ev.x, ev.y);
                draw();
            }
            break;
        case WIN_EVENT_CLOSE:
            finished = 1;
            break;
        case WIN_EVENT_LOOK:                    /* the session's theme changed */
            ui_theme_use(&T, ev.theme);
            draw();
            break;
        }
    }
    gfx_close(&win);
    return rc;
}
