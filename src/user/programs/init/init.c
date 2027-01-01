/*
 * init - starts the programs listed in /kernel/launch.list, once the
 * kernel has finished booting and the desktop is up.
 *
 * The kernel reads no files (the filesystem is a program, like this one),
 * so the kernel starts init from a GRUB module, as root, and init does the
 * reading. One program per line, in order:
 *
 *   [wait] [as <user>] <path> [arguments...]      # comment
 *
 *   wait       wait for it to end before going on (tests, setup steps)
 *   as <user>  run it as that user (from /etc/passwd: uid and group);
 *              without it, it runs as root
 *
 * The list decides what runs as root, so it is only believed when nobody
 * but root can change it: "/", "/kernel" and the list itself, and each
 * program it names, must be owned by root and not writable by group or
 * others. Otherwise init refuses (the whole list, or that line) and says
 * so. A bad line is reported and skipped; the rest still runs.
 *
 * With the kernel option "tests" (its argument) init then runs the boot tests,
 * a list of the same kind in the tests pack.
 *
 * Afterwards init stays, collecting the programs it started when they end.
 */

#include "rat.h"
#include "fs.h"
#include "machineid.h"

#define LAUNCH   "/kernel/launch.list"
#define TESTS    "/apps/tests/share/tests.list"
#define FSTAB    "/etc/fstab"
#define FILE_MAX 65536           /* launch.list outgrew 4096, then 16384 (LP5) */
#define TOKENS   32
#define ARGS_MAX 1024

static char list[FILE_MAX + 1];
static char passwd[FILE_MAX + 1];
static char fstab[FILE_MAX + 1];
static int line_number;
static const char *list_path = LAUNCH;      /* the list being run */
#define LIST list_path

/* "launch.list:3: ..." */
static void complain(const char *what, const char *detail, int64_t code)
{
    if (code)
        rat_printf("%s:%d: %s '%s' (%ld)\n", LIST, line_number, what, detail, code);
    else
        rat_printf("%s:%d: %s '%s'\n", LIST, line_number, what, detail);
}

/* A whole (small) file into buf, 0-terminated; its length or an error. */
static int64_t read_file(const char *path, char *buf)
{
    struct fs_stat st;
    int64_t h = fs_open(path, FS_READ_ACCESS, 0, &st);
    if (h < 0)
        return h;
    int64_t n = st.size <= FILE_MAX ? 0 : RAT_ENOSPC;
    while (n >= 0 && (uint64_t)n < st.size) {   /* one read gives at most FS_DATA_MAX */
        uint64_t want = st.size - (uint64_t)n < FS_DATA_MAX ? st.size - (uint64_t)n : FS_DATA_MAX;
        int64_t got = fs_read((uint32_t)h, (uint64_t)n, buf + n, want);
        if (got <= 0) {
            n = got < 0 ? got : n;
            break;
        }
        n += got;
    }
    fs_close((uint32_t)h);
    if (n >= 0)
        buf[n] = '\0';
    return n;
}

/* Owned by root, and only root may write it? */
static int only_root_writes(const struct fs_stat *st)
{
    return st->uid == RAT_ROOT_UID && !(st->mode & 022);
}

static int path_is_safe(const char *path)
{
    struct fs_stat st;
    int64_t r = fs_stat(path, &st);
    if (r < 0) {
        rat_printf("%s: cannot check '%s' (%ld)\n", LIST, path, r);
        return 0;
    }
    if (!only_root_writes(&st)) {
        rat_printf("refused: '%s' is owned by %u with mode %o; only root may be able to "
                   "change it\n", path, st.uid, st.mode);
        return 0;
    }
    return 1;
}

/* Mount the filesystems in /etc/fstab: "<server> <mountpoint>" per line, '#'
   comments and blank lines ignored. init is root, so mountd accepts these.
   Like the launch list, fstab is believed only if root alone can write it,
   since a mount redirects where paths go. An absent fstab is fine. */
