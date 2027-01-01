/*
 * filer - Files, the file browser, on MGF.
 *
 * A window that lists a folder: its path above, the entries in a list view
 * (name, size and last change, the theme's icon for each kind), what is selected in the
 * status bar. Enter or a double click opens a folder, or a file in the app
 * made for it (/bin/open picks the app from the installed packs' file
 * types); ".." or Backspace goes up; Delete moves to the trash. A right
 * click (or the Menu key) brings the menu for an entry or the folder: open,
 * open with, execute, cut / copy / paste, new file or folder, eject a USB
 * stick or disc, properties.
 *
 * Names that start with '.' (settings, mostly) are left out until Ctrl+H or
 * the folder's menu shows them.
 *
 * Several entries can be selected (Shift, Ctrl, Ctrl+A); cut, copy and
 * delete take them all. Cut and copy put their paths on the clipboard
 * (clip.h) and Paste does the work (fileops.c). Paste also makes a file of
 * a text, a picture or a sound that another program copied.
 *
 * filer --test runs the checks at the end of this file (cliptest does).
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "rat.h"
#include "libintl.h"
#include "tz.h"
#include "gfx.h"
#include "fs.h"
#include "clip.h"
#include "fileops.h"
#include "image.h"
#include "uitheme.h"
#include "mgf.h"
#include <rat/usb.h>
#include <rat/ahci.h>

#define _(s)  gettext(s)
#define N_(s) (s)                 /* marked; translated where shown */

#define START_W 580
#define START_H 340

struct entry {
    char name[FS_NAME_MAX];
    uint32_t type;              /* FS_TYPE_*; of a link, what it leads to
                                   (FS_TYPE_SYMLINK: nothing) */
    uint32_t mode;              /* RATFS_MODE_* bits (for the x bit) */
    uint64_t size;
    uint64_t mtime;             /* 0: not known */
};

static struct ui_theme T;               /* the theme, for ui_file_icon */
static char path[FS_PATH_MAX] = "/";
static struct entry *entries;           /* room for `room` of them */
static int count, room, sel;
static int show_hidden;                 /* names that start with '.' too */
static int64_t dir_error;               /* why the folder cannot be read; 0: it was */

static MgfWidget *win, *where, *list, *status;

/* A program file read off the drive to be started (see launch.c). Big enough
   for the largest program we ship. */
static uint8_t image[1024 * 1024];


/* ------------------------------------------------------------------------ */
/* Reading a directory                                                      */
/* ------------------------------------------------------------------------ */
static int is_dir_entry(const struct entry *e) { return e->type == FS_TYPE_DIR; }

/* Order: ".." first, then directories, then files, each by the column the
   user sorted by (the name at first: as people sort, mgf_compare_natural;
   the size; or the last change, folders too), either way round. */
static int sort_col, sort_desc;

static int order(const void *pa, const void *pb)
{
    const struct entry *a = pa, *b = pb;
    int ua = !strcmp(a->name, ".."), ub = !strcmp(b->name, "..");
    if (ua || ub) return ub - ua;
    int da = is_dir_entry(a), db = is_dir_entry(b);
    if (da != db) return db - da;           /* directories first */
    int c = 0;
    if (sort_col == 1 && !da) c = a->size < b->size ? -1 : a->size > b->size;
    if (sort_col == 2) c = a->mtime < b->mtime ? -1 : a->mtime > b->mtime;
    if (!c) c = mgf_compare_natural(a->name, b->name);
    if (!c) c = strcmp(a->name, b->name);
    return sort_desc ? -c : c;
}

static void sort_entries(void)
{
    if (count > 1)
        qsort(entries, (size_t)count, sizeof *entries, order);
}

/* One more entry at the end, or NULL (out of memory). */
static struct entry *more_entry(void)
{
    if (count == room) {
        int n = room ? room * 2 : 256;
        struct entry *e = realloc(entries, (size_t)n * sizeof *e);
        if (!e)
            return NULL;
        entries = e;
        room = n;
    }
    memset(&entries[count], 0, sizeof *entries);
    return &entries[count++];
}

static void load_dir(void)
{
    struct entry *e;
    count = sel = 0;
    dir_error = 0;

    if (strcmp(path, "/") != 0 && (e = more_entry()) != NULL) { /* ".." everywhere but the root */
        memcpy(e->name, "..", 3);
        e->type = FS_TYPE_DIR;
    }

    struct fs_stat st;
    int64_t h = fs_open(path, FS_READ_ACCESS, 0, &st);
    if (h >= 0) {
        uint64_t idx = 0;
        for (;;) {
            char nm[FS_NAME_MAX], full[FS_PATH_MAX];
            struct fs_stat es, to;
            int64_t r = fs_list((uint32_t)h, idx, nm, &es);
            if (r < 0) {
                if (r != RAT_ENOENT)
                    dir_error = r;
                break;
            }
            if (nm[0] == '.' && !show_hidden) {
                idx = (uint64_t)r + 1;
                continue;
            }
            if (!(e = more_entry())) {
                dir_error = RAT_ENOSPC;
                break;
            }
            /* A link is shown and opened as what it leads to. */
            if (es.type == FS_TYPE_SYMLINK && fileops_join(path, nm, full, sizeof full) == 0 && fs_stat(full, &to) == 0)
                es = to;
            memcpy(e->name, nm, FS_NAME_MAX);
            e->type = es.type;
            e->mode = es.mode;
            e->size = es.size;
            e->mtime = es.mtime;
            idx = (uint64_t)r + 1;
        }
        fs_close((uint32_t)h);
    } else {
        dir_error = h;
    }
    sort_entries();
}

/* What went wrong, collected over the entries of one action, and then said
   once: the first by name, the others as a number. */
static char failed_name[FS_NAME_MAX];
static int64_t failed_err;
static int nfailed;
static int testing;                         /* --test: no dialogs */

static void failed(const char *name, int64_t err)
{
    if (nfailed++ == 0) {
        rat_snprintf(failed_name, sizeof failed_name, "%s", name);
        failed_err = err;
    }
}

