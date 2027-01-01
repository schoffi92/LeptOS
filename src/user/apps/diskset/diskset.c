/*
 * diskset - the Disks panel (Settings > Disks).
 *
 * The disks, their partitions and free space, and what is mounted where,
 * with buttons to make a partition, delete one, format one, mount and
 * unmount. Everything is the disks command's (lib/disks.c): the window
 * reads `disks -p list` (tab-separated lines) and runs `disks -p <change>`
 * through sudo (lib/rootrun), which prints the new list after its
 * "disks: done".
 *
 * Reading a disk's sectors takes root, so as anyone else the list has the
 * disks' sizes and the mounted volumes only. An administrator's window
 * reads the disks through sudo when it opens (one password prompt, as the
 * installer's), or with Read the disks if that was cancelled.
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "disks.h"
#include "gfx.h"
#include "libintl.h"
#include "rootrun.h"
#include "uiform.h"

#define _(s) gettext(s)

#include "diskset_ui.c"
#include "newpart_ui.c"
#include "format_ui.c"

enum { ROW_DISK, ROW_PART, ROW_FREE, ROW_VOL };

struct row {
    int kind;
    char disk[DISKS_NAME];
    int n;                      /* a partition's number */
    char device[DISKS_NAME];
    uint64_t bytes, free_bytes;
    char fs[12], label[20], at[DISKS_AT];
    int system, in_use, readable;
    int table;                  /* a disk's: -1 none, 1 MBR, 2 GPT */
    char text[360];             /* the list item */
};

#define ROWS_MAX 96
static struct row rows[ROWS_MAX];
static int nrows, readable;     /* readable: the list came from root */
static char ui[48 * 1024];
static char out[16 * 1024];

/* s, XML-escaped, appended at o; the new end. */
static size_t add(char *buf, size_t o, size_t cap, const char *s, int escape)
{
    for (; *s; s++) {
        const char *e = !escape ? 0 : *s == '&' ? "&amp;" : *s == '<' ? "&lt;" : *s == '>' ? "&gt;"
                      : *s == '"' ? "&quot;" : 0;
        char one[2] = { *s, 0 };
        for (const char *t = e ? e : one; *t; t++)
            if (o + 1 < cap)
                buf[o++] = *t;
    }
    buf[o < cap ? o : cap - 1] = '\0';
    return o;
}

/* Split a line at tabs into at most max fields (the line is changed). */
static int fields(char *line, char **f, int max)
{
    int n = 0;
    f[n++] = line;
    for (char *p = line; *p && n < max; p++)
        if (*p == '\t') {
            *p = '\0';
            f[n++] = p + 1;
        }
    return n;
}

static void row_text(struct row *r)
{
    char size[32], free_[32];
    disks_size_text(r->bytes, size, sizeof size);
    const char *sys = r->system ? _(" (the system's)") : "";
    switch (r->kind) {
    case ROW_DISK:
        snprintf(r->text, sizeof r->text, "%s  %s  %s%s", r->disk, size,
                 !r->readable ? "" : r->table < 0 ? _("no partition table")
                 : r->table == 1 ? "MBR" : "GPT",
                 r->system ? _(" (the system's disk)") : "");
        break;
    case ROW_FREE:
        snprintf(r->text, sizeof r->text, "      %s: %s", _("free space"), size);
        break;
    case ROW_PART:
    case ROW_VOL: {
        char what[64], where[DISKS_AT + 32];
        if (r->label[0])
            snprintf(what, sizeof what, "%s \"%s\"", r->fs, r->label);
        else
            snprintf(what, sizeof what, "%s", !r->fs[0] ? _("empty") : !strcmp(r->fs, "unknown") ? _("unknown contents") : r->fs);
        if (r->at[0]) {
            disks_size_text(r->free_bytes, free_, sizeof free_);
            snprintf(where, sizeof where, _("at %s, %s free"), r->at, free_);
        } else
            snprintf(where, sizeof where, "%s", r->in_use ? _("in use") : _("not mounted"));
        if (r->kind == ROW_PART)
            snprintf(r->text, sizeof r->text, "   %d  %s  %s  %s  %s%s", r->n, r->device, size, what, where, sys);
        else
            snprintf(r->text, sizeof r->text, "   %s  %s  %s  %s%s", r->device, size, what, where, sys);
        break;
    }
    }
}

