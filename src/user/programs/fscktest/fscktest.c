/*
 * fscktest - checks of the RatFS checker (lib/ratfs/ratfsck.c and
 * /sbin/fsck.ratfs) on partition 4 of the in-memory disk image ("part4",
 * 4 MiB of zeros, which it serves with a diskpart of its own).
 *
 * For each kind of damage: make a small RatFS (the library's formatter),
 * with files in two levels of directories, a file big enough for an
 * indirect block, and a symbolic link; damage it with raw block writes;
 * then
 *   -p   must fix what an interrupted server leaves (exit 1), and leave
 *        anything else (exit 4) for
 *   -y   which must fix it (exit 1);
 *   -fn  must then find nothing (exit 0), and the files must read back.
 *
 * Then the program and the claim, with a real fs on the partition:
 *   fsck.ratfs -y on the partition fs serves is refused (exit 8);
 *   fsck.ratfs -fn on it, once fs has marked it clean, finds nothing;
 *   fs killed while the volume is in use: fsck.ratfs -p repairs what it
 *   left, -fn is clean, and fs mounts it again with the file it wrote.
 */

#include "rat.h"
#include "fs.h"
#include "ratfs/ratfs_lib.h"
#include <rat/block.h>

#define DEV "part4"
#define BS  2048

static uint64_t dev;
static uint64_t dev_sectors;
static int fails;

/* ------------------------------------------------------------------------ */
/* The device                                                               */
/* ------------------------------------------------------------------------ */

static int dev_read(void *ctx, uint64_t sector, uint32_t n, void *buf)
{
    (void)ctx;
    static uint8_t rep[sizeof(struct block_reply) + BLOCK_MAX_PER_REQUEST * BLOCK_SIZE];
    struct block_request rq = { .op = BLOCK_READ, .count = n, .first = sector };
    int64_t got = sys_call(dev, &rq, sizeof rq, rep, sizeof rep);
    if (got < (int64_t)(sizeof(struct block_reply) + (uint64_t)n * BLOCK_SIZE) ||
        ((struct block_reply *)rep)->status < 0)
        return -1;
    memcpy(buf, rep + sizeof(struct block_reply), (uint64_t)n * BLOCK_SIZE);
    return 0;
}

static int dev_write(void *ctx, uint64_t sector, uint32_t n, const void *buf)
{
    (void)ctx;
    static uint8_t req[sizeof(struct block_request) + BLOCK_MAX_PER_REQUEST * BLOCK_SIZE];
    struct block_request *rq = (struct block_request *)req;
    struct block_reply rp;
    rq->op = BLOCK_WRITE;
    rq->count = n;
    rq->first = sector;
    memcpy(req + sizeof *rq, buf, (uint64_t)n * BLOCK_SIZE);
    if (sys_call(dev, req, sizeof *rq + (uint64_t)n * BLOCK_SIZE, &rp, sizeof rp) < 0 || rp.status < 0)
        return -1;
    return 0;
}

static struct ratfs_dev rdev = { NULL, 0, dev_read, dev_write };

/* ------------------------------------------------------------------------ */
/* The test volume                                                          */
/* ------------------------------------------------------------------------ */

struct file {
    const char *dir, *name;
    uint32_t size;
};

static const struct file files[] = {
    { "", "a.txt", 100 },
    { "", "big.bin", 20 * BS + 100 },       /* 6 direct blocks, then the indirect */
    { "dir", "b.txt", 3000 },
    { "dir/sub", "c.txt", 5000 },
};
#define NFILES (sizeof files / sizeof files[0])

static uint8_t byte_of(const struct file *f, uint32_t i)
{
    return (uint8_t)(i * 7 + (uint8_t)f->name[0] + (i >> 8));
}

static struct ratfs_build b;
static uint8_t chunk[BS];