static void say_failed(const char *what)
{
    if (nfailed && !testing) {
        char more[96] = "", text[FS_NAME_MAX + 400];
        if (nfailed > 1)
            rat_snprintf(more, sizeof more, ngettext("\n(and %d more)", "\n(and %d more)", nfailed - 1), nfailed - 1);
        rat_snprintf(text, sizeof text, "%s\n%s: %s%s", what, failed_name, fileops_error(failed_err), more);
        mgf_message(win, "error", "ok", text);
    }
    nfailed = 0;
}

/* ------------------------------------------------------------------------ */
/* Navigation                                                               */
/* ------------------------------------------------------------------------ */
static void go_up(void)
{
    if (!strcmp(path, "/"))
        return;
    int n = (int)strlen(path);
    if (n > 1 && path[n - 1] == '/')
        n--;
    while (n > 1 && path[n - 1] != '/')
        n--;
    char left[FS_NAME_MAX];                 /* the folder we leave: selected after */
    rat_snprintf(left, sizeof left, "%s", path + n);
    size_t ll = strlen(left);
    if (ll && left[ll - 1] == '/')
        left[ll - 1] = '\0';
    if (n > 1)
        n--;                                /* drop the trailing slash too */
    path[n ? n : 1] = '\0';
    if (!path[0]) { path[0] = '/'; path[1] = '\0'; }
    load_dir();
    for (int i = 0; i < count; i++)
        if (!strcmp(entries[i].name, left)) {
            sel = i;
            break;
        }
}

static void enter_dir(const char *name)
{
    char deeper[FS_PATH_MAX];
    int64_t r = fileops_join(path, name, deeper, sizeof deeper);
    if (r < 0) {
        failed(name, r);
        say_failed(_("That folder cannot be opened."));
        return;
    }
    memcpy(path, deeper, sizeof path);
    load_dir();
}

/* Open the selected entry: a directory is entered, a file does nothing yet. */
static void open_file_sel(int choose);

static void open_sel(void)
{
    if (sel < 0 || sel >= count)
        return;
    struct entry *e = &entries[sel];
    if (!strcmp(e->name, ".."))
        go_up();
    else if (is_dir_entry(e))
        enter_dir(e->name);
    else if (e->type == FS_TYPE_FILE && !(e->mode & 0111))
        open_file_sel(0);                   /* a document: its app opens it */
}

/* The entries an action takes: the selected rows', never "..". Their
   indexes in picked[]; how many. */
static int *picked, npicked;

static int pick(void)
{
    static int have;
    npicked = 0;
    if (have < count) {
        int *p = realloc(picked, (size_t)count * sizeof *p);
        if (!p)
            return 0;
        picked = p;
        have = count;
    }
    for (int r = 0, n = mgf_list_count(list); r < n; r++) {
        int i = (int)(intptr_t)mgf_list_data(list, r);
        if (mgf_list_selected(list, r) && i >= 0 && i < count && strcmp(entries[i].name, ".."))
            picked[npicked++] = i;
    }
    return npicked;
}

static int in_trash(const char *p)
{
    return !strcmp(p, "/trash") || !strncmp(p, "/trash/", 7);
}

/* Delete: move the selected entries to /trash (they are "signed for
   deletion", not purged). The trash app lists what lands here and empties
   it for good. Moving needs write on this directory, the same right
   deleting would. */
static void trash_sel(void)
{
    if (!pick() || in_trash(path))
        return;
    fs_mkdir("/trash", 01777);              /* make it if the drive lacks it */
    for (int k = 0; k < npicked; k++) {
        const struct entry *e = &entries[picked[k]];
        char src[FS_PATH_MAX], dst[FS_PATH_MAX];
        int64_t r = fileops_join(path, e->name, src, sizeof src);
        if (r == 0 && in_trash(src))
            continue;                       /* the trash itself */
        if (r == 0)
            r = fileops_free_name("/trash", e->name, is_dir_entry(e), dst, sizeof dst);
        if (r == 0)
            r = fileops_move(src, dst);
        if (r < 0)
            failed(e->name, r);
    }
    int at = picked[0];
    load_dir();
    sel = at < count ? at : count ? count - 1 : 0;
    say_failed(_("Not everything could be moved to the trash."));
}

/* Full path of an entry (by index) into `out`. */
static void entry_path(int idx, char *out, size_t sz)
{
    if (!strcmp(path, "/"))
        rat_snprintf(out, sz, "/%s", entries[idx].name);
    else
        rat_snprintf(out, sz, "%s/%s", path, entries[idx].name);
}

/* A plain file with any execute bit is runnable. */
static int is_exec(const struct entry *e)
{
    return e->type == FS_TYPE_FILE && (e->mode & 0111);
}

/* Read a program file off the drive and start it, passing a command line:
   `argc` NUL-terminated strings packed into `args` (see sys_spawn_args and
   launch.c). Returns the child pid or a negative error. */
static int64_t spawn_file(const char *prog, const char *args, size_t args_size, uint64_t argc)
{
    struct fs_stat st;
    int64_t f = fs_open(prog, FS_READ_ACCESS, 0, &st);
    if (f < 0)
        return f;
    uint64_t size = st.size, done = 0;
    int64_t result = size > sizeof(image) ? RAT_ENOSPC : (int64_t)size;
    if (!(st.mode & 0111))                  /* not a program: refuse before loading */
        result = RAT_EACCES;
    while (result >= 0 && done < size) {
        int64_t n = fs_read((uint32_t)f, done, image + done, size - done);
        if (n <= 0) { result = n < 0 ? n : RAT_EIO; break; }
        done += (uint64_t)n;
    }
    fs_close((uint32_t)f);
    if (result < 0)
        return result;
    const char *base = prog;                /* name the task after the file */
    for (const char *p = prog; *p; p++)
        if (*p == '/') base = p + 1;
    int64_t pid = sys_spawn_args(image, (size_t)size, base, args, args_size, argc);
    if (pid > 0)
        sys_detach((uint64_t)pid);      /* we never wait for it: free its slot */
    return pid;
}

