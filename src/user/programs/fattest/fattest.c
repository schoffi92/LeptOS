/*
 * fattest - a boot self-test for FAT: mkfs.fat, the fatfs server (FatFs),
 * on partition 4 of the in-memory disk image ("part4", 4 MiB, served by a
 * diskpart of our own as fscktest does).
 *
 * FAT (FAT12 at this size), labelled FATTEST, mounted at /mnt/FATTEST:
 * a directory; a file with a long name written in pieces and read back;
 * the same file by another case (one inode); a write past the end leaves
 * zeros between; truncating; renaming an open file (its handle still
 * reads); a UTF-8 name listed as written; a name FAT forbids; deleting an
 * open file (its handle goes stale); a directory that is not empty; the
 * read-only attribute as the w bit; the modification time near the
 * clock's; statfs says fat and part4; links refused; FS_SHUTDOWN, and the
 * files are there after mounting again. Then exFAT: made, mounted at
 * /mnt/part4 (no label), a file written and read back.
 */

#include "rat.h"
#include "fs.h"
#include <rat/block.h>
#include <rat/fs.h>
#include <rat/rtc.h>

#define DEV "part4"
#define M "/mnt/FATTEST"

static int failures, checks;

static void check(int ok, const char *what)
{
    rat_printf("fattest: %s %s\n", ok ? "PASS" : "FAIL", what);
    checks++;
    if (!ok)
        failures++;
}

/* Start a program (args: argc strings); with `wait`, its exit code. */
static int64_t run(const char *path, const char *args, uint64_t size, uint64_t argc, int wait)
{
    struct fs_stat st;
    int64_t h = fs_open(path, FS_READ_ACCESS, 0, &st);
    if (h < 0)
        return h;
    uint64_t len = (st.size + 4095) & ~4095ull;
    int64_t mem = sys_mmap(0, len);
    uint64_t got = 0;
    while (mem > 0 && got < st.size) {
        int64_t n = fs_read((uint32_t)h, got, (uint8_t *)mem + got, st.size - got);
        if (n <= 0)
            break;
        got += (uint64_t)n;
    }
    fs_close((uint32_t)h);
    if (mem < 0)
        return mem;
    int64_t pid = got == st.size ? sys_spawn_args((void *)mem, st.size, args, args, size, argc)
                                 : RAT_EIO;
    sys_munmap((uint64_t)mem, len);
    if (pid < 0 || !wait)
        return pid;
    return sys_wait((uint64_t)pid);
}

static int64_t server = -1;

/* fatfs on part4; up when the filesystem at `at` is FAT (after an
   unmount, the folder is still there: on the root filesystem). */
static int serve(const char *at)
{
    static const char args[] = "fatfs\0" DEV "\0fat-test";
    server = run("/sbin/fatfs", args, sizeof args, 3, 0);
    for (int i = 0; server >= 0 && i < 300; i++) {
        struct fs_statfs sf;
        if (fs_statfs(at, &sf) == 0 && !strcmp(sf.kind, "fat"))
            return 0;
        sys_sleep(10);
    }
    return -1;
}

static void stop(void)
{
    int ok = fs_shutdown("fat-test") == 0;
    check(ok, "the server stops (FS_SHUTDOWN)");
    if (!ok && server >= 0)
        sys_kill((uint64_t)server);
    if (server >= 0)
        sys_wait((uint64_t)server);
    server = -1;
    sys_sleep(50);
}

static int64_t write_all(const char *path, const void *data, uint64_t n)
{
    int64_t h = fs_open(path, FS_CREATE | FS_WRITE_ACCESS, 0644, NULL);
    if (h < 0)
        return h;
    for (uint64_t at = 0; at < n; at += FS_DATA_MAX) {
        uint64_t k = n - at < FS_DATA_MAX ? n - at : FS_DATA_MAX;
        if (fs_write((uint32_t)h, at, (const uint8_t *)data + at, k) != (int64_t)k) {
            fs_close((uint32_t)h);
            return RAT_EIO;
        }
    }
    fs_close((uint32_t)h);
    return 0;
}