static int make_volume(void)
{
    struct ratfs_fmt_opts o = { .block_size = BS, .blocks = (dev_sectors - 1) / (BS / BLOCK_SIZE) };
    rdev.sectors = dev_sectors;
    if (ratfs_fmt_begin(&b, &rdev, &o) < 0)
        return -1;
    int64_t dir = ratfs_fmt_mkdir(&b, RATFS_ROOT, "dir", 0755, 0, 0);
    int64_t sub = dir > 0 ? ratfs_fmt_mkdir(&b, (uint32_t)dir, "sub", 0755, 0, 0) : -1;
    if (sub < 0)
        return -1;
    for (uint32_t k = 0; k < NFILES; k++) {
        const struct file *f = &files[k];
        uint32_t parent = !f->dir[0] ? RATFS_ROOT : f->dir[3] ? (uint32_t)sub : (uint32_t)dir;
        if (ratfs_fmt_create(&b, parent, f->name, RATFS_FILE, 0644, 0, 0) < 0)
            return -1;
        for (uint32_t at = 0; at < f->size; at += BS) {
            uint32_t n = f->size - at < BS ? f->size - at : BS;
            for (uint32_t i = 0; i < n; i++)
                chunk[i] = byte_of(f, at + i);
            if (ratfs_fmt_append(&b, chunk, n) < 0)
                return -1;
        }
    }
    if (ratfs_fmt_create(&b, RATFS_ROOT, "link", RATFS_SYMLINK, 0777, 0, 0) < 0 ||
        ratfs_fmt_append(&b, "dir/sub/c.txt", 13) < 0 ||
        ratfs_fmt_create(&b, RATFS_ROOT, "pipe", RATFS_FILE, 0644, 0, 0) < 0 || ratfs_fmt_finish(&b) < 0)
        return -1;
    static uint8_t sector[BLOCK_SIZE];          /* the backup superblock, as mkfs.ratfs */
    if (dev_read(NULL, 0, 1, sector) < 0 || dev_write(NULL, dev_sectors - 1, 1, sector) < 0)
        return -1;
    return 0;
}

/* The volume as it is on the device now (for damaging and reading back). */
static struct ratfs_vol v;

static int64_t lookup_path(const char *path)
{
    uint32_t at = RATFS_ROOT;
    char part[RATFS_NAME_MAX];
    while (*path) {
        uint32_t n = 0;
        while (*path && *path != '/' && n + 1 < sizeof part)
            part[n++] = *path++;
        part[n] = '\0';
        if (*path == '/')
            path++;
        int64_t r = ratfs_lookup(&v, at, part);
        if (r <= 0)
            return r < 0 ? r : -1;
        at = (uint32_t)r;
    }
    return at;
}

static int64_t inode_of(const struct file *f)
{
    char path[64];
    rat_snprintf(path, sizeof path, "%s%s%s", f->dir, f->dir[0] ? "/" : "", f->name);
    return lookup_path(path);
}

/* Does file f (at inode n) hold what make_volume wrote? */
static int intact(const struct file *f, uint32_t n)
{
    struct ratfs_inode ino;
    if (ratfs_inode_get(&v, n, &ino) < 0 || ino.type != RATFS_FILE || ratfs_size(&ino) != f->size)
        return 0;
    for (uint32_t at = 0; at < f->size; at += BS) {
        int64_t got = ratfs_file_read(&v, &ino, at, chunk, BS);
        if (got <= 0)
            return 0;
        for (uint32_t i = 0; i < (uint32_t)got; i++)
            if (chunk[i] != byte_of(f, at + i))
                return 0;
    }
    return 1;
}

/* ------------------------------------------------------------------------ */
/* Damage                                                                   */
/* ------------------------------------------------------------------------ */

static uint8_t blk[BS];

static void set_state(uint32_t state)
{
    v.sb.state = state;
    memset(blk, 0, BLOCK_SIZE);
    memcpy(blk, &v.sb, sizeof v.sb);
    dev_write(NULL, 0, 1, blk);
}

static void inode_edit(uint32_t n, void (*fn)(struct ratfs_inode *))
{
    struct ratfs_inode ino;
    ratfs_inode_get(&v, n, &ino);
    fn(&ino);
    ratfs_inode_put(&v, n, &ino);
}

/* Set the entry of directory d named `name` to inode `to`. */
static void entry_set(uint32_t d, const char *name, uint32_t to)
{
    struct ratfs_inode ino;
    ratfs_inode_get(&v, d, &ino);
    uint32_t per = BS / sizeof(struct ratfs_dirent);
    for (uint64_t i = 0; i < ratfs_size(&ino) / sizeof(struct ratfs_dirent); i++) {
        int64_t bn = ratfs_bmap(&v, &ino, i / per);
        if (bn <= 0 || ratfs_block_read(&v, (uint32_t)bn, blk) < 0)
            continue;
        struct ratfs_dirent *e = (struct ratfs_dirent *)blk + i % per;
        if (strcmp(e->name, name) == 0) {
            e->inode = to;
            ratfs_block_write(&v, (uint32_t)bn, blk);
            return;
        }
    }
}

