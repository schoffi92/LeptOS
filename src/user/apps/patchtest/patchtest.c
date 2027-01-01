/*
 * patchtest - the boot's test of /sbin/lpatch (system patches). Runs as
 * root (launch.list), on a small system tree in /tmp/patchtest/root, with
 * the patches the build made (tools/mkpatch/mktestpatches.py: the tests
 * pack's share/patchtest). good.lpatch is signed with the build's patch
 * key, which the tree trusts as the drive does (/etc/patch/keys).
 */
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define SHARE "/apps/tests/share/patchtest"
#define TOP   "/tmp/patchtest"
#define ROOT  TOP "/root"
#define BOOT  TOP "/bootpart"               /* the boot partition's files (lpatch --boot) */

static int failures;

static void check(int ok, const char *what, const char *got)
{
    printf("patchtest: %s %s%s%s%s\n", ok ? "PASS" : "FAIL", what, got ? " (got " : "", got ? got : "", got ? ")" : "");
    if (!ok)
        failures++;
}

static char *slurp(const char *path)
{
    static char buf[8192];
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = 0;
    return buf;
}

static int is(const char *path, const char *want)
{
    char *t = slurp(path);
    return t && !strcmp(t, want);
}

static int has(const char *path, const char *want)
{
    char *t = slurp(path);
    return t && strstr(t, want) != NULL;
}

static int exists(const char *path)
{
    struct stat st;
    return lstat(path, &st) == 0;
}

static void put(const char *path, const char *text, int mode)
{
    char dir[512];
    snprintf(dir, sizeof dir, "%s", path);
    for (char *s = dir + 1; *s; s++)
        if (*s == '/') {
            *s = 0;
            mkdir(dir, 0755);
            *s = '/';
        }
    FILE *f = fopen(path, "wb");
    if (f) {
        fputs(text, f);
        fclose(f);
    }
    chmod(path, (mode_t)mode);
}

