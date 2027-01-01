/*
 * sysupgrade - upgrade the LeptOS installed on a disk to the one this disc
 * or stick started: its programs, libraries, kernel and boot files, apps,
 * and the version of its filesystem. Homes, users, settings and other
 * files stay. Behind the installer disc's "System Patcher" menu entry
 * (syspatcher is its window); docs/upgrading.md.
 *
 *   sysupgrade list                 the disks with a LeptOS on them, as
 *                                   tab-separated lines: system, disk,
 *                                   version, name, RatFS version, state
 *   sysupgrade run <disk> [--yes]   upgrade it (without --yes: asks first)
 *   sysupgrade --tree <new> <old>   only the files, from one directory
 *                                   tree to another (for the tests)
 *
 * Runs as root, from the disc's system in memory (root=ram): the disk must
 * not be the running system's.
 *
 * What is the system's: /usr/share/system/files.txt, which every build
 * makes (tools/mkpatch/filelist.py), lists each file with its hash. The
 * new system's says what to write; the installed one's says what the files
 * were when it was installed, and so what somebody changed since:
 *
 *   outside /etc    every file of the new list is written if it differs;
 *                   one changed by hand is kept in /var/lib/patch/changed.
 *                   One the old list has and the new one has not is
 *                   removed, unless it was changed by hand.
 *   /etc            a file nobody changed is replaced; a changed one
 *                   stays, and the new one goes beside it as <file>.new;
 *                   one the administrator removed stays away. Users and
 *                   groups the system has gained are added to passwd,
 *                   group and shadow. os-release is replaced.
 *   /home /tmp /trash /var   left alone (missing folders are made).
 *   packs           an installed app this disc has in a newer or equal
 *                   version is renewed from it, if its signature is good.
 *
 * Cut off (power, a crash): start it again. Every file is written beside
 * its place and renamed, so none is half written; what is done already is
 * passed over. /var/lib/patch/upgrading is there from the first change to
 * the last, and `list` says "unfinished". There is no undo: the older
 * LeptOS could not read the volume any more once its RatFS is raised.
 *
 * What it says is also in /var/lib/patch/upgrade.log on the upgraded disk.
 * Lines "progress <done> <all>" are for the window.
 */

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <rat/block.h>

#include "disks.h"
#include "ratfs/ratfs_lib.h"
#include "rat.h"
#include "sha256.h"

#define LIST     "/usr/share/system/files.txt"
#define STATE    "/var/lib/patch"
#define MARK     STATE "/upgrading"
#define LOG      STATE "/upgrade.log"
#define REGISTRY "/var/lib/pkg/registry"
#define PATHLEN  512

extern char **environ;

/* ---- small things ------------------------------------------------------- */

/* What was said, for LOG on the upgraded disk. */
static char said[32768];
static size_t nsaid;

static void say_v(const char *before, const char *fmt, va_list ap)
{
    char line[1200];
    int n = snprintf(line, sizeof line, "%s", before);
    vsnprintf(line + n, sizeof line - (size_t)n, fmt, ap);
    puts(line);
    fflush(stdout);
    size_t k = strlen(line);
    if (strncmp(line, "progress ", 9) && nsaid + k + 1 < sizeof said) {
        memcpy(said + nsaid, line, k);
        said[nsaid + k] = '\n';
        nsaid += k + 1;
    }
}

static void say(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    say_v("", fmt, ap);
    va_end(ap);
}

static int fail(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    say_v("sysupgrade: ", fmt, ap);
    va_end(ap);
    return -1;
}

/* root + path into out: -1 if it does not fit. */
static int at(char *out, const char *root, const char *path)
{
    int n = snprintf(out, PATHLEN, "%s%s", strcmp(root, "/") ? root : "", path);
    return n < 0 || n >= PATHLEN ? fail("%s: the path is too long", path) : 0;
}

/* A whole file, 0-terminated (free it), or NULL. */
static char *slurp(const char *path, size_t *len)
{
    int fd = open(path, O_RDONLY);
    struct stat st;
    if (fd < 0 || fstat(fd, &st) < 0 || !S_ISREG(st.st_mode)) {
        if (fd >= 0)
            close(fd);
        return NULL;
    }
    char *b = malloc((size_t)st.st_size + 1);
    size_t n = 0;
    ssize_t r;
    while (b && n < (size_t)st.st_size && (r = read(fd, b + n, (size_t)st.st_size - n)) > 0)
        n += (size_t)r;
    close(fd);
    if (b && n != (size_t)st.st_size) {
        free(b);
        return NULL;
    }
    if (b)
        b[n] = '\0';
    if (len)
        *len = n;
    return b;
}

static void hex(const uint8_t *h, char out[65])
{
    for (int i = 0; i < 32; i++)
        snprintf(out + 2 * i, 3, "%02x", h[i]);
}

static char iobuf[65536];