static int same(const char *path, const void *data, uint64_t n)
{
    static uint8_t buf[16384];
    struct fs_stat st;
    int64_t h = fs_open(path, FS_READ_ACCESS, 0, &st);
    if (h < 0 || st.size != n || n > sizeof buf)
        return 0;
    uint64_t got = 0;
    while (got < n) {
        int64_t r = fs_read((uint32_t)h, got, buf + got, n - got);
        if (r <= 0)
            break;
        got += (uint64_t)r;
    }
    fs_close((uint32_t)h);
    return got == n && !memcmp(buf, data, n);
}

/* Is `name` in directory `dir`? */
static int listed(const char *dir, const char *name)
{
    int64_t h = fs_open(dir, FS_READ_ACCESS, 0, NULL);
    if (h < 0)
        return 0;
    char n[FS_NAME_MAX];
    int found = 0;
    for (int64_t i = 0; (i = fs_list((uint32_t)h, (uint64_t)i, n, NULL)) >= 0; i++)
        found |= !strcmp(n, name);
    fs_close((uint32_t)h);
    return found;
}

static int64_t clock_now(void)
{
    int64_t rtc = sys_lookup("rtc");
    struct rtc_time t;
    if (rtc < 0 || sys_call((uint64_t)rtc, "t", 1, &t, sizeof t) != (int64_t)sizeof t)
        return 0;
    int64_t y = t.year, m = t.month, d = t.day;
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    int64_t yoe = y - era * 400;
    int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return (era * 146097 + doe - 719468) * 86400 + t.hour * 3600 + t.minute * 60 + t.second;
}