/* Open the properties window on a path (spawns /bin/props with it as argv). */
static void launch_props(const char *target)
{
    char block[8 + FS_PATH_MAX];
    int n = 6;                              /* "props\0" */
    memcpy(block, "props", 6);
    int tlen = (int)strlen(target) + 1;
    memcpy(block + n, target, (size_t)tlen);
    n += tlen;
    spawn_file("/bin/props", block, (size_t)n, 2);
}

/* Open the selected file in its app: /bin/open <path>, or with `choose`,
   /bin/open --choose <path> (the "Open with" dialog, even if a choice is
   remembered). open reports by itself when no app takes the file. */
static void open_file_sel(int choose)
{
    if (sel < 0 || sel >= count)
        return;
    char target[FS_PATH_MAX];
    entry_path(sel, target, sizeof(target));
    char block[24 + FS_PATH_MAX];
    int n = 0, argc = 0;
    const char *args[3] = { "open", choose ? "--choose" : 0, target };
    for (int a = 0; a < 3; a++) {
        if (!args[a]) continue;
        int t = (int)strlen(args[a]) + 1;
        memcpy(block + n, args[a], (size_t)t);
        n += t;
        argc++;
    }
    spawn_file("/bin/open", block, (size_t)n, (uint64_t)argc);
}

/* Execute the selected file (argv = just its own name). */
static void execute_sel(void)
{
    if (sel < 0 || sel >= count || !is_exec(&entries[sel]))
        return;
    char src[FS_PATH_MAX];
    entry_path(sel, src, sizeof src);
    char argv0[FS_NAME_MAX + 1];
    int len = (int)strlen(entries[sel].name) + 1;
    memcpy(argv0, entries[sel].name, (size_t)len);
    spawn_file(src, argv0, (size_t)len, 1);
}

/* ------------------------------------------------------------------------ */
/* Clipboard: Cut / Copy / Paste (through the clip server)                   */
/* ------------------------------------------------------------------------ */
/* Put the selected entries on the clipboard. */
static void clip_sel(uint32_t kind)
{
    static char paths[CLIP_LIST_MAX];
    size_t n = 0;
    if (!pick())
        return;
    int64_t r = npicked > CLIP_FILES_MAX ? RAT_ENOSPC : 0;
    for (int k = 0; k < npicked && r == 0; k++) {
        char p[FS_PATH_MAX];
        r = fileops_join(path, entries[picked[k]].name, p, sizeof p);
        size_t l = strlen(p) + 1;
        if (r == 0 && n + l > sizeof paths)
            r = RAT_ENOSPC;
        if (r == 0) {
            memcpy(paths + n, p, l);
            n += l;
        }
    }
    if (r == 0)
        r = clip_set_files(kind, paths, n);
    if (r < 0 && !testing)
        mgf_message(win, "error", "ok", r == RAT_ENOSPC
                    ? _("That is too much for the clipboard: it holds 256 files or folders at once.")
                    : _("There is no clipboard."));
}

static char pasted[FS_NAME_MAX];            /* the last thing pasted: selected after */

/* Files and folders: a copy duplicates, a cut moves. What could not be
   moved stays on the clipboard, still cut. */
static void paste_files(const char *destdir, struct clip_data *d)
{
    static char left[CLIP_LIST_MAX];
    size_t nleft = 0;
    int cut = d->info.kind == CLIP_KIND_CUT;
    for (const char *src = NULL; (src = clip_next_path(d, src)) != NULL;) {
        const char *base = fileops_base(src);
        struct fs_stat st;
        char dst[FS_PATH_MAX], home[FS_PATH_MAX];
        rat_snprintf(home, sizeof home, "%s", src);      /* the folder it is in */
        home[base - src > 1 ? base - src - 1 : 1] = '\0';
        int64_t r = fs_lstat(src, &st);
        if (r == 0 && cut && !strcmp(home, destdir))
            continue;                       /* moved to where it is: done */
        if (r == 0 && !*base)
            r = RAT_ELOOP;                  /* "/" itself */
        if (r == 0 && st.type == FS_TYPE_DIR && fileops_inside(destdir, src))
            r = RAT_ELOOP;
        if (r == 0)
            r = fileops_free_name(destdir, base, st.type == FS_TYPE_DIR, dst, sizeof dst);
        if (r == 0)
            r = cut ? fileops_move(src, dst) : fileops_copy(src, dst);
        if (r < 0) {
            failed(base, r);
            memcpy(left + nleft, src, strlen(src) + 1);
            nleft += strlen(src) + 1;
        } else {
            rat_snprintf(pasted, sizeof pasted, "%s", fileops_base(dst));
        }
    }
    /* One cut, one paste, unless something else was copied meanwhile. */
    if (cut && clip_clear(d->info.serial) == 0 && nleft)
        clip_set_files(CLIP_KIND_CUT, left, nleft);
    say_failed(cut ? _("Not everything could be moved.") : _("Not everything could be copied."));
}

/* A text, a picture or a sound: a new file of it. */
static void paste_data(const char *destdir, const struct clip_data *d)
{
    const char *name = d->info.kind == CLIP_KIND_TEXT ? _("Pasted text.txt")
                     : d->info.kind == CLIP_KIND_IMAGE ? _("Pasted picture.png") : _("Pasted sound.wav");
    char dst[FS_PATH_MAX];
    int64_t r = fileops_free_name(destdir, name, 0, dst, sizeof dst);
    if (r == 0) {
        int64_t h = fs_open(dst, FS_CREATE | FS_WRITE_ACCESS, 0644, NULL);
        r = h < 0 ? h : 0;
        if (h >= 0 && d->info.kind != CLIP_KIND_IMAGE)
            for (uint64_t at = 0; at < d->info.size && r >= 0;) {
                uint64_t n = d->info.size - at < FS_DATA_MAX ? d->info.size - at : FS_DATA_MAX;
                int64_t w = fs_write((uint32_t)h, at, (const char *)d->data + at, n);
                r = w == (int64_t)n ? 0 : w < 0 ? w : RAT_ENOSPC;
                at += n;
            }
        if (h >= 0)
            fs_close((uint32_t)h);
        if (r == 0 && d->info.kind == CLIP_KIND_IMAGE) {
            int e = image_save_png(dst, (int)d->info.width, (int)d->info.height, d->pixels, 0);
            r = e == 0 ? 0 : e == IMAGE_EWRITE ? RAT_ENOSPC : RAT_EIO;
        }
        if (r < 0 && h >= 0)
            fs_delete(dst);
    }
    if (r < 0)
        failed(name, r);
    else
        rat_snprintf(pasted, sizeof pasted, "%s", fileops_base(dst));
    say_failed(_("The clipboard could not be pasted."));
}

