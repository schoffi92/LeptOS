/*
 * fstest - checks the filesystem: list, read a file from the image, then
 * create, write, read back, append and delete a file big enough to need
 * all three levels: direct blocks, the indirect block and the
 * double-indirect block. Deleting it must give back every block.
 *
 * Where the double-indirect area starts depends on the block size, so the
 * test file is sized from the filesystem's actual block size: just past
 * that start (about 68 KiB with 512-byte blocks, 1 MiB with 2 KiB, 4 MiB
 * with 4 KiB blocks). The data is generated and checked piece by piece,
 * so the test needs no megabytes of memory.
 *
 * Last, the permissions (RatFS v5): handles, then the rwx bits as another
 * user. That part drops from root to user 1000, which cannot be undone, so
 * it comes at the very end.
 */

#include "rat.h"
#include "fs.h"
#include <rat/ratfs.h>

#define TEST_FILE "fstest.dat"

static uint8_t chunk[FS_DATA_MAX];
static uint8_t back[FS_DATA_MAX];

/* Byte `i` of the test file. Each byte differs from its neighbours and the
   pattern shifts every 512 bytes, so a block in the wrong place shows up. */
static uint8_t pattern(uint64_t i)
{
    return (uint8_t)(i * 13 + i / 512 + 7);
}

static int fail(const char *what, int64_t err)
{
    rat_printf("FAILED: %s (%ld)\n", what, err);
    return 1;
}

/* Create (or open) a file and close it again: the handle is not needed. */
static int64_t touch(const char *path, uint32_t mode)
{
    int64_t h = fs_open(path, FS_CREATE | FS_WRITE_ACCESS, mode, NULL);
    if (h >= 0)
        fs_close((uint32_t)h);
    return h;
}

/* A new file with this text, mode, owner and group. */
static int64_t make_file(const char *path, const char *text, uint32_t mode, uint32_t uid,
                         uint32_t gid)
{
    int64_t h = fs_open(path, FS_CREATE | FS_EXCL | FS_WRITE_ACCESS, mode, NULL);
    if (h < 0)
        return h;
    int64_t n = fs_write((uint32_t)h, 0, text, strlen(text));
    fs_close((uint32_t)h);
    if (n < 0)
        return n;
    return fs_chown(path, uid, gid);
}

/* Print a directory and everything below it. */
static void list_tree(const char *path, int depth)
{
    int64_t dir = fs_open(path[0] ? path : "/", FS_READ_ACCESS, 0, NULL);
    if (dir < 0)
        return;
    char name[FS_NAME_MAX];
    struct fs_stat st;
    for (int64_t i = fs_list((uint32_t)dir, 0, name, &st); i >= 0;
         i = fs_list((uint32_t)dir, (uint64_t)i + 1, name, &st)) {
        char child[FS_PATH_MAX];
        rat_snprintf(child, sizeof(child), "%s/%s", path, name);
        if (st.type == FS_TYPE_DIR) {
            rat_printf("%s/  (%04o, owner %u, group %u)\n", child, st.mode, st.uid, st.gid);
            if (depth < 8)
                list_tree(child, depth + 1);
        } else {
            rat_printf("%s, %lu bytes  (%04o, owner %u, group %u)\n", child, st.size, st.mode,
                       st.uid, st.gid);
        }
    }
    fs_close((uint32_t)dir);
}

/* Directories: create, nest, resolve "." and "..", refuse what must be
   refused, and clean up without leaking a block or an inode. */
