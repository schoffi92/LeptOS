/*
 * installer - the "Install LeptOS" window: leptinstall (/sbin/leptinstall)
 * for people who would rather click.
 *
 * It runs as the user and asks the sudo service to run leptinstall as root
 * on a pseudo-terminal of its own (SUDO_ON_PTY, as the terminal's sudo
 * does): the service asks for the user's password on the trusted prompt,
 * and everything leptinstall says comes out of the pty's master end, which
 * the window shows. Twice: once to list the disks, once to install. The
 * window decides nothing by itself; leptinstall checks everything again.
 *
 *   1. Find disks: leptinstall list --packs --lang <the user's>. One row
 *      per disk, and below, the apps that come with the system (packs),
 *      each with a box to tick: all but the test packs (Tests, Greet).
 *   2. Pick a disk: what installing does to it is said below the list.
 *      Untick the apps not wanted; the total size is shown. The computer's
 *      name (--name): this system's, until it is clicked and changed.
 *   3. Install: on a disk that LeptOS is not already on, it asks for the
 *      disk's size first (leptinstall install <disk> --erase <MiB>), so a
 *      wrong click cannot erase a disk. --packs names the ticked apps.
 *   4. leptinstall's lines as it works; its last one says how it went.
 *
 * The window's own words are in the user's language (domain "installer");
 * what leptinstall prints (a command-line tool) stays English.
 */

#include "rat.h"
#include "libintl.h"
#include "gfx.h"
#include "pty_client.h"
#include "uitheme.h"
#include "hostname.h"
#include <rat/sudo.h>

#define WIDTH   640
#define HEIGHT  560
#define MAX_DISKS 4
#define MAX_PACKS 32
#define LOG_LINES 64
#define LINE_LEN  100
#define LOG_WRAP  74            /* characters of leptinstall's in a line of the window */

#define _(s) gettext(s)

enum stage { START, CHOOSE, RUNNING, DONE };

static struct gfx_window win;
static struct ui_theme T;
static int scale, line_h;
static enum stage stage = START;

struct disk {
    char name[16];
    uint64_t mib;
    char what[LINE_LEN];        /* leptinstall's description */
    int leptos;                 /* LeptOS is on it: kept, not erased */
    int mbr;                    /* ... on an MBR (layout 2): it starts with a BIOS only */
    int blank;
    int in_use;                 /* the running system uses it */
};
static struct disk disks[MAX_DISKS];
static int ndisks, chosen = -1;
static int wipe;                /* ticked: erase the LeptOS on the disk too */

/* The apps that come with the system: leptinstall's "packs" lines. */
struct pack {
    char name[16];
    uint64_t kib;
    char title[64];             /* in the user's language, if the pack has it */
    int on;                     /* ticked: installed */
};
static struct pack packs[MAX_PACKS];
static int npacks;
static int pack_top, pack_col_w, pack_row_h, pack_rows;  /* where they were drawn */
static int pack_fit, pack_first;                        /* rows shown; the first of them */

static char log_text[LOG_LINES][LINE_LEN];
static int nlog;
static char partial[LINE_LEN];
static int partial_len;
static char status[LINE_LEN] = "";
static int listing;             /* the command running is the list */
static int succeeded;
static int asks_first;          /* leptinstall: the first start asks for an account */

/* The installed computer's name. */
static char host[HOSTNAME_LEN + 1];

/* Buttons and the name's field, as drawn last: x, y, w, h. */
static int b1[4], b2[4], bname[4], bwipe[4];

/* ------------------------------------------------------------------------ */

static void add_line(const char *s)
{
    if (nlog == LOG_LINES) {
        for (int i = 0; i < LOG_LINES - 1; i++)
            memcpy(log_text[i], log_text[i + 1], sizeof log_text[i]);
        nlog--;
    }
    rat_snprintf(log_text[nlog++], LINE_LEN, "%s", s);
}