/* Paste the clipboard into destdir. */
static void do_paste(const char *destdir)
{
    struct clip_data d;
    int64_t kind = clip_open(&d, CLIP_KIND_ANY);
    if (kind <= 0)
        return;                             /* nothing there */
    pasted[0] = '\0';
    if (kind == CLIP_KIND_COPY || kind == CLIP_KIND_CUT)
        paste_files(destdir, &d);
    else
        paste_data(destdir, &d);
    clip_close(&d);
    load_dir();
    if (!strcmp(destdir, path) && pasted[0])
        for (int i = 0; i < count; i++)
            if (!strcmp(entries[i].name, pasted)) { sel = i; break; }
}

/* The removable disk a mount point's volume is on, "usb0" or "cd0": 1,
   or 0 when `p` is not the top of a USB stick's volume or a disc (only
   /mnt/<name> can be). */
static int usb_disk_of(const char *p, char *disk, size_t n)
{
    if (memcmp(p, "/mnt/", 5) || !p[5])
        return 0;
    for (const char *c = p + 5; *c; c++)
        if (*c == '/')
            return 0;
    struct fs_statfs sf;
    if (fs_statfs(p, &sf) < 0)
        return 0;
    size_t k = !memcmp(sf.device, "usb", 3) ? 3 : !memcmp(sf.device, "cd", 2) ? 2 : 0;
    if (!k)
        return 0;
    size_t start = k;                       /* "usb0p1" -> "usb0" */
    while (sf.device[k] >= '0' && sf.device[k] <= '9')
        k++;
    if (k == start || k >= n)
        return 0;
    memcpy(disk, sf.device, k);
    disk[k] = '\0';
    return 1;
}

/* Eject the USB stick or disc under `p` (usbstor or satacd does it for
   the user at the screen); then back to /mnt, where it was. */
static void eject_at(const char *p)
{
    char disk[16];
    if (!usb_disk_of(p, disk, sizeof disk))
        return;
    int disc = disk[0] == 'c';
    int64_t svc = sys_lookup(disc ? SATACD_NAME : USBSTOR_NAME);
    struct usbstor_request rq = { .op = USBSTOR_EJECT };
    rat_snprintf(rq.disk, sizeof rq.disk, "%s", disk);
    int64_t status = RAT_ENOENT;
    if (svc >= 0) {
        int64_t n = sys_call((uint64_t)svc, &rq, sizeof rq, &status, sizeof status);
        if (n < (int64_t)sizeof status)
            status = n < 0 ? n : RAT_EIO;
    }
    if (status == 0) {
        gfx_info(disc ? _("The disc can be taken out.") : _("The USB stick can be pulled out."));
    } else {
        if (disc)
            gfx_error(status == RAT_EBUSY ? _("Files on the disc are open: close the programs using them, then eject it again.") :
                      status == RAT_EPERM ? _("Only the user at the screen may eject the disc.") :
                                            _("The disc could not be ejected."));
        else
            gfx_error(status == RAT_EBUSY ? _("Files on the USB stick are open: close the programs using them, then eject it again.") :
                      status == RAT_EPERM ? _("Only the user at the screen may eject the USB stick.") :
                                            _("The USB stick could not be ejected."));
        return;
    }
    size_t pl = strlen(p);
    if (!memcmp(path, p, pl) && (path[pl] == '\0' || path[pl] == '/')) {  /* we were on it */
        rat_snprintf(path, sizeof path, "/mnt");
        sel = 0;
    }
    load_dir();
}


/* ------------------------------------------------------------------------ */
/* The window                                                               */
/* ------------------------------------------------------------------------ */
/* The entry a list row shows. */
static int row_entry(int row)
{
    return row < 0 ? -1 : (int)(intptr_t)mgf_list_data(list, row);
}

static void show_selection(void)
{
    char info[FS_NAME_MAX + 160];
    if (dir_error && pick() < 1) {
        rat_snprintf(info, sizeof info, _("This folder cannot be read: %s"), fileops_error(dir_error));
        mgf_statusbar_message(status, info);
        return;
    }
    if (pick() > 1) {
        uint64_t bytes = 0;
        int folders = 0;
        for (int k = 0; k < npicked; k++) {
            if (is_dir_entry(&entries[picked[k]])) folders++;
            else bytes += entries[picked[k]].size;
        }
        char size[32];
        rat_snprintf(info, sizeof info, ngettext("%d selected", "%d selected", npicked), npicked);
        size_t n = strlen(info);
        if (folders < npicked)
            rat_snprintf(info + n, sizeof info - n, "   %s", intl_size(size, sizeof size, bytes));
    } else if (sel >= 0 && sel < count) {
        struct entry *e = &entries[sel];
        if (is_dir_entry(e))
            rat_snprintf(info, sizeof(info), _("%s%s   directory"),
                         e->name, !strcmp(e->name, "..") ? _(" (up)") : "");
        else {
            char size[32];
            rat_snprintf(info, sizeof(info), "%s   %s", e->name,
                         intl_size(size, sizeof size, e->size));
        }
    } else {
        rat_snprintf(info, sizeof(info), "%s", _("empty"));
    }
    mgf_statusbar_message(status, info);
}

/* For a theme without file icons: a box, yellow for a folder, grey for a
   file, as the theme's other marks are. */
static uint8_t box_icon[2][16 * 16 * 4];
static int box_made[2];

