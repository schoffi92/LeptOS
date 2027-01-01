/*
 * ext2fscktest - checks of the ext2 checker (lib/ext2/ext2fsck.c and
 * /sbin/fsck.ext2) on partition 4 of the in-memory disk image ("part4",
 * which it serves with a diskpart of its own, after fscktest is done).
 *
 * The volume: share/fsck/ext2.img of the tests pack, a 256 KiB ext2 the
 * build makes with mkext2 (and checks with tools/ext2fsck): a.txt, big.bin
 * (past the direct blocks), dir/b.txt, dir/sub/c.txt and a symbolic link.
 * The file stops after the last block in use; the rest is zeros.
 * For each kind of damage: copy it onto the partition, damage it with raw
 * block writes, then
 *   -p   must fix what an interrupted server leaves (exit 1), and leave
 *        anything else (exit 4) for
 *   -y   which must fix it (exit 1);
 *   -fn  must then find nothing (exit 0), and the files must read back as
 *        they were (a small reader here: no ext2 server involved).
 *
 * Then the program and the claim, with a real ext2fs on the partition:
 *   fsck.ext2 -y on the partition ext2fs serves is refused (exit 8);
 *   fsck.ext2 -fn on it, once ext2fs has marked it clean, finds nothing;
 *   ext2fs killed while the volume is in use: fsck.ext2 -p repairs what it
 *   left, -fn is clean, and ext2fs serves it again with the file it wrote.
 * Linux's e2fsck agrees with the repairs on the same kinds of damage (the
 * host harness, docs/fsck.md).
 */

#include "rat.h"
#include "fs.h"
#include "ext2/ext2.h"
#include "ext2/ext2fsck.h"
#include <rat/block.h>

#define DEV    "part4"
#define IMAGE  "/apps/tests/share/fsck/ext2.img"
#define LABEL  "fsckext2"
#define MNT    "/mnt/" LABEL

static uint64_t dev;
static uint64_t dev_bytes;
static int fails;
static uint8_t *image;
static uint64_t image_len;

/* ------------------------------------------------------------------------ */
/* The device                                                               */
/* ------------------------------------------------------------------------ */

static int dev_read(void *ctx, uint64_t offset, void *buf, uint32_t len)
{
    (void)ctx;
    static uint8_t rep[sizeof(struct block_reply) + BLOCK_MAX_PER_REQUEST * BLOCK_SIZE];
    uint32_t n = len / BLOCK_SIZE;
    struct block_request rq = { .op = BLOCK_READ, .count = n, .first = offset / BLOCK_SIZE };
    if (n < 1 || n > BLOCK_MAX_PER_REQUEST)
        return -1;
    int64_t got = sys_call(dev, &rq, sizeof rq, rep, sizeof rep);
    if (got < (int64_t)(sizeof(struct block_reply) + len) || ((struct block_reply *)rep)->status < 0)
        return -1;
    memcpy(buf, rep + sizeof(struct block_reply), len);
    return 0;
}

static int dev_write(void *ctx, uint64_t offset, const void *data, uint32_t len)
{
    (void)ctx;
    static uint8_t req[sizeof(struct block_request) + BLOCK_MAX_PER_REQUEST * BLOCK_SIZE];
    struct block_request *rq = (struct block_request *)req;
    struct block_reply rp;
    uint32_t n = len / BLOCK_SIZE;
    if (n < 1 || n > BLOCK_MAX_PER_REQUEST)
        return -1;
    rq->op = BLOCK_WRITE;
    rq->count = n;
    rq->first = offset / BLOCK_SIZE;
    memcpy(req + sizeof *rq, data, len);
    if (sys_call(dev, req, sizeof *rq + len, &rp, sizeof rp) < 0 || rp.status < 0)
        return -1;
    return 0;
}

static struct ext2fsck_dev edev = { NULL, 0, dev_read, dev_write };

/* The test volume onto the partition, as the build made it: the file, then
   the zeros the build cut off, up to the volume's size. */