/* The file's SHA-256; -1 if it cannot be read. */
static int hash_file(const char *path, char out[65])
{
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return -1;
    struct sha256 s;
    sha256_init(&s);
    ssize_t n;
    while ((n = read(fd, iobuf, sizeof iobuf)) > 0)
        sha256_update(&s, iobuf, (size_t)n);
    close(fd);
    if (n < 0)
        return -1;
    uint8_t h[32];
    sha256_final(&s, h);
    hex(h, out);
    return 0;
}

/* The directories a path needs, as the system's are (root's, 0755). */
static void make_parents(const char *path)
{
    char d[PATHLEN];
    snprintf(d, sizeof d, "%s", path);
    for (char *p = d + 1; *p; p++)
        if (*p == '/') {
            *p = '\0';
            mkdir(d, 0755);
            *p = '/';
        }
}

/* Finish a file written at tmp: mode, owner, on the disk, in its place. */
static int settle(int fd, const char *tmp, const char *path, uint32_t mode, uint32_t uid, uint32_t gid)
{
    int bad = fsync(fd) < 0;
    bad |= close(fd) < 0;
    /* The owner first: giving a file away clears its setuid bit. */
    if (bad || chown(tmp, (uid_t)uid, (gid_t)gid) < 0 || chmod(tmp, (mode_t)mode) < 0 || rename(tmp, path) < 0) {
        fail("cannot write %s: %s", path, strerror(errno));
        unlink(tmp);
        return -1;
    }
    return 0;
}

static int write_text(const char *path, const char *text, size_t len, uint32_t mode, uint32_t uid, uint32_t gid)
{
    char tmp[PATHLEN + 16];
    snprintf(tmp, sizeof tmp, "%s.upgrade", path);
    make_parents(path);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0)
        return fail("cannot write %s: %s", path, strerror(errno));
    for (size_t o = 0; o < len; ) {
        ssize_t n = write(fd, text + o, len - o);
        if (n <= 0) {
            fail("cannot write %s: %s", path, strerror(errno));
            close(fd);
            unlink(tmp);
            return -1;
        }
        o += (size_t)n;
    }
    return settle(fd, tmp, path, mode, uid, gid);
}

static int copy_file(const char *from, const char *to, uint32_t mode, uint32_t uid, uint32_t gid)
{
    char tmp[PATHLEN + 16];
    snprintf(tmp, sizeof tmp, "%s.upgrade", to);
    make_parents(to);
    int in = open(from, O_RDONLY);
    if (in < 0)
        return fail("cannot read %s: %s", from, strerror(errno));
    int out = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (out < 0) {
        fail("cannot write %s: %s", to, strerror(errno));
        close(in);
        return -1;
    }
    ssize_t n;
    while ((n = read(in, iobuf, sizeof iobuf)) > 0)
        for (ssize_t o = 0; o < n; ) {
            ssize_t w = write(out, iobuf + o, (size_t)(n - o));
            if (w <= 0) {
                fail("cannot write %s: %s", to, strerror(errno));
                close(in);
                close(out);
                unlink(tmp);
                return -1;
            }
            o += w;
        }
    close(in);
    if (n < 0) {
        fail("cannot read %s: %s", from, strerror(errno));
        close(out);
        unlink(tmp);
        return -1;
    }
    return settle(out, tmp, to, mode, uid, gid);
}

static int make_link(const char *target, const char *path)
{
    char tmp[PATHLEN + 16];
    snprintf(tmp, sizeof tmp, "%s.upgrade", path);
    make_parents(path);
    unlink(tmp);
    if (symlink(target, tmp) < 0 || rename(tmp, path) < 0) {
        fail("cannot make the link %s: %s", path, strerror(errno));
        unlink(tmp);
        return -1;
    }
    return 0;
}

