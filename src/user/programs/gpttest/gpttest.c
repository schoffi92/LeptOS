/*
 * gpttest - a boot self-test for GPT partition tables: lib/parttable and
 * diskpart reading one through real block devices.
 *
 * Partition 4 of the in-memory disk image ("part4", 4 MiB of zeros, served
 * by a diskpart of our own as fscktest does) plays a whole disk. We write a
 * GPT on it with lib/parttable, read it back, and have diskpart serve its
 * partitions (a diskpart on a diskpart): each must start and end where the
 * table says. Then the primary GPT is damaged -- the backup at the end must
 * take over -- and then the backup too, which must be refused.
 */

#include "rat.h"
#include "fs.h"
#include <rat/block.h>
#include "parttable/parttable.h"

#define DEV "part4"

static int failures;
static int64_t disk = -1;
static uint64_t disk_sectors;
static uint8_t rq_buf[sizeof(struct block_request) + BLOCK_MAX_PER_REQUEST * BLOCK_SIZE];
static uint8_t rp_buf[sizeof(struct block_reply) + BLOCK_MAX_PER_REQUEST * BLOCK_SIZE];

static void check(int ok, const char *what)
{
    rat_printf("gpttest: %s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok)
        failures++;
}

/* Start program `path` with args[0..size) (argc strings); wait for it if
   `wait`: its exit code, else its pid. */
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

static int64_t lookup(const char *name)
{
    int64_t d = -1;
    for (int i = 0; i < 300 && d < 0; i++) {
        d = sys_lookup(name);
        if (d < 0)
            sys_sleep(10);
    }
    return d;
}

/* One block request to `dev`: the reply's status, data in rp_buf. */
static int64_t block(int64_t dev, uint32_t op, uint64_t first, uint32_t count, const void *data,
                     uint64_t *size)
{
    struct block_request *rq = (struct block_request *)rq_buf;
    rq->op = op;
    rq->count = count;
    rq->first = first;
    uint64_t len = sizeof *rq;
    if (op == BLOCK_WRITE) {
        memcpy(rq_buf + sizeof *rq, data, (size_t)count * BLOCK_SIZE);
        len += (uint64_t)count * BLOCK_SIZE;
    }
    int64_t n = sys_call((uint64_t)dev, rq_buf, len, rp_buf, sizeof rp_buf);
    if (n < (int64_t)sizeof(struct block_reply))
        return n < 0 ? n : RAT_EIO;
    struct block_reply *rp = (struct block_reply *)rp_buf;
    if (size)
        *size = rp->block_count;
    return rp->status;
}

static int disk_read(void *ctx, uint64_t lba, uint32_t count, void *out)
{
    (void)ctx;
    if (block(disk, BLOCK_READ, lba, count, NULL, NULL) < 0)
        return -1;
    memcpy(out, rp_buf + sizeof(struct block_reply), (size_t)count * BLOCK_SIZE);
    return 0;
}

static int disk_write(void *ctx, uint64_t lba, uint32_t count, void *in)
{
    (void)ctx;
    return block(disk, BLOCK_WRITE, lba, count, in, NULL) < 0 ? -1 : 0;
}

/* A sector saying `text`, written at `lba` of the disk. */
static void mark(uint64_t lba, const char *text)
{
    static uint8_t s[BLOCK_SIZE];
    memset(s, 0, sizeof s);
    memcpy(s, text, strlen(text) + 1);
    disk_write(NULL, lba, 1, s);
}

/* Serve partition n of part4 as `name` with a diskpart: its pid, or < 0
   when diskpart ended at once (then *code is its exit code). */
static int64_t serve(int n, const char *name, int64_t *code)
{
    char args[48];
    int len = rat_snprintf(args, sizeof args, "diskpart%c" DEV "%c%d%c%s", 0, 0, n, 0, name);
    int64_t pid = run("/sbin/diskpart", args, (uint64_t)len + 1, 4, 0);
    if (pid < 0) {
        *code = pid;
        return pid;
    }
    /* Up when its name answers; or the kernel says it ended. */
    int watched = sys_watch((uint64_t)pid) >= 0;
    for (int i = 0; i < 300; i++) {
        if (sys_lookup(name) >= 0)
            return pid;
        struct rat_message m;
        int ended = !watched;
        while (!ended && sys_receive_poll(&m) >= 0) {
            uint64_t who;               /* (an earlier diskpart's notice may be here too) */
            memcpy(&who, m.data, sizeof who);
            if (m.sender == RAT_KERNEL_PID && m.type == RAT_MSG_EXITED && who == (uint64_t)pid)
                ended = 1;
        }
        if (ended) {
            *code = sys_wait((uint64_t)pid);
            return -1;
        }
        sys_sleep(10);
    }
    *code = RAT_ETIMEOUT;
    sys_kill((uint64_t)pid);
    sys_wait((uint64_t)pid);
    return -1;
}

static void stop(int64_t pid)
{
    sys_kill((uint64_t)pid);
    sys_wait((uint64_t)pid);
}

/* Partition n served as `name`: `sectors` long, sector 0 and the last one
   carrying the marks written there, and nothing past its end. */
static void check_served(int n, const char *name, uint64_t sectors, const char *first, const char *last)
{
    char what[96];
    int64_t code = 0;
    int64_t pid = serve(n, name, &code);
    rat_snprintf(what, sizeof what, "diskpart serves GPT partition %d as '%s'", n, name);
    check(pid > 0, what);
    if (pid <= 0)
        return;
    int64_t dev = sys_lookup(name);
    uint64_t size = 0;
    block(dev, BLOCK_INFO, 0, 0, NULL, &size);
    rat_snprintf(what, sizeof what, "  ... %lu sectors (%lu)", sectors, size);
    check(size == sectors, what);
    int ok = block(dev, BLOCK_READ, 0, 1, NULL, NULL) >= 0 &&
             strcmp((char *)rp_buf + sizeof(struct block_reply), first) == 0;
    rat_snprintf(what, sizeof what, "  ... its first sector is \"%s\"", first);
    check(ok, what);
    if (last) {
        ok = block(dev, BLOCK_READ, sectors - 1, 1, NULL, NULL) >= 0 &&
             strcmp((char *)rp_buf + sizeof(struct block_reply), last) == 0;
        rat_snprintf(what, sizeof what, "  ... its last sector is \"%s\"", last);
        check(ok, what);
    }
    check(block(dev, BLOCK_READ, sectors, 1, NULL, NULL) == RAT_EINVAL,
          "  ... a read past its end is refused");
    stop(pid);
}

static void test(void)
{
    disk = lookup(DEV);
    if (disk < 0) {
        check(0, "part4 is served");
        return;
    }
    check(block(disk, BLOCK_CLAIM, 0, 0, NULL, &disk_sectors) == 0, "part4 claimed: we are its only writer");

    /* Entries 1 (our root), 2 (Linux data) and 5 (BIOS boot); 3 and 4 empty. */
    struct pt_new parts[5];
    memset(parts, 0, sizeof parts);
    parts[0] = (struct pt_new){ .type = PT_GUID_LEPTOS_ROOT, .first = 2048, .count = 2048, .name = "LeptOS root" };
    parts[1] = (struct pt_new){ .type = PT_GUID_LINUX_FS, .first = 4096, .count = 1024, .name = "data" };
    parts[4] = (struct pt_new){ .type = PT_GUID_BIOS_BOOT, .first = 40, .count = 100, .name = "BIOS boot" };
    for (int i = 0; i < 5; i++)
        parts[i].unique.b[0] = (uint8_t)(i + 1);
    pt_guid disk_guid = {{ 0x4c, 0x45, 0x50, 0x54 }};
    static uint8_t mbr[BLOCK_SIZE];
    memset(mbr, 0, sizeof mbr);
    check(pt_gpt_write(disk_write, NULL, disk_sectors, &disk_guid, parts, 5, mbr) == 0,
          "a GPT written on part4 (entries 1, 2 and 5)");
    disk_write(NULL, 0, 1, mbr);
    mark(2048, "root: first");
    mark(4095, "root: last");
    mark(4096, "data: first");
    mark(5119, "data: last");
    mark(40, "bios: first");

    /* Overlapping partitions are refused. */
    struct pt_new bad[2] = { parts[0], parts[1] };
    bad[1].first = 3000;
    check(pt_gpt_write(disk_write, NULL, disk_sectors, &disk_guid, bad, 2, mbr) == -2,
          "overlapping partitions are refused");
    disk_write(NULL, 0, 1, mbr);

    static struct pt_table t;
    static struct pt_entry e;
    /* A FAT boot sector ends in 55 AA as an MBR does: it is no table. */
    static uint8_t vbr[512], keep[512];
    disk_read(NULL, 0, 1, keep);
    vbr[0] = 0xEB;
    vbr[1] = 0x3C;
    vbr[2] = 0x90;
    memcpy(vbr + 54, "FAT16   ", 8);
    vbr[510] = 0x55;
    vbr[511] = 0xAA;
    disk_write(NULL, 0, 1, vbr);
    check(pt_read(disk_read, NULL, disk_sectors, &t) == PT_NONE,
          "a FAT boot sector in sector 0: no table");
    disk_write(NULL, 0, 1, keep);
    check(pt_read(disk_read, NULL, disk_sectors, &t) == PT_GPT && t.entries == 128 && !t.from_backup,
          "read back: a GPT of 128 entries, from the primary");
    check(pt_get(disk_read, NULL, &t, 1, &e) == 1 && e.first == 2048 && e.count == 2048 &&
          pt_is_leptos_root(&e, PT_GPT) && strcmp(e.name, "LeptOS root") == 0,
          "entry 1: the LeptOS root, LBA 2048, 2048 sectors, named");
    check(pt_get(disk_read, NULL, &t, 2, &e) == 1 && pt_guid_eq(&e.type, &PT_GUID_LINUX_FS) &&
          !pt_is_leptos_root(&e, PT_GPT), "entry 2: Linux data, not a root");
    check(pt_get(disk_read, NULL, &t, 3, &e) == 0, "entry 3: empty");
    check(pt_get(disk_read, NULL, &t, 5, &e) == 1 && pt_guid_eq(&e.type, &PT_GUID_BIOS_BOOT),
          "entry 5: BIOS boot");
    check(pt_get(disk_read, NULL, &t, 129, &e) < 0, "entry 129: no such slot");

    check_served(1, "gptp1", 2048, "root: first", "root: last");
    check_served(5, "gptp5", 100, "bios: first", NULL);
    int64_t code = 0;
    check(serve(3, "gptp3", &code) < 0 && code == 5, "diskpart refuses the empty entry 3 (exit 5)");

    /* Damage the primary header: the backup at the end takes over. */
    static uint8_t zero[BLOCK_SIZE];
    disk_write(NULL, 1, 1, zero);
    check(pt_read(disk_read, NULL, disk_sectors, &t) == PT_GPT && t.from_backup,
          "primary header damaged: the backup is read");
    check_served(2, "gptp2", 1024, "data: first", "data: last");

    /* And the backup too: no table at all. */
    disk_write(NULL, disk_sectors - 1, 1, zero);
    check(pt_read(disk_read, NULL, disk_sectors, &t) == -2, "both headers damaged: refused");
    check(serve(1, "gptp1", &code) < 0 && code == 4, "diskpart refuses it too (exit 4)");

    disk_write(NULL, 0, 1, zero);       /* leave part4 without a table */
}

int main(void)
{
    static const char dp_args[] = "diskpart\0parts\0" "4\0" DEV;
    int64_t dp = run("/sbin/diskpart", dp_args, sizeof dp_args, 4, 0);
    if (dp < 0) {
        rat_printf("gpttest: FAIL cannot start diskpart (%ld)\n", (long)dp);
        return 1;
    }
    test();
    stop(dp);
    rat_printf("gpttest: %s (%d failures)\n", failures ? "FAILED" : "all passed", failures);
    return failures ? 1 : 0;
}