static void mount_fstab(void)
{
    struct fs_stat st;
    if (fs_stat(FSTAB, &st) < 0)
        return;                         /* no fstab: just the system mounts */
    if (!path_is_safe(FSTAB))
        return;                         /* path_is_safe already said why */
    int64_t n = read_file(FSTAB, fstab);
    if (n < 0) {
        rat_printf("%s: cannot read (%ld)\n", FSTAB, n);
        return;
    }
    int mounted = 0;
    for (char *line = fstab; line && *line;) {
        char *end = line;
        while (*end && *end != '\n')
            end++;
        char *next = *end ? end + 1 : NULL;
        *end = '\0';

        char *s = line;
        while (*s == ' ' || *s == '\t')
            s++;
        if (*s && *s != '#') {
            char *server = s;
            while (*s && *s != ' ' && *s != '\t')
                s++;
            while (*s == ' ' || *s == '\t')
                *s++ = '\0';            /* terminate the server token */
            char *at = s;
            while (*s && *s != ' ' && *s != '\t')
                s++;
            *s = '\0';
            if (*server && *at) {
                int64_t r = fs_mount(at, server);
                if (r < 0)
                    rat_printf("%s: cannot mount %s at %s (%ld)\n", FSTAB, server, at, r);
                else
                    mounted++;
            }
        }
        line = next;
    }
    if (mounted)
        rat_printf("init: mounted %d filesystem(s) from %s\n", mounted, FSTAB);
}

/* ------------------------------------------------------------------------ */
/* Users                                                                    */
/* ------------------------------------------------------------------------ */

static uint64_t to_number(const char *s, size_t n, int *ok)
{
    uint64_t v = 0;
    *ok = n > 0;
    for (size_t i = 0; i < n; i++) {
        if (s[i] < '0' || s[i] > '9' || v > 100000000)
            *ok = 0;
        v = v * 10 + (uint64_t)(s[i] - '0');
    }
    return v;
}

/* The user's uid and group from /etc/passwd (name:x:uid:gid:...). */
static int find_user(const char *name, uint32_t *uid, uint32_t *gid)
{
    if (passwd[0] == '\0' && read_file("/etc/passwd", passwd) < 0)
        return 0;
    size_t name_len = strlen(name);
    for (const char *l = passwd; *l;) {
        const char *field[4];
        size_t len[4];
        const char *p = l;
        int fields = 0;
        while (fields < 4) {
            field[fields] = p;
            while (*p && *p != ':' && *p != '\n')
                p++;
            len[fields] = (size_t)(p - field[fields]);
            fields++;
            if (*p != ':')
                break;
            p++;
        }
        int ok_uid, ok_gid;
        if (fields == 4 && len[0] == name_len && !memcmp(field[0], name, name_len)) {
            *uid = (uint32_t)to_number(field[2], len[2], &ok_uid);
            *gid = (uint32_t)to_number(field[3], len[3], &ok_gid);
            return ok_uid && ok_gid;
        }
        while (*l && *l != '\n')
            l++;
        if (*l)
            l++;
    }
    return 0;
}

/* ------------------------------------------------------------------------ */
/* Starting a program                                                       */
/* ------------------------------------------------------------------------ */

/* Load `path` (it must have an x bit, and only root may change it: it
   may run as root) and start it with the command line tokens[0..count). */
static int64_t start(char **tokens, int count, int as_user, uint32_t uid, uint32_t gid)
{
    const char *path = tokens[0];
    struct fs_stat st;
    int64_t h = fs_open(path, FS_READ_ACCESS, 0, &st);
    if (h < 0) {
        complain("cannot open", path, h);
        return h;
    }
    int64_t err = 0;
    if (!(st.mode & 0111) || st.type != FS_TYPE_FILE) {
        complain("not a program (no x bit)", path, 0);
        err = RAT_EACCES;
    } else if (!only_root_writes(&st)) {
        complain("refused: not only root may change", path, 0);
        err = RAT_EPERM;
    }
    uint64_t size = (st.size + 4095) & ~4095ull;
    int64_t image = err ? err : sys_mmap(0, size ? size : 4096);
    if (!err && image < 0)
        err = image;
    uint64_t done = 0;
    while (!err && done < st.size) {
        int64_t n = fs_read((uint32_t)h, done, (char *)image + done, st.size - done);
        if (n <= 0)
            err = n < 0 ? n : RAT_EIO;
        done += n > 0 ? (uint64_t)n : 0;
    }
    fs_close((uint32_t)h);

    if (!err) {
        static char args[ARGS_MAX];
        size_t len = 0;
        for (int i = 0; i < count && !err; i++) {
            size_t n = strlen(tokens[i]) + 1;
            if (len + n > sizeof(args))
                err = RAT_ENOSPC;
            else
                memcpy(args + len, tokens[i], n);
            len += n;
        }
        /* The environment: only RAT_EXE, the program's path, for ld.so
           (a pack's own libraries: $ORIGIN, ldso.c). */
        char exe[300];
        rat_snprintf(exe, sizeof exe, "RAT_EXE=%s", path);
        size_t en = strlen(exe) + 1;
        uint64_t envc = 0;
        if (!err && path[0] == '/' && len + en <= sizeof(args)) {
            memcpy(args + len, exe, en);
            len += en;
            envc = 1;
        }
        const char *base = path;
        for (const char *p = path; *p; p++)
            if (*p == '/')
                base = p + 1;
        char name[16];
        rat_snprintf(name, sizeof(name), "%s", base);
        struct rat_spawn s = {
            .image = (uint64_t)image, .image_size = st.size, .name = (uint64_t)name,
            .args = (uint64_t)args, .args_size = len, .argc = (uint64_t)count, .envc = envc,
            .flags = as_user ? RAT_SPAWN_AS : 0, .uid = uid, .gid = gid,
            .path = path[0] == '/' && strlen(path) < RAT_PROC_PATH_MAX ? (uint64_t)path : 0,
        };
        if (!err)
            err = sys_spawn_full(&s);
        if (err < 0)
            complain("cannot start", path, err);
    }
    if (image > 0)
        sys_munmap((uint64_t)image, size ? size : 4096);
    return err;
}