static int directory_test(void)
{
    int64_t n;
    if ((n = fs_mkdir("/fstest-dir", 0755)) < 0)
        return fail("mkdir /fstest-dir", n);
    if ((n = fs_mkdir("/fstest-dir/a", 0755)) < 0)
        return fail("mkdir /fstest-dir/a", n);
    if ((n = fs_mkdir("/fstest-dir", 0755)) != RAT_EEXIST)
        return fail("mkdir of an existing directory was not refused", n);

    struct fs_stat st, same;
    int64_t f = fs_open("/fstest-dir/a/note.txt", FS_CREATE | FS_WRITE_ACCESS, 0644, &st);
    if (f < 0)
        return fail("create /fstest-dir/a/note.txt", f);
    if ((n = fs_write((uint32_t)f, 0, "in a directory", 14)) != 14)
        return fail("write /fstest-dir/a/note.txt", n);
    fs_close((uint32_t)f);

    /* The same file by a winding path. */
    n = fs_stat("fstest-dir/./a/../a//note.txt", &same);
    if (n < 0 || same.inode != st.inode || same.size != 14)
        return fail("lookup through . and ..", n);

    if ((n = fs_open("/fstest-dir", FS_WRITE_ACCESS, 0, NULL)) != RAT_EISDIR)
        return fail("opening a directory for writing was not refused", n);
    if ((n = fs_stat("/fstest-dir/a/note.txt/x", NULL)) != RAT_ENOTDIR)
        return fail("a file used as a directory was not refused", n);
    if ((n = fs_delete("/fstest-dir/a")) != RAT_ENOTEMPTY)
        return fail("deleting a full directory was not refused", n);
    /* Names: 123 characters fit (v8), 124 do not. git needs 50 for its own
       files (a pack: "pack-<40 hex digits>.pack"). */
    if ((n = touch("/fstest-dir/pack-0123456789abcdef0123456789abcdef01234567.pack", 0644)) < 0 ||
        (n = fs_delete("/fstest-dir/pack-0123456789abcdef0123456789abcdef01234567.pack")) < 0)
        return fail("a git pack file name (50 characters)", n);
    char longname[16 + RATFS_NAME_MAX + 1];
    memcpy(longname, "/fstest-dir/", 12);
    memset(longname + 12, 'n', RATFS_NAME_MAX - 1);     /* 123 characters */
    longname[12 + RATFS_NAME_MAX - 1] = 0;
    if ((n = fs_mkdir(longname, 0755)) < 0 || (n = fs_delete(longname)) < 0)
        return fail("a 123-character name", n);
    longname[12 + RATFS_NAME_MAX - 1] = 'n';            /* 124: RatFS's limit */
    longname[12 + RATFS_NAME_MAX] = 0;
    if ((n = fs_mkdir(longname, 0755)) != RAT_ENAMETOOLONG)
        return fail("a 124-character name was not refused", n);
    if ((n = fs_delete("/fstest-dir/a/..")) != RAT_EINVAL)
        return fail("deleting '..' was not refused", n);

    /* A directory bigger than one block (128-byte entries: 4 per 512-byte
       block, 32 per 4 KiB block): list across block boundaries, and reuse a
       freed slot. */
    char path[FS_PATH_MAX];
    if ((n = fs_mkdir("/fstest-dir/many", 0755)) < 0)
        return fail("mkdir /fstest-dir/many", n);
    for (int i = 0; i < 80; i++) {
        rat_snprintf(path, sizeof(path), "/fstest-dir/many/file%d", i);
        if ((n = touch(path, 0644)) < 0)
            return fail("create in /fstest-dir/many", n);
    }
    int64_t many = fs_open("/fstest-dir/many", FS_READ_ACCESS, 0, NULL);
    if (many < 0)
        return fail("open /fstest-dir/many", many);
    char name[FS_NAME_MAX];
    int listed = 0;
    for (int64_t i = fs_list((uint32_t)many, 0, name, NULL); i >= 0;
         i = fs_list((uint32_t)many, (uint64_t)i + 1, name, NULL))
        listed++;
    fs_close((uint32_t)many);
    if (listed != 80)
        return fail("listing 80 entries", listed);
    struct fs_stat before, after;
    fs_stat("/fstest-dir/many", &before);
    if ((n = fs_delete("/fstest-dir/many/file5")) < 0 ||
        (n = touch("/fstest-dir/many/again", 0644)) < 0)
        return fail("delete and create in /fstest-dir/many", n);
    fs_stat("/fstest-dir/many", &after);
    if (after.size != before.size)
        return fail("the freed slot was not reused", (int64_t)after.size);
    if ((n = fs_stat("/fstest-dir/many/file79", NULL)) < 0)
        return fail("lookup of the last entry", n);

    uint64_t used, referenced;
    if ((n = fs_check("/", &used, &referenced)) < 0)
        return fail("consistency check with directories", n);

    for (int i = 0; i < 80; i++) {
        rat_snprintf(path, sizeof(path), "/fstest-dir/many/file%d", i);
        if (i != 5 && (n = fs_delete(path)) < 0)
            return fail("delete in /fstest-dir/many", n);
    }
    if ((n = fs_delete("/fstest-dir/many/again")) < 0 || (n = fs_delete("/fstest-dir/many")) < 0)
        return fail("removing /fstest-dir/many", n);

    if ((n = fs_delete("/fstest-dir/a/note.txt")) < 0 || (n = fs_delete("/fstest-dir/a")) < 0 ||
        (n = fs_delete("/fstest-dir")) < 0)
        return fail("cleaning up", n);
    if ((n = fs_stat("/fstest-dir", NULL)) != RAT_ENOENT)
        return fail("/fstest-dir still there", n);
    if ((n = fs_check("/", &used, &referenced)) < 0)
        return fail("consistency check after cleaning up", n);

    print("directories: mkdir, nested files, '.' and '..', refusals, 80 entries across "
          "blocks, slot reuse, rmdir, check: all good\n");
    return 0;
}