/* Output from the pty: whole lines into the log. */
static void take(const char *buf, int64_t n)
{
    for (int64_t i = 0; i < n; i++) {
        char c = buf[i];
        if (c == '\r')
            continue;
        if (c == '\n') {
            partial[partial_len] = '\0';
            add_line(partial);
            partial_len = 0;
            continue;
        }
        if (partial_len == (listing ? LINE_LEN - 1 : LOG_WRAP)) {
            /* Too long for the window: on in the next line, from a space. */
            int cut = partial_len;
            while (!listing && cut > LOG_WRAP / 2 && partial[cut - 1] != ' ')
                cut--;
            if (cut <= LOG_WRAP / 2)
                cut = partial_len;
            char rest[LINE_LEN];
            int n_rest = partial_len - cut;
            memcpy(rest, partial + cut, (size_t)n_rest);
            partial[cut] = '\0';
            add_line(partial);
            partial_len = 0;
            if (!listing) {
                partial[partial_len++] = ' ';
                partial[partial_len++] = ' ';
            }
            memcpy(partial + partial_len, rest, (size_t)n_rest);
            partial_len += n_rest;
        }
        partial[partial_len++] = c;
    }
}

static int starts(const char *s, const char *p)
{
    return memcmp(s, p, strlen(p)) == 0;
}

static int contains(const char *s, const char *p)
{
    uint64_t n = strlen(p);
    for (; *s; s++)
        if (memcmp(s, p, n) == 0)
            return 1;
    return 0;
}

/* A "packs" line: "<name> <version> <KiB> KiB <title...>". */
static void parse_pack(const char *s)
{
    if (npacks == MAX_PACKS || starts(s, "leptinstall:"))
        return;
    struct pack *p = &packs[npacks];
    memset(p, 0, sizeof *p);
    int k = 0;
    while (*s && *s != ' ' && k < 15)
        p->name[k++] = *s++;
    while (*s == ' ')
        s++;
    while (*s && *s != ' ')                     /* the version */
        s++;
    while (*s == ' ')
        s++;
    while (*s >= '0' && *s <= '9')
        p->kib = p->kib * 10 + (uint64_t)(*s++ - '0');
    if (!starts(s, " KiB") || !p->name[0])
        return;
    s += 4;
    while (*s == ' ')
        s++;
    rat_snprintf(p->title, sizeof p->title, "%s", *s ? s : p->name);
    p->on = strcmp(p->name, "tests") != 0 && strcmp(p->name, "greet") != 0;   /* as leptinstall */
    npacks++;
}

/* leptinstall list's lines: "<name> <MiB> MiB  <what>", then "packs" and
   a line each. */
static void parse_list(void)
{
    ndisks = 0;
    npacks = 0;
    int in_packs = 0;
    for (int i = 0; i < nlog; i++) {
        const char *s = log_text[i];
        if (strcmp(s, "packs") == 0) {
            in_packs = 1;
            continue;
        }
        if (in_packs) {
            parse_pack(s);
            continue;
        }
        if (ndisks == MAX_DISKS || (!starts(s, "sata") && !starts(s, "nvme")))
            continue;
        struct disk *d = &disks[ndisks];
        memset(d, 0, sizeof *d);
        int k = 0;
        while (*s && *s != ' ' && k < 15)
            d->name[k++] = *s++;
        while (*s == ' ')
            s++;
        while (*s >= '0' && *s <= '9')
            d->mib = d->mib * 10 + (uint64_t)(*s++ - '0');
        if (starts(s, " MiB"))
            s += 4;
        while (*s == ' ')
            s++;
        rat_snprintf(d->what, sizeof d->what, "%s", s);
        d->mbr = starts(s, "LeptOS (MBR");
        d->leptos = d->mbr || starts(s, "LeptOS (GPT");
        d->blank = starts(s, "blank");
        d->in_use = contains(s, "; in use");
        for (char *c = d->what; *c; c++)
            if (*c == ';')
                *c = '\0';             /* shown as "(in use)" */
        ndisks++;
    }
    chosen = ndisks == 1 ? 0 : -1;
}

/* ------------------------------------------------------------------------ */
/* Running leptinstall                                                      */
/* ------------------------------------------------------------------------ */

static int64_t pty_master = -1, pty_slave = -1;
static uint64_t child;

static void draw(void);