static const uint8_t *fallback_icon(int dir)
{
    uint8_t *px = box_icon[dir];
    if (box_made[dir]) return px;
    box_made[dir] = 1;
    uint32_t fill = dir ? 0xE8C050 : 0xB8C0C8, edge = dir ? 0x9A7A20 : 0x707880;
    for (int y = 0; y < 16; y++)
        for (int x = 0; x < 16; x++) {
            uint8_t *p = px + (y * 16 + x) * 4;
            int in = x >= 2 && x < 14 && y >= 3 && y < 13;
            int rim = in && (x == 2 || x == 13 || y == 3 || y == 12);
            uint32_t c = rim ? edge : fill;
            p[0] = (uint8_t)(c >> 16); p[1] = (uint8_t)(c >> 8); p[2] = (uint8_t)c;
            p[3] = in ? 255 : 0;
        }
    return px;
}

/* Fill the list from entries[] (the folder just read), sel current. (Each
   row added may change the list's current row, and on_changed with it:
   sel is kept first.) */
static void refill(void)
{
    int want = sel;
    mgf_set_text(where, path);
    mgf_list_clear(list);
    for (int i = 0; i < count; i++) {
        struct entry *e = &entries[i];
        int row = mgf_list_add(list, e->name);
        mgf_list_set_data(list, row, (void *)(intptr_t)i);
        if (!is_dir_entry(e)) {
            char size[32];
            mgf_list_set_cell(list, row, 1, intl_size(size, sizeof size, e->size));
        }
        if (e->mtime) {
            char when[48];
            struct intl_time it;
            intl_time_from_unix((unsigned long long)tz_local((int64_t)e->mtime), &it);
            mgf_list_set_cell(list, row, 2, intl_strftime(when, sizeof when, "%x %R", &it));
        }
        const struct theme_image *ic = ui_file_icon(e->name, is_dir_entry(e), is_exec(e), 16);
        if (ic) mgf_list_set_icon(list, row, ic->rgba, ic->width, ic->height);
        else mgf_list_set_icon(list, row, fallback_icon(is_dir_entry(e)), 16, 16);
    }
    sel = want;
    if (count) mgf_list_set_current(list, sel >= 0 && sel < count ? sel : 0);
    show_selection();
}

/* Do something to the current entry, then show the folder as it is now. */
static void act(void (*fn)(void))
{
    sel = row_entry(mgf_list_current(list));
    fn();
    refill();
}

static void on_activated(MgfWidget *w, void *d) { (void)w; (void)d; act(open_sel); }

static void on_changed(MgfWidget *w, void *d)
{
    (void)w; (void)d;
    sel = row_entry(mgf_list_current(list));
    show_selection();
}

/* A header click: the list sorted its rows; sort entries[] our way instead
   (".." and the folders first), by that column. */
static void on_sorted(MgfWidget *w, void *d)
{
    (void)w; (void)d;
    int desc;
    sort_col = mgf_list_sort_column(list, &desc);
    if (sort_col < 0) sort_col = 0;
    sort_desc = desc;
    int keep = row_entry(mgf_list_current(list));
    char name[FS_NAME_MAX] = "";
    if (keep >= 0) memcpy(name, entries[keep].name, FS_NAME_MAX);
    sort_entries();
    sel = 0;
    for (int i = 0; i < count; i++)
        if (!strcmp(entries[i].name, name)) { sel = i; break; }
    refill();
}

static void key_up(MgfWidget *w, void *d) { (void)w; (void)d; act(go_up); }
static void key_delete(MgfWidget *w, void *d) { (void)w; (void)d; act(trash_sel); }
static void key_reload(MgfWidget *w, void *d)
{
    (void)w; (void)d;
    char name[FS_NAME_MAX] = "";
    int cur = row_entry(mgf_list_current(list));
    if (cur >= 0) memcpy(name, entries[cur].name, FS_NAME_MAX);
    load_dir();
    for (int i = 0; i < count; i++)
        if (!strcmp(entries[i].name, name)) { sel = i; break; }
    refill();
}
static void key_hidden(MgfWidget *w, void *d)
{
    show_hidden = !show_hidden;
    key_reload(w, d);
}
static void paste_here(void) { do_paste(path); }
static void key_cut(MgfWidget *w, void *d) { (void)w; (void)d; clip_sel(CLIP_KIND_CUT); }
static void key_copy(MgfWidget *w, void *d) { (void)w; (void)d; clip_sel(CLIP_KIND_COPY); }
static void key_paste(MgfWidget *w, void *d) { (void)w; (void)d; act(paste_here); }

static void key_all(MgfWidget *w, void *d)
{
    (void)w; (void)d;
    for (int r = 0, n = mgf_list_count(list); r < n; r++) {
        int i = row_entry(r);
        mgf_list_select(list, r, i >= 0 && strcmp(entries[i].name, "..") != 0);
    }
    show_selection();
}

/* New file / New folder: ask for a name, make it, select it. */
static void new_entry(int make_dir)
{
    char name[FS_NAME_MAX];
    if (mgf_input(win, make_dir ? _("New folder") : _("New file"), "", name, sizeof name) != 0 ||
        !name[0])
        return;
    if (strchr(name, '/')) {                    /* a name has no '/' */
        mgf_message(win, "error", "ok", _("A name cannot hold a '/'."));
        return;
    }
    char full[FS_PATH_MAX];
    int64_t r = fileops_join(path, name, full, sizeof full);
    if (r == 0 && make_dir) {
        r = fs_mkdir(full, 0755);
    } else if (r == 0) {
        r = fs_open(full, FS_CREATE | FS_WRITE_ACCESS, 0644, NULL);
        if (r >= 0)
            fs_close((uint32_t)r);
    }
    if (r < 0 && r != RAT_EEXIST) {
        failed(name, r);
        say_failed(_("It could not be made."));
    } else if (name[0] == '.') {
        show_hidden = 1;                        /* to be seen */
    }
    load_dir();
    for (int i = 0; i < count; i++)             /* land the selection on the new entry */
        if (!strcmp(entries[i].name, name)) { sel = i; break; }
    refill();
}