/* Handles: rights, other processes' numbers, files deleted while open. */
static int handle_test(void)
{
    int64_t n;
    char buf[16];

    /* logd keeps system.log open as its handle 1. We have no handle 1
       (everything we opened is closed), so the number means nothing here:
       no other process's handle can be named. */
    if ((n = fs_read(1, 0, buf, sizeof(buf))) != RAT_EBADF)
        return fail("another process's handle number was usable", n);

    /* A handle can do what it was opened for, nothing more. */
    if ((n = touch("/handles.txt", 0644)) < 0)
        return fail("create /handles.txt", n);
    int64_t ro = fs_open("/handles.txt", FS_READ_ACCESS, 0, NULL);
    if ((n = fs_write((uint32_t)ro, 0, "x", 1)) != RAT_EBADF)
        return fail("writing through a read-only handle was not refused", n);
    if ((n = fs_truncate((uint32_t)ro)) != RAT_EBADF)
        return fail("truncating through a read-only handle was not refused", n);

    /* A handle goes only to one's own child (posix_spawn): not to init,
       not to a process that does not exist. */
    if ((n = fs_grant((uint32_t)ro, 1)) != RAT_EPERM)
        return fail("a handle was granted to a process that is not our child", n);
    if ((n = fs_grant((uint32_t)ro, 999999)) != RAT_EPERM)
        return fail("a handle was granted to a process that does not exist", n);

    /* Deleted while open: the handle goes stale. A new file may get the
       same inode at once; the old handle must not reach it. */
    struct fs_stat old_st, new_st;
    fs_fstat((uint32_t)ro, &old_st);
    if ((n = fs_delete("/handles.txt")) < 0)
        return fail("delete /handles.txt", n);
    if ((n = make_file("/reused.txt", "someone else's", 0600, 0, 0)) < 0)
        return fail("create /reused.txt", n);
    fs_stat("/reused.txt", &new_st);
    if ((n = fs_read((uint32_t)ro, 0, buf, sizeof(buf))) != RAT_ENOENT)
        return fail("a deleted file's handle still read something", n);
    if ((n = fs_close((uint32_t)ro)) < 0 || (n = fs_close((uint32_t)ro)) != RAT_EBADF)
        return fail("closing a stale handle (once)", n);
    fs_delete("/reused.txt");

    rat_printf("handles: other processes' numbers unusable, rights enforced, grants only to "
               "children, stale after "
               "delete (inode %u reused: %s)\n", old_st.inode,
               new_st.inode == old_st.inode ? "yes, and not reachable" : "no");
    return 0;
}

/* Expect `got` to be `want`; on a mismatch, say which check it was. */
static int expect(int64_t got, int64_t want, const char *what)
{
    if (got == want || (want == 0 && got >= 0))
        return 0;
    rat_printf("FAILED: %s: got %ld, expected %ld\n", what, got, want);
    return 1;
}

/* What the review of the server found (fixed in it). */
static int review_test(void)
{
    /* A UTF-8 name: char is signed, so its bytes once looked like
       control characters. */
    const char *utf = "\xc3\xa9t\xc3\xa9.txt";
    if (make_file(utf, "x", 0644, 0, 0) < 0 || fs_delete(utf) != 0)
        return fail("a UTF-8 name: create and delete", -1);

    /* An empty write past the end changes nothing; nor does a refused one. */
    int64_t h = fs_open("review.dat", FS_CREATE | FS_WRITE_ACCESS, 0644, NULL);
    struct fs_stat st;
    if (h < 0 || fs_write((uint32_t)h, 1u << 20, "", 0) != 0 ||
        fs_fstat((uint32_t)h, &st) != 0 || st.size != 0)
        return fail("an empty write past the end leaves the size", (int64_t)st.size);
    fs_close((uint32_t)h);

    /* A request longer than the server's buffer, its length past
       FS_DATA_MAX: refused, not served from memory after the buffer. */
    static struct { struct fs_request rq; uint8_t data[16000]; } big;
    static struct { struct fs_reply rp; uint8_t data[64]; } rep;
    int64_t server = sys_lookup("fs");
    big.rq = (struct fs_request){ .op = FS_OPEN, .flags = FS_WRITE_ACCESS, .length = 10 };
    memcpy(big.data, "review.dat", 10);
    int64_t n = sys_call((uint64_t)server, &big, sizeof big.rq + 10, &rep, sizeof rep);
    if (n < (int64_t)sizeof rep.rp || rep.rp.status < 0)
        return fail("open review.dat by hand", n < 0 ? n : rep.rp.status);
    uint32_t file = rep.rp.file;
    big.rq = (struct fs_request){ .op = FS_WRITE, .file = file, .length = 16000 };
    n = sys_call((uint64_t)server, &big, sizeof big, &rep, sizeof rep);
    int64_t status = n < (int64_t)sizeof rep.rp ? n : rep.rp.status;
    big.rq = (struct fs_request){ .op = FS_CLOSE, .file = file };
    sys_call((uint64_t)server, &big, sizeof big.rq, &rep, sizeof rep);
    if (status != RAT_EINVAL || fs_stat("review.dat", &st) != 0 || st.size != 0)
        return fail("a write of 16000 bytes in one request is refused", status);
    fs_delete("review.dat");
    print("fstest: review: UTF-8 names, empty writes, oversized requests: ok\n");
    return 0;
}

/* The rwx bits, seen by user 1000 (group 100). Root sets the scene first:
     /perm            0755 root           go through, list; not write
     /perm/secret     0600 root           not even read
     /perm/public     0644 root           read, not write
     /perm/group      0640 root:100       read through the group
     /perm/mine-not   0077 1000:0         owner class has nothing (the
                                          classes do not add up)
     /perm/locked     0700 root           not go through
     /tmp/rootfile    0666 root           in the sticky /tmp: writable, but
                                          not deletable by others */