/* /sbin/lpatch <args...> --root ROOT, its exit code (args end at NULL). */
static int lpatchv(const char *a, ...)
{
    char *argv[16];
    int n = 0;
    argv[n++] = "/sbin/lpatch";
    va_list ap;
    va_start(ap, a);
    for (const char *x = a; x && n < 12; x = va_arg(ap, const char *))
        argv[n++] = (char *)x;
    va_end(ap);
    argv[n++] = "--root";
    argv[n++] = ROOT;
    argv[n] = NULL;
    pid_t pid;
    if (posix_spawn(&pid, argv[0], NULL, NULL, argv, NULL) != 0)
        return -1;
    int st = 0;
    waitpid(pid, &st, 0);
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

/* lpatch info <file> --lang <ll> --root ROOT, its output into out. */
static int info_to(const char *file, const char *ll, const char *out)
{
    char *argv[] = { "/sbin/lpatch", "info", (char *)file, "--lang", (char *)ll, "--root", ROOT, NULL };
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 1, out, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    pid_t pid;
    int st = 0;
    int e = posix_spawn(&pid, argv[0], &fa, NULL, argv, NULL);
    posix_spawn_file_actions_destroy(&fa);
    if (e != 0)
        return -1;
    waitpid(pid, &st, 0);
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static int lpatch(const char *a, const char *b, const char *c)
{
    return b ? lpatchv(a, b, c, NULL) : lpatchv(a, NULL);
}

static int lpatch4(const char *a, const char *b, const char *c, const char *d)
{
    return lpatchv(a, b, c, d, NULL);
}

static int link_is(const char *path, const char *want)
{
    char t[64];
    ssize_t n = readlink(path, t, sizeof t - 1);
    if (n < 0)
        return 0;
    t[n] = 0;
    return !strcmp(t, want);
}

/* ---- the System Patcher's file rules (sysupgrade --tree) ---- */

#define NEW TOP "/new"
#define OLD TOP "/old"

/* A line of a tree's file list for what is there now. */
static void listed(const char *root, const char *path)
{
    char full[256], cmd[900];
    snprintf(full, sizeof full, "%s%s", root, path);
    snprintf(cmd, sizeof cmd, "mkdir -p %s/usr/share/system; printf 'file\\t%s\\t0644\\t0\\t0\\t%%s\\t%%s\\n' "
             "$(sha256sum %s | cut -d' ' -f1) $(wc -c < %s) >> %s/usr/share/system/files.txt", root, path, full, full, root);
    if (system(cmd) != 0)
        check(0, "a file list line", path);
}

static void both(const char *path, const char *old, const char *new_)
{
    char p[256];
    if (old) {
        snprintf(p, sizeof p, OLD "%s", path);
        put(p, old, 0644);
        listed(OLD, path);
    }
    if (new_) {
        snprintf(p, sizeof p, NEW "%s", path);
        put(p, new_, 0644);
        listed(NEW, path);
    }
}

static int upgrade_tree(void)
{
    return system("/sbin/sysupgrade --tree " NEW " " OLD " > " TOP "/upgrade.txt");
}

static void test_upgrade(void)
{
    both("/bin/same", "same", "same");
    both("/bin/tool", "tool 1", "tool 2");
    both("/bin/mine", "mine 1", "mine 2");
    both("/bin/gone", "gone", NULL);
    both("/bin/gonemine", "gone", NULL);
    both("/bin/fresh", NULL, "fresh");
    both("/bin/own", NULL, "own 2");
    both("/etc/plain", "plain 1", "plain 2");
    both("/etc/edited", "edited 1", "edited 2");
    both("/etc/calm", "calm", "calm");
    both("/etc/deleted", "deleted", "deleted 2");
    both("/etc/added", NULL, "added");
    both("/etc/os-release", "VERSION_ID=1\n", "VERSION_ID=2\n");
    both("/etc/passwd", "root:x:0:0::/:/bin/sh\n", "root:x:0:0::/:/bin/sh\nprint:x:40:40::/:/bin/sh\njack:x:1000:100::/:/bin/sh\n");
    both("/etc/group", "root:x:0:\n", "root:x:0:\nprint:x:40:jack\n");
    both("/home/jack/letter", "dear", "demo");
    put(OLD "/etc/shadow", "root:!\nann:HASH\n", 0600);
    put(OLD "/etc/passwd", "root:x:0:0::/:/bin/sh\nann:x:1000:100::/home/ann:/bin/sh\n", 0644);
    put(OLD "/bin/mine", "changed by hand", 0755);
    put(OLD "/bin/gonemine", "changed by hand", 0755);
    put(OLD "/bin/own", "somebody's", 0755);
    put(OLD "/var/lib/patch/backup/x/restore.txt", "none\t/bin/x\n", 0600);
    put(OLD "/etc/edited", "my settings", 0644);
    put(OLD "/etc/calm", "my calm", 0644);
    unlink(OLD "/etc/deleted");
    system("cd " NEW " && ln -s tool bin/link && printf 'link\\t/bin/link\\ttool\\ndir\\t/srv\\t1777\\t0\\t0\\n' >> usr/share/system/files.txt");

    check(upgrade_tree() == 0, "sysupgrade --tree", slurp(TOP "/upgrade.txt"));
    struct stat st;
    check(is(OLD "/bin/same", "same") && is(OLD "/bin/tool", "tool 2") && is(OLD "/bin/fresh", "fresh"),
          "upgrade: changed and new files", NULL);
    check(link_is(OLD "/bin/link", "tool") && stat(OLD "/srv", &st) == 0 && (st.st_mode & 07777) == 01777,
          "upgrade: links and folders", NULL);
    check(is(OLD "/bin/mine", "mine 2") && is(OLD "/var/lib/patch/changed/bin/mine", "changed by hand"),
          "upgrade: a program changed by hand is replaced, and kept aside", NULL);
    check(is(OLD "/bin/own", "own 2") && is(OLD "/var/lib/patch/changed/bin/own", "somebody's"),
          "upgrade: a file of one's own where a new one goes is kept aside too", NULL);
    check(!exists(OLD "/var/lib/patch/backup"), "upgrade: the backups for undoing patches are gone", NULL);
    check(!exists(OLD "/bin/gone") && is(OLD "/bin/gonemine", "changed by hand"),
          "upgrade: files the new system has not: gone, but a changed one", NULL);
    check(is(OLD "/etc/plain", "plain 2") && is(OLD "/etc/added", "added"), "upgrade: /etc, untouched and new", NULL);
    check(is(OLD "/etc/edited", "my settings") && is(OLD "/etc/edited.new", "edited 2"),
          "upgrade: /etc, a changed one stays, the new one beside it", NULL);
    check(is(OLD "/etc/calm", "my calm") && !exists(OLD "/etc/calm.new") && !exists(OLD "/etc/deleted"),
          "upgrade: /etc, nothing new to say; a deleted one stays away", NULL);
    check(is(OLD "/etc/passwd", "root:x:0:0::/:/bin/sh\nann:x:1000:100::/home/ann:/bin/sh\nprint:x:40:40::/:/bin/sh\n") &&
          is(OLD "/etc/group", "root:x:0:\nprint:x:40:\n") && is(OLD "/etc/shadow", "root:!\nann:HASH\nprint:!\n"),
          "upgrade: system users and groups added, people's kept", NULL);
    check(is(OLD "/home/jack/letter", "dear") && is(OLD "/etc/os-release", "VERSION_ID=2\n") &&
          exists(OLD "/var/lib/patch/upgrading"), "upgrade: homes alone, os-release new", NULL);
    check(upgrade_tree() == 0 && has(TOP "/upgrade.txt", "0 files to write") && is(OLD "/etc/edited", "my settings") &&
          is(OLD "/etc/passwd", "root:x:0:0::/:/bin/sh\nann:x:1000:100::/home/ann:/bin/sh\nprint:x:40:40::/:/bin/sh\n"),
          "upgrade: twice changes nothing more", slurp(TOP "/upgrade.txt"));
}

/* The tree as 2027.1 left it, or as 2027.2 did. */
static int is_v1(void)
{
    return is(ROOT "/bin/hello", "hello one\n") && is(ROOT "/bin/old", "an old program\n") && !exists(ROOT "/bin/new") &&
           is(ROOT "/lib/libz.so.1.4.0", "libz 1.4.0\n") && !exists(ROOT "/lib/libz.so.1.4.1") &&
           link_is(ROOT "/lib/libz.so.1", "libz.so.1.4.0") && has(ROOT "/etc/os-release", "VERSION_ID=\"2027.1\"\n") &&
           has(ROOT "/etc/os-release", "# /etc/os-release of patchtest's tree\n");
}

static int is_v2(void)
{
    return is(ROOT "/bin/hello", "hello two\n") && !exists(ROOT "/bin/old") && is(ROOT "/bin/new", "a new program\n") &&
           !exists(ROOT "/lib/libz.so.1.4.0") && is(ROOT "/lib/libz.so.1.4.1", "libz 1.4.1\n") &&
           link_is(ROOT "/lib/libz.so.1", "libz.so.1.4.1") && has(ROOT "/etc/os-release", "VERSION_ID=\"2027.2\"\n");
}

static int no_leftovers(void)
{
    return !exists(ROOT "/var/lib/patch/journal") && !exists(ROOT "/var/lib/patch/stage/2027.2");
}

static char codebuf[16];
static const char *code(int c)
{
    snprintf(codebuf, sizeof codebuf, "%d", c);
    return codebuf;
}

static void rm_r(const char *path)
{
    char *argv[] = { "/bin/rm", "-rf", (char *)path, NULL };
    pid_t pid;
    if (posix_spawn(&pid, argv[0], NULL, NULL, argv, NULL) == 0) {
        int st;
        waitpid(pid, &st, 0);
    }
}

/* The tree at 2027.1, as mktestpatches.py's "from". */
static void setup(void)
{
    rm_r(TOP);
    static const char *const files[] = { "/bin/hello", "/bin/old", "/lib/libz.so.1.4.0", "/etc/os-release", NULL };
    for (int i = 0; files[i]; i++) {
        char src[256], dst[256];
        snprintf(src, sizeof src, SHARE "/from%s", files[i]);
        snprintf(dst, sizeof dst, ROOT "%s", files[i]);
        char *t = slurp(src);
        put(dst, t ? t : "", strncmp(files[i], "/etc/", 5) ? 0755 : 0644);
    }
    symlink("libz.so.1.4.0", ROOT "/lib/libz.so.1");
    char *key = slurp("/etc/patch/keys/build.pub");
    put(ROOT "/etc/patch/keys/build.pub", key ? key : "", 0644);
}

/* A boot partition from before versions: its files straight in /boot. */
static void boot_setup(void)
{
    rm_r(BOOT);
    put(BOOT "/boot/kernel", "kernel one\n", 0644);
    put(BOOT "/boot/hello", "hello mod\n", 0644);
    put(BOOT "/boot/old", "old mod\n", 0644);
    put(BOOT "/boot/grub/grub.cfg",
        "set default=0\n"
        "function load_leptos {\n"
        "    multiboot2 /boot/kernel root=1234abcd $1\n"
        "    module2 /boot/kernel kernel\n"
        "    module2 /boot/hello hello\n"
        "    module2 /boot/old old\n"
        "}\n"
        "menuentry \"LeptOS\" {\n    load_leptos\n    boot\n}\n", 0644);
}

/* The boot partition with 2027.2 the default and 2027.1 kept. */
static int boot_v2(void)
{
    char *cfg = slurp(BOOT "/boot/grub/grub.cfg");
    char *e2 = cfg ? strstr(cfg, "menuentry \"LeptOS 2027.2\" {\n    multiboot2 /boot/2027.2/kernel root=1234abcd\n") : NULL;
    char *e1 = cfg ? strstr(cfg, "menuentry \"LeptOS 2027.1 (previous)\" {\n    multiboot2 /boot/2027.1/kernel root=1234abcd\n") : NULL;
    int cfg_ok = e2 && e1 && e2 < e1 && strstr(cfg, "    module2 /boot/2027.2/new new\n") &&
                 strstr(cfg, "    module2 /boot/2027.1/old old\n");
    return cfg_ok && is(BOOT "/boot/2027.2/kernel", "kernel two\n") && is(BOOT "/boot/2027.2/hello", "hello mod\n") &&
           is(BOOT "/boot/2027.2/new", "new mod\n") && !exists(BOOT "/boot/2027.2/old") &&
           is(BOOT "/boot/2027.2/modules", "kernel\nhello\nnew\n") && is(BOOT "/boot/2027.1/kernel", "kernel one\n") &&
           is(BOOT "/boot/2027.1/old", "old mod\n") && is(BOOT "/boot/2027.1/modules", "kernel\nhello\nold\n") &&
           !exists(BOOT "/boot/kernel") && !exists(BOOT "/boot/old") && !exists(BOOT "/boot/hello");
}

int main(void)
{
    if (!exists(SHARE "/good.lpatch") || !exists("/etc/patch/keys/build.pub")) {
        check(0, "the test patches and /etc/patch/keys/build.pub are there", NULL);
        return 1;
    }
    setup();
    int r = lpatch("info", SHARE "/good.lpatch", NULL);
    check(r == 0, "info: a good patch checks out", code(r));
    r = info_to(SHARE "/good.lpatch", "hu_HU", TOP "/info.txt");
    check(r == 0 && has(TOP "/info.txt", "title: LeptOS 2027.2 (Test)\nid: 2027.2\nfrom: 2027.1\nto: 2027.2\nsystem: 2027.1\n") &&
          has(TOP "/info.txt", "\nfiles: 6\n") && has(TOP "/info.txt", "\nrestart: yes\n") &&
          has(TOP "/info.txt", "\ndescription:\nJavítások a teszt fához.\n"),
          "info --lang hu_HU: key: value lines, the Hungarian description", code(r));
    r = info_to(SHARE "/good.lpatch", "fr", TOP "/info.txt");
    check(r == 0 && has(TOP "/info.txt", "\ndescription:\nFixes for the test tree.\n"),
          "info --lang fr: no French one, the plain description", code(r));
    r = lpatch("apply", SHARE "/tampered.lpatch", NULL);
    check(r == 2 && is(ROOT "/bin/hello", "hello one\n"), "a file changed inside the patch: refused (2), nothing touched",
          code(r));
    r = lpatch("apply", SHARE "/otherkey.lpatch", NULL);
    check(r == 4, "a patch signed by a key not trusted: refused (4)", code(r));
    r = lpatch("apply", SHARE "/wrongfrom.lpatch", NULL);
    check(r == 7, "a patch from another version: refused (7)", code(r));

    put(ROOT "/bin/hello", "hello mine\n", 0755);
    r = lpatch("apply", SHARE "/good.lpatch", NULL);
    check(r == 8 && is(ROOT "/bin/hello", "hello mine\n") && !exists(ROOT "/var/lib/patch/journal"),
          "a file changed here: refused (8), left as it is", code(r));
    r = lpatch("apply", SHARE "/good.lpatch", "--force");
    check(r == 0 && is(ROOT "/bin/hello", "hello two\n"), "... and applied with --force", code(r));

    setup();
    r = lpatch("apply", SHARE "/good.lpatch", NULL);
    check(r == 0, "a good patch applies", code(r));
    struct stat st;
    check(is(ROOT "/bin/hello", "hello two\n") && stat(ROOT "/bin/hello", &st) == 0 && (st.st_mode & 0777) == 0755,
          "a program replaced, mode 0755", NULL);
    check(is(ROOT "/bin/new", "a new program\n") && stat(ROOT "/bin/new", &st) == 0 && (st.st_mode & 07777) == 04755,
          "a program added, its setuid bit kept", NULL);
    check(!exists(ROOT "/bin/old"), "a program removed", NULL);
    char target[64] = "";
    ssize_t tl = readlink(ROOT "/lib/libz.so.1", target, sizeof target - 1);
    target[tl > 0 ? tl : 0] = 0;
    check(is(ROOT "/lib/libz.so.1.4.1", "libz 1.4.1\n") && !exists(ROOT "/lib/libz.so.1.4.0") &&
          !strcmp(target, "libz.so.1.4.1"), "a library: the new one added, its link moved, the old one gone", target);
    check(has(ROOT "/etc/os-release", "VERSION_ID=\"2027.2\"\n") &&
          has(ROOT "/etc/os-release", "PRETTY_NAME=\"LeptOS 2027.2 (Test)\"\n") &&
          has(ROOT "/etc/os-release", "# /etc/os-release of patchtest's tree\n") && has(ROOT "/etc/os-release", "ID=lept\n"),
          "os-release: the version lines changed, the rest kept", NULL);
    check(has(ROOT "/var/lib/patch/history", " 2027.2 2027.1 2027.2 LeptOS 2027.2 (Test)\n"), "a line in the history",
          NULL);
    check(!exists(ROOT "/var/lib/patch/journal") && !exists(ROOT "/var/lib/patch/stage/2027.2"),
          "the journal and the stage are gone", NULL);
    check(is(ROOT "/var/lib/patch/backup/2027.2/files/bin/hello", "hello one\n") &&
          has(ROOT "/var/lib/patch/backup/2027.2/restore.txt", "none\t/bin/new\n") &&
          has(ROOT "/var/lib/patch/backup/2027.2/restore.txt", "link\t/lib/libz.so.1\tlibz.so.1.4.0\n") &&
          has(ROOT "/var/lib/patch/backup/2027.2/os-release", "VERSION_ID=\"2027.1\""),
          "the backup: the old files, what each path was, the old os-release", NULL);
    r = lpatch("apply", SHARE "/good.lpatch", NULL);
    check(r == 7, "the same patch again: the system is 2027.2 now (7)", code(r));
    r = lpatch("history", NULL, NULL);
    check(r == 0, "history", code(r));

    r = lpatch("keys", "remove", "build.pub");
    int r2 = lpatch("info", SHARE "/good.lpatch", NULL);
    check(r == 0 && r2 == 4 && !exists(ROOT "/etc/patch/keys/build.pub"), "keys remove: its patches are not trusted",
          code(r2));
    r = lpatch("keys", "add", "/etc/patch/keys/build.pub");
    r2 = lpatch("info", SHARE "/good.lpatch", NULL);
    check(r == 0 && r2 == 0, "keys add: trusted again (as <key id>.pub)", code(r2));


    /* Undo (P3): the system at 2027.2, from the backup. */
    r = lpatch("rollback", NULL, NULL);
    check(r == 0 && is_v1() && !exists(ROOT "/var/lib/patch/backup/2027.2"),
          "rollback: every path back as it was, os-release 2027.1 again, the backup used up", code(r));
    check(has(ROOT "/var/lib/patch/history", " undo 2027.2 2027.2 2027.1\n"), "rollback: a line in the history", NULL);
    r = lpatch("rollback", NULL, NULL);
    check(r == 1, "rollback again: no patch left to undo", code(r));
    r = lpatch("recover", NULL, NULL);
    check(r == 0 && is_v1(), "recover with nothing cut off: nothing to do", code(r));

    /* A power cut while applying: two files in, lpatch stops. */
    r = lpatch4("apply", SHARE "/good.lpatch", "--stop-after", "2");
    check(r == 1 && exists(ROOT "/var/lib/patch/journal") && !is_v1() && !is_v2(),
          "apply cut off after two files: the journal left, the system half done", code(r));
    r = lpatch("rollback", NULL, NULL);
    check(r == 0 && is_v1() && no_leftovers() && !exists(ROOT "/var/lib/patch/backup/2027.2"),
          "rollback undoes a patch left half done", code(r));
    r = lpatch4("apply", SHARE "/good.lpatch", "--stop-after", "1");
    put(ROOT "/var/lib/patch/stage/2027.2/files/lib/libz.so.1.4.1", "libz 1.4", 0600);
    r = lpatch("recover", NULL, NULL);
    check(r == 1 && !exists(ROOT "/lib/libz.so.1.4.1") && exists(ROOT "/var/lib/patch/journal"),
          "a staged file damaged: recover does not install it", code(r));
    r = lpatch("rollback", NULL, NULL);
    check(r == 0 && is_v1() && no_leftovers(), "... and rollback still leads back", code(r));
    r = lpatch4("apply", SHARE "/good.lpatch", "--stop-after", "2");
    r = lpatch("apply", SHARE "/good.lpatch", NULL);
    check(r == 1, "apply refuses too (1: half done, before any other check)", code(r));
    r = lpatch("recover", NULL, NULL);
    check(r == 0 && is_v2() && no_leftovers(), "recover finishes the patch: 2027.2, no journal or stage", code(r));

    /* A power cut while undoing. */
    r = lpatch4("rollback", "--stop-after", "3", NULL);
    check(r == 1 && has(ROOT "/var/lib/patch/journal", "rollback 2027.2"), "rollback cut off after three files",
          code(r));
    r = lpatch("recover", NULL, NULL);
    check(r == 0 && is_v1() && no_leftovers() && !exists(ROOT "/var/lib/patch/backup/2027.2"),
          "recover finishes the undo: 2027.1 again", code(r));


    /* Boot modules (P4): a fresh tree, a boot partition from before. */
    setup();
    boot_setup();
    r = lpatch("apply", SHARE "/boot.lpatch", NULL);
    check(r == 11 && is_v1(), "a patch with boot modules, no boot partition: refused (11)", code(r));
    put(BOOT "/boot/kernel", "kernel mine\n", 0644);
    r = lpatchv("apply", SHARE "/boot.lpatch", "--boot", BOOT, NULL);
    check(r == 8 && is_v1() && !exists(BOOT "/boot/2027.1"), "a boot module changed here: refused (8)", code(r));
    put(BOOT "/boot/kernel", "kernel one\n", 0644);
    r = lpatchv("apply", SHARE "/boot.lpatch", "--boot", BOOT, NULL);
    check(r == 0 && is_v2(), "a patch with boot modules applies", code(r));
    check(boot_v2(), "/boot/2027.2: the new kernel, a module added, one kept, one gone; /boot/2027.1 from the flat "
                     "files; grub.cfg: 2027.2 the default, 2027.1 (previous)", NULL);
    r = lpatchv("rollback", "--boot", BOOT, NULL);
    char *cfg = slurp(BOOT "/boot/grub/grub.cfg");     /* (slurp's buffer: checked before is_v1 reuses it) */
    int cfg1 = cfg && strstr(cfg, "menuentry \"LeptOS 2027.1\" {\n    multiboot2 /boot/2027.1/kernel") && !strstr(cfg, "2027.2");
    check(r == 0 && cfg1 && is_v1() && !exists(BOOT "/boot/2027.2") && is(BOOT "/boot/2027.1/kernel", "kernel one\n"),
          "rollback: grub.cfg starts 2027.1 alone, /boot/2027.2 gone", code(r));
    r = lpatchv("apply", SHARE "/boot.lpatch", "--boot", BOOT, "--stop-after", "7", NULL);
    check(r == 1 && exists(ROOT "/var/lib/patch/journal") && exists(BOOT "/boot/2027.2/kernel") &&
          !exists(BOOT "/boot/2027.2/modules"), "apply cut off among the boot modules", code(r));
    r = lpatchv("recover", "--boot", BOOT, NULL);
    check(r == 0 && is_v2() && boot_v2() && no_leftovers(), "recover finishes it, boot partition and all", code(r));

    /* A patch of programs alone, then one with boot modules: the boot files
       are still under the name of the version before the first. */
    r = lpatchv("rollback", "--boot", BOOT, NULL);
    r2 = lpatchv("apply", SHARE "/prog.lpatch", "--boot", BOOT, NULL);
    check(r == 0 && r2 == 0 && is(ROOT "/bin/hello", "hello 1a\n") && exists(BOOT "/boot/2027.1/kernel") &&
          !exists(BOOT "/boot/2027.1a"), "2027.1a, programs alone: the boot files stay as they are", code(r2));
    r = lpatchv("apply", SHARE "/later.lpatch", "--boot", BOOT, "--stop-after", "8", NULL);
    check(r == 1 && exists(ROOT "/var/lib/patch/journal"), "then one with boot modules, cut off among them", code(r));
    r = lpatchv("recover", "--boot", BOOT, NULL);
    check(r == 0 && is_v2() && no_leftovers() && is(BOOT "/boot/2027.2/kernel", "kernel two\n") &&
          is(BOOT "/boot/2027.2/hello", "hello mod\n") && is(BOOT "/boot/2027.1/kernel", "kernel one\n") &&
          has(BOOT "/boot/grub/grub.cfg", "menuentry \"LeptOS 2027.1a (previous)\" {\n    multiboot2 /boot/2027.1/kernel"),
          "recover: 2027.2 the default, 2027.1a starts from /boot/2027.1", code(r));
    r = lpatchv("rollback", "--boot", BOOT, NULL);
    check(r == 0 && is(ROOT "/bin/hello", "hello 1a\n") && !exists(BOOT "/boot/2027.2") &&
          has(BOOT "/boot/grub/grub.cfg", "menuentry \"LeptOS 2027.1a\" {\n    multiboot2 /boot/2027.1/kernel") &&
          !has(BOOT "/boot/grub/grub.cfg", "2027.2"), "rollback: 2027.1a again, from /boot/2027.1", code(r));

    test_upgrade();

    rm_r(TOP);
    printf("patchtest: %s\n", failures ? "FAILED" : "all passed");
    return failures ? 1 : 0;
}