static int restore(void)
{
    static const uint8_t zeros[4096];
    const struct ext2_super *s = (const struct ext2_super *)(image + EXT2_SUPER_OFFSET);
    uint64_t size = (uint64_t)s->s_blocks_count << (10 + s->s_log_block_size);
    if (size > dev_bytes)
        return -1;
    for (uint64_t at = 0; at < size; at += 4096)
        if (dev_write(NULL, at, at < image_len ? image + at : zeros, 4096) < 0)
            return -1;
    return 0;
}

/* ------------------------------------------------------------------------ */
/* A small reader (and the damage)                                          */
/* ------------------------------------------------------------------------ */

static struct ext2_super sb;
static uint32_t bs;
static uint8_t blk[EXT2_MAX_BLOCK_SIZE], ind[EXT2_MAX_BLOCK_SIZE];

static int rd(uint32_t b, void *buf)  { return dev_read(NULL, (uint64_t)b * bs, buf, bs); }
static int wr(uint32_t b, const void *buf) { return dev_write(NULL, (uint64_t)b * bs, buf, bs); }

static int load_super(void)
{
    static uint8_t buf[EXT2_SUPER_SIZE];
    if (dev_read(NULL, EXT2_SUPER_OFFSET, buf, EXT2_SUPER_SIZE) < 0)
        return -1;
    memcpy(&sb, buf, sizeof sb);
    bs = 1024u << sb.s_log_block_size;
    return sb.s_magic == EXT2_MAGIC ? 0 : -1;
}

static void save_super(void)
{
    dev_write(NULL, EXT2_SUPER_OFFSET, &sb, EXT2_SUPER_SIZE);
}

static struct ext2_group_desc *group0(void)
{
    rd(sb.s_first_data_block + 1, blk);
    return (struct ext2_group_desc *)blk;
}

/* Inode n's table block (read into blk) and its offset in it. */
static uint32_t inode_at(uint32_t ino, uint32_t *off)
{
    uint32_t isz = sb.s_rev_level ? sb.s_inode_size : 128;
    uint32_t g = (ino - 1) / sb.s_inodes_per_group, i = (ino - 1) % sb.s_inodes_per_group;
    rd(sb.s_first_data_block + 1 + g / (bs / 32), blk);
    uint32_t table = ((struct ext2_group_desc *)blk)[g % (bs / 32)].bg_inode_table;
    uint64_t byte = (uint64_t)i * isz;
    *off = (uint32_t)(byte % bs);
    uint32_t b = table + (uint32_t)(byte / bs);
    rd(b, blk);
    return b;
}

static void get_inode(uint32_t ino, struct ext2_inode *in)
{
    uint32_t off;
    inode_at(ino, &off);
    memcpy(in, blk + off, sizeof *in);
}

static void put_inode(uint32_t ino, const struct ext2_inode *in)
{
    uint32_t off, b = inode_at(ino, &off);
    memcpy(blk + off, in, sizeof *in);
    wr(b, blk);
}

/* Block n of a file (direct, single or double indirect); 0: none. */
static uint32_t bmap(const struct ext2_inode *in, uint32_t n)
{
    uint32_t ppb = bs / 4;
    if (n < 12)
        return in->i_block[n];
    n -= 12;
    if (n < ppb) {
        if (!in->i_block[12] || rd(in->i_block[12], ind) < 0)
            return 0;
        return ((uint32_t *)ind)[n];
    }
    n -= ppb;
    if (n >= ppb * ppb || !in->i_block[13] || rd(in->i_block[13], ind) < 0)
        return 0;
    uint32_t b = ((uint32_t *)ind)[n / ppb];
    if (!b || rd(b, ind) < 0)
        return 0;
    return ((uint32_t *)ind)[n % ppb];
}

/* The entry `name` in directory dir: its block (in blk) and offset; 0 if none. */
static uint32_t entry_at(uint32_t dir, const char *name, uint32_t *off)
{
    struct ext2_inode in;
    get_inode(dir, &in);
    uint32_t len = (uint32_t)strlen(name);
    for (uint32_t k = 0; k < in.i_size / bs; k++) {
        uint32_t b = bmap(&in, k);
        if (!b || rd(b, blk) < 0)
            continue;
        for (uint32_t at = 0; at + 8 <= bs;) {
            struct ext2_dirent *e = (struct ext2_dirent *)(blk + at);
            if (e->rec_len < 8)
                break;
            if (e->inode && e->name_len == len && !memcmp(e->name, name, len)) {
                *off = at;
                return b;
            }
            at += e->rec_len;
        }
    }
    return 0;
}