static int permission_test(void)
{
    struct fs_stat st;
    int bad = 0;
    /* This fs is persistent, so a reused drive still holds the last run's
       tree -- and once we drop to user 1000 we cannot delete root's files.
       Clear any leftovers now, as root, before setting the scene again;
       paths that are not there simply return ENOENT. */
    fs_delete("/perm/locked/inside");
    fs_delete("/perm/locked");
    fs_delete("/perm/secret");
    fs_delete("/perm/public");
    fs_delete("/perm/group");
    fs_delete("/perm/mine-not");
    fs_delete("/perm");
    fs_delete("/tmp/rootfile");
    /* A drive converted from v4 has no /tmp yet: make it, as a system's
       startup would. */
    if (fs_stat("/tmp", NULL) == RAT_ENOENT)
        bad |= expect(fs_mkdir("/tmp", 01777), 0, "mkdir /tmp");
    bad |= expect(fs_mkdir("/perm", 0755), 0, "mkdir /perm");
    bad |= expect(make_file("/perm/secret", "secret", 0600, 0, 0), 0, "secret");
    bad |= expect(make_file("/perm/public", "public", 0644, 0, 0), 0, "public");
    bad |= expect(make_file("/perm/group", "group", 0640, 0, 100), 0, "group");
    bad |= expect(make_file("/perm/mine-not", "x", 0077, 1000, 0), 0, "mine-not");
    bad |= expect(fs_mkdir("/perm/locked", 0700), 0, "mkdir /perm/locked");
    bad |= expect(make_file("/perm/locked/inside", "x", 0644, 0, 0), 0, "locked/inside");
    bad |= expect(make_file("/tmp/rootfile", "x", 0666, 0, 0), 0, "/tmp/rootfile");
    bad |= expect(fs_stat("/tmp", &st), 0, "stat /tmp");
    if (bad || st.mode != 01777)
        return fail("setting up (is /tmp 1777?)", st.mode);

    if (sys_setcred(1000, 100) != 0)
        return fail("becoming user 1000", 0);

    uint32_t R = FS_READ_ACCESS, W = FS_WRITE_ACCESS, C = FS_CREATE | FS_WRITE_ACCESS;
    int64_t h;
    bad |= expect(fs_open("/perm/secret", R, 0, NULL), RAT_EACCES, "read 0600 of root");
    bad |= expect(h = fs_open("/perm/public", R, 0, NULL), 0, "read 0644 of root");
    fs_close((uint32_t)h);
    bad |= expect(fs_open("/perm/public", W, 0, NULL), RAT_EACCES, "write 0644 of root");
    bad |= expect(h = fs_open("/perm/group", R, 0, NULL), 0, "read 0640 through the group");
    fs_close((uint32_t)h);
    bad |= expect(fs_open("/perm/mine-not", R, 0, NULL), RAT_EACCES,
                  "owner with 0077: others' bits must not count");
    bad |= expect(fs_stat("/perm/secret", &st), 0, "stat needs no read permission");
    bad |= expect(st.uid == 0 && st.mode == 0600, 1, "stat shows owner and mode");
    bad |= expect(fs_open("/perm/new", C, 0644, NULL), RAT_EACCES, "create in 0755 of root");
    bad |= expect(fs_mkdir("/mine", 0755), RAT_EACCES, "mkdir in /");
    bad |= expect(fs_delete("/perm/public"), RAT_EACCES, "delete in 0755 of root");
    bad |= expect(fs_chmod("/perm/public", 0666), RAT_EPERM, "chmod of root's file");
    bad |= expect(fs_chown("/perm/public", 1000, FS_KEEP), RAT_EPERM, "chown of root's file");
    bad |= expect(fs_stat("/perm/locked/inside", NULL), RAT_EACCES, "through 0700 of root");
    bad |= expect(fs_open("/perm/locked", R, 0, NULL), RAT_EACCES, "list 0700 of root");

    /* /tmp: anyone may create; only the owner may delete. */
    bad |= expect(h = fs_open("/tmp/mine", C, 0644, NULL), 0, "create in /tmp");
    fs_close((uint32_t)h);
    bad |= expect(fs_stat("/tmp/mine", &st), 0, "stat /tmp/mine");
    bad |= expect(st.uid == 1000 && st.gid == 100 && st.mode == 0644, 1,
                  "a new file belongs to its creator");
    bad |= expect(fs_chmod("/tmp/mine", 0600), 0, "chmod of one's own file");
    bad |= expect(fs_chown("/tmp/mine", FS_KEEP, 100), 0, "chgrp to one's own group");
    bad |= expect(fs_chown("/tmp/mine", FS_KEEP, 0), RAT_EPERM, "chgrp to another group");
    bad |= expect(fs_chown("/tmp/mine", 0, FS_KEEP), RAT_EPERM, "giving a file away");
    bad |= expect(h = fs_open("/tmp/rootfile", W, 0, NULL), 0, "write a 0666 file");
    fs_close((uint32_t)h);
    bad |= expect(fs_delete("/tmp/rootfile"), RAT_EPERM, "delete root's file in sticky /tmp");
    bad |= expect(fs_delete("/tmp/mine"), 0, "delete one's own file in /tmp");
    bad |= expect(fs_mount("/mnt2", "devfs"), RAT_EPERM, "mount as a non-root user");

    if (bad)
        return 5;
    print("permissions (as user 1000, group 100): read/write/list/traverse bits, owner "
          "class over others, group, sticky /tmp, chmod/chown rules: all as expected\n");
    return 0;
}

/* A second filesystem mounted at /dev: this crosses a mount point, so it
   checks that the client library routes a path to the right server AND sends
   that server's handles back to it (not to the root fs). */