/* The rows from `disks -p` lines in text; 0 if there were none. */
static int parse(char *text)
{
    static struct row r0[ROWS_MAX];
    int n = 0, any_unreadable = 0;
    uint64_t free_count = 0;            /* the disk read last: after its partitions */
    char free_disk[DISKS_NAME] = "";
    for (char *line = strtok(text, "\r\n"); line; line = strtok(NULL, "\r\n")) {
        char *f[13];
        int k = fields(line, f, 13);
        if (n >= ROWS_MAX - 2)
            break;
        if (free_count && ((!strcmp(f[0], "disk") && k >= 8) || (!strcmp(f[0], "vol") && k >= 7))) {
            memset(&r0[n], 0, sizeof r0[n]);
            r0[n].kind = ROW_FREE;
            snprintf(r0[n].disk, sizeof r0[n].disk, "%s", free_disk);
            r0[n].bytes = free_count * 512;
            n++;
            free_count = 0;
        }
        struct row *r = &r0[n];
        memset(r, 0, sizeof *r);
        if (!strcmp(f[0], "disk") && k >= 8) {
            r->kind = ROW_DISK;
            snprintf(r->disk, sizeof r->disk, "%s", f[1]);
            r->bytes = strtoull(f[2], NULL, 10) * 512;
            r->readable = strcmp(f[3], "?") != 0;
            r->table = !strcmp(f[3], "none") ? -1 : !strcmp(f[3], "mbr") ? 1 : 2;
            r->system = atoi(f[4]);
            free_count = r->readable && atoi(f[7]) ? strtoull(f[6], NULL, 10) : 0;
            snprintf(free_disk, sizeof free_disk, "%s", r->disk);
            any_unreadable |= !r->readable;
        } else if (!strcmp(f[0], "part") && k >= 12) {
            r->kind = ROW_PART;
            snprintf(r->disk, sizeof r->disk, "%s", f[1]);
            r->n = atoi(f[2]);
            snprintf(r->device, sizeof r->device, "%s", f[3]);
            r->bytes = strtoull(f[4], NULL, 10);
            snprintf(r->fs, sizeof r->fs, "%s", f[6]);
            r->system = atoi(f[7]);
            r->in_use = atoi(f[8]);
            r->free_bytes = strtoull(f[9], NULL, 10);
            snprintf(r->at, sizeof r->at, "%s", f[10]);
            snprintf(r->label, sizeof r->label, "%s", f[11]);
            r->readable = 1;
        } else if (!strcmp(f[0], "vol") && k >= 7) {
            r->kind = ROW_VOL;
            snprintf(r->device, sizeof r->device, "%s", f[1]);
            snprintf(r->fs, sizeof r->fs, "%s", f[2]);
            r->bytes = strtoull(f[3], NULL, 10);
            r->free_bytes = strtoull(f[4], NULL, 10);
            r->system = atoi(f[5]);
            snprintf(r->at, sizeof r->at, "%s", f[6]);
        } else
            continue;
        n++;
    }
    if (free_count && n < ROWS_MAX) {
        memset(&r0[n], 0, sizeof r0[n]);
        r0[n].kind = ROW_FREE;
        snprintf(r0[n].disk, sizeof r0[n].disk, "%s", free_disk);
        r0[n].bytes = free_count * 512;
        n++;
    }
    if (!n)
        return 0;
    /* The mounted volumes are listed on their own only where a disk could
       not be read (they are among the partitions otherwise). */
    nrows = 0;
    for (int i = 0; i < n; i++) {
        if (r0[i].kind == ROW_VOL && !any_unreadable)
            continue;
        rows[nrows] = r0[i];
        row_text(&rows[nrows]);
        nrows++;
    }
    readable = !any_unreadable;
    return 1;
}

/* The list as this user may see it (no password). */
static void read_as_user(void)
{
    out[0] = '\0';
    FILE *p = popen("/bin/disks -p list 2>/dev/null", "r");
    if (p) {
        size_t n = fread(out, 1, sizeof out - 1, p);
        out[n] = '\0';
        pclose(p);
    }
    parse(out);
}

/* Lines of out that start "disks:" (what went wrong), for a message. */
static void said(const char *text, char *msg, size_t cap)
{
    size_t o = 0;
    msg[0] = '\0';
    for (const char *l = text; *l; ) {
        const char *e = strchr(l, '\n');
        size_t len = e ? (size_t)(e - l) : strlen(l);
        if (len > 6 && !strncmp(l, "disks:", 6) && o + len + 2 < cap) {
            memcpy(msg + o, l, len);
            o += len;
            msg[o++] = '\n';
            msg[o] = '\0';
        }
        l += len + (e ? 1 : 0);
    }
}

