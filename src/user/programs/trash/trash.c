/*
 * trash - the trash can.
 *
 * Lists everything under /trash, the files "signed for deletion" (the file
 * browser moves them here instead of destroying them). From here they go for
 * good: 'E' empties the whole trash, Delete removes just the selected item.
 * Deletion is permanent, so emptying asks for a second 'E' to confirm.
 */

#include "rat.h"
#include "gfx.h"
#include "fs.h"
#include "libintl.h"

#define _(s)  gettext(s)

#define TRASH  "/trash"
#define WIDTH  460
#define HEIGHT 340
#define HEADER 26
#define FOOTER 26
#define ROW    18
#define ROWS   ((HEIGHT - HEADER - FOOTER) / ROW)
#define MAX_ENTRIES 2048

struct entry {
    char name[FS_NAME_MAX];
    uint32_t type;
    uint64_t size;
};

static struct gfx_window win;
static struct entry entries[MAX_ENTRIES];
static int count, sel, top;
static int confirming;                      /* 'E' pressed once, waiting for the second */

/* ------------------------------------------------------------------------ */
/* Deleting                                                                 */
/* ------------------------------------------------------------------------ */
/* Remove a path for good: 0, or the error that stopped it. A directory is
   emptied first: fs_delete refuses a non-empty one, so we delete its first
   child until none is left, then it. A symbolic link is deleted itself, never
   what it leads to (so fs_lstat). */
static int64_t rm_recursive(const char *p)
{
    struct fs_stat st;
    int64_t err = fs_lstat(p, &st);
    if (err < 0)
        return err;
    if (st.type == FS_TYPE_DIR) {
        for (;;) {
            int64_t h = fs_open(p, FS_READ_ACCESS, 0, NULL);
            if (h < 0)
                return h;
            char nm[FS_NAME_MAX];
            int64_t r = fs_list((uint32_t)h, 0, nm, NULL);
            fs_close((uint32_t)h);
            if (r < 0)
                break;                      /* empty now */
            char child[FS_PATH_MAX];
            if (strlen(p) + 1 + strlen(nm) >= sizeof child)
                return RAT_ENAMETOOLONG;    /* cut short it could be another file */
            rat_snprintf(child, sizeof(child), "%s/%s", p, nm);
            /* One we may not delete (not ours, say) would be listed first
               again for ever: stop. */
            if ((err = rm_recursive(child)) < 0)
                return err;
        }
    }
    return fs_delete(p);
}

static void load_dir(void)
{
    count = sel = top = 0;
    fs_mkdir(TRASH, 01777);                 /* make it if the drive lacks it */
    int64_t h = fs_open(TRASH, FS_READ_ACCESS, 0, NULL);
    if (h >= 0) {
        uint64_t idx = 0;
        while (count < MAX_ENTRIES) {
            char nm[FS_NAME_MAX];
            struct fs_stat es;
            int64_t r = fs_list((uint32_t)h, idx, nm, &es);
            if (r < 0)
                break;
            memcpy(entries[count].name, nm, FS_NAME_MAX);
            entries[count].type = es.type;
            entries[count].size = es.size;
            count++;
            idx = (uint64_t)r + 1;
        }
        fs_close((uint32_t)h);
    }
}

static void delete_sel(void)
{
    if (sel < 0 || sel >= count)
        return;
    char p[FS_PATH_MAX];
    rat_snprintf(p, sizeof(p), "%s/%s", TRASH, entries[sel].name);
    rm_recursive(p);
    load_dir();
    if (sel >= count) sel = count ? count - 1 : 0;
}

/* Empty everything: delete each entry the last listing found. Walking the
   already-read list (not re-listing after each delete) means an entry we are
   not allowed to remove is skipped, never retried forever. */
static void empty_all(void)
{
    int gone;
    do {
        gone = 0;
        int full = count == MAX_ENTRIES;    /* there may be more than we hold */
        for (int i = 0; i < count; i++) {
            char p[FS_PATH_MAX];
            rat_snprintf(p, sizeof(p), "%s/%s", TRASH, entries[i].name);
            gone += rm_recursive(p) >= 0;
        }
        load_dir();
        gone = full ? gone : 0;
    } while (gone);
}