static void fat(void)
{
    static const char mk[] = "mkfs.fat\0-f\0-L\0FATTEST\0" DEV;
    check(run("/bin/mkfs.fat", mk, sizeof mk, 5, 1) == 0, "mkfs.fat -L FATTEST part4");
    check(serve(M) == 0, "fatfs mounts it at /mnt/FATTEST (its label)");
    if (server < 0)
        return;

    struct fs_statfs sf;
    check(fs_statfs(M, &sf) == 0 && !strcmp(sf.kind, "fat") && !strcmp(sf.device, DEV) &&
          sf.free > 0 && sf.free <= sf.blocks, "statfs: fat on part4, free space");
    check(fs_mkdir(M "/Docs", 0755) >= 0, "a directory");

    static uint8_t data[10000], back[10000];
    for (unsigned i = 0; i < sizeof data; i++)
        data[i] = (uint8_t)(i * 13 + 7);
    const char *name = M "/Docs/A long file name.txt";
    check(write_all(name, data, sizeof data) == 0 && same(name, data, sizeof data),
          "10000 bytes under a long name, in three writes, read back");
    check(listed(M "/Docs", "A long file name.txt"), "listed as it was written");
    struct fs_stat a, b;
    check(fs_stat(name, &a) == 0 && fs_stat(M "/docs/A LONG FILE NAME.TXT", &b) == 0 &&
          a.inode == b.inode && b.size == sizeof data, "another case is the same file");
    int64_t now = clock_now();
    check(a.mtime + 10 >= (uint64_t)now && a.mtime <= (uint64_t)now + 10,
          "its time is the clock's (to the zone and 2 seconds)");

    /* Past the end: zeros between. */
    int64_t h = fs_open(name, FS_READ_ACCESS | FS_WRITE_ACCESS, 0, NULL);
    check(h >= 0 && fs_write((uint32_t)h, 12000, "end", 3) == 3 &&
          fs_read((uint32_t)h, 10000, back, 2003) == 2003 &&
          back[0] == 0 && back[1999] == 0 && !memcmp(back + 2000, "end", 3),
          "a write past the end: zeros up to it");
    check(fs_truncate_to((uint32_t)h, 100) == 0 && fs_fstat((uint32_t)h, &a) == 0 && a.size == 100,
          "truncated to 100 bytes");

    /* Renamed while open: the handle follows. */
    check(fs_rename(name, M "/Docs/renamed.txt") == 0 && !listed(M "/Docs", "A long file name.txt") &&
          listed(M "/Docs", "renamed.txt"), "renamed");
    check(fs_read((uint32_t)h, 0, back, 100) == 100 && !memcmp(back, data, 100) &&
          fs_write((uint32_t)h, 100, "more", 4) == 4, "its open handle still reads and writes");
    fs_close((uint32_t)h);
    check(fs_stat(M "/Docs/renamed.txt", &a) == 0 && a.size == 104,
          "the write went to the renamed file");

    const char *utf = M "/\xc3\x81rv\xc3\xadzt\xc5\xb1r\xc5\x91 t\xc3\xbck\xc3\xb6rf\xc3\xbar\xc3\xb3g\xc3\xa9p.txt";
    check(write_all(utf, "ok", 2) == 0 &&
          listed(M, "\xc3\x81rv\xc3\xadzt\xc5\xb1r\xc5\x91 t\xc3\xbck\xc3\xb6rf\xc3\xbar\xc3\xb3g\xc3\xa9p.txt"),
          "a UTF-8 name, listed as written");
    check(write_all(M "/a:b", "x", 1) == RAT_EINVAL, "a name with ':' is refused (RAT_EINVAL)");

    /* Deleted while open: the handle is stale. */
    check(write_all(M "/gone.txt", "bye", 3) == 0, "a file to delete");
    h = fs_open(M "/gone.txt", FS_READ_ACCESS, 0, NULL);
    check(h >= 0 && fs_delete(M "/gone.txt") == 0 && fs_read((uint32_t)h, 0, back, 3) == RAT_ENOENT,
          "deleted while open: its handle answers RAT_ENOENT");
    if (h >= 0)
        fs_close((uint32_t)h);
    check(fs_delete(M "/Docs") == RAT_ENOTEMPTY, "a directory that is not empty stays");

    check(fs_chmod(M "/Docs/renamed.txt", 0444) == 0 && fs_stat(M "/Docs/renamed.txt", &a) == 0 &&
          a.mode == 0444 && fs_chmod(M "/Docs/renamed.txt", 0644) == 0 &&
          fs_stat(M "/Docs/renamed.txt", &a) == 0 && a.mode == 0644,
          "chmod: the read-only attribute is the w bit");
    check(fs_symlink("renamed.txt", M "/Docs/link") == RAT_EPERM, "no symbolic links (RAT_EPERM)");

    /* Characters FatFs reads as something else. */
    check(fs_mkdir(M "/Victim", 0755) >= 0 && fs_delete(M "/Victim\x01" "junk") == RAT_EINVAL &&
          fs_stat(M "/Victim", &a) == 0, "a control character is refused (FatFs: the path's end)");
    check(write_all(M "/Docs\\inner.txt", "x", 1) == RAT_EINVAL && fs_stat(M "/Docs/inner.txt", &a) < 0,
          "a backslash is refused (FatFs: a separator)");

    /* The read-only attribute: no writing, not even by root; deleting is
       the directory's business; clearing it lets a writer in while a
       reader holds the file. */
    int64_t rd = fs_open(M "/Docs/renamed.txt", FS_READ_ACCESS, 0, NULL);
    check(rd >= 0 && fs_chmod(M "/Docs/renamed.txt", 0444) == 0 &&
          fs_open(M "/Docs/renamed.txt", FS_WRITE_ACCESS, 0, NULL) == RAT_EACCES,
          "a read-only file: no writing, also for root (RAT_EACCES)");
    h = fs_chmod(M "/Docs/renamed.txt", 0644) == 0
      ? fs_open(M "/Docs/renamed.txt", FS_WRITE_ACCESS, 0, NULL) : -1;
    check(h >= 0 && fs_write((uint32_t)h, 104, "!", 1) == 1 &&
          fs_read((uint32_t)rd, 104, back, 1) == 1 && back[0] == '!',
          "writable again while a reader has it open; the reader sees the write");
    if (h >= 0)
        fs_close((uint32_t)h);
    if (rd >= 0)
        fs_close((uint32_t)rd);
    h = fs_open(M "/made-ro.txt", FS_CREATE | FS_WRITE_ACCESS, 0444, NULL);
    check(h >= 0 && fs_write((uint32_t)h, 0, "mine", 4) == 4 && fs_close((uint32_t)h) == 0 &&
          fs_stat(M "/made-ro.txt", &a) == 0 && a.mode == 0444 && a.size == 4,
          "created with mode 0444: its creator writes, then it is read-only");
    check(fs_delete(M "/made-ro.txt") == 0 && fs_delete(M "/Victim") == 0,
          "a read-only file is deleted (as on Unix)");
    check(fs_chown(M "/Docs/renamed.txt", FS_KEEP, FS_KEEP) == 0 &&
          fs_chown(M "/Docs/renamed.txt", 1000, FS_KEEP) == RAT_EPERM,
          "chown: what changes nothing is done; FAT keeps no owners");

    /* Past FAT's 4 GiB, at once (not after writing 4 GiB of zeros). */
    h = fs_open(M "/Docs/renamed.txt", FS_WRITE_ACCESS, 0, NULL);
    check(h >= 0 && fs_write((uint32_t)h, 5ull << 30, "x", 1) == RAT_ENOSPC &&
          fs_fstat((uint32_t)h, &a) == 0 && a.size == 105, "a write past 4 GiB: RAT_ENOSPC, nothing written");
    if (h >= 0)
        fs_close((uint32_t)h);

    /* FAT12's root directory has a fixed number of entries: full is
       RAT_ENOSPC, not "permission denied". */
    char fname[64];
    int made = 0;
    int64_t full = 0;
    for (; made < 600; made++) {
        rat_snprintf(fname, sizeof fname, M "/a long name for entry %d", made);
        int64_t f = fs_open(fname, FS_CREATE | FS_WRITE_ACCESS, 0644, NULL);
        if (f < 0) {
            full = f;
            break;
        }
        fs_close((uint32_t)f);
    }
    check(made > 50 && full == RAT_ENOSPC, "a full root directory: RAT_ENOSPC");
    int gone = 0;
    for (int i = 0; i < made; i++) {
        rat_snprintf(fname, sizeof fname, M "/a long name for entry %d", i);
        gone += fs_delete(fname) == 0;
    }
    check(gone == made, "and emptied again");

    stop();
    struct fs_stat st;
    check(fs_stat(M "/Docs/renamed.txt", &st) < 0, "unmounted");
    check(serve(M) == 0 && fs_stat(M "/Docs/renamed.txt", &st) == 0 && st.size == 105 &&
          same(M "/\xc3\x81rv\xc3\xadzt\xc5\xb1r\xc5\x91 t\xc3\xbck\xc3\xb6rf\xc3\xbar\xc3\xb3g\xc3\xa9p.txt", "ok", 2),
          "mounted again: the files are there");
    stop();
}