/* ---- The context menu ------------------------------------------------- */

enum {                                  /* what a menu row does */
    ACT_OPEN, ACT_OPENWITH, ACT_EXECUTE, ACT_DELETE,
    ACT_CUT, ACT_COPY, ACT_PASTE, ACT_PASTE_INTO, ACT_EJECT,
    ACT_NEWFILE, ACT_NEWFOLDER, ACT_PROPS, ACT_HIDDEN,
};

static MgfMenu *menu;                   /* the one shown (freed at the next) */
static int menu_target;                 /* the entry it acts on, or -1: the folder */

static void menu_invoke(MgfMenuItem *it, void *data)
{
    (void)it;
    int act_id = (int)(intptr_t)data, idx = menu_target;
    if (idx >= 0)
        sel = idx;                          /* the action works on this entry */
    char p[FS_PATH_MAX];
    if (idx >= 0) entry_path(idx, p, sizeof p);
    else rat_snprintf(p, sizeof p, "%s", path);
    switch (act_id) {
    case ACT_OPEN:       open_sel();                 break;
    case ACT_OPENWITH:   open_file_sel(1);           break;
    case ACT_EXECUTE:    execute_sel();              break;
    case ACT_DELETE:     trash_sel();                break;
    case ACT_CUT:        clip_sel(CLIP_KIND_CUT);    return;
    case ACT_COPY:       clip_sel(CLIP_KIND_COPY);   return;
    case ACT_PASTE:      do_paste(path);             break;  /* into this folder */
    case ACT_PASTE_INTO: do_paste(p);                break;  /* into the folder at hand */
    case ACT_EJECT:      eject_at(p);                break;
    case ACT_NEWFILE:    new_entry(0);               return;
    case ACT_NEWFOLDER:  new_entry(1);               return;
    case ACT_PROPS:      launch_props(p);            return;
    case ACT_HIDDEN:     key_hidden(NULL, NULL);     return;
    }
    refill();
}

static void on_context(MgfWidget *w, void *d)
{
    (void)d;
    int x, y;
    mgf_context_pos(w, &x, &y);
    /* Over a row: that entry (the list made it current); below them: the folder. */
    int idx = row_entry(mgf_list_row_at(list, x, y));
    if (menu) mgf_menu_free(menu);
    menu = mgf_menu_new();
    menu_target = idx;
#define ADD(txt, a) mgf_menu_add(menu, _(txt), NULL, menu_invoke, (void *)(intptr_t)(a))
    if (idx < 0) {                          /* empty area: acts on the folder */
        ADD(N_("New file"),   ACT_NEWFILE);
        ADD(N_("New folder"), ACT_NEWFOLDER);
        ADD(N_("Paste"),      ACT_PASTE);
        MgfMenuItem *it = mgf_menu_add(menu, _("Show hidden files"), "Ctrl+H", menu_invoke,
                                       (void *)(intptr_t)ACT_HIDDEN);
        mgf_menu_item_set_checkable(it, 1);
        mgf_menu_item_set_checked(it, show_hidden);
        ADD(N_("Properties"), ACT_PROPS);
        char disk[16];
        if (usb_disk_of(path, disk, sizeof disk))
            ADD(N_("Eject"),  ACT_EJECT);   /* the top of a USB stick */
    } else if (pick() > 1) {                /* several: what takes them all */
        ADD(N_("Cut"),        ACT_CUT);
        ADD(N_("Copy"),       ACT_COPY);
        ADD(N_("Delete"),     ACT_DELETE);
    } else if (!strcmp(entries[idx].name, "..")) {
        ADD(N_("Open"),       ACT_OPEN);        /* the parent link: only go up */
    } else if (is_exec(&entries[idx])) {    /* an executable file */
        ADD(N_("Execute"),    ACT_EXECUTE);
        ADD(N_("Cut"),        ACT_CUT);
        ADD(N_("Copy"),       ACT_COPY);
        ADD(N_("Delete"),     ACT_DELETE);
        ADD(N_("Properties"), ACT_PROPS);
    } else if (entries[idx].type == FS_TYPE_DIR) {      /* a folder */
        char p[FS_PATH_MAX], disk[16];
        entry_path(idx, p, sizeof p);
        int usb = usb_disk_of(p, disk, sizeof disk);   /* a USB stick in /mnt */
        ADD(N_("Open"),       ACT_OPEN);
        if (usb)
            ADD(N_("Eject"),  ACT_EJECT);
        ADD(N_("Cut"),        ACT_CUT);
        ADD(N_("Copy"),       ACT_COPY);
        ADD(N_("Paste into"), ACT_PASTE_INTO);
        if (!usb)
            ADD(N_("Delete"), ACT_DELETE);
        ADD(N_("Properties"), ACT_PROPS);
    } else {                                 /* a plain file */
        ADD(N_("Open"),       ACT_OPEN);
        ADD(N_("Open with..."), ACT_OPENWITH);
        ADD(N_("Cut"),        ACT_CUT);
        ADD(N_("Copy"),       ACT_COPY);
        ADD(N_("Delete"),     ACT_DELETE);
        ADD(N_("Properties"), ACT_PROPS);
    }
#undef ADD
    mgf_menu_popup(menu, w, x, y);
}

/* ---- filer --test ------------------------------------------------------ */

/* In a folder of its own in /tmp, with the window but no hands: the rows
   are selected and the shortcuts' functions called. Needs a clipboard. */

#define TDIR "/tmp/filertest"
static int test_failures;

