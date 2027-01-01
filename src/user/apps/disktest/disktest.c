/*
 * disktest - checks of the disks command at boot (docs/settings.md,
 * "Disks").
 *
 * Runs as root (launch.list), after gpttest. Partition 4 of the boot
 * image's test disk ("part4", 4 MiB, served by a diskpart of our own as
 * gpttest does) plays a whole disk, wiped first. Through /bin/disks:
 *   1. a blank disk: no table, all of it free
 *   2. new 1M ext2 "dtest": a GPT, partition part4p1, mounted at /mnt/dtest;
 *      a file written there
 *   3. refusals while mounted: delete, format; unmount with a file open
 *   4. unmount: the mount and its server gone; mount: the file is back
 *   5. new rest ratfs: part4p2 at /mnt/part4p2; then no room for more
 *   6. delete 2 (after unmounting); format part4p1 as RatFS, mount it
 *   7. refusals: a label on RatFS, the system's partitions (the root, an
 *      installed disk's LEPTBOOT) and "/"
 *   8. delete 1: an empty table again, its diskparts gone
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <spawn.h>
#include <sys/stat.h>
#include <unistd.h>

#include "rat.h"
#include <rat/block.h>

extern char **environ;

static int failures, checks;

static void check(int ok, const char *what)
{
    checks++;
    if (!ok)
        failures++;
    printf("disktest: %s %s\n", ok ? "PASS" : "FAIL", what);
}

/* Run a shell command; its output (and errors) into out. */
static void sh(const char *cmd, char *out, size_t cap)
{
    out[0] = '\0';
    FILE *p = popen(cmd, "r");
    if (!p)
        return;
    size_t n = fread(out, 1, cap - 1, p);
    out[n] = '\0';
    pclose(p);
}

static int has(const char *out, const char *text)
{
    return strstr(out, text) != NULL;
}

static int write_file(const char *path, const char *text)
{
    FILE *f = fopen(path, "w");
    if (!f)
        return -1;
    fputs(text, f);
    return fclose(f);
}

static int file_holds(const char *path, const char *text)
{
    char buf[128];
    FILE *f = fopen(path, "r");
    if (!f)
        return 0;
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = '\0';
    return !strcmp(buf, text);
}

/* Zero sectors [first, first + count) of dev. */
static int wipe(int64_t dev, uint64_t first, uint64_t count)
{
    static uint8_t rq[sizeof(struct block_request) + BLOCK_MAX_PER_REQUEST * BLOCK_SIZE];
    struct block_reply rp;
    for (uint64_t s = first, n; s < first + count; s += n) {
        n = first + count - s < BLOCK_MAX_PER_REQUEST ? first + count - s : BLOCK_MAX_PER_REQUEST;
        struct block_request *r = (struct block_request *)rq;
        memset(rq, 0, sizeof rq);
        r->op = BLOCK_WRITE;
        r->count = (uint32_t)n;
        r->first = s;
        if (sys_call((uint64_t)dev, rq, sizeof rq, &rp, sizeof rp) < 0 || rp.status < 0)
            return -1;
    }
    return 0;
}