static void finish(void)
{
    char buf[512];
    int64_t n;
    while (pty_master >= 0 && (n = pty_read((uint32_t)pty_master, buf, sizeof buf)) > 0)
        take(buf, n);
    if (partial_len)
        take("\n", 1);
    if (pty_master >= 0)
        pty_close((uint32_t)pty_master);
    if (pty_slave >= 0)
        pty_close((uint32_t)pty_slave);
    pty_master = pty_slave = -1;
    child = 0;
    if (listing) {
        parse_list();
        stage = CHOOSE;
        rat_snprintf(status, sizeof status, "%s",
                     ndisks ? _("Pick the disk to install on.") : _("No disks found."));
    } else {
        succeeded = 0;                  /* the last line, or the one a long last line began on */
        for (int i = nlog - 1; i >= 0 && i >= nlog - 3; i--)
            succeeded |= starts(log_text[i], "leptinstall: done.");
        for (int i = 0; i < nlog; i++)
            asks_first |= contains(log_text[i], "its first start asks");
        stage = DONE;
        rat_snprintf(status, sizeof status, "%s",
                     succeeded ? _("Installed. Remove the ISO or USB stick, then restart.")
                               : _("The installation did not finish (see above)."));
    }
    draw();
}

/* Run /sbin/leptinstall with args (argc strings in a row) on a pty. */
static void start(const char *args, uint64_t size, int argc, int is_list)
{
    static struct sudo_request rq;
    memset(&rq, 0, sizeof rq);
    static const char prog[] = "/sbin/leptinstall";
    memcpy(rq.args, prog, sizeof prog);
    memcpy(rq.args + sizeof prog, args, size);
    rq.op = SUDO_RUN;
    rq.argc = (uint32_t)argc + 1;
    rq.flags = SUDO_ON_PTY;

    uint32_t m, s;
    int64_t sudo = sys_lookup("sudo");
    if (sudo < 0 || pty_create(&m, &s) < 0) {
        rat_snprintf(status, sizeof status, "%s", _("No sudo service or terminal service."));
        draw();
        return;
    }
    pty_master = m;
    pty_slave = s;
    struct pty_attr a;                  /* lines as they are: no \r added */
    if (pty_getattr(s, &a) == 0) {
        a.oflag = 0;
        pty_setattr(s, &a);
    }
    rq.pty = s;
    listing = is_list;
    nlog = 0;
    partial_len = 0;
    rat_snprintf(status, sizeof status, "%s", _("Asking for your password..."));
    draw();

    struct sudo_reply rp;
    int64_t n = sys_call((uint64_t)sudo, &rq, sizeof rq - SUDO_ARGS_MAX + sizeof prog + size,
                         &rp, sizeof rp);
    if (n != sizeof rp || rp.result != SUDO_STARTED) {
        const char *why = n != sizeof rp ? _("The sudo service failed.")
                        : rp.result == SUDO_NOT_ALLOWED ? _("Only members of wheel may install.")
                        : rp.result == SUDO_WRONG_PASSWORD ? _("Wrong password.")
                        : rp.result == SUDO_CANCELLED ? _("Cancelled.")
                        : _("leptinstall could not be started.");
        pty_close(m);
        pty_close(s);
        pty_master = pty_slave = -1;
        rat_snprintf(status, sizeof status, "%s", why);
        if (stage == RUNNING)
            stage = CHOOSE;
        draw();
        return;
    }
    child = rp.pid;
    sys_watch(child);
    pty_grant(s, child);
    struct sudo_request resume;
    memset(&resume, 0, sizeof resume);
    resume.op = SUDO_RESUME;
    resume.pid = child;
    sys_call((uint64_t)sudo, &resume, sizeof resume - SUDO_ARGS_MAX, &rp, sizeof rp);
    if (!is_list)
        stage = RUNNING;
    rat_snprintf(status, sizeof status, "%s", is_list ? _("Reading the disks...")
                 : _("Installing. Do not switch the computer off."));
    draw();
}

static void find_disks(void)
{
    char args[64];
    uint64_t size = (uint64_t)rat_snprintf(args, sizeof args, "list%c--packs%c--lang%c%s", 0, 0, 0,
                                           intl_language()) + 1;
    start(args, size, 4, 1);
}

/* "--packs" and its value, after args[0..*size): the ticked apps, "all"
   or "none". Nothing when the system came with none. */