static int run(const char *const *argv)
{
    pid_t pid;
    int st;
    fflush(stdout);
    if (posix_spawn(&pid, argv[0], NULL, NULL, (char *const *)argv, environ) != 0 ||
        waitpid(pid, &st, 0) != pid)
        return -1;
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

/* Versions by their numbers: "2027.10" is newer than "2027.2". */
static int version_cmp(const char *a, const char *b)
{
    while (*a || *b) {
        if (*a >= '0' && *a <= '9' && *b >= '0' && *b <= '9') {
            char *ea, *eb;
            unsigned long x = strtoul(a, &ea, 10), y = strtoul(b, &eb, 10);
            if (x != y)
                return x < y ? -1 : 1;
            a = ea;
            b = eb;
        } else if (*a != *b) {
            return (unsigned char)*a < (unsigned char)*b ? -1 : 1;
        } else {
            a++;
            b++;
        }
    }
    return 0;
}

/* KEY=value or KEY="value" in an os-release text. */
static void release_value(const char *text, const char *key, char *out, size_t cap)
{
    size_t k = strlen(key);
    out[0] = '\0';
    for (const char *l = text; l && *l; l = strchr(l, '\n') ? strchr(l, '\n') + 1 : NULL)
        if (!strncmp(l, key, k) && l[k] == '=') {
            const char *v = l + k + 1;
            if (*v == '"')
                v++;
            size_t n = strcspn(v, "\"\n\t");
            snprintf(out, cap, "%.*s", (int)n, v);
            return;
        }
}

/* ---- the lists ----------------------------------------------------------- */

struct item {
    char kind;                      /* 'f'ile, 'l'ink, 'd'irectory */
    const char *path;
    uint32_t mode, uid, gid;
    const char *hash;               /* a file's */
    unsigned long long size;
    const char *target;             /* a link's */
};
struct list {
    struct item *v;
    int n;
    char *text;                     /* what the items point into */
};

static int by_path(const void *a, const void *b)
{
    return strcmp(((const struct item *)a)->path, ((const struct item *)b)->path);
}

/* A plain absolute path: nothing in a list may lead out of the tree. */
static int path_ok(const char *p)
{
    return p[0] == '/' && p[1] && strlen(p) < PATHLEN - 128 && !strstr(p, "/../") && !strstr(p, "//") &&
           (strlen(p) < 3 || strcmp(p + strlen(p) - 3, "/.."));
}

/* tools/mkpatch/filelist.py's lines. 0, or -1: no list, or damaged. */
static int load_list(const char *path, struct list *l)
{
    memset(l, 0, sizeof *l);
    l->text = slurp(path, NULL);
    if (!l->text)
        return -1;
    int cap = 0;
    for (char *s = l->text; *s; s++)
        cap += *s == '\n';
    l->v = calloc((size_t)cap + 1, sizeof *l->v);
    char *save = NULL;
    for (char *line = strtok_r(l->text, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        if (*line == '#')
            continue;
        char *f[8];
        int n = 0;
        for (char *p = line; p && n < 8; ) {
            f[n++] = p;
            p = strchr(p, '\t');
            if (p)
                *p++ = '\0';
        }
        struct item it = { 0 };
        if (n == 7 && !strcmp(f[0], "file") && strlen(f[5]) == 64)
            it = (struct item){ 'f', f[1], (uint32_t)strtoul(f[2], NULL, 8), (uint32_t)atoi(f[3]),
                                (uint32_t)atoi(f[4]), f[5], strtoull(f[6], NULL, 10), NULL };
        else if (n == 3 && !strcmp(f[0], "link"))
            it = (struct item){ .kind = 'l', .path = f[1], .target = f[2] };
        else if (n == 5 && !strcmp(f[0], "dir"))
            it = (struct item){ 'd', f[1], (uint32_t)strtoul(f[2], NULL, 8), (uint32_t)atoi(f[3]),
                                (uint32_t)atoi(f[4]), NULL, 0, NULL };
        else if (!strcmp(f[0], "version"))
            continue;
        else
            return fail("%s: a line it does not know: %s", path, f[0]);
        if (!path_ok(it.path) || l->n > cap)
            return fail("%s: a bad path", path);
        l->v[l->n++] = it;
    }
    qsort(l->v, (size_t)l->n, sizeof *l->v, by_path);
    return l->n ? 0 : fail("%s is empty", path);
}

static const struct item *find(const struct list *l, const char *path)
{
    struct item key = { .path = path };
    return l->n ? bsearch(&key, l->v, (size_t)l->n, sizeof key, by_path) : NULL;
}

static int under(const char *path, const char *dir)
{
    size_t n = strlen(dir);
    return !strncmp(path, dir, n) && (path[n] == '/' || !path[n]);
}

/* The users' and the system's own data: files there are never touched. */
static int left_alone(const char *path)
{
    return under(path, "/home") || under(path, "/tmp") || under(path, "/trash") || under(path, "/var");
}

/* ---- the files ----------------------------------------------------------- */

enum { SAME, WRITE, WRITE_KEEP, BESIDE, SKIP };

/* What becomes of a file of the new list. have: does the tree's differ from
   the old list's (cur: its hash, "" if there is none)? */
static int decide(const struct item *it, const struct list *old, const char *path)
{
    char cur[65] = "", link[PATHLEN];
    struct stat st;
    int there = lstat(path, &st) == 0;
    if (there && S_ISREG(st.st_mode)) {
        if (hash_file(path, cur) < 0)
            snprintf(cur, sizeof cur, "unreadable");
    } else if (there && S_ISLNK(st.st_mode)) {
        ssize_t n = readlink(path, link, sizeof link - 1);
        link[n > 0 ? n : 0] = '\0';
    }
    const struct item *was = find(old, it->path);
    if (it->kind == 'l') {
        if (there && S_ISLNK(st.st_mode) && !strcmp(link, it->target))
            return SAME;
        return there && !S_ISLNK(st.st_mode) ? WRITE_KEEP : WRITE;
    }
    if (!strcmp(cur, it->hash))
        return (st.st_mode & 07777) == it->mode && st.st_uid == it->uid && st.st_gid == it->gid ? SAME
             : under(it->path, "/etc") ? SKIP : WRITE;
    /* There, but not in the installed system's list: somebody's own. */
    int changed = there && (was ? was->kind != 'f' || strcmp(cur, was->hash) : old->n > 0);
    if (under(it->path, "/etc")) {
        if (!there)
            return was ? SKIP : WRITE;          /* removed on purpose, or new */
        if (was && !changed)
            return WRITE;
        /* Changed here. If the system's own did not change, there is
           nothing to tell the administrator. */
        return was && !strcmp(was->hash, it->hash) ? SKIP : BESIDE;
    }
    return changed || (there && !S_ISREG(st.st_mode)) ? WRITE_KEEP : WRITE;
}

/* These have rules of their own, after all the others. */
static int special(const char *path)
{
    static const char *const s[] = { "/etc/os-release", "/etc/passwd", "/etc/group", "/etc/shadow",
                                     "/etc/machine-id", "/etc/hostname", LIST };
    for (size_t i = 0; i < sizeof s / sizeof s[0]; i++)
        if (!strcmp(path, s[i]))
            return 1;
    return 0;
}

/* Move a file somebody changed to /var/lib/patch/changed. */
static int keep_changed(const char *root, const char *path, const char *full)
{
    char to[PATHLEN], rel[PATHLEN];
    struct stat st;
    snprintf(rel, sizeof rel, STATE "/changed%s", path);
    if (at(to, root, rel) < 0)
        return -1;
    if (lstat(full, &st) == 0 && S_ISDIR(st.st_mode))
        return fail("%s is a folder here, but a file of the new system: move it away first", path);
    say("  %s was changed on this system: kept in " STATE "/changed", path);
    make_parents(to);
    if (S_ISREG(st.st_mode))
        return copy_file(full, to, (uint32_t)st.st_mode & 0777, (uint32_t)st.st_uid, (uint32_t)st.st_gid);
    unlink(to);
    return rename(full, to);
}

/* The lines of the new passwd or group (text) whose names the installed
   one has not, below id 1000 (the system's own): added at its end. Member
   lists stay empty: who is in a group is the administrator's to say.
   Names added to passwd go in names, for shadow. */
static int merge_users(const char *src, const char *dst, const char *file, char *names, size_t cap)
{
    char a[PATHLEN], b[PATHLEN];
    if (at(a, src, file) < 0 || at(b, dst, file) < 0)
        return -1;
    size_t len;
    struct stat st;
    char *new_ = slurp(a, NULL), *old = slurp(b, &len);
    if (!new_ || !old || stat(b, &st) < 0) {
        free(new_);
        free(old);
        return new_ ? fail("%s cannot be read", b) : 0;
    }
    int passwd = !strcmp(file, "/etc/passwd"), added = 0;
    char *out = malloc(len + strlen(new_) + 2);
    memcpy(out, old, len + 1);
    if (len && out[len - 1] != '\n')
        strcpy(out + len++, "\n");
    char *save = NULL;
    for (char *l = strtok_r(new_, "\n", &save); l; l = strtok_r(NULL, "\n", &save)) {
        size_t n = strcspn(l, ":");
        char *id = l[n] ? strchr(l + n + 1, ':') : NULL;
        if (*l == '#' || !n || n > 31 || !id || atoi(id + 1) >= 1000)
            continue;
        int there = 0;
        for (const char *o = old; o && *o; o = strchr(o, '\n') ? strchr(o, '\n') + 1 : NULL)
            there |= !strncmp(o, l, n + 1);
        if (there)
            continue;
        if (!passwd) {                  /* name:x:gid: */
            char *end = strchr(id + 1, ':');
            if (end)
                end[1] = '\0';
        }
        len += (size_t)sprintf(out + len, "%s\n", l);
        say("  %s: %.*s added", file, (int)n, l);
        if (names)
            snprintf(names + strlen(names), cap - strlen(names), "%.*s\n", (int)n, l);
        added++;
    }
    int r = added ? write_text(b, out, len, (uint32_t)st.st_mode & 0777, (uint32_t)st.st_uid,
                               (uint32_t)st.st_gid) : 0;
    free(out);
    free(new_);
    free(old);
    return r;
}

/* New system users cannot log in: a locked line each. */
static int lock_users(const char *dst, const char *names)
{
    char path[PATHLEN];
    if (!*names || at(path, dst, "/etc/shadow") < 0)
        return 0;
    size_t len;
    char *old = slurp(path, &len);
    if (!old)
        return 0;
    char *out = malloc(len + 4 * strlen(names) + 1);
    memcpy(out, old, len + 1);
    char list[512];
    snprintf(list, sizeof list, "%s", names);
    char *save = NULL;
    for (char *n = strtok_r(list, "\n", &save); n; n = strtok_r(NULL, "\n", &save))
        len += (size_t)sprintf(out + len, "%s:!\n", n);
    int r = write_text(path, out, len, 0600, 0, 0);
    free(out);
    free(old);
    return r;
}

/* The files of the new tree src into dst. 0, or -1 (said why). */
/* A patch half applied, and the backups for undoing patches, are about files
   that are replaced now: they go, once it is sure that the upgrade has room. */
static const char *const stale[] = { STATE "/journal", STATE "/stage", STATE "/backup" };

static void drop_stale(const char *dst)
{
    for (int i = 0; i < 3; i++) {
        char p[PATHLEN];
        const char *const rm[] = { "/bin/rm", "-rf", p, NULL };
        if (at(p, dst, stale[i]) < 0 || run(rm) != 0)
            say("%s could not be removed", stale[i]);
    }
}

/* The bytes of a file, or of everything in a folder. */
static unsigned long long tree_bytes(const char *path, int depth)
{
    struct stat st;
    if (lstat(path, &st) < 0)
        return 0;
    if (!S_ISDIR(st.st_mode))
        return S_ISREG(st.st_mode) ? (unsigned long long)st.st_size : 0;
    unsigned long long sum = 0;
    DIR *d = depth < 32 ? opendir(path) : NULL;
    for (struct dirent *e; d && (e = readdir(d)) != NULL; ) {
        char p[PATHLEN];
        if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..") &&
            snprintf(p, sizeof p, "%s/%s", path, e->d_name) < PATHLEN)
            sum += tree_bytes(p, depth + 1);
    }
    if (d)
        closedir(d);
    return sum;
}

static unsigned long long packs_room(const char *dst);

static int upgrade_tree(const char *src, const char *dst)
{
    static struct list new_, old;
    char a[PATHLEN], b[PATHLEN];
    if (at(a, src, LIST) < 0 || load_list(a, &new_) < 0)
        return fail("this system has no usable list of its files (" LIST ")");
    if (at(b, dst, LIST) < 0)
        return -1;
    if (load_list(b, &old) < 0)
        say("The installed system has no list of its files: changed ones cannot be told apart");

    /* First only look: what is to do, and is there room. */
    unsigned char *todo = calloc((size_t)new_.n, 1);
    unsigned long long bytes = 0;
    int count = 0, done = 0;
    say("Comparing the files...");
    for (int i = 0; i < new_.n; i++) {
        const struct item *it = &new_.v[i];
        if (it->kind == 'd' || left_alone(it->path) || special(it->path)) {
            todo[i] = SKIP;
            continue;
        }
        if (at(b, dst, it->path) < 0)
            return -1;
        todo[i] = (unsigned char)decide(it, &old, b);
        if (todo[i] == WRITE || todo[i] == WRITE_KEEP || todo[i] == BESIDE) {
            count++;
            bytes += it->size + 4096;
        }
        if (i % 100 == 0)
            say("progress %d %d", i, new_.n * 4);
    }
    struct statvfs vf;
    unsigned long long need = bytes + bytes / 8 + packs_room(dst) + (4u << 20), freed = 0;
    for (int i = 0; i < 3; i++)
        if (at(a, dst, stale[i]) == 0)
            freed += tree_bytes(a, 0);
    if (statvfs(dst, &vf) == 0 && (unsigned long long)vf.f_bfree * vf.f_frsize + freed < need)
        return fail("not enough room on the disk: %llu MiB are needed", (need >> 20) + 1);
    say("%d files to write (%llu MiB)", count, bytes >> 20);
    drop_stale(dst);

    char mark[PATHLEN];
    if (at(mark, dst, MARK) < 0 || write_text(mark, "sysupgrade\n", 11, 0644, 0, 0) < 0)
        return -1;
    for (int i = 0; i < new_.n; i++) {
        const struct item *it = &new_.v[i];
        if (at(a, src, it->path) < 0 || at(b, dst, it->path) < 0)
            return -1;
        if (it->kind == 'd') {              /* new folders: with their mode and owner */
            if (!under(it->path, "/home") && mkdir(b, 0755) == 0) {
                if (chown(b, it->uid, it->gid) < 0)
                    return fail("%s: %s", b, strerror(errno));
                chmod(b, (mode_t)it->mode);
            }
            continue;
        }
        if (todo[i] == SAME || todo[i] == SKIP)
            continue;
        if (todo[i] == WRITE_KEEP && keep_changed(dst, it->path, b) < 0)
            return -1;
        if (todo[i] == BESIDE) {
            strncat(b, ".new", sizeof b - strlen(b) - 1);
            say("  %s was changed on this system and stays; the new one is %s.new", it->path, it->path);
        }
        if ((it->kind == 'l' ? make_link(it->target, b) : copy_file(a, b, it->mode, it->uid, it->gid)) < 0)
            return -1;
        if (++done % 25 == 0 || done == count)
            say("progress %d %d", count + done * 3, count * 4 + 1);
    }

    /* What the new system does not have any more. */
    int removed = 0;
    for (int i = 0; i < old.n; i++) {
        const struct item *it = &old.v[i];
        char h[65], t[PATHLEN];
        if (it->kind == 'd' || left_alone(it->path) || special(it->path) || under(it->path, "/etc") ||
            find(&new_, it->path) || at(b, dst, it->path) < 0)
            continue;
        ssize_t n;
        int ours = it->kind == 'f' ? hash_file(b, h) == 0 && !strcmp(h, it->hash)
                 : (n = readlink(b, t, sizeof t - 1)) >= 0 && (t[n] = '\0', !strcmp(t, it->target));
        if (ours && unlink(b) == 0)
            removed++;
    }
    if (removed)
        say("%d files the new system does not need were removed", removed);

    char names[512] = "";
    if (merge_users(src, dst, "/etc/group", NULL, 0) < 0 ||
        merge_users(src, dst, "/etc/passwd", names, sizeof names) < 0 || lock_users(dst, names) < 0)
        return -1;
    /* These two last: until then the disk is what it was, by its own word. */
    static const char *const last[] = { "/etc/os-release", LIST };
    for (int i = 0; i < 2; i++)
        if (at(a, src, last[i]) < 0 || at(b, dst, last[i]) < 0 || copy_file(a, b, 0644, 0, 0) < 0)
            return -1;
    free(todo);
    return 0;
}

/* ---- the packs ----------------------------------------------------------- */

/* The registry line of pack `name` in text: its version and type. */
static int registry_find(const char *text, const char *name, char version[32], char type[32])
{
    for (const char *l = text; l && *l; l = strchr(l, '\n') ? strchr(l, '\n') + 1 : NULL) {
        char n[64], v[32], t[32];
        if (*l != '#' && sscanf(l, "%63s %31s %31s", n, v, t) == 3 && !strcmp(n, name)) {
            strcpy(version, v);
            strcpy(type, t);
            return 1;
        }
    }
    return 0;
}

/* Is this registry line's app one to renew? Then its new pack (from) and
   where it goes (to), and the version and type this disc has. */
static int pack_line(const char *l, const char *here, const char *dst, char name[64], char mount[128], char file[256],
                     char v2[32], char t2[32], char from[96], char to[PATHLEN])
{
    char ver[32], type[32];
    if (*l == '#' || sscanf(l, "%63s %31s %31s %127s %255s", name, ver, type, mount, file) != 5 ||
        !under(file, "/var/lib/pkg") || strstr(file, "/../") || !registry_find(here, name, v2, t2) ||
        version_cmp(ver, v2) > 0)
        return 0;
    snprintf(from, 96, "/proc/boot/%s.lapp", name);
    return access(from, R_OK) == 0 && at(to, dst, file) == 0;
}

/* The room upgrade_packs needs at most: each new pack is written beside the
   old one first, and may be larger. */
static unsigned long long packs_room(const char *dst)
{
    char path[PATHLEN];
    if (at(path, dst, REGISTRY) < 0)
        return 0;
    char *old = slurp(path, NULL), *here = slurp(REGISTRY, NULL), *save = NULL;
    unsigned long long grow = 0, largest = 0;
    for (char *l = old && here ? strtok_r(old, "\n", &save) : NULL; l; l = strtok_r(NULL, "\n", &save)) {
        char name[64], mount[128], file[256], v2[32], t2[32], from[96], to[PATHLEN];
        struct stat a, b;
        if (!pack_line(l, here, dst, name, mount, file, v2, t2, from, to) || stat(from, &a) < 0)
            continue;
        unsigned long long n = (unsigned long long)a.st_size, o = stat(to, &b) == 0 ? (unsigned long long)b.st_size : 0;
        grow += n > o ? n - o : 0;
        largest = n > largest ? n : largest;
    }
    free(old);
    free(here);
    return grow + largest + largest / 8;
}

static int upgrade_packs(const char *dst)
{
    char path[PATHLEN];
    if (at(path, dst, REGISTRY) < 0)
        return -1;
    size_t len;
    char *old = slurp(path, &len), *here = slurp(REGISTRY, NULL);
    struct stat st;
    if (!old || !here || stat(path, &st) < 0) {
        free(old);
        free(here);
        return 0;                       /* no apps */
    }
    char *out = malloc(len * 2 + 4096);
    size_t o = 0;
    int renewed = 0;                    /* (each line is written again, changed or not) */
    for (char *l = old, *nl; *l; l = nl) {
        nl = l + strcspn(l, "\n");
        if (*nl)
            *nl++ = '\0';
        char name[64], mount[128], file[256], v2[32], t2[32], from[96], to[PATHLEN];
        if (pack_line(l, here, dst, name, mount, file, v2, t2, from, to)) {
            char h1[65] = "", h2[65] = "";
            const char *const verify[] = { "/bin/pkg", "verify", from, NULL };
            int differs = hash_file(from, h1) == 0 && (hash_file(to, h2) < 0 || strcmp(h1, h2));
            if (differs && run(verify) != 0) {
                say("  app %s: this disc's copy does not pass its check: left as it was", name);
            } else if (differs && copy_file(from, to, 0644, 0, 0) < 0) {
                /* Not worth a stop: the boot files must still fit the new root. */
                say("  app %s: not renewed, left as it was", name);
            } else if (differs) {
                say("  app %s: %s", name, v2);
                renewed++;
                o += (size_t)sprintf(out + o, "%s %s %s %s %s\n", name, v2, t2, mount, file);
                continue;
            }
        }
        o += (size_t)sprintf(out + o, "%s\n", l);
    }
    int r = renewed ? write_text(path, out, o, (uint32_t)st.st_mode & 0777, (uint32_t)st.st_uid,
                                 (uint32_t)st.st_gid) : 0;
    if (r == 0)
        say("%d apps renewed", renewed);
    free(out);
    free(old);
    free(here);
    return r;
}

/* ---- the disks ----------------------------------------------------------- */

struct found {
    char disk[DISKS_NAME], part[DISKS_NAME];
    uint32_t ratfs;                 /* its volume's version */
    char version[32], pretty[64];
    int unfinished, bootable;
    const char *problem;            /* why it cannot be upgraded, or NULL */
};

struct peek {
    int64_t dev;
    uint64_t first;
};

static int peek_read(void *ctx, uint64_t sector, uint32_t count, void *buf)
{
    struct peek *p = ctx;
    static uint8_t rep[sizeof(struct block_reply) + BLOCK_MAX_PER_REQUEST * BLOCK_SIZE];
    struct block_request rq = { .op = BLOCK_READ, .count = count, .first = p->first + sector };
    if (count > BLOCK_MAX_PER_REQUEST)
        return -1;
    int64_t n = sys_call((uint64_t)p->dev, &rq, sizeof rq, rep, sizeof rep);
    if (n < (int64_t)(sizeof(struct block_reply) + (size_t)count * BLOCK_SIZE) ||
        ((struct block_reply *)rep)->status < 0)
        return -1;
    memcpy(buf, rep + sizeof(struct block_reply), (size_t)count * BLOCK_SIZE);
    return 0;
}

static int peek_write(void *ctx, uint64_t sector, uint32_t count, const void *buf)
{
    (void)ctx, (void)sector, (void)count, (void)buf;
    return -1;                          /* only looking */
}

static int64_t peek_path(struct ratfs_vol *v, const char *path)
{
    int64_t ino = RATFS_ROOT;
    char name[64];
    while (ino > 0 && *path) {
        size_t n = strcspn(++path, "/");
        snprintf(name, sizeof name, "%.*s", (int)n, path);
        ino = ratfs_lookup(v, (uint32_t)ino, name);
        path += n;
    }
    return ino;
}

/* What is on partition p of disk d, without mounting it: that would raise
   its RatFS at once. */
static int look(const struct disks_disk *d, const struct disks_part *p, struct found *f)
{
    static struct ratfs_vol v;
    memset(f, 0, sizeof *f);
    snprintf(f->disk, sizeof f->disk, "%s", d->name);
    snprintf(f->part, sizeof f->part, "%s", p->device);
    struct peek pk = { sys_lookup(d->name), p->first };
    struct ratfs_dev dev = { &pk, p->count, peek_read, peek_write };
    uint8_t sector[BLOCK_SIZE];
    if (pk.dev < 0 || peek_read(&pk, 0, 1, sector) < 0)
        return 0;
    const struct ratfs_super *sb = (const struct ratfs_super *)sector;
    if (!memcmp(sb->magic, RATFS_MAGIC, 8) && sb->version > RATFS_VERSION) {
        f->ratfs = sb->version;
        snprintf(f->version, sizeof f->version, "?");
        snprintf(f->pretty, sizeof f->pretty, "LeptOS");
        f->problem = "newer";
        return 1;
    }
    if (ratfs_open(&v, &dev) < 0)
        return 0;
    f->ratfs = v.sb.version;
    char text[4096];
    struct ratfs_inode ino;
    int64_t n = peek_path(&v, "/etc/os-release");
    if (n <= 0 || ratfs_inode_get(&v, (uint32_t)n, &ino) < 0 ||
        (n = ratfs_file_read(&v, &ino, 0, text, sizeof text - 1)) <= 0)
        return 0;
    text[n] = '\0';
    release_value(text, "VERSION_ID", f->version, sizeof f->version);
    release_value(text, "PRETTY_NAME", f->pretty, sizeof f->pretty);
    f->unfinished = peek_path(&v, MARK) > 0;
    for (int i = 0; i < d->nparts; i++)
        f->bootable |= !strcmp(d->parts[i].type, "boot");
    char *here = slurp("/etc/os-release", NULL), mine[32] = "";
    if (here)
        release_value(here, "VERSION_ID", mine, sizeof mine);
    free(here);
    f->problem = version_cmp(f->version, mine) > 0 ? "newer" : p->in_use || p->at[0] ? "in-use"
               : !f->bootable ? "no-boot" : NULL;
    return 1;
}

static struct disks_list disks;

static int find_systems(struct found *f, int max)
{
    int n = 0;
    if (disks_scan(&disks) < 0)
        return 0;
    for (int i = 0; i < disks.n; i++) {
        const struct disks_disk *d = &disks.d[i];
        /* Installed on SATA and NVMe disks only. "disk" is one of them. */
        if (strncmp(d->name, "sata", 4) && strncmp(d->name, "nvme", 4) && strcmp(d->name, "disk"))
            continue;
        for (int j = 0; j < d->nparts && n < max; j++)
            if (d->parts[j].n == 1 && !strcmp(d->parts[j].fs, "ratfs"))
                n += look(d, &d->parts[j], &f[n]);
    }
    return n;
}

static int cmd_list(void)
{
    static struct found f[16];
    int n = find_systems(f, 16);
    for (int i = 0; i < n; i++)
        printf("system\t%s\t%s\t%s\t%u\t%s\n", f[i].disk, f[i].version, f[i].pretty, f[i].ratfs,
               f[i].problem ? f[i].problem : f[i].unfinished ? "unfinished" : "ok");
    if (!n)
        printf("none\n");
    return 0;
}

/* The disc's own system, all of it in memory? */
static int from_ram(void)
{
    int fd = open("/proc/boot/cmdline", O_RDONLY);
    char text[256] = " ";
    ssize_t n = fd >= 0 ? read(fd, text + 1, sizeof text - 3) : 0;
    if (fd >= 0)
        close(fd);
    text[1 + (n > 0 ? n : 0)] = '\0';
    for (char *p = text; *p; p++)
        if (*p == '\n')
            *p = ' ';
    strcat(text, " ");
    return strstr(text, " root=ram ") != NULL;
}

static void history(const char *root, const char *from, const char *to)
{
    char path[PATHLEN], line[160], date[32];
    if (at(path, root, STATE "/history") < 0)
        return;
    time_t now = time(NULL);
    strftime(date, sizeof date, "%Y-%m-%dT%H:%M:%SZ", gmtime(&now));
    int n = snprintf(line, sizeof line, "%s disc %s %s Upgraded with the System Patcher\n", date, from, to);
    int fd = open(path, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd >= 0) {
        if (write(fd, line, (size_t)n) != n)
            say("The history of patches could not be written");
        close(fd);
    }
}

static int cmd_run(const char *disk, int yes)
{
    static struct found f[16];
    int n = find_systems(f, 16), k = -1;
    for (int i = 0; i < n; i++)
        if (!strcmp(f[i].disk, disk))
            k = i;
    if (k < 0)
        return fail("no LeptOS on '%s' (sysupgrade list shows them)", disk);
    struct found *s = &f[k];
    if (!from_ram() || (s->problem && !strcmp(s->problem, "in-use")))
        return fail("start the disc's \"System Patcher\" entry: the disk must not be in use");
    if (s->problem)
        return fail(!strcmp(s->problem, "newer") ? "the LeptOS on %s is newer than this disc's"
                    : "%s has no LeptOS boot partition: install over it instead", disk);
    char here[32] = "?", pretty[64] = "";
    char *rel = slurp("/etc/os-release", NULL);
    if (rel) {
        release_value(rel, "VERSION_ID", here, sizeof here);
        release_value(rel, "PRETTY_NAME", pretty, sizeof pretty);
    }
    free(rel);
    say("%s: %s (RatFS %u) becomes %s (RatFS %d)", disk, s->pretty, s->ratfs, pretty, RATFS_VERSION);
    if (!yes) {
        char answer[16] = "";
        printf("There is no way back but a copy of the disk. Go on? [y/N] ");
        fflush(stdout);
        if (!fgets(answer, sizeof answer, stdin) || (answer[0] != 'y' && answer[0] != 'Y'))
            return fail("nothing was changed");
    }

    say("Checking and mounting the disk...");
    char root[DISKS_AT];
    if (disks_mount(s->part, root, sizeof root) < 0)
        return fail("%s", disks_why());
    int r = upgrade_tree("/", root);
    if (r == 0)
        r = upgrade_packs(root);
    char log[PATHLEN];
    if (at(log, root, LOG) == 0)
        write_text(log, said, nsaid, 0644, 0, 0);
    if (chdir("/") < 0 || disks_unmount(root) < 0)
        r = fail("%s", disks_why());
    if (r < 0)
        return fail("NOT finished. Nothing of yours was lost: put right what it says above, and start the upgrade again");

    say("The kernel and the boot files...");
    const char *const boot[] = { "/sbin/leptinstall", "update", disk, "--upgraded", NULL };
    if (run(boot) != 0)
        return fail("the boot files could not be written: the disk may not start. Start the upgrade again");

    if (disks_mount(s->part, root, sizeof root) < 0)
        return fail("%s", disks_why());
    char mark[PATHLEN];
    if (at(mark, root, MARK) == 0)
        unlink(mark);
    history(root, s->version, here);
    if (disks_unmount(root) < 0)
        return fail("%s", disks_why());
    say("progress 1 1");
    say("Done. %s has %s now: take the disc or stick out and restart.", disk, pretty);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 4 && !strcmp(argv[1], "--tree"))
        return upgrade_tree(argv[2], argv[3]) < 0;
    if (argc < 2 || (strcmp(argv[1], "list") && strcmp(argv[1], "run")) ||
        (argv[1][0] == 'r' && (argc < 3 || argc > 4 || (argc == 4 && strcmp(argv[3], "--yes")))) ||
        (argv[1][0] == 'l' && argc != 2)) {
        fprintf(stderr, "usage: sysupgrade list\n       sysupgrade run <disk> [--yes]\n");
        return 2;
    }
    if (geteuid() != 0) {
        fprintf(stderr, "sysupgrade: only root may read and upgrade the disks\n");
        return 1;
    }
    return argv[1][0] == 'l' ? cmd_list() : cmd_run(argv[2], argc == 4) < 0;
}