static uint32_t lookup(const char *path)
{
    uint32_t at = EXT2_ROOT_INO;
    char part[EXT2_NAME_LEN + 1];
    while (*path) {
        uint32_t n = 0;
        while (*path && *path != '/' && n < EXT2_NAME_LEN)
            part[n++] = *path++;
        part[n] = '\0';
        if (*path == '/')
            path++;
        uint32_t off, b = entry_at(at, part, &off);
        if (!b)
            return 0;
        at = ((struct ext2_dirent *)(blk + off))->inode;
    }
    return at;
}

/* A file's size and a sum of its bytes, read block by block. */
static uint64_t sum_of(uint32_t ino, uint64_t *size)
{
    static uint8_t data[EXT2_MAX_BLOCK_SIZE];
    struct ext2_inode in;
    get_inode(ino, &in);
    *size = in.i_size;
    uint64_t sum = 0;
    for (uint32_t k = 0; (uint64_t)k * bs < in.i_size; k++) {
        uint32_t b = bmap(&in, k);
        uint32_t n = in.i_size - (uint64_t)k * bs < bs ? (uint32_t)(in.i_size - (uint64_t)k * bs) : bs;
        if (b)
            rd(b, data);
        else
            memset(data, 0, bs);
        for (uint32_t i = 0; i < n; i++)
            sum = sum * 31 + data[i] + 1;
    }
    return sum;
}

static const char *const paths[] = { "a.txt", "big.bin", "dir/b.txt", "dir/sub/c.txt" };
#define NFILES 4
static uint64_t want_sum[NFILES], want_size[NFILES];

/* Damage: each as a crash, a bad disk or a bad driver could leave it. */
static void set_unclean(void)
{
    load_super();
    sb.s_state = 0;
    save_super();
}

static void inode_edit(const char *path, void (*fn)(struct ext2_inode *))
{
    struct ext2_inode in;
    uint32_t ino = lookup(path);
    get_inode(ino, &in);
    fn(&in);
    put_inode(ino, &in);
}

static uint32_t orphaned;

static void d_leak(void)
{
    struct ext2_group_desc *g = group0();
    uint32_t bitmap = g->bg_block_bitmap;
    rd(bitmap, blk);
    uint32_t i = sb.s_blocks_count - sb.s_first_data_block - 10;   /* free: near the end */
    blk[i / 8] |= (uint8_t)(1u << (i % 8));
    wr(bitmap, blk);
}
static void d_count(void)
{
    load_super();
    sb.s_free_blocks_count -= 5;
    save_super();
}
static void d_group(void)
{
    struct ext2_group_desc *g = group0();
    g->bg_free_blocks_count = 3;
    wr(sb.s_first_data_block + 1, blk);
}
static void unlinked(struct ext2_inode *in) { in->i_links_count = 0; in->i_dtime = 1; }
static void d_dangling(void) { inode_edit("a.txt", unlinked); }
static void d_orphan(void)
{
    uint32_t off, b = entry_at(lookup("dir"), "b.txt", &off);
    struct ext2_dirent *e = (struct ext2_dirent *)(blk + off);
    orphaned = e->inode;
    e->inode = 0;
    wr(b, blk);
}
static void three(struct ext2_inode *in) { in->i_links_count = 3; }
static void d_links(void) { inode_edit("a.txt", three); }
static void d_ftype(void)
{
    uint32_t off, b = entry_at(EXT2_ROOT_INO, "a.txt", &off);
    ((struct ext2_dirent *)(blk + off))->file_type = EXT2_FT_DIR;
    wr(b, blk);
}
static uint32_t a_block;
static void take_a(struct ext2_inode *in) { in->i_block[0] = a_block; }
static void d_dup(void)
{
    struct ext2_inode big;
    get_inode(lookup("big.bin"), &big);
    a_block = big.i_block[3];
    inode_edit("dir/sub/c.txt", take_a);
}
static void far_away(struct ext2_inode *in) { in->i_block[1] = 0x7FFFFF00; }
/* c.txt's data taken for big.bin's indirect block: bad as pointers, but
   its bytes must stay c.txt's. */