static void d_leak(void)
{
    uint32_t last = v.sb.block_count - 1;       /* free in a nearly empty volume */
    ratfs_block_read(&v, v.sb.bitmap_start + last / (BS * 8), blk);
    blk[(last % (BS * 8)) / 8] |= (uint8_t)(1 << (last % 8));
    ratfs_block_write(&v, v.sb.bitmap_start + last / (BS * 8), blk);
}

static void d_count(void)
{
    v.sb.free_blocks -= 5;
}

static void free_it(struct ratfs_inode *ino) { ino->type = RATFS_FREE; }
static void d_dangling(void)
{
    inode_edit((uint32_t)inode_of(&files[0]), free_it);
}

static uint32_t orphaned;
static void d_orphan(void)
{
    orphaned = (uint32_t)inode_of(&files[2]);
    entry_set((uint32_t)lookup_path("dir"), "b.txt", 0);
}

static uint32_t a_block;
static void take_a(struct ratfs_inode *ino) { ino->direct[0] = a_block; }
static void d_dup(void)
{
    struct ratfs_inode a;
    ratfs_inode_get(&v, (uint32_t)inode_of(&files[0]), &a);
    a_block = a.direct[0];
    inode_edit((uint32_t)inode_of(&files[1]), take_a);
}

static void far_away(struct ratfs_inode *ino) { ino->direct[1] = 0x7FFFFF00; }
static void d_badptr(void)
{
    inode_edit((uint32_t)inode_of(&files[1]), far_away);
}

static void d_dotdot(void)
{
    entry_set((uint32_t)lookup_path("dir/sub"), "..", RATFS_ROOT);
}

/* c.txt's data taken for big.bin's pointer block (big.bin comes first): bad
   as pointers, but its bytes must stay c.txt's. */
static void take_ind(struct ratfs_inode *ino) { ino->indirect = a_block; }
static void d_shared(void)
{
    struct ratfs_inode c;
    ratfs_inode_get(&v, (uint32_t)inode_of(&files[3]), &c);
    a_block = c.direct[0];
    inode_edit((uint32_t)inode_of(&files[1]), take_ind);
}

/* What a mkdir and a symlink cut off half way leave: inodes, no names. */
static void d_unfinished(void)
{
    static const uint16_t types[] = { RATFS_DIR, RATFS_SYMLINK };
    uint32_t n = v.sb.inode_count - 1;
    for (int k = 0; k < 2; k++, n--) {
        struct ratfs_inode ino;
        memset(&ino, 0, sizeof ino);
        ino.type = types[k];
        ino.mode = 0755;
        ratfs_inode_put(&v, n, &ino);
    }
}

static void d_super(void)
{
    memset(blk, 0, BLOCK_SIZE);
    dev_write(NULL, 0, 1, blk);
}

struct tcase {
    const char *name;
    void (*damage)(void);
    enum ratfsck_kind kind;
    int crash;                  /* what a stopped server leaves: -p fixes it */
    int big_changes;            /* big.bin's data is not kept (dup, bad pointer) */
};

static const struct tcase cases[] = {
    { "leaked block", d_leak, RATFSCK_BITMAP, 1, 0 },
    { "wrong free count", d_count, RATFSCK_COUNTS, 1, 0 },
    { "entry naming a free inode", d_dangling, RATFSCK_DANGLING, 1, 0 },
    { "orphan", d_orphan, RATFSCK_ORPHAN, 1, 0 },
    { "block claimed twice", d_dup, RATFSCK_DUP, 0, 1 },
    { "pointer outside the data area", d_badptr, RATFSCK_BADPTR, 0, 1 },
    { "a file's data taken for a pointer block", d_shared, RATFSCK_DUP, 0, 1 },
    { "folder and link never finished", d_unfinished, RATFSCK_ORPHAN, 1, 0 },
    { "wrong ..", d_dotdot, RATFSCK_DOTS, 0, 0 },
    { "damaged primary superblock", d_super, RATFSCK_SUPER, 0, 0 },
};

/* ------------------------------------------------------------------------ */
/* Running the checker                                                      */
/* ------------------------------------------------------------------------ */