static void exfat(void)
{
    static const char mk[] = "mkfs.fat\0-f\0-t\0exfat\0" DEV;
    check(run("/bin/mkfs.fat", mk, sizeof mk, 5, 1) == 0, "mkfs.fat -t exfat part4");
    check(serve("/mnt/" DEV) == 0, "fatfs mounts it at /mnt/part4 (no label)");
    if (server < 0)
        return;
    static uint8_t data[9000];
    for (unsigned i = 0; i < sizeof data; i++)
        data[i] = (uint8_t)(i ^ (i >> 8));
    check(write_all("/mnt/" DEV "/big name on exFAT.bin", data, sizeof data) == 0 &&
          same("/mnt/" DEV "/big name on exFAT.bin", data, sizeof data), "exFAT: a file written and read back");
    stop();
}

int main(void)
{
    static const char dp_args[] = "diskpart\0parts\0" "4\0" DEV;
    int64_t dp = run("/sbin/diskpart", dp_args, sizeof dp_args, 4, 0);
    if (dp < 0) {
        rat_printf("fattest: FAIL cannot start diskpart (%ld)\n", (long)dp);
        return 1;
    }
    for (int i = 0; i < 300 && sys_lookup(DEV) < 0; i++)
        sys_sleep(10);
    fat();
    exfat();
    sys_kill((uint64_t)dp);
    sys_wait((uint64_t)dp);
    rat_printf("fattest: %s (%d checks, %d failures)\n", failures ? "FAILED" : "all passed",
               checks, failures);
    return failures ? 1 : 0;
}