/* Run disks as root; with its done line, the list it printed is ours.
   With done == NULL (reading), any list will do. */
static int run(char *const argv[], const char *done)
{
    int r = root_run(argv, out, sizeof out);
    if (r == 0 && (!done || strstr(out, done))) {
        static char copy[sizeof out];
        memcpy(copy, out, sizeof out);
        if (parse(copy))
            return 0;
        if (!done)
            return -1;
        return 0;
    }
    char msg[1200], why[1000];
    said(out, why, sizeof why);
    if (r < 0)
        snprintf(msg, sizeof msg, _("Could not run sudo: %s."), strerror(errno));
    else if (!done)
        return -1;                      /* the reading was cancelled */
    else
        snprintf(msg, sizeof msg, "%s\n\n%.900s", _("The change was not made."), why[0] ? why : out);
    gfx_error(msg);
    return -1;
}

static int read_as_root(void)
{
    char *argv[] = { "/bin/disks", "-p", "list", NULL };
    return run(argv, NULL);
}

/* Eject the USB disk or the disc of the chosen row: disks eject, which
   asks usbstor or satacd for the user at the screen (root runs it
   directly). A stick leaves the list; a drive stays, empty. */
static void eject(const struct row *sel)
{
    char disk[DISKS_NAME];
    snprintf(disk, sizeof disk, "%s", sel->kind == ROW_VOL ? sel->device : sel->disk);
    size_t start = !strncmp(disk, "usb", 3) ? 3 : !strncmp(disk, "cd", 2) ? 2 : 0;
    size_t k = start;                   /* "usb0p1" -> "usb0" */
    while (k && disk[k] >= '0' && disk[k] <= '9')
        k++;
    if (!start || k == start) {
        gfx_info(_("Only a USB disk or a disc in a CD/DVD drive can be ejected."));
        return;
    }
    disk[k] = '\0';
    char cmd[64];
    snprintf(cmd, sizeof cmd, "/bin/disks eject %s 2>&1", disk);
    out[0] = '\0';
    FILE *p = popen(cmd, "r");
    int code = -1;
    if (p) {
        size_t n = fread(out, 1, sizeof out - 1, p);
        out[n] = '\0';
        code = pclose(p);
    }
    if (code != 0) {
        char msg[1200], why[1000];
        said(out, why, sizeof why);
        snprintf(msg, sizeof msg, "%s\n\n%.900s", _("The disk was not ejected."), why[0] ? why : out);
        gfx_error(msg);
        return;
    }
    int j = 0;                          /* its rows go */
    for (int i = 0; start == 3 && i < nrows; i++) {
        const char *of = rows[i].kind == ROW_VOL ? rows[i].device : rows[i].disk;
        if (!strncmp(of, disk, k) && !(of[k] >= '0' && of[k] <= '9'))
            continue;
        rows[j++] = rows[i];
    }
    if (start == 3)
        nrows = j;
    char msg[160];
    snprintf(msg, sizeof msg, start == 2 ? _("The disc in %s is ejected: it can be taken out.")
                                         : _("%s is ejected: it can be pulled out."), disk);
    gfx_info(msg);
}

/* Is the user in the group wheel (an administrator)? */
static int administrator(void)
{
    const char *me = getenv("USER");
    char line[512];
    FILE *f = fopen("/etc/group", "r");
    int yes = 0;
    if (!f || !me)
        return f ? (fclose(f), 0) : 0;
    while (!yes && fgets(line, sizeof line, f)) {
        if (strncmp(line, "wheel:", 6))
            continue;
        char *members = strrchr(line, ':');
        for (char *m = strtok(members ? members + 1 : line, ",\r\n"); m; m = strtok(NULL, ",\r\n"))
            yes |= !strcmp(m, me);
    }
    fclose(f);
    return yes;
}

static void write_values(const char *path, const char *text)
{
    FILE *f = fopen(path, "w");
    if (f) {
        fputs(text, f);
        fclose(f);
    }
}

/* Show a form (filled from kv) with values; 0 OK or a button, 1 cancelled. */
static int show(const char *tmpl, const char *const *kv, const char *values, char *res, size_t cap)
{
    if (uf_fill(ui, sizeof ui, tmpl, kv) < 0)
        return 1;
    char path[48];
    snprintf(path, sizeof path, "/tmp/.diskset-%d", (int)getpid());
    write_values(path, values ? values : "");
    int r = gfx_form(ui, path, res, cap);
    unlink(path);
    return r;
}