static int devfs_test(void)
{
    struct fs_stat st;
    char name[FS_NAME_MAX];
    char buf[64];
    int64_t n;

    int64_t d = fs_open("/dev", FS_READ_ACCESS, 0, &st);
    if (d < 0)
        return fail("open /dev", d);
    if (st.type != FS_TYPE_DIR)
        return fail("/dev is not a directory", st.type);
    int saw_null = 0, saw_zero = 0;
    for (int64_t i = fs_list((uint32_t)d, 0, name, &st); i >= 0;
         i = fs_list((uint32_t)d, (uint64_t)i + 1, name, &st)) {
        saw_null |= strcmp(name, "null") == 0;
        saw_zero |= strcmp(name, "zero") == 0;
    }
    fs_close((uint32_t)d);
    if (!saw_null || !saw_zero)
        return fail("/dev did not list null and zero", saw_null * 2 + saw_zero);

    /* /dev/zero: its handle belongs to devfs, so a correct read proves that
       fs_read followed the handle to devfs, not to the root fs. */
    int64_t z = fs_open("/dev/zero", FS_READ_ACCESS, 0, NULL);
    if (z < 0)
        return fail("open /dev/zero", z);
    memset(buf, 0xAA, sizeof(buf));
    if ((n = fs_read((uint32_t)z, 0, buf, sizeof(buf))) != (int64_t)sizeof(buf))
        return fail("read /dev/zero", n);
    for (size_t i = 0; i < sizeof(buf); i++)
        if (buf[i] != 0)
            return fail("/dev/zero was not all zeros", (int64_t)i);
    fs_close((uint32_t)z);

    /* /dev/null: swallows writes, reads as end of file. */
    int64_t nul = fs_open("/dev/null", FS_READ_ACCESS | FS_WRITE_ACCESS, 0, NULL);
    if (nul < 0)
        return fail("open /dev/null", nul);
    if ((n = fs_write((uint32_t)nul, 0, "discarded", 9)) != 9)
        return fail("write /dev/null", n);
    if ((n = fs_read((uint32_t)nul, 0, buf, sizeof(buf))) != 0)
        return fail("/dev/null was not empty on read", n);
    fs_close((uint32_t)nul);

    /* And the root fs is untouched: a root-fs handle still reads. */
    int64_t w = fs_open("welcome.txt", FS_READ_ACCESS, 0, NULL);
    if (w < 0 || fs_read((uint32_t)w, 0, buf, 1) != 1)
        return fail("root fs broken after devfs", w);
    fs_close((uint32_t)w);

    print("devfs at /dev: listed null and zero, zero reads zeros, null sinks writes; "
          "handles routed to their own server\n");
    return 0;
}

/* mount/umount at run time, and the fact that this already-running process
   sees the change -- the mount table is fetched from mountd and refreshed on
   a path lookup when its generation moves. */
static int mount_test(void)
{
    int64_t n;
    char buf[16];

    int64_t before = fs_open("/mnt/zero", FS_READ_ACCESS, 0, NULL);
    if (before >= 0) {
        fs_close((uint32_t)before);
        return fail("/mnt/zero existed before mounting", before);
    }

    if ((n = fs_mount("/mnt", "devfs")) != 0)
        return fail("mount devfs at /mnt", n);

    /* The same running process must now route /mnt to devfs. */
    int64_t z = fs_open("/mnt/zero", FS_READ_ACCESS, 0, NULL);
    if (z < 0)
        return fail("open /mnt/zero after mounting (live refresh?)", z);
    memset(buf, 0xAA, sizeof(buf));
    if ((n = fs_read((uint32_t)z, 0, buf, sizeof(buf))) != (int64_t)sizeof(buf) || buf[0] != 0)
        return fail("read /mnt/zero after mounting", n);
    fs_close((uint32_t)z);

    if ((n = fs_umount("/mnt")) != 0)
        return fail("umount /mnt", n);
    if ((n = fs_open("/mnt/zero", FS_READ_ACCESS, 0, NULL)) != RAT_ENOENT) {
        if (n >= 0)
            fs_close((uint32_t)n);
        return fail("/mnt/zero still reachable after umount", n);
    }

    print("mount/umount: mounted devfs at /mnt and saw it live, then unmounted and saw "
          "it gone, all in one running process\n");
    return 0;
}

/* Does `hay` contain `needle`? (No strstr in the freestanding lib.) */
static int pf_contains(const char *hay, const char *needle)
{
    for (const char *h = hay; *h; h++) {
        const char *a = h, *b = needle;
        while (*b && *a == *b) {
            a++;
            b++;
        }
        if (!*b)
            return 1;
    }
    return 0;
}

/* Read a whole (small) file at `path` into buf, 0-terminated; length or <0. */
static int pf_slurp(const char *path, char *buf, size_t cap)
{
    int64_t h = fs_open(path, FS_READ_ACCESS, 0, NULL);
    if (h < 0)
        return (int)h;
    int64_t n = fs_read((uint32_t)h, 0, buf, cap - 1);
    fs_close((uint32_t)h);
    if (n < 0)
        return (int)n;
    buf[n] = '\0';
    return (int)n;
}

/* procfs at /proc: kernel statistics as files, including a directory per
   live process. Another mount, another server, exercised through the lib. */
