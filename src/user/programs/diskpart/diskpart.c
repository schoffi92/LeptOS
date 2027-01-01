/*
 * diskpart - serves one partition of a disk as a block device of its own.
 *
 *   diskpart <device> <n> <name>      e.g. diskpart parts 2 part2
 *
 * It reads the partition table of the whole-disk block device <device>
 * ("disk": the system disk; "parts": GRUB's in-memory image) -- an MBR
 * (partitions 1-4) or a GPT (1-128, lib/parttable) -- finds partition n
 * and registers <name>: a block device that starts at the partition's
 * first sector and ends at its last. Every request is passed
 * on to <device> with the partition's start added, after a range check,
 * so a filesystem on the partition can never reach outside it.
 *
 * One process per partition: a block request carries no device id, so one
 * process answers for one name.
 *
 * Claims (BLOCK_CLAIM, rat/block.h): the first process to claim the
 * partition is its only writer until it ends (the kernel tells us: we
 * watch it). The filesystem server on it claims it, and so does a checker
 * that repairs it, so neither can write under the other.
 *
 * When the disk's driver ends (a USB stick pulled out: usbstor ends its
 * block device), so does diskpart: the partition is gone too, and its
 * name is free for the next disk.
 *
 * Started by the kernel (no command line), it serves partition arg0 of
 * "disk" as "disk<arg0>", and ends quietly if there is no disk, no
 * partition table on it, or no such partition: a disk laid out the old
 * way (RatFS from sector 0) has none.
 */

#include "rat.h"
#include <rat/block.h>
#include "parttable/parttable.h"

static int64_t dev;                 /* the whole disk */
static uint64_t part_lba;           /* the partition's first sector on it */
static uint64_t part_sectors;
static int quiet;                   /* started by the kernel: no complaints */
static uint64_t owner;              /* the process that claimed the partition; 0: none */

static uint8_t request_buf[sizeof(struct block_request) + BLOCK_MAX_PER_REQUEST * BLOCK_SIZE];
static uint8_t reply_buf[sizeof(struct block_reply) + BLOCK_MAX_PER_REQUEST * BLOCK_SIZE];

/* The partition library reads the disk through this. */
static int read_disk(void *ctx, uint64_t lba, uint32_t count, void *out)
{
    (void)ctx;
    struct block_request rq = { .op = BLOCK_READ, .count = count, .first = lba };
    int64_t n = sys_call((uint64_t)dev, &rq, sizeof rq, reply_buf, sizeof reply_buf);
    if (n < (int64_t)(sizeof(struct block_reply) + (uint64_t)count * BLOCK_SIZE) ||
        ((struct block_reply *)reply_buf)->status < 0)
        return -1;
    memcpy(out, reply_buf + sizeof(struct block_reply), (size_t)count * BLOCK_SIZE);
    return 0;
}

static int complain(const char *what, int code)
{
    if (!quiet)
        rat_printf("diskpart: %s\n", what);
    return code;
}

static int range_ok(uint64_t first, uint32_t count)
{
    return count >= 1 && count <= BLOCK_MAX_PER_REQUEST &&
           first < part_sectors && count <= part_sectors - first;
}

/* One request from `client`: answered here (INFO, CLAIM, a bad range, a
   write by someone else than the owner) or passed to the disk. */
static uint64_t handle(uint64_t client, uint64_t len)
{
    struct block_request *rq = (struct block_request *)request_buf;
    struct block_reply *rp = (struct block_reply *)reply_buf;
    rp->status = 0;
    rp->block_count = part_sectors;
    if (len < sizeof(*rq)) {
        rp->status = RAT_EINVAL;
        return sizeof(*rp);
    }
    switch (rq->op) {
    case BLOCK_INFO:
        return sizeof(*rp);
    case BLOCK_CLAIM:
        if (owner && owner != client)
            rp->status = RAT_EBUSY;
        else if (sys_watch(client) < 0)
            rp->status = RAT_EINVAL;    /* we would not hear of its end */
        else
            owner = client;
        return sizeof(*rp);
    case BLOCK_RELEASE:
        if (owner && owner != client)
            rp->status = RAT_EPERM;
        else
            owner = 0;
        return sizeof(*rp);
    case BLOCK_READ:
    case BLOCK_WRITE: {
        if (!range_ok(rq->first, rq->count) ||
            (rq->op == BLOCK_WRITE && len < sizeof(*rq) + (uint64_t)rq->count * BLOCK_SIZE)) {
            rp->status = RAT_EINVAL;
            return sizeof(*rp);
        }
        if (rq->op == BLOCK_WRITE && owner && owner != client) {
            rp->status = RAT_EBUSY;
            return sizeof(*rp);
        }
        rq->first += part_lba;                      /* the offset translation */
        int64_t n = sys_call((uint64_t)dev, request_buf, len, reply_buf, sizeof reply_buf);
        if (n < (int64_t)sizeof(*rp)) {
            rp->status = n < 0 ? n : RAT_EIO;
            rp->block_count = part_sectors;
            return sizeof(*rp);
        }
        rp->block_count = part_sectors;             /* our size, not the disk's */
        return (uint64_t)n;
    }
    default:
        rp->status = RAT_EINVAL;
        return sizeof(*rp);
    }
}

