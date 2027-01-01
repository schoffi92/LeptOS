/*
 * simfstest: the simulator's file system, as an app sees it.
 *
 *   simkernel siminit --root ROOT --as 1000 simfstest     (make sim-check)
 *
 * Runs as jack (uid 1000), through the fs client library (fs.h) and the
 * C library's stdio (LeptOS's POSIX layer, as for Lua): owners and modes
 * from the place a file is in, permissions as LeptOS's fs checks them,
 * reading, writing, appending, RatFS's truncate, directories, renames,
 * symbolic links, the mount table (mountd), and paths that try to climb
 * out of the root. PASS/FAIL lines; the exit code is the failures.
 *
 *   simfstest keep     makes /tmp/simfs-kept, jack's
 *   simfstest kept     a later run: it is still jack's (simfs keeps owners
 *                      in root.owners); deletes it
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <rat/fs.h>
#include <rat/mount.h>
#include "fs.h"
#include "rat.h"

static int failures;

static void check(int ok, const char *what)
{
    printf("%s simfs: %s\n", ok ? "PASS" : "FAIL", what);
    fflush(stdout);
    if (!ok)
        failures++;
}

#define HOME "/home/jack"

static int64_t put(const char *path, const char *text)
{
    int64_t h = fs_open(path, FS_WRITE_ACCESS | FS_CREATE, 0644, NULL);
    if (h < 0)
        return h;
    fs_truncate((uint32_t)h);
    int64_t n = fs_write((uint32_t)h, 0, text, strlen(text));
    fs_close((uint32_t)h);
    return n;
}

static int listed(const char *dir, const char *name)
{
    int64_t h = fs_open(dir, FS_READ_ACCESS, 0, NULL);
    if (h < 0)
        return 0;
    char n[FS_NAME_MAX];
    struct fs_stat st;
    int found = 0;
    for (int64_t i = 0; (i = fs_list((uint32_t)h, (uint64_t)i, n, &st)) >= 0; i++)
        if (!strcmp(n, name))
            found = 1;
    fs_close((uint32_t)h);
    return found;
}

int main(int argc, char **argv)
{
    struct fs_stat st, st2;
    if (argc >= 2 && !strcmp(argv[1], "keep")) {
        check(put("/tmp/simfs-kept", "x") == 1, "make /tmp/simfs-kept for the next run");
        return failures;
    }
    if (argc >= 2 && !strcmp(argv[1], "kept")) {
        check(fs_stat("/tmp/simfs-kept", &st) == 0 && st.uid == 1000 && st.gid == 100,
              "/tmp/simfs-kept, made by the last run, is still jack's");
        check(fs_delete("/tmp/simfs-kept") == 0, "and jack may delete it (sticky /tmp)");
        return failures;
    }

    /* Owners and modes. */
    check(fs_stat("/etc/passwd", &st) == 0 && st.uid == 0 && st.mode == 0644 &&
          st.type == FS_TYPE_FILE, "/etc/passwd: root's, 0644");
    check(fs_stat(HOME, &st) == 0 && st.uid == 1000 && st.gid == 100 && st.type == FS_TYPE_DIR,
          "the home: jack's (1000:100), a directory");
    check(fs_stat("/tmp", &st) == 0 && st.mode == 01777, "/tmp: 1777 (sticky)");

    /* Permissions. */
    check(fs_open("/etc/passwd", FS_WRITE_ACCESS, 0, NULL) == RAT_EACCES,
          "writing root's file: RAT_EACCES");
    check(fs_open("/etc/simfs-test", FS_WRITE_ACCESS | FS_CREATE, 0644, NULL) == RAT_EACCES,
          "creating in /etc: RAT_EACCES");
    check(fs_chmod("/etc/passwd", 0666) == RAT_EPERM, "chmod of root's file: RAT_EPERM");

    /* Read, write, append, truncate. */
    const char *f = HOME "/simfs-test.txt";
    check(put(f, "hello, ") == 7, "write a new file in the home");
    check(fs_stat(f, &st) == 0 && st.uid == 1000 && st.size == 7, "it is jack's, 7 bytes");
    int64_t h = fs_open(f, FS_READ_ACCESS | FS_WRITE_ACCESS, 0, NULL);
    check(h >= 0 && fs_append((uint32_t)h, "world", 5) == 5, "append");
    char buf[64] = { 0 };
    check(h >= 0 && fs_read((uint32_t)h, 0, buf, sizeof buf - 1) == 12 &&
          !strcmp(buf, "hello, world"), "read it back");
    check(h >= 0 && fs_truncate_to((uint32_t)h, 5) == 0 && fs_fstat((uint32_t)h, &st) == 0 &&
          st.size == 5, "cut to 5");
    check(h >= 0 && fs_truncate_to((uint32_t)h, 20) == 0 && fs_fstat((uint32_t)h, &st) == 0 &&
          st.size == 20 && fs_read((uint32_t)h, 0, buf, sizeof buf) == 20 &&
          !memcmp(buf, "hello\0\0\0\0\0\0\0", 12), "grow to 20: zeros, not what was there");
    fs_close((uint32_t)h);
    check(fs_read((uint32_t)h, 0, buf, 1) == RAT_EBADF, "a closed handle: RAT_EBADF");
    h = fs_open(f, FS_READ_ACCESS, 0, NULL);
    check(h >= 0 && fs_write((uint32_t)h, 0, "x", 1) == RAT_EBADF,
          "write on a read-only handle: RAT_EBADF");
    fs_close((uint32_t)h);
    check(fs_chmod(f, 0600) == 0 && fs_stat(f, &st) == 0 && st.mode == 0600, "chmod own file");
    check(fs_chown(f, 0, FS_KEEP) == RAT_EPERM, "give it to root: RAT_EPERM");
    check(fs_utimes(f, 5, 1000000000) == 0 && fs_stat(f, &st) == 0 && st.mtime == 1000000000 &&
          st.atime == st.mtime, "utimes: the modification time");
    h = fs_open(f, FS_READ_ACCESS, 0, NULL);
    check(h >= 0 && fs_futimes((uint32_t)h, FS_TIME_OMIT, 2000) == 0 && fs_fstat((uint32_t)h, &st) == 0 &&
          st.mtime == 2000 && fs_futimes((uint32_t)h, FS_TIME_NOW, FS_TIME_NOW) == 0 &&
          fs_stat(f, &st) == 0 && st.mtime > 1700000000, "futimes: a time, and now");
    fs_close((uint32_t)h);
    check(fs_utimes("/etc/passwd", 5, 5) == RAT_EPERM &&
          fs_utimes("/etc/passwd", FS_TIME_NOW, FS_TIME_NOW) == RAT_EACCES, "utimes on root's file: refused");

    /* Directories and renames. */
    const char *d = HOME "/simfs-dir";
    check(fs_mkdir(d, 0755) > 0 && fs_stat(d, &st) == 0 && st.type == FS_TYPE_DIR &&
          st.uid == 1000, "mkdir");
    check(fs_mkdir(d, 0755) == RAT_EEXIST, "again: RAT_EEXIST");
    check(fs_rename(f, HOME "/simfs-dir/moved.txt") == 0 && listed(d, "moved.txt") &&
          !listed(HOME, "simfs-test.txt"), "rename into it; listed there, not here");
    check(fs_delete(d) == RAT_ENOTEMPTY, "delete it full: RAT_ENOTEMPTY");
    check(fs_rename(HOME "/simfs-dir/moved.txt", "/etc/moved.txt") == RAT_EACCES,
          "rename into /etc: RAT_EACCES");

    /* Symbolic links: resolved by simfs, against the sim root. */
    const char *l = HOME "/simfs-link";
    check(fs_symlink("/etc/passwd", l) == 0, "symlink to /etc/passwd");
    char target[64] = { 0 };
    check(fs_readlink(l, target, sizeof target - 1) == 11 && !strcmp(target, "/etc/passwd"),
          "readlink");
    check(fs_stat(l, &st) == 0 && fs_stat("/etc/passwd", &st2) == 0 && st.inode == st2.inode,
          "stat follows it, into the sim root");
    check(fs_lstat(l, &st) == 0 && st.type == FS_TYPE_SYMLINK, "lstat does not");
    check(fs_delete(l) == 0, "delete the link");

    /* Out of the root: ".." stops at "/". */
    check(fs_stat("/../../../etc/passwd", &st) == 0 && fs_stat("/etc/passwd", &st2) == 0 &&
          st.inode == st2.inode, "/../../../etc/passwd is the root's /etc/passwd");
    char longname[200];
    memset(longname, 'a', sizeof longname);
    memcpy(longname, HOME "/", sizeof HOME);
    longname[sizeof longname - 1] = '\0';
    check(fs_open(longname, FS_WRITE_ACCESS | FS_CREATE, 0644, NULL) == RAT_ENAMETOOLONG,
          "a 188-byte name: RAT_ENAMETOOLONG");

    /* /tmp: what jack makes there is jack's. */
    check(put("/tmp/simfs-jack", "x") == 1 && fs_stat("/tmp/simfs-jack", &st) == 0 &&
          st.uid == 1000, "a file made in /tmp is its maker's");
    check(fs_delete("/tmp/simfs-jack") == 0, "and its maker may delete it");

    /* The C library's files (the POSIX layer): the same file system. */
    FILE *fp = fopen("stdio.txt", "w");         /* relative: from the home */
    check(fp && fprintf(fp, "line %d\n", 1) == 7 && fclose(fp) == 0,
          "fopen/fprintf a relative path");
    check(fs_stat(HOME "/stdio.txt", &st) == 0 && st.size == 7, "it is in the home");
    fp = fopen(HOME "/stdio.txt", "a+");
    char line[32] = { 0 };
    check(fp && fputs("line 2\n", fp) >= 0 && fseek(fp, 0, SEEK_SET) == 0 &&
          fgets(line, sizeof line, fp) && !strcmp(line, "line 1\n"), "append, seek, fgets");
    if (fp)
        fclose(fp);
    check(fopen("/etc/shadow-not-there", "r") == NULL && errno == ENOENT, "a missing file: ENOENT");
    check(fopen("/etc/passwd", "w") == NULL && errno == EACCES, "root's file for writing: EACCES");
    check(rename(HOME "/stdio.txt", HOME "/stdio2.txt") == 0 && remove(HOME "/stdio2.txt") == 0,
          "rename and remove");
    fp = tmpfile();
    check(fp && fputs("scratch", fp) >= 0 && fclose(fp) == 0, "tmpfile");
    check(system(NULL) != 0, "system(NULL): there is a shell (LeptOS's sh)");

    /* The mount table: mountd's, with simfs behind /, /dev and /proc. */
    struct mount_entry table[MOUNT_MAX];
    int64_t n = fs_mount_list(table, MOUNT_MAX);
    check(n >= 3, "mountd lists the mounts");
    check(fs_stat("/dev", &st) == 0 && st.type == FS_TYPE_DIR, "/dev answers (devfs)");
    check(fs_mount("/mnt/x", "fs") == RAT_EPERM, "mounting needs root: RAT_EPERM");

    fs_delete(HOME "/simfs-dir/moved.txt");
    fs_delete(d);
    printf("simfstest: %d failure(s)\n", failures);
    return failures;
}