static int procfs_test(void)
{
    char buf[256];
    int n;

    if ((n = pf_slurp("/proc/uptime", buf, sizeof(buf))) <= 0 || buf[0] < '0' || buf[0] > '9')
        return fail("read /proc/uptime", n);
    if ((n = pf_slurp("/proc/meminfo", buf, sizeof(buf))) <= 0 || !pf_contains(buf, "MemTotal"))
        return fail("read /proc/meminfo", n);

    int64_t d = fs_open("/proc", FS_READ_ACCESS, 0, NULL);
    if (d < 0)
        return fail("open /proc", d);
    struct fs_stat st;
    char name[FS_NAME_MAX];
    int saw_uptime = 0, saw_meminfo = 0, saw_pid = 0;
    for (int64_t i = fs_list((uint32_t)d, 0, name, &st); i >= 0;
         i = fs_list((uint32_t)d, (uint64_t)i + 1, name, &st)) {
        saw_uptime |= strcmp(name, "uptime") == 0;
        saw_meminfo |= strcmp(name, "meminfo") == 0;
        saw_pid |= name[0] >= '0' && name[0] <= '9';
    }
    fs_close((uint32_t)d);
    if (!saw_uptime || !saw_meminfo || !saw_pid)
        return fail("/proc listing incomplete", saw_uptime * 4 + saw_meminfo * 2 + saw_pid);

    char path[64];
    rat_snprintf(path, sizeof(path), "/proc/%lu/stat", (uint64_t)sys_getpid());
    if ((n = pf_slurp(path, buf, sizeof(buf))) <= 0 || !pf_contains(buf, "fstest"))
        return fail("read /proc/<pid>/stat", n);

    print("procfs at /proc: uptime and meminfo readable, /proc lists processes, and "
          "/proc/<pid>/stat names the caller\n");
    return 0;
}

static uint64_t mtime_of(const char *path)
{
    struct fs_stat st;
    return fs_stat(path, &st) < 0 ? ~0ull : st.mtime;
}

/* What changes a modification time and what does not: 0, or the step that
   went wrong. A time is set far back first, so a change shows. */
static int64_t times(void)
{
#define TD "/fstest-times"
#define OLD(p, t) (fs_utimes(p, 5, t) == 0 && mtime_of(p) == (t))
    const uint64_t recent = 1700000000;
    fs_mkdir(TD, 0755);
    fs_mkdir(TD "/a", 0755);
    fs_mkdir(TD "/b", 0755);
    fs_mkdir(TD "/a/sub", 0755);
    int64_t h = fs_open(TD "/a/f", FS_CREATE | FS_READ_ACCESS | FS_WRITE_ACCESS, 0644, NULL);
    if (h < 0) return 1;
    uint32_t f = (uint32_t)h;
    char c;

    if (!OLD(TD "/a/f", 1000) || fs_write(f, 0, "xy", 2) != 2 || mtime_of(TD "/a/f") < recent) return 2;
    if (!OLD(TD "/a/f", 1001) || fs_append(f, "z", 1) != 1 || mtime_of(TD "/a/f") < recent) return 3;
    if (!OLD(TD "/a/f", 1002) || fs_truncate_to(f, 9) < 0 || mtime_of(TD "/a/f") < recent) return 4;
    if (!OLD(TD "/a/f", 1003) || fs_truncate_to(f, 0) < 0 || mtime_of(TD "/a/f") < recent) return 5;
    if (!OLD(TD "/a/f", 1004) || fs_read(f, 0, &c, 1) < 0 || fs_chmod(TD "/a/f", 0600) < 0 ||
        fs_write(f, 0, "", 0) != 0 || mtime_of(TD "/a/f") != 1004) return 6;
    if (fs_futimes(f, FS_TIME_OMIT, 2000) != 0 || mtime_of(TD "/a/f") != 2000 ||
        fs_futimes(f, 7, FS_TIME_OMIT) != 0 || mtime_of(TD "/a/f") != 2000) return 7;
    if (fs_futimes(f, FS_TIME_NOW, FS_TIME_NOW) != 0 || mtime_of(TD "/a/f") < recent) return 8;
    if (!OLD(TD "/a/f", 4294967295ull) || fs_utimes(TD "/a/f", 5, 4294967296ull) != RAT_EINVAL) return 9;
    fs_close(f);

    /* The image's files have one (mkratfs), as a commit's or a builder's. */
    if (mtime_of("/etc/passwd") < recent || mtime_of("/etc/passwd") > 0xFFFFFFFFull) return 15;

    /* A directory's time follows its entries; a renamed thing keeps its own. */
    if (!OLD(TD "/a", 3000) || (h = fs_open(TD "/a/g", FS_CREATE | FS_WRITE_ACCESS, 0644, NULL)) < 0 ||
        mtime_of(TD "/a") < recent) return 10;
    fs_close((uint32_t)h);
    if (!OLD(TD "/a", 3001) || fs_delete(TD "/a/g") < 0 || mtime_of(TD "/a") < recent) return 11;
    if (!OLD(TD "/a", 3002) || !OLD(TD "/b", 3003) || !OLD(TD "/a/f", 3004) ||
        fs_rename(TD "/a/f", TD "/b/f") < 0 || mtime_of(TD "/b/f") != 3004 ||
        mtime_of(TD "/a") < recent || mtime_of(TD "/b") < recent) return 12;
    if (!OLD(TD "/a/sub", 3005) || fs_rename(TD "/a/sub", TD "/b/sub") < 0 ||
        mtime_of(TD "/b/sub") != 3005) return 13;

    if (fs_delete(TD "/b/sub") < 0 || fs_delete(TD "/b/f") < 0 || fs_delete(TD "/b") < 0 ||
        fs_delete(TD "/a") < 0 || fs_delete(TD) < 0) return 14;
    return 0;
}