int main(uint64_t arg0, uint64_t arg1)
{
    char **argv = (char **)arg1;
    const char *device;
    char name[16];
    uint64_t n;
    int tries;
    if (argv) {
        if (arg0 != 4) {
            print("usage: diskpart <device> <n> <name>\n");
            return 1;
        }
        device = argv[1];
        n = 0;
        for (const char *c = argv[2]; *c && n <= PT_GPT_ENTRIES; c++)
            n = *c >= '0' && *c <= '9' ? n * 10 + (uint64_t)(*c - '0') : PT_GPT_ENTRIES + 1;
        if (strlen(argv[3]) >= sizeof name) {
            print("diskpart: a name has 15 characters at most\n");
            return 1;
        }
        memcpy(name, argv[3], strlen(argv[3]) + 1);
        tries = 300;
    } else {
        quiet = 1;
        device = "disk";
        n = arg0;
        rat_snprintf(name, sizeof name, "disk%lu", n);
        tries = 1;                      /* ahcid registers before the kernel starts us */
    }
    if (n < 1 || n > PT_GPT_ENTRIES)
        return complain("n is 1 to 128 (1 to 4 on an MBR disk)", 1);

    dev = -1;
    for (int i = 0; i < tries && dev < 0; i++) {
        dev = sys_lookup(device);
        if (dev < 0 && i + 1 < tries)
            sys_sleep(10);
    }
    if (dev < 0)
        return complain("no such block device", 2);

    struct block_request rq = { .op = BLOCK_INFO };
    struct block_reply info;
    if (sys_call((uint64_t)dev, &rq, sizeof rq, &info, sizeof info) < (int64_t)sizeof info ||
        info.status < 0)
        return complain("cannot ask the disk its size", 3);

    static struct pt_table table;
    static struct pt_entry entry;
    int kind = pt_read(read_disk, NULL, info.block_count, &table);
    if (kind == -1)
        return complain("cannot read the partition table", 3);
    if (kind == -2)
        return complain("the GPT is damaged, and so is its backup", 4);
    if (kind == PT_NONE)
        return complain("the disk has no partition table", 4);
    if (table.from_backup)
        complain("the GPT is damaged; using its backup at the disk's end", 0);
    int used = pt_get(read_disk, NULL, &table, (int)n, &entry);
    if (used < 0 && (int)n > table.entries)
        return complain("no such partition", 5);
    if (used < 0)
        return complain("cannot read the partition table", 3);
    if (!used)
        return complain("no such partition (or it lies outside the disk)", 5);
    part_lba = entry.first;
    part_sectors = entry.count;

    sys_watch((uint64_t)dev);           /* we end with the disk */
    if (sys_register(name) < 0) {
        rat_printf("diskpart: cannot register the name '%s'\n", name);
        return 7;
    }
    char type[40];
    if (kind == PT_GPT)
        pt_guid_text(&entry.type, type);
    else
        rat_snprintf(type, sizeof type, "%02x", entry.mbr_type);
    rat_printf("diskpart: %s partition %lu of '%s' (type %s, %lu sectors at LBA %lu) "
               "served as '%s'\n", kind == PT_GPT ? "GPT" : "MBR", n, device, type,
               part_sectors, part_lba, name);

    for (;;) {
        uint64_t len;
        uint32_t uid, gid;
        int64_t client = sys_accept_cred(request_buf, sizeof(request_buf), &len, 1, &uid, &gid);
        if (client == RAT_EMSG) {
            /* The owner ended: the partition is free to claim. Only the
               kernel's word counts. */
            struct rat_message msg;
            uint64_t pid;
            if (sys_receive(&msg) >= 0 && msg.sender == RAT_KERNEL_PID &&
                msg.type == RAT_MSG_EXITED) {
                memcpy(&pid, msg.data, sizeof pid);
                if (pid == owner)
                    owner = 0;
                if (pid == (uint64_t)dev) {
                    rat_printf("diskpart: '%s' is gone, and so is '%s'\n", device, name);
                    return 0;
                }
            }
            continue;
        }
        if (client < 0)
            continue;
        if (block_refused(uid, request_buf, len)) {
            struct block_reply no = { .status = RAT_EPERM };
            sys_reply((uint64_t)client, &no, sizeof no);
            continue;
        }
        uint64_t out = handle((uint64_t)client, len);
        sys_reply((uint64_t)client, reply_buf, out);
    }
}