static void packs_arg(char *args, uint64_t cap, uint64_t *size, int *argc)
{
    if (!npacks)
        return;
    int on = 0;
    for (int i = 0; i < npacks; i++)
        on += packs[i].on;
    uint64_t at = *size;
    at += (uint64_t)rat_snprintf(args + at, cap - at, "--packs") + 1;
    if (on == npacks || on == 0) {
        at += (uint64_t)rat_snprintf(args + at, cap - at, "%s", on ? "all" : "none") + 1;
    } else {
        int first = 1;
        for (int i = 0; i < npacks; i++)
            if (packs[i].on && at + 20 < cap) {
                at += (uint64_t)rat_snprintf(args + at, cap - at, "%s%s", first ? "" : ",",
                                             packs[i].name);
                first = 0;
            }
        args[at++] = '\0';
    }
    *size = at;
    *argc += 2;
}

/* A LeptOS disk the running system does not use can be erased as well. */
static int can_wipe(const struct disk *d)
{
    return d->leptos && !d->in_use;
}

/* Do the files on it stay? */
static int kept(const struct disk *d)
{
    return d->leptos && !(wipe && can_wipe(d));
}

/* Can installing on it name the computer? Not where a root stays that is
   not the running one: leptinstall does not touch that. */
static int can_name(const struct disk *d)
{
    return !kept(d) || d->in_use;
}

static void ask_name(void)
{
    char answer[128] = "";
    if (gfx_input(_("The computer's name:"), host, answer,
                  sizeof answer) != 0)
        return;
    if (hostname_ok(answer))
        rat_snprintf(host, sizeof host, "%s", answer);
    else
        gfx_error(_("The computer's name can have letters, digits and hyphens, at most 63, "
                    "and no hyphen at either end."));
    draw();
}

static void install(void)
{
    if (chosen < 0)
        return;
    struct disk *d = &disks[chosen];
    char args[512];
    uint64_t size;
    int argc;
    if (kept(d)) {
        char q[160];
        rat_snprintf(q, sizeof q, _("Install LeptOS on %s? Its boot partition is written anew; "
                     "the files on the disk are kept."), d->name);
        if (!gfx_confirm(q))
            return;
        size = (uint64_t)rat_snprintf(args, sizeof args, "install%c%s", 0, d->name) + 1;
        argc = 2;
    } else {
        if (d->in_use) {
            rat_snprintf(status, sizeof status, "%s", _("In use: restart with \"LeptOS from RAM, disks "
                         "untouched\"."));
            draw();
            return;
        }
        char q[160], answer[24] = "";
        rat_snprintf(q, sizeof q, _("Type %lu to erase %s:"), (unsigned long)d->mib, d->name);
        if (gfx_input(q, "", answer, sizeof answer) < 0)
            return;
        uint64_t v = 0;
        int ok = answer[0] != '\0';
        for (const char *p = answer; *p; p++) {
            if (*p < '0' || *p > '9')
                ok = 0;
            else
                v = v * 10 + (uint64_t)(*p - '0');
        }
        if (!ok || v != d->mib) {
            rat_snprintf(status, sizeof status, _("That is not %s's size: nothing was done."),
                         d->name);
            draw();
            return;
        }
        size = (uint64_t)rat_snprintf(args, sizeof args, "install%c%s%c--erase%c%lu", 0,
                                      d->name, 0, 0, (unsigned long)v) + 1;
        argc = 4;
    }
    if (can_name(d)) {
        size += (uint64_t)rat_snprintf(args + size, sizeof args - size, "--name%c%s", 0, host) + 1;
        argc += 2;
    }
    packs_arg(args, sizeof args, &size, &argc);
    start(args, size, argc, 0);
}

/* ------------------------------------------------------------------------ */
/* Drawing                                                                  */
/* ------------------------------------------------------------------------ */

static void text(int x, int y, const char *s, uint32_t c)
{
    gfx_text(&win, x, y, s, c, scale);
}

static void button(int *b, int x, int y, const char *label, int primary)
{
    int w = gfx_text_width(&win, label, scale) + 24, h = line_h + 12;
    b[0] = x - w;
    b[1] = y;
    b[2] = w;
    b[3] = h;
    ui_button(&win, &T, b[0], b[1], w, h, label, primary, scale);
}

/* A size in KiB for people: "45 KiB", "12.1 MiB". */
static void size_text(char *out, uint64_t cap, uint64_t kib)
{
    if (kib < 1024)
        rat_snprintf(out, cap, "%lu KiB", (unsigned long)kib);
    else
        rat_snprintf(out, cap, "%lu.%lu MiB", (unsigned long)(kib / 1024),
                     (unsigned long)(kib % 1024 * 10 / 1024));
}