static void take_ind(struct ext2_inode *in) { in->i_block[EXT2_IND_BLOCK] = a_block; }
static void d_shared(void)
{
    struct ext2_inode c;
    get_inode(lookup("dir/sub/c.txt"), &c);
    a_block = c.i_block[0];
    inode_edit("big.bin", take_ind);
}
static void d_badptr(void) { inode_edit("big.bin", far_away); }
static void d_dotdot(void)
{
    uint32_t off, b = entry_at(lookup("dir/sub"), "..", &off);
    ((struct ext2_dirent *)(blk + off))->inode = EXT2_ROOT_INO;
    wr(b, blk);
}
static void d_reclen(void)
{
    uint32_t off, b = entry_at(EXT2_ROOT_INO, "link", &off);
    ((struct ext2_dirent *)(blk + off))->rec_len = 7;
    wr(b, blk);
}

struct tcase {
    const char *name;
    void (*damage)(void);
    enum ext2fsck_kind kind;
    int crash;                  /* what -p fixes (else -p leaves it, -y fixes) */
    uint32_t skip;              /* files (bits) whose data is not kept */
};

static const struct tcase cases[] = {
    { "leaked block", d_leak, EXT2FSCK_BITMAP, 1, 0 },
    { "wrong free count", d_count, EXT2FSCK_COUNTS, 1, 0 },
    { "wrong group count", d_group, EXT2FSCK_GROUPS, 1, 0 },
    { "entry naming a free inode", d_dangling, EXT2FSCK_DANGLING, 1, 1 },
    { "orphan", d_orphan, EXT2FSCK_ORPHAN, 1, 0 },
    { "wrong link count", d_links, EXT2FSCK_LINKS, 1, 0 },
    { "wrong file type", d_ftype, EXT2FSCK_FILETYPE, 1, 0 },
    { "block claimed twice", d_dup, EXT2FSCK_DUP, 0, 8 },
    { "a file's data taken for an indirect block", d_shared, EXT2FSCK_DUP, 0, 2 },
    { "pointer outside the volume", d_badptr, EXT2FSCK_BADPTR, 0, 2 },
    { "wrong ..", d_dotdot, EXT2FSCK_DOTS, 0, 0 },
    { "broken rec_len", d_reclen, EXT2FSCK_DIRENT, 0, 0 },
};

/* ------------------------------------------------------------------------ */
/* Running the checker                                                      */
/* ------------------------------------------------------------------------ */