static const struct row *disk_of(const struct row *r)
{
    for (int i = 0; i < nrows; i++)
        if (rows[i].kind == ROW_DISK && !strcmp(rows[i].disk, r->disk))
            return &rows[i];
    return NULL;
}

static uint64_t free_on(const char *disk)
{
    for (int i = 0; i < nrows; i++)
        if (rows[i].kind == ROW_FREE && !strcmp(rows[i].disk, disk))
            return rows[i].bytes;
    return 0;
}

/* The combo box's English item as the disks command's word ("" if none). */
static const char *fs_word(const char *item)
{
    return !strcmp(item, "ext2") ? "ext2" : !strcmp(item, "RatFS") ? "ratfs"
         : !strcmp(item, "FAT") ? "fat" : !strcmp(item, "exFAT") ? "exfat" : "";
}

static void new_part(const struct row *sel)
{
    const struct row *d = disk_of(sel);
    if (!d || sel->kind == ROW_VOL) {
        gfx_info(_("Choose a disk or its free space first."));
        return;
    }
    uint64_t room = free_on(d->disk);
    if (!room) {
        gfx_error(_("There is no free space on this disk."));
        return;
    }
    char where[300], size[32];
    disks_size_text(room, size, sizeof size);
    snprintf(where, sizeof where, _("A new partition on %s, which has %s of free space."), d->disk, size);
    const char *kv[] = { "where", where, 0 };
    static char res[2048], values[256];
    values[0] = '\0';
    for (;;) {
        if (show(newpart_ui, kv, values, res, sizeof res) != 0)
            return;
        char mib[16] = "", fs[40] = "", label[24] = "";
        gfx_form_get(res, "size", mib, sizeof mib);
        gfx_form_get(res, "fs", fs, sizeof fs);
        gfx_form_get(res, "label", label, sizeof label);
        snprintf(values, sizeof values, "size=%s\nfs=%s\nlabel=%s\n", mib, fs, label);
        char amount[24] = "rest";
        if (mib[0]) {
            char *end;
            unsigned long long m = strtoull(mib, &end, 10);
            if (*end || !m || m * 1048576ull > room) {
                gfx_error(_("The size is a whole number of MiB, at most the free space; or empty for all of it."));
                continue;
            }
            snprintf(amount, sizeof amount, "%lluM", m);
        }
        const char *word = fs_word(fs);
        int ratfs = !strcmp(word, "ratfs");
        if (ratfs && label[0]) {
            gfx_error(_("RatFS has no label: leave it empty (it is mounted under the partition's name)."));
            continue;
        }
        char *argv[9];
        int a = 0;
        argv[a++] = "/bin/disks";
        argv[a++] = "-p";
        argv[a++] = "new";
        argv[a++] = (char *)d->disk;
        argv[a++] = amount;
        if (word[0]) {
            argv[a++] = (char *)word;
            if (label[0])
                argv[a++] = label;
        }
        argv[a] = NULL;
        if (run(argv, "disks: done") == 0)
            return;
    }
}

static void delete_part(const struct row *sel)
{
    char q[300], n[12];
    snprintf(q, sizeof q, _("Delete partition %d (%s) of %s? Everything on it is lost."), sel->n,
             sel->device, sel->disk);
    if (!gfx_confirm(q))
        return;
    snprintf(n, sizeof n, "%d", sel->n);
    char *argv[] = { "/bin/disks", "-p", "delete", (char *)sel->disk, n, NULL };
    run(argv, "disks: done");
}

static void format_part(const struct row *sel)
{
    char warning[300];
    snprintf(warning, sizeof warning, _("An empty filesystem on %s (%s): everything on it now is lost."),
             sel->device, sel->disk);
    const char *kv[] = { "warning", warning, 0 };
    static char res[2048], values[128];
    values[0] = '\0';
    for (;;) {
        if (show(format_ui, kv, values, res, sizeof res) != 0)
            return;
        char fs[40] = "", label[24] = "";
        gfx_form_get(res, "fs", fs, sizeof fs);
        gfx_form_get(res, "label", label, sizeof label);
        snprintf(values, sizeof values, "fs=%s\nlabel=%s\n", fs, label);
        const char *word = fs_word(fs);
        if (!strcmp(word, "ratfs") && label[0]) {
            gfx_error(_("RatFS has no label: leave it empty (it is mounted under the partition's name)."));
            continue;
        }
        char *argv[] = { "/bin/disks", "-p", "format", (char *)sel->device, (char *)word,
                         label[0] ? label : NULL, NULL };
        if (run(argv, "disks: done") == 0)
            return;
    }
}