/* The apps, in two columns from y down to the line `end`: a box, the title,
   the size. More than fit scroll (the wheel, Up and Down, a click on the
   bar). */
static void draw_packs(int pad, int y, int end)
{
    text(pad, y, _("Apps to install (click to leave one out):"), T.text);
    y += line_h + 6;
    pack_rows = (npacks + 1) / 2;
    pack_row_h = line_h + 4;
    pack_col_w = (WIDTH - 2 * pad) / 2;
    pack_top = y;
    pack_fit = (end - line_h - 12 - 8 - y) / pack_row_h;
    if (pack_fit > pack_rows)
        pack_fit = pack_rows;
    if (pack_first > pack_rows - pack_fit)
        pack_first = pack_rows - pack_fit;
    if (pack_first < 0)
        pack_first = 0;
    ui_field(&win, &T, pad, y, WIDTH - 2 * pad, pack_fit * pack_row_h + 6);
    if (pack_fit < pack_rows) {         /* the bar */
        int h = pack_fit * pack_row_h, len = h * pack_fit / pack_rows;
        gfx_fill(&win, WIDTH - pad - 10, y + 3, 7, h, T.bg);
        gfx_fill(&win, WIDTH - pad - 10, y + 3 + h * pack_first / pack_rows, 7, len, T.sel);
    }
    uint64_t total = 0;
    int on = 0;
    for (int i = 0; i < npacks; i++) {
        if (packs[i].on) {
            total += packs[i].kib;
            on++;
        }
        int row = i % pack_rows - pack_first;
        if (row < 0 || row >= pack_fit)
            continue;
        int x = pad + 6 + (i / pack_rows) * pack_col_w;
        int ry = y + 4 + row * pack_row_h;
        int box = line_h - 2;
        ui_outline(&win, x, ry, box, box, 1, T.text);
        if (packs[i].on)
            gfx_fill(&win, x + 3, ry + 3, box - 6, box - 6, T.sel);
        text(x + box + 8, ry + 1, packs[i].title, packs[i].on ? T.text : T.dim);
        char sz[24];
        size_text(sz, sizeof sz, packs[i].kib);
        int w = gfx_text_width(&win, sz, scale);
        text(x + pack_col_w - 18 - w, ry + 1, sz, T.dim);
    }
    char sum[96], sz[24];
    size_text(sz, sizeof sz, total);
    rat_snprintf(sum, sizeof sum, _("%d of %d apps, %s"), on, npacks, sz);
    text(pad, y + pack_fit * pack_row_h + 12, sum, T.dim);
}

static const char *what_happens(const struct disk *d)
{
    if (d->leptos && !kept(d))
        return _("ERASED: everything on it is lost, then LeptOS is copied onto it.");
    if (d->mbr)
        return _("LeptOS is on it (MBR, BIOS only): it is updated; files stay.");
    if (d->leptos)
        return _("LeptOS is on it: its boot partition and GRUB are written; files stay.");
    if (d->in_use)
        return _("The running system uses it: restart \"from RAM, disks untouched\" first.");
    if (d->blank)
        return _("It is blank: it is laid out and LeptOS copied onto it.");
    return _("ERASED: everything on it is lost, then LeptOS is copied onto it.");
}

