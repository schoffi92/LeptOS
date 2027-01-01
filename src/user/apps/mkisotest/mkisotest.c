/*
 * mkisotest - checks of mkiso at boot: an image of a folder, read back
 * through imgdev (the image as a block device) and isofs.
 *
 * Runs as root (launch.list). The folder, in /tmp/mkisotest/src, holds
 * what a disc's names and records have to survive: files of 0, 1, 2048
 * (a whole sector) and 5000 bytes and 300 KiB, upper and lower case, a
 * name in Hungarian (UTF-8), one of 100 characters, two names that are
 * the same in ISO 9660's form ("a b.txt", "a_b.txt"), 40 long names in one
 * folder (its records span sectors), 9 levels of folders, an empty one, a
 * file of mode 0600, and two symbolic links.
 *
 *   1. mkiso -V MKISO1 makes the image (Rock Ridge + Joliet); isofs mounts
 *      it at /mnt/MKISO1 with Rock Ridge names: every file reads the same
 *      as its source, the long and the Hungarian names whole, the links'
 *      targets and the 0600 mode kept, the empty folder there.
 *   2. Ejecting the image (BLOCK_EJECT to imgdev) unmounts it.
 *   3. mkiso -no-rock -V MKISO2: isofs takes Joliet's names: the
 *      Hungarian name whole, the 100-character one cut to 64, the files the
 *      same, no links (Joliet has none).
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "rat.h"
#include <rat/block.h>

extern char **environ;

#define TOP "/tmp/mkisotest"
#define SRC TOP "/src"
#define HU  "\xc3\x81rv\xc3\xadzt\xc5\xb1r\xc5\x91 t\xc3\xbck\xc3\xb6rf\xc3\xbar\xc3\xb3g\xc3\xa9p.txt"

static int failures, checks;
static char long_name[101];

static void check(int ok, const char *what)
{
    checks++;
    if (!ok)
        failures++;
    printf("mkisotest: %s %s\n", ok ? "PASS" : "FAIL", what);
}

static int run(const char *const *argv)
{
    pid_t pid;
    int st;
    if (posix_spawn(&pid, argv[0], NULL, NULL, (char *const *)argv, environ) != 0)
        return -1;
    if (waitpid(pid, &st, 0) < 0)
        return -1;
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static pid_t start(const char *const *argv)
{
    pid_t pid;
    return posix_spawn(&pid, argv[0], NULL, NULL, (char *const *)argv, environ) == 0 ? pid : -1;
}

static int make_file(const char *path, size_t size, unsigned seed)
{
    FILE *f = fopen(path, "wb");
    if (!f)
        return -1;
    for (size_t i = 0; i < size; i++)
        fputc((int)((i * 131 + seed * 7 + (i >> 9)) & 0xFF), f);
    return fclose(f);
}

static int same(const char *a, const char *b)
{
    FILE *x = fopen(a, "rb"), *y = fopen(b, "rb");
    int ok = x && y;
    static char ba[8192], bb[8192];
    while (ok) {
        size_t na = fread(ba, 1, sizeof ba, x), nb = fread(bb, 1, sizeof bb, y);
        ok = na == nb && !memcmp(ba, bb, na);
        if (!na)
            break;
    }
    if (x)
        fclose(x);
    if (y)
        fclose(y);
    return ok;
}

static int exists(const char *path)
{
    struct stat st;
    return lstat(path, &st) == 0;
}

static int wait_for(const char *path, int want, int ms)
{
    for (int t = 0; t <= ms; t += 100) {
        if (exists(path) == want)
            return 1;
        usleep(100000);
    }
    return 0;
}

static void build_source(void)
{
    char p[300];
    mkdir(TOP, 0755);
    mkdir(SRC, 0755);
    mkdir(SRC "/sub", 0755);
    mkdir(SRC "/empty", 0755);
    mkdir(SRC "/many", 0755);
    int ok = make_file(SRC "/zero.bin", 0, 1) == 0 && make_file(SRC "/one.bin", 1, 2) == 0 &&
             make_file(SRC "/sector.bin", 2048, 3) == 0 && make_file(SRC "/odd.bin", 5000, 4) == 0 &&
             make_file(SRC "/sub/Big File.DAT", 300 * 1024, 5) == 0 &&
             make_file(SRC "/" HU, 777, 6) == 0 && make_file(SRC "/a b.txt", 10, 7) == 0 &&
             make_file(SRC "/a_b.txt", 20, 8) == 0 && make_file(SRC "/.profile", 30, 9) == 0 &&
             make_file(SRC "/secret.txt", 40, 10) == 0;
    memset(long_name, 'n', 100);
    memcpy(long_name, "long-", 5);
    long_name[100] = '\0';
    snprintf(p, sizeof p, SRC "/%s", long_name);
    ok = ok && make_file(p, 50, 11) == 0;
    for (int i = 0; i < 40 && ok; i++) {
        snprintf(p, sizeof p, SRC "/many/a-file-with-a-rather-long-name-%02d.dat", i);
        ok = make_file(p, (size_t)(i * 37), (unsigned)i) == 0;
    }
    strcpy(p, SRC);
    for (int i = 0; i < 9; i++) {
        strcat(p, "/d");
        mkdir(p, 0755);
    }
    strcat(p, "/deep.txt");
    ok = ok && make_file(p, 99, 12) == 0;
    ok = ok && chmod(SRC "/secret.txt", 0600) == 0;
    ok = ok && symlink("sub/Big File.DAT", SRC "/link") == 0 &&
         symlink("/proc/boot/kernel", SRC "/abslink") == 0;
    check(ok, "the source folder made");
}

static void eject(const char *dev, const char *at)
{
    int64_t d = sys_lookup(dev);
    struct block_request rq = { .op = BLOCK_EJECT };
    struct block_reply rp;
    check(d >= 0 && sys_call((uint64_t)d, &rq, sizeof rq, &rp, sizeof rp) >= 0 && rp.status == 0,
          "the image ejected (BLOCK_EJECT to imgdev)");
    check(wait_for(at, 0, 5000), "its volume is unmounted");
}

/* The files every image has, the same as their sources. */
static void same_files(const char *at, int rock)
{
    static const char *const names[] = { "zero.bin", "one.bin", "sector.bin", "odd.bin",
                                         "sub/Big File.DAT", HU, "a b.txt", "a_b.txt",
                                         ".profile", "secret.txt", "d/d/d/d/d/d/d/d/d/deep.txt" };
    char a[400], b[400];
    int ok = 1;
    for (size_t i = 0; i < sizeof names / sizeof *names; i++) {
        snprintf(a, sizeof a, SRC "/%s", names[i]);
        snprintf(b, sizeof b, "%s/%s", at, names[i]);
        if (!same(a, b)) {
            printf("mkisotest: %s differs\n", b);
            ok = 0;
        }
    }
    check(ok, rock ? "every file reads the same (Rock Ridge names)" : "every file reads the same (Joliet names)");
    for (int i = 0; i < 40 && ok; i++) {
        snprintf(a, sizeof a, SRC "/many/a-file-with-a-rather-long-name-%02d.dat", i);
        snprintf(b, sizeof b, "%s/many/a-file-with-a-rather-long-name-%02d.dat", at, i);
        ok = same(a, b);
    }
    check(ok, "40 files in one folder (records over several sectors)");
    snprintf(a, sizeof a, "%s/empty", at);
    struct stat st;
    check(stat(a, &st) == 0 && S_ISDIR(st.st_mode), "the empty folder is there");
}