/* One line of the list: split at spaces (it is changed in place). */
static void run_line(char *line)
{
    char *tokens[TOKENS];
    int count = 0;
    for (char *p = line; *p && count < TOKENS;) {
        while (*p == ' ' || *p == '\t')
            p++;
        if (!*p || *p == '#')
            break;
        tokens[count++] = p;
        while (*p && *p != ' ' && *p != '\t')
            p++;
        if (*p)
            *p++ = '\0';
    }
    if (count == 0)
        return;                         /* blank or only a comment */

    int first = 0, wait = 0, as_user = 0;
    uint32_t uid = RAT_ROOT_UID, gid = 0;
    const char *user = "root";
    for (;;) {
        if (first < count && !strcmp(tokens[first], "wait")) {
            wait = 1;
            first++;
        } else if (first + 1 < count && !strcmp(tokens[first], "as")) {
            user = tokens[first + 1];
            if (!find_user(user, &uid, &gid)) {
                complain("no such user", user, 0);
                return;
            }
            as_user = 1;
            first += 2;
        } else {
            break;
        }
    }
    if (first == count || tokens[first][0] != '/') {
        complain("expected an absolute path, not", first < count ? tokens[first] : "", 0);
        return;
    }

    int64_t pid = start(tokens + first, count - first, as_user, uid, gid);
    if (pid < 0)
        return;
    rat_printf("started %s as %s (pid %ld)\n", tokens[first], user, pid);
    if (wait) {
        int64_t code = sys_wait((uint64_t)pid);
        rat_printf("%s (pid %ld) exited with code %ld\n", tokens[first], pid, code);
    } else {
        sys_watch((uint64_t)pid);       /* to collect it when it ends */
    }
}

/*
 * Empty /tmp, as Unix systems do at boot: on the persistent disk it would
 * otherwise keep every earlier boot's files, and programs that name their
 * files by pid (pids repeat from boot to boot) would find old ones. /tmp
 * itself stays, with its mode. Nothing has used /tmp yet: init starts
 * before any session, and the launch list after this.
 *
 * Without recursion (init's stack is small): list the current directory
 * from `skip[depth]`; a file or link is deleted, a directory is entered,
 * and an empty directory is deleted on the way back up. An entry that
 * cannot be removed is passed over (its index + 1 becomes the level's
 * skip), so a stuck entry never makes it loop.
 */
#define TMP_DEPTH 64