static void draw(void)
{
    int pad = 12, status_y = HEIGHT - 2 * line_h - 40;
    gfx_fill(&win, 0, 0, WIDTH, HEIGHT, T.bg);
    ui_strip(&win, &T, 0, 0, WIDTH, line_h * 2 + 8, 0);
    text(pad, 6, _("Install LeptOS"), T.text);
    text(pad, 6 + line_h, _("Copies this system to a disk, so the computer starts it alone."),
         T.dim);
    int y = line_h * 2 + 20;
    b1[2] = b2[2] = bname[2] = bwipe[2] = 0;

    if (stage == START) {
        text(pad, y, _("Reading the disks needs your password (sudo)."), T.text);
        text(pad, y + line_h, _("Booted from the ISO, a blank disk is laid out already;"), T.dim);
        text(pad, y + 2 * line_h, _("installing then adds what starts it (GRUB)."), T.dim);
        text(pad, y + 4 * line_h, _("The disk starts with UEFI or with a BIOS (legacy, CSM)."), T.dim);
        text(pad, y + 5 * line_h, _("With UEFI, turn Secure Boot off in the firmware setup:"), T.dim);
        text(pad, y + 6 * line_h, _("LeptOS is not signed, and the firmware would refuse it."), T.dim);
    } else if (stage == CHOOSE) {
        int row_h = line_h + 8;
        int disk_rows = ndisks < 2 ? 2 : ndisks;   /* room for the apps below */
        ui_field(&win, &T, pad, y, WIDTH - 2 * pad, row_h * disk_rows + 4);
        for (int i = 0; i < ndisks; i++) {
            int ry = y + 2 + i * row_h;
            int sel = i == chosen;
            if (sel)
                gfx_fill(&win, pad + 2, ry, WIDTH - 2 * pad - 4, row_h, T.sel);
            char line[LINE_LEN + 32];
            rat_snprintf(line, sizeof line, "%s  %lu MiB  %s%s", disks[i].name,
                         (unsigned long)disks[i].mib, disks[i].what,
                         disks[i].in_use ? _(" (in use)") : "");
            text(pad + 6, ry + 4, line, sel ? T.onsel : T.text);
        }
        int below = y + row_h * disk_rows + 14;
        if (chosen >= 0)
            text(pad, below, what_happens(&disks[chosen]),
                 kept(&disks[chosen]) || disks[chosen].blank ? T.text : T.error);
        int ny = below + line_h + 8;
        if (chosen >= 0 && can_wipe(&disks[chosen])) {
            const char *l = _("Erase it and install fresh (files, apps and accounts on it are lost)");
            int box = line_h - 2;
            ui_outline(&win, pad, ny, box, box, 1, T.text);
            if (wipe)
                gfx_fill(&win, pad + 3, ny + 3, box - 6, box - 6, T.sel);
            text(pad + box + 8, ny + 1, l, T.text);
            bwipe[0] = pad;
            bwipe[1] = ny - 2;
            bwipe[2] = box + 8 + gfx_text_width(&win, l, scale);
            bwipe[3] = line_h + 4;
            ny += line_h + 8;
        }
        const char *label = _("Computer name:");
        text(pad, ny + 6, label, T.text);
        int nx = pad + gfx_text_width(&win, label, scale) + 10;
        if (chosen < 0 || can_name(&disks[chosen])) {
            bname[0] = nx;
            bname[1] = ny;
            bname[2] = WIDTH - pad - nx;
            bname[3] = line_h + 10;
            ui_field(&win, &T, nx, ny, bname[2], bname[3]);
            text(nx + 6, ny + 6, host, T.text);
            const char *hint = _("click to change");
            int hw = gfx_text_width(&win, hint, scale);
            if (gfx_text_width(&win, host, scale) + hw + 30 < bname[2])
                text(WIDTH - pad - 8 - hw, ny + 6, hint, T.dim);
        } else {
            text(nx, ny + 6, _("stays as it is on that disk"), T.dim);
        }
        if (npacks)
            draw_packs(pad, ny + line_h + 20, status_y - 6);
    } else {
        int top = y, rows = (status_y - line_h - 20 - top) / line_h;
        ui_field(&win, &T, pad, top, WIDTH - 2 * pad, rows * line_h + 8);
        int first = nlog > rows ? nlog - rows : 0;
        for (int i = first; i < nlog; i++) {
            const char *l = log_text[i];
            if (starts(l, "leptinstall: "))
                l += 13;                /* whose lines they are goes without saying */
            text(pad + 6, top + 4 + (i - first) * line_h, l, T.text);
        }
        if (stage == DONE && succeeded && asks_first) {     /* below how it went */
            text(pad, status_y, _("The first start then asks for your name and a password."), T.text);
            status_y -= line_h + 2;
        }
    }

    int by = HEIGHT - line_h - 24;
    ui_strip(&win, &T, 0, by - 10, WIDTH, HEIGHT - by + 10, 1);
    text(pad, status_y, status, stage == DONE && !succeeded ? T.error : T.text);
    if (stage == START)
        button(b1, WIDTH - pad, by, _("Find disks"), 1);
    else if (stage == CHOOSE)
        button(b1, WIDTH - pad, by, _("Install"), chosen >= 0);
    if (stage != RUNNING)
        button(b2, (b1[2] ? b1[0] - 8 : WIDTH - pad), by, _("Close"), 0);
    gfx_show(&win);
}