int main(void)
{
    build_source();

    /* 1. Rock Ridge + Joliet. */
    const char *mk1[] = { "/bin/mkiso", "-q", "-V", "mkiso1", "-o", TOP "/one.iso", SRC, NULL };
    check(run(mk1) == 0, "mkiso -V mkiso1 made the image");
    const char *img1[] = { "/sbin/imgdev", TOP "/one.iso", "img8", NULL };
    const char *iso1[] = { "/sbin/isofs", "img8", "iso-img8", NULL };
    start(img1);
    usleep(300000);
    start(iso1);
    check(wait_for("/mnt/MKISO1/sub", 1, 8000), "isofs mounted it at /mnt/MKISO1");
    same_files("/mnt/MKISO1", 1);
    char p[300], t[300];
    snprintf(p, sizeof p, "/mnt/MKISO1/%s", long_name);
    snprintf(t, sizeof t, SRC "/%s", long_name);
    check(same(t, p), "a 100-character name, whole");
    ssize_t n = readlink("/mnt/MKISO1/link", t, sizeof t - 1);
    check(n == 16 && !memcmp(t, "sub/Big File.DAT", 16) && same("/mnt/MKISO1/link", SRC "/sub/Big File.DAT"),
          "a relative symbolic link: its target, followed");
    n = readlink("/mnt/MKISO1/abslink", t, sizeof t - 1);
    check(n == 17 && !memcmp(t, "/proc/boot/kernel", 17), "an absolute symbolic link: its target");
    struct stat st;
    check(stat("/mnt/MKISO1/secret.txt", &st) == 0 && (st.st_mode & 0777) == 0600,
          "the 0600 mode is kept");
    check(stat("/mnt/MKISO1/sub", &st) == 0 && (st.st_mode & 0777) == 0755, "a folder: 0755");
    FILE *w = fopen("/mnt/MKISO1/new.txt", "w");
    check(!w, "nothing can be written on it");
    if (w)
        fclose(w);

    /* 2. */
    eject("img8", "/mnt/MKISO1/sub");

    /* 3. Joliet only. */
    const char *mk2[] = { "/bin/mkiso", "-q", "-no-rock", "-V", "MKISO2", "-o", TOP "/two.iso", SRC, NULL };
    check(run(mk2) == 0, "mkiso -no-rock made the image");
    const char *img2[] = { "/sbin/imgdev", TOP "/two.iso", "img9", NULL };
    const char *iso2[] = { "/sbin/isofs", "img9", "iso-img9", NULL };
    start(img2);
    usleep(300000);
    start(iso2);
    check(wait_for("/mnt/MKISO2/sub", 1, 8000), "isofs mounted it at /mnt/MKISO2");
    same_files("/mnt/MKISO2", 0);
    char cut[65];
    memcpy(cut, long_name, 64);
    cut[64] = '\0';
    snprintf(p, sizeof p, "/mnt/MKISO2/%s", cut);
    snprintf(t, sizeof t, SRC "/%s", long_name);
    check(same(t, p), "the 100-character name, cut to Joliet's 64");
    check(!exists("/mnt/MKISO2/link"), "no symbolic links without Rock Ridge");
    eject("img9", "/mnt/MKISO2/sub");

    char out[300];
    snprintf(out, sizeof out, "rm -r " TOP);
    system(out);
    printf("mkisotest: %s (%d checks, %d failures)\n", failures ? "FAILED" : "all passed", checks,
           failures);
    return failures ? 1 : 0;
}