int main(void)
{
    static char out[8192];

    /* part4 as a disk of its own, wiped (all of it: what
       earlier tests left behind makes it "unknown", not blank). */
    const char *argv[] = { "/sbin/diskpart", "parts", "4", "part4", NULL };
    pid_t dp;
    if (posix_spawn(&dp, argv[0], NULL, NULL, (char *const *)argv, environ) != 0) {
        printf("disktest: FAIL cannot start diskpart\n");
        return 1;
    }
    int64_t dev = -1;
    for (int i = 0; i < 100 && dev < 0; i++) {
        dev = sys_lookup("part4");
        if (dev < 0)
            usleep(50000);
    }
    struct block_request info = { .op = BLOCK_INFO };
    struct block_reply ir;
    int up = dev >= 0 && sys_call((uint64_t)dev, &info, sizeof info, &ir, sizeof ir) >= 0;
    check(up && wipe(dev, 0, ir.block_count) == 0,
          "part4 served and wiped");
    if (!up)
        return 1;

    /* 1. blank */
    sh("/bin/disks list part4 2>&1", out, sizeof out);
    check(has(out, "no partition table") && has(out, "free"), "a blank disk: no table, free space");

    /* 2. a new ext2 partition */
    sh("/bin/disks new part4 1M ext2 dtest 2>&1", out, sizeof out);
    check(has(out, "part4p1") && has(out, "/mnt/dtest") && has(out, "disks: done"),
          "new 1M ext2 dtest: part4p1 at /mnt/dtest");
    check(write_file("/mnt/dtest/hello.txt", "kept\n") == 0 && file_holds("/mnt/dtest/hello.txt", "kept\n"),
          "a file written there");
    sh("/bin/disks -p list part4 2>&1", out, sizeof out);
    check(has(out, "disk\tpart4\t") && has(out, "\tgpt\t") &&
          has(out, "part\tpart4\t1\tpart4p1\t1048576\tdata\text2\t0\t1\t"),
          "the list: GPT, 1 MiB data ext2, in use");
    check(has(out, "\t/mnt/dtest\tdtest\n"), "and where, with its label");

    /* fsinfo, by the mount point, then by the UUID it told */
    sh("/bin/fsinfo /mnt/dtest 2>&1", out, sizeof out);
    check(has(out, "ext2, revision 1.0") && has(out, "filetype") && has(out, "1 MiB (1048576 bytes)") &&
          has(out, "Block size:         1 KiB (1024 bytes)") && has(out, "Maximum file size:  16 GiB") &&
          has(out, "Journal:            off"), "fsinfo of the ext2 volume");
    const char *u = strstr(out, "UUID:");
    char uuid[37] = "", cmd[96];
    if (u)
        sscanf(u + 5, " %36s", uuid);
    snprintf(cmd, sizeof cmd, "/bin/fsinfo %s 2>&1", uuid);
    sh(cmd, out, sizeof out);
    check(strlen(uuid) == 36 && has(out, "part4p1, mounted at /mnt/dtest"), "fsinfo by its UUID");
    sh("/bin/fsinfo 00000000-1111-2222-3333-444444444444 2>&1; echo rc $?", out, sizeof out);
    check(has(out, "no volume") && has(out, "rc 1"), "fsinfo of a UUID nobody has: an error");

    /* 3. refusals while it is mounted */
    sh("/bin/disks delete part4 1 2>&1", out, sizeof out);
    check(has(out, "unmount it first") && !has(out, "done"), "delete while mounted: refused");
    sh("/bin/disks format part4p1 ratfs 2>&1", out, sizeof out);
    check(has(out, "unmount it first") && !has(out, "done"), "format while mounted: refused");
    FILE *held = fopen("/mnt/dtest/hello.txt", "r");
    sh("/bin/disks unmount /mnt/dtest 2>&1", out, sizeof out);
    check(held && has(out, "files are open") && file_holds("/mnt/dtest/hello.txt", "kept\n"),
          "unmount with a file open: refused, still served");
    if (held)
        fclose(held);

    /* 4. unmount and mount again */
    sh("/bin/disks unmount /mnt/dtest/ 2>&1", out, sizeof out);
    check(has(out, "disks: done") && sys_lookup("ext2-part4p1") < 0, "unmount: its server ended");
    sh("/bin/mount", out, sizeof out);
    check(!has(out, "/mnt/dtest"), "and the mount is gone");
    sh("/bin/disks mount part4p1 2>&1", out, sizeof out);
    check(has(out, "mounted at /mnt/dtest") && file_holds("/mnt/dtest/hello.txt", "kept\n"),
          "mount: checked, at /mnt/dtest, the file is there");

    /* 5. the rest as RatFS */
    sh("/bin/disks new part4 rest ratfs 2>&1", out, sizeof out);
    check(has(out, "part4p2") && has(out, "/mnt/part4p2") && has(out, "disks: done"),
          "new rest ratfs: part4p2 at /mnt/part4p2");
    check(write_file("/mnt/part4p2/r.txt", "ratfs\n") == 0 && file_holds("/mnt/part4p2/r.txt", "ratfs\n"),
          "a file on it");
    sh("/bin/fsinfo /mnt/part4p2 2>&1", out, sizeof out);
    check(has(out, "RatFS, version 11") && has(out, "modification times") && has(out, "Journal:            on"),
          "fsinfo of the RatFS volume");
    sh("/bin/disks new part4 1M 2>&1", out, sizeof out);
    check(has(out, "not enough free space") && !has(out, "done"), "no room for another: refused");

    /* 6. delete 2, RatFS on 1 */
    sh("/bin/disks unmount /mnt/part4p2 2>&1", out, sizeof out);
    check(has(out, "disks: done"), "unmount /mnt/part4p2");
    sh("/bin/disks delete part4 2 2>&1", out, sizeof out);
    check(has(out, "disks: done") && sys_lookup("part4p2") < 0, "delete 2: done, its diskpart gone");
    sh("/bin/disks unmount /mnt/dtest 2>&1", out, sizeof out);
    sh("/bin/disks format part4p1 ratfs dtest 2>&1", out, sizeof out);
    check(has(out, "RatFS has no label") && !has(out, "done"), "a label on RatFS: refused");
    sh("/bin/disks format part4p1 ratfs 2>&1", out, sizeof out);
    check(has(out, "empty ratfs") && has(out, "disks: done"), "format part4p1 ratfs");
    sh("/bin/disks mount part4p1 2>&1", out, sizeof out);
    check(has(out, "mounted at /mnt/part4p1"), "mount it: /mnt/part4p1");
    struct stat st;
    check(stat("/mnt/part4p1/hello.txt", &st) < 0, "empty: the ext2 file is gone");
    sh("/bin/disks unmount /mnt/part4p1 2>&1", out, sizeof out);
    check(has(out, "disks: done"), "unmount it");

    /* 7. what is the system's stays */
    sh("/bin/disks unmount / 2>&1", out, sizeof out);
    check(!has(out, "done"), "unmount /: refused");
    if (sys_lookup("disk1") >= 0) {
        sh("/bin/disks delete disk 1 2>&1", out, sizeof out);
        check(has(out, "system's partitions") && !has(out, "done"), "delete disk 1 (the root): refused");
        sh("/bin/disks format disk1 ext2 2>&1", out, sizeof out);
        check(!has(out, "done"), "format disk1: refused");
    }
    sh("/bin/disks -p list disk 2>&1", out, sizeof out);
    if (has(out, "\tdisk3\t") && has(out, "\tboot\text2\t")) {     /* an installed disk */
        sh("/bin/disks format disk3 ext2 2>&1", out, sizeof out);
        check(has(out, "system's partitions") && !has(out, "done"),
              "format disk3 (the installer's LEPTBOOT): refused");
    }

    /* 8. empty again */
    sh("/bin/disks delete part4 1 2>&1", out, sizeof out);
    check(has(out, "disks: done") && sys_lookup("part4p1") < 0, "delete 1: done");
    sh("/bin/disks -p list part4 2>&1", out, sizeof out);
    check(has(out, "\tgpt\t") && !has(out, "part\t"), "an empty GPT left");

    sys_kill((uint64_t)dev);
    printf("disktest: %s (%d checks, %d failures)\n", failures ? "FAILED" : "all passed", checks, failures);
    return failures ? 1 : 0;
}