int main(void)
{
    textdomain("diskset");
    int admin = administrator();
    if (!(admin && read_as_root() == 0))
        read_as_user();

    static char items[40 * 1024], res[4096], info[400], values[400];
    char selected[360] = "";
    int keep_kind = -1;                 /* the row chosen last: found again after a change */
    char keep[DISKS_NAME] = "";
    for (;;) {
        for (int i = 0; keep_kind >= 0 && i < nrows; i++)
            if (rows[i].kind == keep_kind &&
                !strcmp(keep, keep_kind == ROW_PART || keep_kind == ROW_VOL ? rows[i].device : rows[i].disk)) {
                snprintf(selected, sizeof selected, "%s", rows[i].text);
                break;
            }
        size_t o = 0;
        items[0] = '\0';
        for (int i = 0; i < nrows; i++) {
            if (i)
                o = add(items, o, sizeof items, "</string></property></item><item><property name=\"text\"><string>", 0);
            o = add(items, o, sizeof items, rows[i].text, 1);
        }
        snprintf(info, sizeof info, "%s",
                 !admin ? _("Only an administrator may change the disks. These are the disks, and what is mounted from them.")
                 : !readable ? _("To see the partitions and free space, read the disks: it asks for your password.")
                 : _("Choose a partition, or a disk's free space for a new one. Each change asks for your password."));
        const char *kv[] = { "items", items, "info", info, 0 };
        snprintf(values, sizeof values, "part=%s\n", selected);
        if (show(diskset_ui, kv, values, res, sizeof res) != 0)
            return 0;

        const struct row *sel = NULL;
        if (gfx_form_get(res, "part", selected, sizeof selected))
            for (int i = 0; i < nrows; i++)
                if (!strcmp(rows[i].text, selected))
                    sel = &rows[i];
        keep_kind = sel ? sel->kind : -1;
        if (sel)
            snprintf(keep, sizeof keep, "%s",
                     sel->kind == ROW_PART || sel->kind == ROW_VOL ? sel->device : sel->disk);
        char v[8];
#define PRESSED(name) (gfx_form_get(res, name, v, sizeof v) && v[0] == '1')
        if (PRESSED("readDisks")) {
            if (!admin)
                gfx_error(_("Only an administrator may read the disks."));
            else
                read_as_root();
            continue;
        }
        if (PRESSED("ejectDisk")) {         /* anyone at the screen: no password */
            if (sel)
                eject(sel);
            else
                gfx_info(_("Choose a USB disk, or one of its partitions, in the list first."));
            continue;
        }
        int change = PRESSED("newPart") || PRESSED("deletePart") || PRESSED("formatPart") ||
                     PRESSED("mountPart") || PRESSED("unmountPart");
        if (!change)
            continue;
        if (!admin) {
            gfx_error(_("Only an administrator may change the disks."));
            continue;
        }
        if (!readable && read_as_root() < 0)
            continue;
        if (!sel) {
            gfx_info(_("Choose a partition or a disk in the list first."));
            continue;
        }
        if (PRESSED("newPart")) {
            new_part(sel);
            continue;
        }
        if (sel->kind != ROW_PART && !(sel->kind == ROW_VOL && PRESSED("unmountPart"))) {
            gfx_info(_("Choose a partition in the list first."));
            continue;
        }
        if (sel->system) {
            gfx_error(_("The system runs from this partition: it is left as it is."));
            continue;
        }
        if (PRESSED("unmountPart")) {
            if (!sel->at[0]) {
                gfx_info(_("It is not mounted."));
                continue;
            }
            char *argv[] = { "/bin/disks", "-p", "unmount", (char *)sel->at, NULL };
            run(argv, "disks: done");
            continue;
        }
        if (sel->at[0]) {
            char msg[200];
            snprintf(msg, sizeof msg, _("It is mounted at %s: unmount it first."), sel->at);
            gfx_error(msg);
            continue;
        }
        if (PRESSED("mountPart")) {
            char *argv[] = { "/bin/disks", "-p", "mount", (char *)sel->device, NULL };
            run(argv, "disks: done");
        } else if (PRESSED("deletePart"))
            delete_part(sel);
        else
            format_part(sel);
    }
}