static void say(void *ctx, const char *line)
{
    rat_printf("ext2fscktest:   %s %s\n", (const char *)ctx, line);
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

static int check(enum ext2fsck_mode mode, int force, const char *tag, struct ext2fsck_stats *st)
{
    struct ext2fsck_opts o = { .mode = mode, .force = force, .say = say, .say_ctx = (void *)tag,
                               .alloc = alloc, .release = release };
    return ext2fsck(&edev, &o, st);
}

static void fail(const char *what, const char *why)
{
    rat_printf("ext2fscktest: FAIL %s: %s\n", what, why);
    fails++;
}

static void run_case(const struct tcase *c)
{
    struct ext2fsck_stats st;
    if (restore() < 0 || load_super() < 0)
        return fail(c->name, "cannot put the test volume on " DEV);
    set_unclean();                              /* as a stopped server leaves it */
    c->damage();

    int p = check(EXT2FSCK_PREEN, 0, "[-p]", &st);
    if (p != (c->crash ? 1 : 4) || !st.count[c->kind]) {
        rat_printf("ext2fscktest: FAIL %s: -p exit %d, %u found of the kind\n", c->name, p,
                   st.count[c->kind]);
        fails++;
        return;
    }
    if (!c->crash) {
        int y = check(EXT2FSCK_YES, 0, "[-y]", &st);
        if (y != 1 || !st.count[c->kind]) {
            rat_printf("ext2fscktest: FAIL %s: -y exit %d\n", c->name, y);
            fails++;
            return;
        }
    }
    int n = check(EXT2FSCK_CHECK, 1, "[-fn]", &st);
    if (n != 0) {
        rat_printf("ext2fscktest: FAIL %s: after the repair, -fn exit %d\n", c->name, n);
        fails++;
        return;
    }
    load_super();
    for (uint32_t k = 0; k < NFILES; k++) {
        if (c->skip & (1u << k))
            continue;
        uint32_t ino;
        if (c->damage == d_orphan && k == 2) {
            char at[40];
            rat_snprintf(at, sizeof at, "lost+found/#%u", orphaned);
            ino = lookup(at);
        } else {
            ino = lookup(paths[k]);
        }
        uint64_t size, sum = ino ? sum_of(ino, &size) : 0;
        if (!ino || size != want_size[k] || sum != want_sum[k]) {
            rat_printf("ext2fscktest: FAIL %s: %s does not read back\n", c->name, paths[k]);
            fails++;
            return;
        }
    }
    rat_printf("ext2fscktest: PASS %s: -p exit %d%s, then -fn clean, files intact\n", c->name, p,
               c->crash ? "" : ", -y exit 1");
}

/* ------------------------------------------------------------------------ */
/* The programs: fsck.ext2 and ext2fs                                       */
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

/* Run /sbin/fsck.ext2 <flags> part4 and wait: its exit code. */
static int64_t fsck(const char *flags)
{
    const char *argv[3] = { "fsck.ext2", flags, DEV };
    char args[64];
    uint64_t n = 0;
    for (int k = 0; k < 3; k++) {
        uint64_t len = strlen(argv[k]) + 1;
        memcpy(args + n, argv[k], len);
        n += len;
    }
    return run("/sbin/fsck.ext2", args, n, 3, 1);
}

static int64_t fs_pid;

static int start_fs(void)
{
    static const char args[] = "ext2fs\0" DEV "\0e2fsck4";
    fs_pid = run("/sbin/ext2fs", args, sizeof args, 3, 0);
    if (fs_pid < 0)
        return -1;
    for (int i = 0; i < 300; i++) {             /* up when it answers at /mnt/<label> */
        struct fs_stat st;
        if (fs_stat(MNT "/a.txt", &st) == 0)
            return 0;
        sys_sleep(10);
    }
    return -1;
}

/* Stop ext2fs as a crash would: no warning. Its claim ends with it. */
static void kill_fs(void)
{
    fs_umount(MNT);
    sys_kill((uint64_t)fs_pid);
    sys_wait((uint64_t)fs_pid);
    sys_sleep(100);                             /* diskpart hears of it too */
}

static void programs(void)
{
    if (restore() < 0)
        return fail("programs", "cannot put the test volume on " DEV);
    if (start_fs() < 0)
        return fail("programs", "ext2fs does not serve " DEV);

    int64_t r = fsck("-y");
    if (r != 8)
        rat_printf("ext2fscktest: FAIL fsck.ext2 -y on a served device: exit %ld, not 8\n", (long)r), fails++;
    else
        print("ext2fscktest: PASS fsck.ext2 -y is refused while ext2fs serves the device (exit 8)\n");

    /* Write through ext2fs, wait for it to mark the volume clean, check. */
    struct fs_stat st;
    int64_t h = fs_open(MNT "/new.txt", FS_CREATE | FS_WRITE_ACCESS, 0644, &st);
    if (h < 0 || fs_write((uint32_t)h, 0, "written by ext2fs\n", 18) != 18) {
        fail("programs", "cannot write through ext2fs");
        kill_fs();
        return;
    }
    fs_close((uint32_t)h);
    sys_sleep(2600);
    r = fsck("-fn");
    if (r != 0)
        rat_printf("ext2fscktest: FAIL fsck.ext2 -fn on ext2fs's idle volume: exit %ld\n", (long)r), fails++;
    else
        print("ext2fscktest: PASS fsck.ext2 -fn: clean once ext2fs is idle\n");

    /* A change, and ext2fs stopped before it is idle: as after a crash. */
    h = fs_open(MNT "/crash.txt", FS_CREATE | FS_WRITE_ACCESS, 0644, &st);
    if (h >= 0) {
        fs_write((uint32_t)h, 0, "before the crash\n", 17);
        fs_close((uint32_t)h);
    }
    kill_fs();
    if (load_super() < 0 || (sb.s_state & EXT2_VALID_FS)) {
        fail("crash", "the volume does not say \"not clean\"");
        return;
    }
    r = fsck("-p");
    int64_t n = fsck("-fn");
    if ((r != 0 && r != 1) || n != 0)
        rat_printf("ext2fscktest: FAIL after a crash: -p exit %ld, -fn exit %ld\n", (long)r, (long)n), fails++;
    else
        rat_printf("ext2fscktest: PASS after a crash: fsck.ext2 -p exit %ld, then -fn clean\n", (long)r);
    r = fsck("-p");
    if (r != 0)
        rat_printf("ext2fscktest: FAIL -p on a clean volume: exit %ld\n", (long)r), fails++;

    if (start_fs() < 0 || fs_stat(MNT "/crash.txt", &st) < 0 || st.size != 17)
        fail("crash", "ext2fs does not serve the file written before the crash");
    else
        print("ext2fscktest: PASS ext2fs serves the checked volume, with the file from before the crash\n");
    kill_fs();
}

/* ------------------------------------------------------------------------ */

static int test(void);

int main(void)
{
    /* Partition 4 is ours alone: serve it for the length of the test. */
    static const char dp_args[] = "diskpart\0parts\0" "4\0" DEV;
    int64_t dp = run("/sbin/diskpart", dp_args, sizeof dp_args, 4, 0);
    if (dp < 0) {
        rat_printf("ext2fscktest: FAIL cannot start diskpart (%ld)\n", (long)dp);
        return 1;
    }
    int rc = test();
    sys_kill((uint64_t)dp);
    sys_wait((uint64_t)dp);
    return rc;
}

static int load_image(void)
{
    struct fs_stat st;
    int64_t h = fs_open(IMAGE, FS_READ_ACCESS, 0, &st);
    if (h < 0 || st.size == 0 || st.size % 4096 || st.size > dev_bytes)
        return -1;
    int64_t mem = sys_mmap(0, st.size);
    if (mem < 0)
        return -1;
    image = (uint8_t *)mem;
    image_len = st.size;
    uint64_t got = 0;
    while (got < st.size) {
        int64_t n = fs_read((uint32_t)h, got, image + got, st.size - got);
        if (n <= 0)
            break;
        got += (uint64_t)n;
    }
    fs_close((uint32_t)h);
    return got == st.size ? 0 : -1;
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
        print("ext2fscktest: FAIL no block device '" DEV "'\n");
        return 1;
    }
    dev = (uint64_t)d;
    struct block_request rq = { .op = BLOCK_INFO };
    struct block_reply rp;
    if (sys_call(dev, &rq, sizeof rq, &rp, sizeof rp) < 0 || rp.status < 0) {
        print("ext2fscktest: FAIL cannot read '" DEV "'\n");
        return 1;
    }
    dev_bytes = rp.block_count * BLOCK_SIZE;
    edev.bytes = dev_bytes;
    if (load_image() < 0) {
        print("ext2fscktest: FAIL cannot read " IMAGE "\n");
        return 1;
    }

    /* The volume as made: clean, and the files' sums to compare with. */
    struct ext2fsck_stats st;
    if (restore() < 0 || load_super() < 0 || check(EXT2FSCK_CHECK, 1, "[new]", &st) != 0) {
        print("ext2fscktest: FAIL the test volume is not clean as made\n");
        return 1;
    }
    for (uint32_t k = 0; k < NFILES; k++) {
        uint32_t ino = lookup(paths[k]);
        if (!ino) {
            rat_printf("ext2fscktest: FAIL the test volume has no %s\n", paths[k]);
            return 1;
        }
        want_sum[k] = sum_of(ino, &want_size[k]);
    }

    for (uint32_t k = 0; k < sizeof cases / sizeof cases[0]; k++)
        run_case(&cases[k]);
    programs();

    if (fails)
        rat_printf("ext2fscktest: FAIL %d check(s)\n", fails);
    else
        print("ext2fscktest: PASS all checks\n");
    return fails ? 1 : 0;
}