static void check(int ok, const char *what)
{
    printf("filer: %s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) test_failures++;
}

static void put_file(const char *p, const char *text)
{
    int64_t h = fs_open(p, FS_CREATE | FS_WRITE_ACCESS, 0644, NULL);
    if (h < 0) return;
    fs_write((uint32_t)h, 0, text, strlen(text));
    fs_close((uint32_t)h);
}

static int holds(const char *p, const char *text)
{
    char b[64];
    struct fs_stat st;
    int64_t h = fs_open(p, FS_READ_ACCESS, 0, &st);
    if (h < 0) return 0;
    int64_t n = st.size < sizeof b ? fs_read((uint32_t)h, 0, b, sizeof b) : -1;
    fs_close((uint32_t)h);
    return n == (int64_t)strlen(text) && !memcmp(b, text, (size_t)n);
}

static int there(const char *p) { struct fs_stat st; return fs_lstat(p, &st) == 0; }

static void go_to(const char *dir)
{
    rat_snprintf(path, sizeof path, "%s", dir);
    load_dir();
    refill();
}

/* Select these names (NULL ends them) and no others. */
static void choose(const char *const *names)
{
    for (int r = 0; r < mgf_list_count(list); r++) {
        int on = 0;
        for (int k = 0; names[k]; k++)
            on |= !strcmp(entries[row_entry(r)].name, names[k]);
        mgf_list_select(list, r, on);
    }
}
#define CHOOSE(...) choose((const char *const[]){ __VA_ARGS__, NULL })

static int self_test(void)
{
    struct clip_info in;
    fileops_remove(TDIR);
    fs_mkdir(TDIR, 0755);
    fs_mkdir(TDIR "/a", 0755);
    fs_mkdir(TDIR "/a/tree", 0755);
    fs_mkdir(TDIR "/b", 0755);
    put_file(TDIR "/a/one.txt", "1");
    put_file(TDIR "/a/two", "22");
    put_file(TDIR "/a/tree/three", "333");
    put_file(TDIR "/a/kept", "k");

    go_to(TDIR "/a");
    key_all(NULL, NULL);
    check(pick() == 4, "Ctrl+A selects all but ..");
    CHOOSE("one.txt", "two", "tree");
    key_copy(NULL, NULL);
    check(clip_get_info(&in) == 0 && in.kind == CLIP_KIND_COPY && in.count == 3 && pick() == 3,
          "Ctrl+C with three selected, which stay selected");
    go_to(TDIR "/b");
    key_paste(NULL, NULL);
    check(holds(TDIR "/b/one.txt", "1") && holds(TDIR "/b/two", "22") && holds(TDIR "/b/tree/three", "333") &&
          !there(TDIR "/b/kept") && there(TDIR "/a/one.txt"), "Ctrl+V copies the three, a folder with what is in it");
    key_paste(NULL, NULL);
    check(holds(TDIR "/b/one-copy.txt", "1") && holds(TDIR "/b/two-copy", "22") && there(TDIR "/b/tree-copy/three"),
          "... and again beside them, the extension kept");

    go_to(TDIR "/a");
    CHOOSE("one.txt", "two");
    key_cut(NULL, NULL);
    key_paste(NULL, NULL);
    check(there(TDIR "/a/one.txt") && there(TDIR "/a/two") && !there(TDIR "/a/two-copy"),
          "cut and pasted where they are: nothing changes");
    CHOOSE("one.txt", "two");
    key_cut(NULL, NULL);
    fs_delete(TDIR "/a/two");
    fs_mkdir(TDIR "/c", 0755);
    go_to(TDIR "/c");
    key_paste(NULL, NULL);
    check(holds(TDIR "/c/one.txt", "1") && !there(TDIR "/a/one.txt"), "a cut moves what it can");
    struct clip_data d;
    check(clip_open(&d, CLIP_KIND_CUT) == CLIP_KIND_CUT && d.info.count == 1 &&
          !strcmp(d.data, TDIR "/a/two"), "... and what failed stays cut");
    clip_close(&d);
    CHOOSE("one.txt");
    key_cut(NULL, NULL);
    go_to(TDIR "/b");
    key_paste(NULL, NULL);
    check(there(TDIR "/b/one-copy2.txt") && clip_get_info(&in) == 0 && in.kind == CLIP_KIND_NONE,
          "one cut, one paste: then the clipboard is empty");

    go_to(TDIR "/a");
    CHOOSE("tree");
    key_copy(NULL, NULL);
    go_to(TDIR "/a/tree");
    key_paste(NULL, NULL);
    check(!there(TDIR "/a/tree/tree"), "a folder does not go into itself");

    go_to(TDIR "/c");
    clip_set_text("some text", 9);
    key_paste(NULL, NULL);
    check(count == 2 && holds(TDIR "/c/Pasted text.txt", "some text"), "a text becomes a file");
    static const uint8_t px[2 * 1 * 4] = { 255, 0, 0, 255, 0, 0, 255, 128 };
    clip_set_image(px, 2, 1, 0);
    key_paste(NULL, NULL);
    int err;
    struct image *im = image_load(TDIR "/c/Pasted picture.png", &err);
    check(im && im->width == 2 && im->height == 1 && !memcmp(im->pixels, px, sizeof px), "a picture becomes a PNG");
    if (im) image_free(im);

    /* Links: copied as links, opened as what they lead to. */
    fs_mkdir(TDIR "/l", 0755);
    fs_mkdir(TDIR "/l/sub", 0755);
    put_file(TDIR "/l/sub/file", "f");
    fs_symlink("..", TDIR "/l/sub/up");         /* the folder it is in */
    fs_symlink("nowhere", TDIR "/l/sub/gone");
    fs_symlink("sub", TDIR "/l/way");
    struct fs_stat ls;
    check(fileops_copy(TDIR "/l/sub", TDIR "/l/sub2") == 0 && holds(TDIR "/l/sub2/file", "f") &&
          fs_lstat(TDIR "/l/sub2/up", &ls) == 0 && ls.type == FS_TYPE_SYMLINK && there(TDIR "/l/sub2/gone"),
          "a folder with links in it is copied, the links as links");
    go_to(TDIR "/l");
    for (int i = 0; i < count; i++)
        if (!strcmp(entries[i].name, "way")) sel = i;
    open_sel();
    check(!strcmp(path, TDIR "/l/way") && count == 4, "a link to a folder opens it");
    fileops_remove(TDIR "/l/way");
    check(holds(TDIR "/l/sub/file", "f"), "a link deleted: what it led to stays");

    check(fileops_move("/dev", TDIR "/dev") == RAT_EBUSY && there("/dev/null") && !there(TDIR "/dev"),
          "a mounted volume is not moved");

    /* Pasting over: a private file's copy stays private. */
    put_file(TDIR "/b/secret", "s");
    fs_chmod(TDIR "/b/secret", 0600);
    check(fileops_copy(TDIR "/b/secret", TDIR "/b/secret2") == 0 &&
          fs_stat(TDIR "/b/secret2", &ls) == 0 && (ls.mode & 0777) == 0600, "a private file's copy is private");

    fs_mkdir(TDIR "/many", 0755);
    for (int i = 0; i < 700; i++) {
        char p[64];
        rat_snprintf(p, sizeof p, TDIR "/many/f%d", i);
        put_file(p, "");
    }
    go_to(TDIR "/many");
    key_all(NULL, NULL);
    check(count == 701 && pick() == 700 && !strcmp(entries[1].name, "f0") && !strcmp(entries[700].name, "f699"),
          "a folder of 700 files is shown whole, in order");

    fs_mkdir(TDIR "/names", 0755);
    put_file(TDIR "/names/.conf", "");
    put_file(TDIR "/names/zene", "");
    put_file(TDIR "/names/\xC3\x93ra", "");         /* Ora, with an accent */
    put_file(TDIR "/names/alma", "");
    go_to(TDIR "/names");
    check(count == 4 && !strcmp(entries[1].name, "alma") && !strcmp(entries[2].name, "\xC3\x93ra"),
          "an accented name sorts with its plain letter, a hidden one is not shown");
    sel = 3;
    refill();
    key_hidden(NULL, NULL);
    check(count == 5 && !strcmp(entries[1].name, ".conf") && sel == 4, "Ctrl+H shows it, and keeps the selection");
    key_hidden(NULL, NULL);
    check(count == 4 && sel == 3, "... and hides it again");

    char longdir[FS_PATH_MAX], out[FS_PATH_MAX];
    memset(longdir, 'x', sizeof longdir);
    longdir[0] = '/';
    longdir[sizeof longdir - 3] = '\0';
    check(fileops_join(longdir, "abc", out, sizeof out) == RAT_ENAMETOOLONG, "a path too long is refused, not cut");

    char t1[FS_PATH_MAX], t2[FS_PATH_MAX];
    put_file(TDIR "/b/filertest-x", "x");
    fileops_free_name("/trash", "filertest-x", 0, t1, sizeof t1);
    go_to(TDIR "/b");
    CHOOSE("filertest-x");
    key_delete(NULL, NULL);
    put_file(TDIR "/b/filertest-x", "y");
    fileops_free_name("/trash", "filertest-x", 0, t2, sizeof t2);
    go_to(TDIR "/b");
    CHOOSE("filertest-x");
    key_delete(NULL, NULL);
    check(!there(TDIR "/b/filertest-x") && there(TDIR "/b/two") && holds(t1, "x") && holds(t2, "y"),
          "Delete moves to the trash, beside a namesake there");
    fileops_remove(t1);
    fileops_remove(t2);

    fileops_remove(TDIR);
    check(!there(TDIR), "a folder and all in it removed");
    printf(test_failures ? "filer: %d FAILED\n" : "filer: all passed\n", test_failures);
    return test_failures != 0;
}

int main(int argc, char **argv)
{
    /* Optional first argument: an absolute path to open in, e.g. a folder
       the desktop was told to open. Else the user's home, or "/". */
    testing = argc > 1 && !strcmp(argv[1], "--test");
    const char *home = getenv("HOME");
    struct stat at;
    if (!testing && home && home[0] == '/' && strlen(home) < sizeof(path) &&
        stat(home, &at) == 0 && S_ISDIR(at.st_mode))
        strcpy(path, home);
    if (argc > 1 && argv[1][0] == '/' && strlen(argv[1]) < sizeof(path)) {
        memcpy(path, argv[1], strlen(argv[1]) + 1);
        int n = (int)strlen(path);          /* drop a trailing slash (but keep "/") */
        if (n > 1 && path[n - 1] == '/')
            path[n - 1] = '\0';
    }

    ui_theme_load(&T);
    textdomain("filer");
    mgf_init(argc, argv);
    win = mgf_window(_("Files"), START_W, START_H, MGF_RESIZABLE);
    if (!win) {
        fprintf(stderr, "filer: no window\n");
        return 1;
    }
    MgfWidget *col = mgf_vbox(win);
    mgf_set_margins(col, 0);
    mgf_set_spacing(col, 0);
    MgfWidget *top = mgf_hbox(col);
    mgf_set_margins(top, 6);
    where = mgf_label(top, path);
    list = mgf_listview(col);
    mgf_set_stretch(list, 1);
    mgf_list_set_multi(list, 1);
    mgf_list_add_column(list, _("Name"), -1);
    mgf_list_add_column(list, _("Size"), 90);
    mgf_list_add_column(list, _("Modified"), 150);
    status = mgf_statusbar(win);

    mgf_on(list, MGF_ACTIVATED, on_activated, NULL);
    mgf_on(list, MGF_CHANGED, on_changed, NULL);
    mgf_on(list, MGF_SORTED, on_sorted, NULL);
    mgf_on(list, MGF_CONTEXT, on_context, NULL);
    mgf_shortcut(win, "Backspace", key_up, NULL);
    mgf_shortcut(win, "Del", key_delete, NULL);
    mgf_shortcut(win, "F5", key_reload, NULL);
    mgf_shortcut(win, "Ctrl+X", key_cut, NULL);
    mgf_shortcut(win, "Ctrl+C", key_copy, NULL);
    mgf_shortcut(win, "Ctrl+V", key_paste, NULL);
    mgf_shortcut(win, "Ctrl+A", key_all, NULL);
    mgf_shortcut(win, "Ctrl+H", key_hidden, NULL);

    if (testing)
        return self_test();
    load_dir();
    refill();
    mgf_set_focus(list);
    return mgf_run();
}