static void say(void *ctx, const char *line)
{
    rat_printf("fscktest:   %s %s\n", (const char *)ctx, line);
}

static void *alloc(uint64_t bytes)
{
    int64_t a = sys_mmap(0, (bytes + 4095) & ~4095ull);
    return a < 0 ? NULL : (void *)a;
}

static void release(void *p, uint64_t bytes)
{
    sys_munmap((uint64_t)p, (bytes + 4095) & ~4095ull);
}

static int check(enum ratfsck_mode mode, int force, const char *tag, struct ratfsck_stats *st)
{
    struct ratfsck_opts o = { .mode = mode, .force = force, .say = say, .say_ctx = (void *)tag,
                              .alloc = alloc, .release = release };
    return ratfsck(&rdev, &o, st);
}

static void fail(const char *what, const char *why)
{
    rat_printf("fscktest: FAIL %s: %s\n", what, why);
    fails++;
}

static void fifo(struct ratfs_inode *ino) { ino->type = RATFS_FIFO; }

static void run_case(const struct tcase *c)
{
    struct ratfsck_stats st;
    if (make_volume() < 0 || ratfs_open(&v, &rdev) < 0)
        return fail(c->name, "cannot make the test volume");
    inode_edit((uint32_t)lookup_path("pipe"), fifo);    /* (the formatter makes none) */
    if (check(RATFSCK_CHECK, 1, "[new]", &st) != 0)
        return fail(c->name, "a new volume is not clean");
    if (c->damage != d_super)
        set_state(RATFS_STATE_IN_USE);          /* as a stopped server leaves it */
    c->damage();
    if (c->damage == d_count)
        set_state(RATFS_STATE_IN_USE);          /* writes the changed count too */

    int p = check(RATFSCK_PREEN, 0, "[-p]", &st);
    if (p != (c->crash ? 1 : 4) || !st.count[c->kind]) {
        rat_printf("fscktest: FAIL %s: -p exit %d, %u found of the kind\n", c->name, p,
                   st.count[c->kind]);
        fails++;
        return;
    }
    if (!c->crash) {
        int y = check(RATFSCK_YES, 0, "[-y]", &st);
        if (y != 1 || !st.count[c->kind]) {
            rat_printf("fscktest: FAIL %s: -y exit %d\n", c->name, y);
            fails++;
            return;
        }
    }
    int n = check(RATFSCK_CHECK, 1, "[-fn]", &st);
    if (n != 0) {
        rat_printf("fscktest: FAIL %s: after the repair, -fn exit %d\n", c->name, n);
        fails++;
        return;
    }

    /* The files, read back with the library's reader. */
    if (ratfs_open(&v, &rdev) < 0)
        return fail(c->name, "cannot open the repaired volume");
    for (uint32_t k = 0; k < NFILES; k++) {
        const struct file *f = &files[k];
        if (c->damage == d_dangling && k == 0)
            continue;                           /* its inode was freed: gone */
        if (c->big_changes && k == 1)
            continue;
        int64_t n_ino;
        if (c->damage == d_orphan && k == 2) {
            char at[32];
            rat_snprintf(at, sizeof at, "lost+found/#%u", orphaned);
            n_ino = lookup_path(at);
        } else {
            n_ino = inode_of(f);
        }
        if (n_ino <= 0 || !intact(f, (uint32_t)n_ino)) {
            rat_printf("fscktest: FAIL %s: %s/%s does not read back\n", c->name, f->dir, f->name);
            fails++;
            return;
        }
    }
    struct ratfs_inode pipe;
    int64_t pn = lookup_path("pipe");
    if (pn <= 0 || ratfs_inode_get(&v, (uint32_t)pn, &pipe) < 0 || pipe.type != RATFS_FIFO)
        return fail(c->name, "the named pipe is gone");
    rat_printf("fscktest: PASS %s: -p exit %d%s, then -fn clean, files intact\n", c->name, p,
               c->crash ? "" : ", -y exit 1");
}

/* ------------------------------------------------------------------------ */
/* The programs: fsck.ratfs and fs                                          */
/* ------------------------------------------------------------------------ */

/* Start program `path` with the command line args[0..size) (argc strings);
   wait for it if `wait`: its exit code, else its pid. */