/* ------------------------------------------------------------------------ */
/* Drawing                                                                  */
/* ------------------------------------------------------------------------ */
static void draw(void)
{
    gfx_fill(&win, 0, 0, WIDTH, HEADER, 0xDDE2E8);
    char head[96];
    rat_snprintf(head, sizeof(head), ngettext("Trash  (%d item)", "Trash  (%d items)", (unsigned long)count),
                 count);
    gfx_text(&win, 8, 6, head, 0x202830, 2);
    gfx_fill(&win, 0, HEADER - 1, WIDTH, 1, 0xA8B0B8);

    if (sel < top) top = sel;
    if (sel >= top + ROWS) top = sel - ROWS + 1;
    gfx_fill(&win, 0, HEADER, WIDTH, HEIGHT - HEADER - FOOTER, 0xFFFFFF);
    if (count == 0)
        gfx_text(&win, 28, HEADER + 10, _("(empty)"), 0x808890, 2);
    for (int r = 0; r < ROWS; r++) {
        int i = top + r;
        if (i >= count)
            break;
        int y = HEADER + r * ROW;
        struct entry *e = &entries[i];
        int dir = e->type == FS_TYPE_DIR;
        uint32_t fg = 0x000000;
        if (i == sel) {
            gfx_fill(&win, 0, y, WIDTH, ROW, 0x3A74C0);
            fg = 0xFFFFFF;
        }
        gfx_fill(&win, 8, y + 4, 12, 10, dir ? 0xE0B040 : 0xB8C0C8);
        gfx_text(&win, 28, y + 2, e->name, dir ? (i == sel ? 0xFFFFFF : 0x204A80) : fg, 2);
    }

    /* Footer: either the confirm prompt (red) or the key hints. */
    gfx_fill(&win, 0, HEIGHT - FOOTER, WIDTH, FOOTER, 0xDDE2E8);
    gfx_fill(&win, 0, HEIGHT - FOOTER, WIDTH, 1, 0xA8B0B8);
    if (confirming)
        gfx_text(&win, 8, HEIGHT - FOOTER + 6,
                 _("Empty the trash for good? Press E again"), 0xC02020, 2);
    else
        /* TRANSLATORS: the keys stay E and Del. */
        gfx_text(&win, 8, HEIGHT - FOOTER + 6,
                 _("E: empty all   Del: delete item"), 0x303840, 2);

    gfx_show(&win);
}

/* ------------------------------------------------------------------------ */
int main(void)
{
    textdomain("trash");
    int r = gfx_open(&win, WIDTH, HEIGHT, _("Trash"));
    if (r < 0) {
        rat_printf("trash: no window: %d\n", r);
        return 1;
    }
    load_dir();
    draw();

    for (;;) {
        struct gfx_event ev;
        gfx_wait(&win, &ev);
        switch (ev.type) {
        case WIN_EVENT_KEY:
            if (!ev.key.pressed)
                break;
            if (ev.key.extended) {
                if (ev.key.scancode == 0x48 && sel > 0) sel--;             /* up */
                else if (ev.key.scancode == 0x50 && sel < count - 1) sel++; /* down */
                else if (ev.key.scancode == 0x47) sel = 0;                 /* home */
                else if (ev.key.scancode == 0x4F) sel = count - 1;         /* end */
                else if (ev.key.scancode == 0x53) {                        /* Delete */
                    confirming = 0;
                    delete_sel();
                } else break;
            } else if (ev.key.ascii == 'e' || ev.key.ascii == 'E') {
                if (confirming) { confirming = 0; empty_all(); }
                else confirming = count > 0;   /* ask once; nothing to confirm if empty */
            } else if (ev.key.scancode == 0x3B) {   /* F1: refresh */
                confirming = 0;
                load_dir();
            } else {
                confirming = 0;
                break;
            }
            draw();
            break;
        case WIN_EVENT_MOUSE:
            if (ev.kind == WIN_MOUSE_PRESS && (ev.buttons & INPUT_BUTTON_LEFT) &&
                ev.y >= HEADER && ev.y < HEIGHT - FOOTER) {
                int row = (ev.y - HEADER) / ROW + top;
                if (row >= 0 && row < count) {
                    sel = row;
                    confirming = 0;
                    draw();
                }
            }
            break;
        case WIN_EVENT_CLOSE:
            gfx_close(&win);
            return 0;
        }
    }
}