static int inside(const int *b, int x, int y)
{
    return b[2] && x >= b[0] && x < b[0] + b[2] && y >= b[1] && y < b[1] + b[3];
}

static int click(int x, int y)
{
    if (child)
        return 0;
    if (inside(b2, x, y))
        return 1;                       /* Close */
    if (inside(b1, x, y)) {
        if (stage == START)
            find_disks();
        else if (stage == CHOOSE)
            install();
        return 0;
    }
    if (inside(bname, x, y)) {
        ask_name();
        return 0;
    }
    if (inside(bwipe, x, y)) {
        wipe = !wipe;
        draw();
        return 0;
    }
    if (stage == CHOOSE) {
        int row_h = line_h + 8, top = line_h * 2 + 22;
        int i = (y - top) / row_h;
        if (y >= top && i < ndisks) {
            wipe = wipe && i == chosen;
            chosen = i;
            draw();
        }
        if (npacks && pack_rows && y >= pack_top + 4 && y < pack_top + 4 + pack_fit * pack_row_h &&
            x >= 12) {
            if (pack_fit < pack_rows && x >= WIDTH - 24) {  /* the bar: a page up or down */
                int mid = pack_fit * pack_row_h * (2 * pack_first + pack_fit) / (2 * pack_rows);
                pack_first += y - pack_top - 3 < mid ? -pack_fit : pack_fit;
                draw();
                return 0;
            }
            int col = (x - 12) / pack_col_w, row = (y - pack_top - 4) / pack_row_h + pack_first;
            int k = col * pack_rows + row;
            if (col < 2 && k < npacks) {
                packs[k].on = !packs[k].on;
                draw();
            }
        }
    }
    return 0;
}

int main(void)
{
    textdomain("installer");
    ui_theme_load(&T);
    hostname_read(host);
    if (gfx_open(&win, WIDTH, HEIGHT, _("Install LeptOS")) < 0)
        return 2;
    scale = gfx_font_scale(&win);
    line_h = 9 * scale;
    draw();

    for (;;) {
        struct gfx_event ev;
        gfx_wait_timeout(&win, &ev, child ? 100 : 1000);
        if (child && pty_master >= 0) {
            char buf[512];
            int64_t n;
            int any = 0;
            while ((n = pty_read((uint32_t)pty_master, buf, sizeof buf)) > 0) {
                take(buf, n);
                any = 1;
            }
            if (any)
                draw();
        }
        switch (ev.type) {
        case WIN_EVENT_CLOSE:
            if (!child) {
                gfx_close(&win);
                return 0;
            }
            break;
        case WIN_EVENT_LOOK:
            ui_theme_use(&T, ev.theme);
            draw();
            break;
        case WIN_EVENT_KEY:                     /* Enter: the main button; Escape: Close */
            if (!ev.key.pressed || child)
                break;
            if (ev.key.extended) {              /* Up, Down: the apps */
                if (stage == CHOOSE && (ev.key.scancode == 0x48 || ev.key.scancode == 0x50)) {
                    pack_first += ev.key.scancode == 0x48 ? -1 : 1;
                    draw();
                }
                break;
            }
            if (ev.key.scancode == 0x1C) {
                if (stage == START)
                    find_disks();
                else if (stage == CHOOSE)
                    install();
            } else if (ev.key.scancode == 0x01) {
                gfx_close(&win);
                return 0;
            }
            break;
        case WIN_EVENT_MOUSE:
            if (ev.kind == WIN_MOUSE_WHEEL && stage == CHOOSE) {
                pack_first += ev.wheel;
                draw();
                break;
            }
            if ((ev.buttons & INPUT_BUTTON_LEFT) && ev.kind == WIN_MOUSE_PRESS &&
                click(ev.x, ev.y)) {
                gfx_close(&win);
                return 0;
            }
            break;
        case GFX_EVENT_MESSAGE:
            if (child && ev.from == RAT_KERNEL_PID && ev.message.type == RAT_MSG_EXITED) {
                uint64_t pid;
                memcpy(&pid, ev.message.data, sizeof pid);
                if (pid == child)
                    finish();
            }
            break;
        default:
            break;
        }
    }
}