static int64_t run(const char *path, const char *args, uint64_t size, uint64_t argc, int wait)
{
    struct fs_stat st;
    int64_t h = fs_open(path, FS_READ_ACCESS, 0, &st);
    if (h < 0)
        return h;
    uint64_t len = (st.size + 4095) & ~4095ull;
    int64_t mem = sys_mmap(0, len);
    if (mem < 0) {
        fs_close((uint32_t)h);
        return mem;
    }
    uint64_t got = 0;
    while (got < st.size) {
        int64_t n = fs_read((uint32_t)h, got, (uint8_t *)mem + got, st.size - got);
        if (n <= 0)
            break;
        got += (uint64_t)n;
    }
    fs_close((uint32_t)h);
    int64_t pid = got == st.size ? sys_spawn_args((void *)mem, st.size, args, args, size, argc) : RAT_EIO;
    sys_munmap((uint64_t)mem, len);
    if (pid < 0 || !wait)
        return pid;
    return sys_wait((uint64_t)pid);
}

/* Run /sbin/fsck.ratfs <flags> part4 and wait: its exit code. */
static int64_t fsck(const char *flags)
{
    const char *argv[3] = { "fsck.ratfs", flags, DEV };
    char args[64];
    uint64_t n = 0;
    for (int k = 0; k < 3; k++) {
        uint64_t len = strlen(argv[k]) + 1;
        memcpy(args + n, argv[k], len);
        n += len;
    }
    return run("/sbin/fsck.ratfs", args, n, 3, 1);
}

static int64_t fs_pid;

static int start_fs(void)
{
    static const char args[] = "fs\0" DEV "\0fsck4";
    fs_pid = run("/sbin/fs", args, sizeof args, 3, 0);
    if (fs_pid < 0)
        return -1;
    for (int i = 0; i < 300; i++) {             /* up when it answers at /mnt/part4 */
        struct fs_stat st;
        if (fs_stat("/mnt/" DEV "/a.txt", &st) == 0)
            return 0;
        sys_sleep(10);
    }
    return -1;
}

/* Stop fs as a crash would: no warning. Its claim ends with it. */
static void kill_fs(void)
{
    fs_umount("/mnt/" DEV);
    sys_kill((uint64_t)fs_pid);
    sys_wait((uint64_t)fs_pid);
    sys_sleep(100);                             /* diskpart hears of it too */
}

static void programs(void)
{
    if (make_volume() < 0)
        return fail("programs", "cannot make the test volume");
    if (start_fs() < 0)
        return fail("programs", "fs does not serve part4");

    int64_t r = fsck("-y");
    if (r != 8)
        rat_printf("fscktest: FAIL fsck.ratfs -y on a served device: exit %ld, not 8\n", (long)r), fails++;
    else
        print("fscktest: PASS fsck.ratfs -y is refused while fs serves the device (exit 8)\n");

    /* Write through fs, wait for it to mark the volume clean, check. */
    struct fs_stat st;
    int64_t h = fs_open("/mnt/" DEV "/new.txt", FS_CREATE | FS_WRITE_ACCESS, 0644, &st);
    if (h < 0 || fs_write((uint32_t)h, 0, "written by fs\n", 14) != 14) {
        fail("programs", "cannot write through fs");
        return;
    }
    fs_close((uint32_t)h);
    sys_sleep(2600);
    r = fsck("-fn");
    if (r != 0)
        rat_printf("fscktest: FAIL fsck.ratfs -fn on fs's idle volume: exit %ld\n", (long)r), fails++;
    else
        print("fscktest: PASS fsck.ratfs -fn: clean once fs is idle\n");

    /* A change, and fs stopped before it is idle: in use, as after a crash. */
    h = fs_open("/mnt/" DEV "/crash.txt", FS_CREATE | FS_WRITE_ACCESS, 0644, &st);
    if (h >= 0) {
        fs_write((uint32_t)h, 0, "before the crash\n", 17);
        fs_close((uint32_t)h);
    }
    kill_fs();
    if (ratfs_open(&v, &rdev) < 0 || v.sb.state != RATFS_STATE_IN_USE) {
        fail("crash", "the volume does not say \"in use\"");
        return;
    }
    r = fsck("-p");
    int64_t n = fsck("-fn");
    if ((r != 0 && r != 1) || n != 0)
        rat_printf("fscktest: FAIL after a crash: -p exit %ld, -fn exit %ld\n", (long)r, (long)n), fails++;
    else
        rat_printf("fscktest: PASS after a crash: fsck.ratfs -p exit %ld, then -fn clean\n", (long)r);
    r = fsck("-p");
    if (r != 0)
        rat_printf("fscktest: FAIL -p on a clean volume: exit %ld\n", (long)r), fails++;

    if (start_fs() < 0 || fs_stat("/mnt/" DEV "/crash.txt", &st) < 0 || st.size != 17)
        fail("crash", "fs does not serve the file written before the crash");
    else
        print("fscktest: PASS fs mounts the checked volume, with the file from before the crash\n");
    kill_fs();
}