int main(uint64_t arg0, uint64_t arg1)
{
    (void)arg0;
    (void)arg1;

    /* 1. What is on the drive? */
    struct fs_stat st;
    list_tree("", 0);

    /* 2. A file mkratfs put into the image at build time. */
    int64_t w = fs_open("welcome.txt", FS_READ_ACCESS, 0, NULL);
    if (w < 0)
        return fail("open welcome.txt", w);
    char text[128] = { 0 };
    int64_t n = fs_read((uint32_t)w, 0, text, sizeof(text) - 1);
    if (n <= 0)
        return fail("read welcome.txt", n);
    char *end = text;
    while (*end && *end != '\n')
        end++;
    *end = '\0';
    rat_printf("welcome.txt says: \"%s\"\n", text);
    fs_close((uint32_t)w);

    /* 3. Size the test file from the block size: 3 blocks and a bit into
          the double-indirect area. */
    struct fs_statfs sf;
    if ((n = fs_statfs("/", &sf)) < 0)
        return fail("statfs", n);
    if (sf.blocks == 0 || sf.free > sf.blocks || sf.avail != sf.free || sf.files == 0 ||
        sf.files_free > sf.files)
        return fail("statfs: the counts do not add up", (int64_t)sf.free);
    uint64_t free_blocks = sf.free;
    uint32_t bs = sf.block_size;
    uint64_t test_size = (RATFS_DIRECT + ratfs_ptrs_per_block(bs) + 3) * (uint64_t)bs + 1000;
    if (test_size + 16 * (uint64_t)bs > free_blocks * bs) {
        /* The drive is seeded from a nearly full image: test with a small
           file (direct blocks only) rather than skip everything below. */
        rat_printf("not enough free space for the large-file test (%lu KiB needed): "
                   "a 2-block file instead\n", test_size / 1024);
        test_size = 2 * (uint64_t)bs + 1000;
        if (test_size + 16 * (uint64_t)bs > free_blocks * bs)
            return 2;
    }

    /* 4. Create, write, read back, one FS_DATA_MAX piece at a time. */
    int64_t f = fs_open(TEST_FILE, FS_CREATE | FS_READ_ACCESS | FS_WRITE_ACCESS, 0644, NULL);
    if (f < 0)
        return fail("create", f);
    for (uint64_t off = 0; off < test_size; off += FS_DATA_MAX) {
        uint64_t len = test_size - off < FS_DATA_MAX ? test_size - off : FS_DATA_MAX;
        for (uint64_t i = 0; i < len; i++)
            chunk[i] = pattern(off + i);
        if ((n = fs_write((uint32_t)f, off, chunk, len)) != (int64_t)len)
            return fail("write", n);
    }
    for (uint64_t off = 0; off < test_size; off += FS_DATA_MAX) {
        uint64_t len = test_size - off < FS_DATA_MAX ? test_size - off : FS_DATA_MAX;
        if ((n = fs_read((uint32_t)f, off, back, len)) != (int64_t)len)
            return fail("read back", n);
        for (uint64_t i = 0; i < len; i++)
            if (back[i] != pattern(off + i))
                return fail("read back: wrong byte at offset", (int64_t)(off + i));
    }

    /* 5. Append, and check the new size. */
    if ((n = fs_append((uint32_t)f, "tail", 4)) != 4)
        return fail("append", n);
    if (fs_fstat((uint32_t)f, &st) < 0 || st.size != test_size + 4)
        return fail("size after append", (int64_t)st.size);
    if (st.nlink != 1)
        return fail("RatFS stat: one link", (int64_t)st.nlink);
    if (st.mtime < 1700000000 || st.atime != st.mtime || st.ctime != st.mtime)
        return fail("RatFS stat: a new file's time", (int64_t)st.mtime);

    /* 5b. What the protocol carries and RatFS does not keep (ext2 does):
           growing with zeros works (cutting short: 5c); no hard links. */
    if ((n = fs_truncate_to((uint32_t)f, test_size + 4 + 5000)) < 0)
        return fail("truncate to a longer size", n);
    if (fs_fstat((uint32_t)f, &st) < 0 || st.size != test_size + 4 + 5000)
        return fail("size after growing", (int64_t)st.size);
    if ((n = fs_read((uint32_t)f, test_size + 4 + 4000, back, 1000)) != 1000)
        return fail("read in the grown part", n);
    for (int i = 0; i < 1000; i++)
        if (back[i] != 0)
            return fail("the grown part is not zeros", i);
    if ((n = fs_link(TEST_FILE, "/fstest-link")) != RAT_EPERM)
        return fail("RatFS hard link was not refused", n);
    if ((n = times()) != 0)
        return fail("RatFS times: step", n);
    if ((n = fs_utimes("/fstest-nothing", 1, 1)) != RAT_ENOENT)
        return fail("utimes on a missing file", n);
    struct fs_statfs sf2;
    if ((n = fs_fstatfs((uint32_t)f, &sf2)) < 0 || sf2.blocks != sf.blocks)
        return fail("statfs by handle", n);
    if ((n = fs_statfs("/dev", &sf2)) >= 0)
        return fail("statfs of /dev reached the root fs", n);
    print("protocol: grow with zeros, refusals (link), utimes, statfs by path "
          "and by handle: all good\n");
    fs_close((uint32_t)f);

    /* 5c. A big sparse file (RatFS v9: 64-bit sizes, the triple-indirect
           block): 4 bytes at 5 GiB take a data block and the pointer
           blocks above it, the rest is a hole that reads as zeros. */
    if (ratfs_max_file_size(bs) > (5ull << 30) + 4) {
        const char *sparse = "/fstest-sparse";
        uint64_t at = 5ull << 30;
        struct fs_statfs base, sf3;
        if ((n = fs_statfs("/", &base)) < 0)
            return fail("statfs", n);
        int64_t g = fs_open(sparse, FS_CREATE | FS_READ_ACCESS | FS_WRITE_ACCESS, 0644, NULL);
        if (g < 0)
            return fail("create the sparse file", g);
        if ((n = fs_write((uint32_t)g, at, "BIG!", 4)) != 4)
            return fail("write at 5 GiB", n);
        if (fs_fstat((uint32_t)g, &st) < 0 || st.size != at + 4)
            return fail("size of the sparse file", (int64_t)st.size);
        if ((n = fs_read((uint32_t)g, at - 2, back, 10)) != 6 || back[0] || back[1] ||
            memcmp(back + 2, "BIG!", 4) != 0)
            return fail("read back at 5 GiB", n);
        if ((n = fs_read((uint32_t)g, 3ull << 30, back, 1000)) != 1000)
            return fail("read in the hole", n);
        for (int i = 0; i < 1000; i++)
            if (back[i] != 0)
                return fail("the hole is not zeros", i);
        if (fs_statfs("/", &sf3) < 0 || base.free - sf3.free > 8)
            return fail("the sparse file took more than a few blocks", (int64_t)(base.free - sf3.free));
        if ((n = fs_truncate_to((uint32_t)g, at + 4 + 1000000)) < 0)
            return fail("grow the sparse file", n);
        if (fs_statfs("/", &sf3) < 0 || base.free - sf3.free > 8)
            return fail("growing took blocks", (int64_t)(base.free - sf3.free));
        /* Cut in the hole, below the data: only the file's end is left to
           know of 5 GiB, and the blocks come back. */
        if ((n = fs_truncate_to((uint32_t)g, (4ull << 30) + 7)) < 0 ||
            fs_fstat((uint32_t)g, &st) < 0 || st.size != (4ull << 30) + 7)
            return fail("cut the sparse file short", n);
        struct fs_statfs cut;
        if (fs_statfs("/", &cut) < 0 || cut.free <= sf3.free)
            return fail("cutting gave no blocks back", (int64_t)(cut.free - sf3.free));
        if ((n = fs_truncate_to((uint32_t)g, at + 4)) < 0 ||
            (n = fs_read((uint32_t)g, at, back, 4)) != 4 || back[0] || back[1] || back[2] || back[3])
            return fail("grown again, the old bytes are back", n);
        fs_close((uint32_t)g);
        if ((n = fs_delete(sparse)) < 0)
            return fail("delete the sparse file", n);
        rat_printf("a sparse file of 5 GiB (4 bytes at 5 GiB): read back, the hole reads as "
                   "zeros, %lu blocks used: good\n", (unsigned long)(base.free - sf3.free));
    }

    /* 6. Consistency check with the big file in place: every block the
          bitmap marks as used must be pointed to by some file (and the
          other way round). Counting free blocks before and after would not
          do: logd keeps appending to system.log at the same time. The
          server does the whole check in one request instead. */
    uint64_t used, referenced;
    if ((n = fs_check("/", &used, &referenced)) < 0)
        return fail("consistency check with the file", (int64_t)used - (int64_t)referenced);

    /* 7. Delete; it must be gone, and no block may stay behind. */
    if ((n = fs_delete(TEST_FILE)) < 0)
        return fail("delete", n);
    if ((n = fs_stat(TEST_FILE, NULL)) != RAT_ENOENT)
        return fail("file still there after delete", n);
    if ((n = fs_check("/", &used, &referenced)) < 0)
        return fail("blocks leaked by delete", (int64_t)used - (int64_t)referenced);
    if (directory_test() != 0)
        return 3;

    rat_printf("%u-byte blocks: wrote and read back %lu bytes (%s), appended, deleted; "
               "consistency check before and after: %lu blocks used = %lu referenced\n",
               bs, test_size,
               test_size > 3 * (uint64_t)bs ? "direct, indirect and double-indirect"
                                            : "direct blocks only",
               used, referenced);

    if (handle_test() != 0)
        return 4;
    if (devfs_test() != 0)
        return 6;
    if (mount_test() != 0)
        return 7;
    if (procfs_test() != 0)
        return 8;
    if (review_test() != 0)
        return 9;
    return permission_test();               /* last: we stop being root */
}