static void clear_tmp(void)
{
    static char path[FS_PATH_MAX];
    static uint64_t skip[TMP_DEPTH], at[TMP_DEPTH], cut[TMP_DEPTH];
    char name[FS_NAME_MAX];
    struct fs_stat st;
    int depth = 0;
    uint32_t removed = 0, left = 0;

    memcpy(path, "/tmp", 5);
    skip[0] = 0;
    for (;;) {
        int64_t h = fs_open(path, FS_READ_ACCESS, 0, NULL);
        int64_t r = h < 0 ? h : fs_list((uint32_t)h, skip[depth], name, &st);
        if (h >= 0)
            fs_close((uint32_t)h);
        if (r < 0) {                        /* empty (or only stuck entries) */
            if (depth == 0)
                break;
            int gone = fs_delete(path) == 0;
            depth--;
            path[cut[depth]] = '\0';        /* back up one level */
            if (gone) {
                removed++;
            } else {
                left++;
                skip[depth] = at[depth] + 1;
            }
            continue;
        }
        uint64_t len = strlen(path), nlen = strlen(name);
        if (len + 1 + nlen >= sizeof path) {
            left++;                         /* cannot even name it */
            skip[depth] = (uint64_t)r + 1;
            continue;
        }
        path[len] = '/';
        memcpy(path + len + 1, name, nlen + 1);
        if (st.type == FS_TYPE_DIR && depth + 1 < TMP_DEPTH) {
            at[depth] = (uint64_t)r;
            cut[depth] = len;
            depth++;
            skip[depth] = 0;
            continue;
        }
        if (st.type != FS_TYPE_DIR && fs_delete(path) == 0) {
            removed++;
        } else {
            left++;
            skip[depth] = (uint64_t)r + 1;
        }
        path[len] = '\0';
    }
    if (removed || left)
        rat_printf("init: /tmp emptied: %u removed%s\n", removed,
                   left ? ", some could not be" : "");
}

/* /etc/machine-id, if there is none yet (machineid.h): 0444, root's. */
static void make_machine_id(void)
{
    struct fs_stat st;
    if (fs_stat(MACHINE_ID_PATH, &st) == 0)
        return;
    char id[MACHINE_ID_LEN + 1];
    int64_t h = machine_id_make(id) < 0 ? RAT_EIO
                                        : fs_open(MACHINE_ID_PATH, FS_CREATE | FS_WRITE_ACCESS, 0444, &st);
    if (h < 0) {
        rat_printf("init: cannot write %s (%ld)\n", MACHINE_ID_PATH, h);
        return;
    }
    int64_t w = fs_write((uint32_t)h, 0, id, MACHINE_ID_LEN);
    fs_close((uint32_t)h);
    if (w != MACHINE_ID_LEN) {
        fs_delete(MACHINE_ID_PATH);         /* none rather than half of one */
        rat_printf("init: cannot write %s (%ld)\n", MACHINE_ID_PATH, w);
        return;
    }
    rat_printf("init: this machine's ID made: %s", id);
}

/* Run a list, line by line. It, and everything on the way to it, must be
   root's alone. */
static void run_list(const char *path)
{
    static char part[128];
    list_path = path;
    line_number = 0;
    int64_t n = path_is_safe("/") ? 0 : RAT_EPERM;
    for (size_t i = 1; n == 0 && path[i]; i++) {
        if (path[i] != '/')
            continue;
        rat_snprintf(part, sizeof part, "%s", path);
        part[i] = '\0';
        if (!path_is_safe(part))
            n = RAT_EPERM;
    }
    if (n == 0)
        n = path_is_safe(path) ? read_file(path, list) : RAT_EPERM;
    if (n < 0) {
        rat_printf("nothing launched: cannot use %s (%ld)\n", path, n);
        return;
    }
    for (char *line = list; line;) {
        char *end = line;
        while (*end && *end != '\n')
            end++;
        char *next = *end ? end + 1 : NULL;
        *end = '\0';
        line_number++;
        run_line(line);
        line = next;
    }
}

int main(uint64_t tests)
{
    /* Bring up the filesystems in /etc/fstab before launching anything. */
    mount_fstab();

    /* A fresh /tmp for this boot. */
    clear_tmp();

    /* The machine's ID, once (the first boot of an installed disk has the
       installer's; a live system makes one at every boot). */
    make_machine_id();

    run_list(LAUNCH);
    if (tests) {
        /* Both answer once they are ready: the packs mounted, the daemons
           started. */
        char packs[] = "wait /bin/pkg list", daemons[] = "wait /bin/daemon list";
        run_line(packs);
        run_line(daemons);
        run_list(TESTS);
        rat_printf("init: the boot tests are over\n");
    }

    /* Collect the programs we started as they end (only the kernel's
       word counts). */
    for (;;) {
        struct rat_message msg;
        if (sys_receive(&msg) < 0 || msg.sender != RAT_KERNEL_PID ||
            msg.type != RAT_MSG_EXITED)
            continue;
        uint64_t pid;
        memcpy(&pid, msg.data, sizeof(pid));
        int64_t code = sys_wait(pid);
        rat_printf("pid %lu ended with code %ld\n", pid, code);
    }
}