/* The volume says it is version 10, both superblocks, as one made before
   there were times (the library leaves them 0). */
static int older(void)
{
    static uint8_t s[BLOCK_SIZE];
    if (dev_read(NULL, 0, 1, s) < 0)
        return -1;
    ((struct ratfs_super *)s)->version = 10;
    return dev_write(NULL, 0, 1, s) < 0 || dev_write(NULL, dev_sectors - 1, 1, s) < 0 ? -1 : 0;
}

/* A version 10 volume: its files keep "no time" until they change. */
static void upgrade(void)
{
    if (make_volume() < 0 || older() < 0)
        return fail("upgrade", "cannot make a version 10 volume");
    if (start_fs() < 0)
        return fail("upgrade", "fs does not serve a version 10 volume");
    struct fs_stat st, dir;
    int64_t h = -1;
    int ok = fs_stat("/mnt/" DEV "/a.txt", &st) == 0 && st.mtime == 0 && st.size == files[0].size &&
             fs_chmod("/mnt/" DEV "/a.txt", 0600) >= 0 && fs_stat("/mnt/" DEV "/a.txt", &st) == 0 && st.mtime == 0 &&
             (h = fs_open("/mnt/" DEV "/a.txt", FS_WRITE_ACCESS, 0, NULL)) >= 0 &&
             fs_write((uint32_t)h, 0, "\x61", 1) == 1 && fs_stat("/mnt/" DEV "/a.txt", &st) == 0 &&
             st.mtime > 1700000000 && fs_stat("/mnt/" DEV "/dir", &dir) == 0 && dir.mtime == 0;
    if (h >= 0)
        fs_close((uint32_t)h);
    sys_sleep(2600);                            /* idle: marked clean */
    kill_fs();
    int64_t n = fsck("-fn");
    if (!ok || n != 0 || ratfs_open(&v, &rdev) < 0 || v.sb.version != RATFS_VERSION)
        rat_printf("fscktest: FAIL a version 10 volume: times %s, -fn exit %ld, now version %u\n",
                   ok ? "right" : "wrong", (long)n, v.sb.version), fails++;
    else
        rat_printf("fscktest: PASS a version 10 volume is version %u, a file has a time once it changes\n",
                   v.sb.version);
}

static int test(void);

int main(void)
{
    /* Partition 4 is ours alone: serve it for the length of the test (a
       service of init's own would take one of its few child slots). */
    static const char dp_args[] = "diskpart\0parts\0" "4\0" DEV;
    int64_t dp = run("/sbin/diskpart", dp_args, sizeof dp_args, 4, 0);
    if (dp < 0) {
        rat_printf("fscktest: FAIL cannot start diskpart (%ld)\n", (long)dp);
        return 1;
    }
    int rc = test();
    sys_kill((uint64_t)dp);
    sys_wait((uint64_t)dp);
    return rc;
}

static int test(void)
{
    int64_t d = -1;
    for (int i = 0; i < 300 && d < 0; i++) {
        d = sys_lookup(DEV);
        if (d < 0)
            sys_sleep(10);
    }
    if (d < 0) {
        print("fscktest: FAIL no block device '" DEV "'\n");
        return 1;
    }
    dev = (uint64_t)d;
    struct block_request rq = { .op = BLOCK_INFO };
    struct block_reply rp;
    if (sys_call(dev, &rq, sizeof rq, &rp, sizeof rp) < 0 || rp.status < 0) {
        print("fscktest: FAIL cannot read '" DEV "'\n");
        return 1;
    }
    dev_sectors = rp.block_count;

    for (uint32_t k = 0; k < sizeof cases / sizeof cases[0]; k++)
        run_case(&cases[k]);
    programs();
    upgrade();

    if (fails)
        rat_printf("fscktest: FAIL %d check(s)\n", fails);
    else
        print("fscktest: PASS all checks\n");
    return fails ? 1 : 0;
}
