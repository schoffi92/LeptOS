/*
 * disks - the disks, their partitions, and what is mounted where (disks.h).
 *
 * Everything goes through the block devices themselves: the whole disk for
 * its partition table (lib/parttable) and for what is on each partition,
 * diskpart's names for the partitions that are served, the mount table
 * and each server's FS_STATFS for what is mounted where. Changes run the
 * programs that own each job: diskpart serves a partition, mkfs.ext2,
 * mkfs.ratfs and mkfs.fat format, fsck.* check, ext2fs, fs and fatfs serve
 * and mount.
 */

#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <spawn.h>
#include <sys/random.h>
#include <sys/wait.h>
#include <unistd.h>

#include "rat.h"
#include "fs.h"
#include "disks.h"
#include "blkprobe.h"
#include "parttable/parttable.h"
#include <rat/block.h>
#include <rat/fs.h>
#include <rat/mount.h>
#include <rat/ratfs.h>

extern char **environ;

static char why[200];

const char *disks_why(void)
{
    return why;
}

static int fail(const char *fmt, const char *a, const char *b)
{
    snprintf(why, sizeof why, fmt, a ? a : "", b ? b : "");
    return -1;
}

/* ------------------------------------------------------------------------ */
/* Block devices                                                            */
/* ------------------------------------------------------------------------ */

static uint8_t rq_buf[sizeof(struct block_request) + BLOCK_MAX_PER_REQUEST * BLOCK_SIZE];
static uint8_t rp_buf[sizeof(struct block_reply) + BLOCK_MAX_PER_REQUEST * BLOCK_SIZE];

/* One request: the reply's status (data, for a read, in rp_buf). */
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
    if (n < 0)
        return n;
    if (n < (int64_t)sizeof(struct block_reply))
        return RAT_EIO;
    struct block_reply *rp = (struct block_reply *)rp_buf;
    if (size)
        *size = rp->block_count;
    if (rp->status >= 0 && op == BLOCK_READ && n < (int64_t)(sizeof *rp + (uint64_t)count * BLOCK_SIZE))
        return RAT_EIO;
    return rp->status;
}

static int read_fn(void *ctx, uint64_t lba, uint32_t count, void *out)
{
    if (block(*(int64_t *)ctx, BLOCK_READ, lba, count, NULL, NULL) < 0)
        return -1;
    memcpy(out, rp_buf + sizeof(struct block_reply), (size_t)count * BLOCK_SIZE);
    return 0;
}

static int write_fn(void *ctx, uint64_t lba, uint32_t count, void *buf)
{
    return block(*(int64_t *)ctx, BLOCK_WRITE, lba, count, buf, NULL) < 0 ? -1 : 0;
}

/* Is the device claimed by someone (a filesystem server, a checker, the
   installer)? We claim it ourselves to see, and give it back at once. */
static int claimed(int64_t dev)
{
    int64_t r = block(dev, BLOCK_CLAIM, 0, 0, NULL, NULL);
    if (r == RAT_EBUSY)
        return 1;
    if (r == 0)
        block(dev, BLOCK_RELEASE, 0, 0, NULL, NULL);
    return 0;
}

/* The name a partition of `disk` is served as (disks.h). */
static void part_name(const char *disk, int n, char *out, size_t cap)
{
    if (!strcmp(disk, "disk"))
        snprintf(out, cap, "disk%d", n);
    else if (!strcmp(disk, "parts"))
        snprintf(out, cap, "part%d", n);
    else
        snprintf(out, cap, "%sp%d", disk, n);
}

/* A CD or DVD drive (satacd: cd0-cd3, usbstor: cd4-cd7): a disc has no
   table here, and is not changed (burning is mkiso's and the writer's). */
static int is_disc(const char *name)
{
    return name[0] == 'c' && name[1] == 'd' && name[2] >= '0' && name[2] <= '9';
}

/* A volume at `first` of `dev`, for lib/blkprobe.h. */
struct part_at {
    int64_t dev;
    uint64_t first;
};

static int part_fn(void *ctx, uint64_t lba, uint32_t count, void *out)
{
    struct part_at *p = ctx;
    return read_fn(&p->dev, p->first + lba, count, out);
}

/* A label from the disk: what is no plain character becomes '_'. */
static void take_label(char *label, size_t label_n, const uint8_t *l, size_t n, int spaces)
{
    size_t k = 0;
    for (; k < n && k + 1 < label_n && l[k]; k++)
        label[k] = (char)(l[k] < 32 || l[k] == 127 ? '_' : l[k]);
    while (spaces && k > 0 && label[k - 1] == ' ')
        k--;
    label[k] = '\0';
}

/* What is on a partition that starts at `first` of `dev`: fs and label. fs
   is blkprobe's word; "unknown" if there is something it does not know; ""
   if the volume is empty (its start is all zeros). */
static void probe_fs(int64_t dev, uint64_t first, uint64_t count, char *fs, size_t fs_n,
                     char *label, size_t label_n)
{
    static uint8_t s[4 * BLOCK_SIZE];
    struct part_at at = { dev, first };
    fs[0] = label[0] = '\0';
    if (count < 8 || part_fn(&at, 0, 4, s) < 0)
        return;
    const char *known = blk_known(part_fn, &at, count);
    if (!known) {
        /* A whole disk is looked at further: a table goes on an empty one. */
        if (blk_zero(part_fn, &at, first ? 8 : count, first ? 8 : BLK_START) == 0)
            snprintf(fs, fs_n, "unknown");
        return;
    }
    snprintf(fs, fs_n, "%s", known);
    if (!strcmp(known, "ext2")) {
        take_label(label, label_n, s + 1024 + 120, 16, 0);
    } else if (!strcmp(known, "fat")) {         /* (exFAT's is in its root: fatfs reads it) */
        const uint8_t *l = s + (memcmp(s + 82, "FAT", 3) ? 43 : 71);
        if (memcmp(l, "NO NAME    ", 11))
            take_label(label, label_n, l, 11, 1);
    } else if (!strcmp(known, "iso9660") && part_fn(&at, 64, 4, s) == 0) {
        take_label(label, label_n, s + 40, 32, 1);
    }
}

int disks_can_mount(const char *fs)
{
    static const char *const ours[] = { "ratfs", "ext2", "fat", "exfat", "iso9660" };
    for (size_t i = 0; i < sizeof ours / sizeof ours[0]; i++)
        if (!strcmp(fs, ours[i]))
            return 1;
    return 0;
}

/* An MBR's extended partition: a box for more partitions, which LeptOS
   does not read. Never formatted or deleted from here. */
static int is_extended(const struct pt_entry *e, int kind)
{
    return kind == PT_MBR && (e->mbr_type == 0x05 || e->mbr_type == 0x0F || e->mbr_type == 0x85);
}

static const char *type_word(const struct pt_entry *e, int kind, int n)
{
    if (n == 1 && pt_is_leptos_root(e, kind))
        return "root";
    if (kind == PT_GPT) {
        if (pt_guid_eq(&e->type, &PT_GUID_LEPTOS_ROOT))
            return "root";
        if (pt_guid_eq(&e->type, &PT_GUID_ESP))
            return "esp";
        if (pt_guid_eq(&e->type, &PT_GUID_BIOS_BOOT))
            return "bios";
        if (pt_guid_eq(&e->type, &PT_GUID_LINUX_FS) || pt_guid_eq(&e->type, &PT_GUID_MS_BASIC))
            return "data";
        return "other";
    }
    if (e->mbr_type == 0xEF)
        return "esp";
    switch (e->mbr_type) {
    case 0x83:                                  /* Linux */
    case 0x01: case 0x04: case 0x06: case 0x0B: case 0x0C: case 0x0E:  /* FAT */
    case 0x07:                                  /* exFAT, NTFS */
        return "data";
    }
    return e->mbr_type == 0x7F ? "root" : "other";
}

/* ------------------------------------------------------------------------ */
/* Reading                                                                  */
/* ------------------------------------------------------------------------ */

/* The volumes mounted from block devices. */
static void read_mounts(struct disks_list *l)
{
    static struct mount_entry t[MOUNT_MAX];
    int64_t n = fs_mount_list(t, MOUNT_MAX);
    l->nvols = 0;
    for (int64_t i = 0; i < n && i < MOUNT_MAX && l->nvols < DISKS_VOLS_MAX; i++) {
        struct fs_statfs st;
        if (fs_statfs(t[i].at, &st) < 0 || !st.kind[0] || !st.device[0])
            continue;
        struct disks_part *v = &l->vols[l->nvols++];
        memset(v, 0, sizeof *v);
        snprintf(v->device, sizeof v->device, "%s", st.device);
        snprintf(v->fs, sizeof v->fs, "%s", st.kind);
        snprintf(v->at, sizeof v->at, "%.63s", t[i].at);
        snprintf(v->server, sizeof v->server, "%.15s", t[i].server);
        v->bytes = st.blocks * st.block_size;
        v->free_bytes = st.free * st.block_size;
        v->served = v->in_use = 1;
        v->system = !strcmp(t[i].at, "/");
    }
}

static const struct disks_part *mounted(const struct disks_list *l, const char *device)
{
    for (int i = 0; i < l->nvols; i++)
        if (!strcmp(l->vols[i].device, device))
            return &l->vols[i];
    return NULL;
}

/* Align new partitions to 1 MiB on a disk of 128 MiB and more, else 4 KiB. */
static uint64_t alignment(uint64_t sectors)
{
    return sectors >= 262144 ? 2048 : 8;
}

/* The biggest free space between [lo, hi] and the partitions. */
static void find_free(struct disks_disk *d, uint64_t lo, uint64_t hi)
{
    uint64_t a = alignment(d->sectors);
    d->free_first = d->free_count = 0;
    uint64_t at = lo;
    for (;;) {
        /* the partition that starts first at or after `at` */
        const struct disks_part *next = NULL;
        for (int i = 0; i < d->nparts; i++) {
            const struct disks_part *p = &d->parts[i];
            if (p->first + p->count > at && (!next || p->first < next->first))
                next = p;
        }
        uint64_t end = next ? (next->first > hi + 1 ? hi + 1 : next->first) : hi + 1;
        uint64_t start = (at + a - 1) / a * a;
        if (end > start) {
            uint64_t count = (end - start) / 8 * 8;
            if (count > d->free_count) {
                d->free_first = start;
                d->free_count = count;
            }
        }
        if (!next || next->first > hi)
            break;
        uint64_t after = next->first + next->count;
        if (after <= at)
            break;
        at = after;
    }
}

static int read_disk(const char *name, int64_t dev, const struct disks_list *l, struct disks_disk *d)
{
    memset(d, 0, sizeof *d);
    snprintf(d->name, sizeof d->name, "%s", name);
    d->system = !strcmp(name, "disk");
    if (block(dev, BLOCK_INFO, 0, 0, NULL, &d->sectors) < 0)
        return fail("'%s' does not answer as a block device", name, NULL);
    if (is_disc(name) && !d->sectors) {
        d->readable = 1;                /* a drive with no disc in */
        return 0;
    }
    static uint8_t s0[BLOCK_SIZE];
    if (read_fn(&dev, 0, 1, s0) < 0)
        return 0;                       /* not root: its size only */
    d->readable = 1;

    static struct pt_table t;
    /* A disc's sector 0 may hold a table (an ISO made to boot from a
       stick too), but the disc is one volume. */
    int kind = is_disc(name) ? PT_NONE : pt_read(read_fn, &dev, d->sectors, &t);
    if (kind < 0)
        return fail("cannot read the partition table of '%s'", name, NULL);
    d->table = kind;
    uint64_t lo, hi;
    if (kind == PT_GPT) {
        lo = t.first_usable;
        hi = t.last_usable;
    } else if (kind == PT_MBR) {
        lo = 1;
        hi = d->sectors - 1;
    } else {                            /* a GPT goes on it first */
        lo = PT_GPT_FIRST_USABLE;
        hi = d->sectors - PT_GPT_FIRST_USABLE - 1;  /* the backup's 33 sectors */
        char fs[12], label[20];
        probe_fs(dev, 0, d->sectors, fs, sizeof fs, label, sizeof label);
        d->slot_free = !fs[0] && !is_disc(name);  /* a whole-disk filesystem: no room */
        if (fs[0]) {
            /* One filesystem on all of it (many USB sticks): "partition 0",
               served by the disk itself. */
            struct disks_part *p = &d->parts[d->nparts++];
            memset(p, 0, sizeof *p);
            p->count = d->sectors;
            p->bytes = d->sectors * BLOCK_SIZE;
            snprintf(p->device, sizeof p->device, "%s", name);
            snprintf(p->type, sizeof p->type, "data");
            snprintf(p->fs, sizeof p->fs, "%s", fs);
            snprintf(p->label, sizeof p->label, "%s", label);
            p->served = 1;
            const struct disks_part *m = mounted(l, name);
            if (m) {
                snprintf(p->at, sizeof p->at, "%s", m->at);
                snprintf(p->server, sizeof p->server, "%s", m->server);
                p->free_bytes = m->free_bytes;
                p->in_use = 1;
            } else
                p->in_use = claimed(dev);
            p->system = d->system || !strcmp(p->at, "/");
            return 0;
        }
        find_free(d, lo, hi);
        return 0;
    }
    for (int n = 1; n <= t.entries; n++) {
        static struct pt_entry e;
        int used = pt_get(read_fn, &dev, &t, n, &e);
        if (used < 0)
            break;
        if (!used) {
            d->slot_free = 1;
            continue;
        }
        if (d->nparts >= DISKS_PARTS_MAX)
            continue;
        struct disks_part *p = &d->parts[d->nparts++];
        memset(p, 0, sizeof *p);
        p->n = n;
        p->first = e.first;
        p->count = e.count;
        p->bytes = e.count * BLOCK_SIZE;
        part_name(name, n, p->device, sizeof p->device);
        if (kind == PT_GPT && !pt_guid_zero(&e.unique))
            pt_guid_text(&e.unique, p->uuid);
        else if (kind == PT_MBR && t.signature)
            snprintf(p->uuid, sizeof p->uuid, "%08x-%02x", (unsigned)t.signature, (unsigned)n);
        snprintf(p->type, sizeof p->type, "%s", type_word(&e, kind, n));
        probe_fs(dev, e.first, e.count, p->fs, sizeof p->fs, p->label, sizeof p->label);
        if (is_extended(&e, kind)) {
            snprintf(p->fs, sizeof p->fs, "extended");
            p->label[0] = '\0';
        }
        int64_t pd = sys_lookup(p->device);
        p->served = pd >= 0;
        const struct disks_part *m = mounted(l, p->device);
        if (m) {
            snprintf(p->at, sizeof p->at, "%s", m->at);
            snprintf(p->server, sizeof p->server, "%s", m->server);
            p->free_bytes = m->free_bytes;
            p->in_use = 1;
        } else if (p->served)
            p->in_use = claimed(pd);
        /* The installer's boot partition is a plain data partition by its
           type; its label (INST_BOOT_LABEL, lib/install) says what it is. */
        if (!strcmp(p->fs, "ext2") && !strcmp(p->label, "LEPTBOOT"))
            snprintf(p->type, sizeof p->type, "boot");
        p->system = strcmp(p->type, "data") && strcmp(p->type, "other");
        if (!strcmp(p->at, "/"))
            p->system = 1;
    }
    find_free(d, lo, hi);
    return 0;
}

/* The pid serving `name`, or < 0. */
static int64_t lookup(const char *name)
{
    return sys_lookup(name);
}

/* "sata0" (or whichever) when it is the system disk is "disk". */
static const char *disk_alias(const char *name)
{
    int64_t a = lookup(name), s = lookup("disk");
    return a >= 0 && a == s ? "disk" : name;
}

int disks_scan(struct disks_list *out)
{
    static const char *const names[] = { "disk",
                                         "sata0", "sata1", "sata2", "sata3",
                                         "sata4", "sata5", "sata6", "sata7",
                                         "nvme0", "nvme1", "nvme2", "nvme3",
                                         "parts", "usb0", "usb1",
                                         "usb2", "usb3", "usb4", "usb5", "usb6", "usb7",
                                         "cd0", "cd1", "cd2", "cd3",     /* satacd: SATA */
                                         "cd4", "cd5", "cd6", "cd7" };   /* usbstor: USB */
    enum { N = sizeof names / sizeof names[0] };
    int64_t pids[N];
    memset(out, 0, sizeof *out);
    read_mounts(out);
    for (int i = 0; i < N && out->n < DISKS_MAX; i++) {
        pids[i] = lookup(names[i]);
        if (pids[i] < 0)
            continue;
        int seen = 0;
        for (int j = 0; j < i; j++)
            seen |= pids[j] == pids[i];
        if (seen)                       /* sata<n> that is "disk" */
            continue;
        if (read_disk(names[i], pids[i], out, &out->d[out->n]) == 0)
            out->n++;
    }
    return 0;
}

int disks_read(const char *name, struct disks_disk *out)
{
    static struct disks_list l;
    memset(&l, 0, sizeof l);
    read_mounts(&l);
    name = disk_alias(name);
    int64_t dev = lookup(name);
    if (dev < 0)
        return fail("no disk '%s'", name, NULL);
    if (read_disk(name, dev, &l, out) < 0)
        return -1;
    if (!out->readable)
        return fail("only root may read '%s'", name, NULL);
    return 0;
}

/* The partition named `dev` (part_name backwards: disk3, part2, sata0p1,
   part4p2), read fresh from its disk; NULL if there is none. */
static struct disks_disk found;
static struct disks_part *find_entry(const char *dev, struct disks_disk **disk)
{
    size_t len = strlen(dev), i = len;
    while (i > 0 && dev[i - 1] >= '0' && dev[i - 1] <= '9')
        i--;
    if (i == 0 || i == len || len >= DISKS_NAME)
        return NULL;
    int n = 0;
    for (size_t k = i; k < len; k++)
        n = n * 10 + (dev[k] - '0');
    char name[DISKS_NAME];
    memcpy(name, dev, i);
    name[i] = '\0';
    if (!strcmp(name, "part"))
        snprintf(name, sizeof name, "parts");
    else if (strcmp(name, "disk")) {
        if (name[i - 1] != 'p')
            return NULL;
        name[i - 1] = '\0';
    }
    if (disks_read(name, &found) < 0)
        return NULL;
    for (int j = 0; j < found.nparts; j++)
        if (found.parts[j].n == n && !strcmp(found.parts[j].device, dev)) {
            *disk = &found;
            return &found.parts[j];
        }
    return NULL;
}

/* A partition by its device name, or a disk with one filesystem on all of
   it (many USB sticks): its "partition 0", named as the disk. */
static struct disks_part *find_part(const char *dev, struct disks_disk **disk)
{
    struct disks_part *p = find_entry(dev, disk);
    if (p)
        return p;
    int is_partition = 0;               /* a name a table entry would have */
    for (const char *c = dev; *c; c++)
        is_partition |= *c == 'p' && c[1] >= '0' && c[1] <= '9' && c > dev && c[-1] >= '0' &&
                        c[-1] <= '9';
    if (is_partition || !strncmp(dev, "disk", 4) || !strncmp(dev, "part", 4) ||
        disks_read(dev, &found) < 0 || found.nparts != 1 || found.parts[0].n != 0)
        return NULL;
    *disk = &found;
    return &found.parts[0];
}

/* ------------------------------------------------------------------------ */
/* Programs                                                                 */
/* ------------------------------------------------------------------------ */

/* Run a program and wait: its exit code, or -1 if it did not start. */
static int run(const char *const *argv)
{
    pid_t pid;
    if (posix_spawn(&pid, argv[0], NULL, NULL, (char *const *)argv, environ) != 0)
        return -1;
    int st = 0;
    if (waitpid(pid, &st, 0) < 0)
        return -1;
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

/* Start a server that stays after we end. Its standard files are
   /dev/null (it logs through the kernel): ours may be a pipe whose reader
   waits for the end of it, which would never come while the server runs. */
static int start(const char *const *argv)
{
    pid_t pid;
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 1, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
    int r = posix_spawn(&pid, argv[0], &fa, NULL, (char *const *)argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    if (r != 0)
        return -1;
    sys_detach((uint64_t)pid);
    return 0;
}

/* Wait up to `ms` for a name to answer (want 1) or to be gone (want 0). */
static int wait_name(const char *name, int want, int ms)
{
    for (int t = 0; t <= ms; t += 50) {
        if ((lookup(name) >= 0) == want)
            return 0;
        usleep(50000);
    }
    return -1;
}

/* Serve partition n of `disk` as `dev` (if nobody does yet). */
static int serve(const char *disk, int n, const char *dev)
{
    if (lookup(dev) >= 0)
        return 0;
    char num[12];
    snprintf(num, sizeof num, "%d", n);
    const char *argv[] = { "/sbin/diskpart", disk, num, dev, NULL };
    if (start(argv) < 0 || wait_name(dev, 1, 5000) < 0)
        return fail("diskpart could not serve '%s'", dev, NULL);
    return 0;
}

/* ------------------------------------------------------------------------ */
/* Changing the table                                                       */
/* ------------------------------------------------------------------------ */

static void random_guid(pt_guid *g)
{
    getrandom(g->b, sizeof g->b, 0);
    g->b[7] = (uint8_t)((g->b[7] & 0x0F) | 0x40);  /* version 4 (time_hi, little-endian) */
    g->b[8] = (uint8_t)((g->b[8] & 0x3F) | 0x80);  /* the variant */
}

/* Write `disk`'s GPT again with entry `n` set to `add` (or emptied when
   add is NULL), every other entry as it was. `t` is what pt_read found,
   or kind PT_NONE for a disk that gets its first table. */
static int rewrite_gpt(int64_t dev, uint64_t sectors, const struct pt_table *t, int n,
                       const struct pt_new *add)
{
    static struct pt_new parts[PT_GPT_ENTRIES];
    static struct pt_entry e[PT_GPT_ENTRIES];
    static uint8_t mbr[BLOCK_SIZE];
    memset(parts, 0, sizeof parts);
    int count = 0;
    pt_guid disk_guid;
    if (t->kind == PT_GPT) {
        disk_guid = t->disk_guid;
        for (int i = 1; i <= t->entries && i <= PT_GPT_ENTRIES; i++) {
            int used = pt_get(read_fn, &dev, t, i, &e[i - 1]);
            if (used < 0)
                return fail("cannot read the partition table", NULL, NULL);
            if (!used)
                continue;
            parts[i - 1] = (struct pt_new){ .type = e[i - 1].type, .unique = e[i - 1].unique,
                                            .first = e[i - 1].first, .count = e[i - 1].count,
                                            .attributes = e[i - 1].attributes,
                                            .name = e[i - 1].name };
            count = i;
        }
        if (read_fn(&dev, 0, 1, mbr) < 0)
            return fail("cannot read the disk", NULL, NULL);
    } else {
        random_guid(&disk_guid);
        memset(mbr, 0, sizeof mbr);
    }
    if (add)
        parts[n - 1] = *add;
    else
        memset(&parts[n - 1], 0, sizeof parts[n - 1]);
    if (n > count)
        count = n;
    while (count > 0 && pt_guid_zero(&parts[count - 1].type))
        count--;
    int r = pt_gpt_write(write_fn, &dev, sectors, &disk_guid, parts, count, mbr);
    if (r == -2)
        return fail("the new partition does not fit", NULL, NULL);
    if (r < 0 || write_fn(&dev, 0, 1, mbr) < 0)
        return fail("cannot write the partition table", NULL, NULL);
    return 0;
}

/* Set or empty MBR entry n (1-4), of this type. */
static int rewrite_mbr(int64_t dev, int n, uint64_t first, uint64_t count, uint8_t type)
{
    static uint8_t mbr[BLOCK_SIZE];
    if (read_fn(&dev, 0, 1, mbr) < 0)
        return fail("cannot read the disk", NULL, NULL);
    uint8_t *e = mbr + 446 + 16 * (n - 1);
    memset(e, 0, 16);
    if (count) {
        if (first + count > 0xFFFFFFFFull)
            return fail("an MBR reaches only the first 2 TiB of a disk", NULL, NULL);
        e[1] = 0xFE; e[2] = 0xFF; e[3] = 0xFF;      /* CHS: "use the LBA" */
        e[4] = type;
        e[5] = 0xFE; e[6] = 0xFF; e[7] = 0xFF;
        for (int i = 0; i < 4; i++) {
            e[8 + i] = (uint8_t)(first >> (8 * i));
            e[12 + i] = (uint8_t)(count >> (8 * i));
        }
    }
    return write_fn(&dev, 0, 1, mbr) < 0 ? fail("cannot write the partition table", NULL, NULL) : 0;
}

static int is_fat(const char *fs)
{
    return !strcmp(fs, "fat") || !strcmp(fs, "exfat");
}

static int check_fs(const char *fs, const char *label)
{
    if (strcmp(fs, "ext2") && strcmp(fs, "ratfs") && !is_fat(fs))
        return fail("'%s' is not a filesystem this knows: ext2, ratfs, fat or exfat", fs, NULL);
    if (label && label[0] && !strcmp(fs, "ratfs"))
        return fail("RatFS has no label: it is mounted under its device's name", NULL, NULL);
    if (label && strlen(label) > (is_fat(fs) ? 11u : 16u))
        return fail(is_fat(fs) ? "a FAT label is at most 11 characters"
                               : "a label is at most 16 characters", NULL, NULL);
    return 0;
}

int disks_new(const char *disk, uint64_t bytes, const char *fs, const char *label,
              char *dev_out, size_t dev_n, char *at, size_t at_n)
{
    if (at_n)
        at[0] = '\0';
    if (is_disc(disk))
        return fail("'%s' is a CD or DVD drive: a disc is not partitioned", disk, NULL);
    if (fs && fs[0] && check_fs(fs, label) < 0)
        return -1;
    static struct disks_disk d;
    if (disks_read(disk, &d) < 0)
        return -1;
    disk = d.name;
    int64_t dev = lookup(disk);
    if (d.table == PT_NONE && !d.slot_free)
        return fail("'%s' holds a filesystem without a partition table", disk, NULL);
    if (!d.slot_free)
        return fail("the partition table of '%s' has no empty entry left", disk, NULL);
    uint64_t want = bytes ? (bytes + BLOCK_SIZE - 1) / BLOCK_SIZE : d.free_count;
    want = (want + 7) / 8 * 8;
    if (!d.free_count || want > d.free_count) {
        char room[32];
        disks_size_text(d.free_count * BLOCK_SIZE, room, sizeof room);
        return fail("not enough free space on '%s' (%s free in one piece)", disk, room);
    }

    /* The whole disk is ours while the table changes (the installer
       claims it while it lays a disk out). */
    int64_t c = block(dev, BLOCK_CLAIM, 0, 0, NULL, NULL);
    if (c == RAT_EBUSY)
        return fail("'%s' is in use by another program", disk, NULL);
    static struct pt_table t;
    int kind = pt_read(read_fn, &dev, d.sectors, &t);
    int n = 0, r;
    if (kind != d.table) {              /* unreadable now, or not what was looked at */
        r = fail("the partition table of '%s' could not be read again: nothing was changed", disk, NULL);
    } else if (kind == PT_MBR) {
        for (int i = 1; i <= 4 && !n; i++) {
            static struct pt_entry e;
            if (pt_get(read_fn, &dev, &t, i, &e) == 0)
                n = i;
        }
        /* Windows reads only partitions of FAT's own types: 0x0C FAT32
           (LBA), 0x07 exFAT; ext2 and RatFS get Linux's, 0x83. */
        uint8_t type = fs && !strcmp(fs, "fat") ? 0x0C : fs && !strcmp(fs, "exfat") ? 0x07 : 0x83;
        r = n ? rewrite_mbr(dev, n, d.free_first, want, type) : fail("no empty entry", NULL, NULL);
    } else {
        if (kind != PT_GPT)
            memset(&t, 0, sizeof t);
        for (int i = 1; i <= PT_GPT_ENTRIES && !n; i++) {
            static struct pt_entry e;
            if (kind != PT_GPT || i > t.entries || pt_get(read_fn, &dev, &t, i, &e) == 0)
                n = i;
        }
        struct pt_new p = { .type = fs && is_fat(fs) ? PT_GUID_MS_BASIC : PT_GUID_LINUX_FS,
                            .first = d.free_first, .count = want,
                            .name = label && label[0] ? label : "LeptOS data" };
        random_guid(&p.unique);
        r = rewrite_gpt(dev, d.sectors, &t, n, &p);
    }
    if (c == 0)
        block(dev, BLOCK_RELEASE, 0, 0, NULL, NULL);
    if (r < 0)
        return -1;

    char name[DISKS_NAME];
    part_name(disk, n, name, sizeof name);
    if (dev_n)
        snprintf(dev_out, dev_n, "%s", name);
    if (serve(disk, n, name) < 0)
        return -1;
    if (fs && fs[0]) {
        if (disks_format(name, fs, label) < 0 || disks_mount(name, at, at_n) < 0)
            return -1;
    }
    return n;
}

int disks_delete(const char *disk, int n)
{
    if (n < 1)
        return fail("there is no partition 0: a filesystem on a whole disk stays (disks format)",
                    NULL, NULL);
    static struct disks_disk d;
    if (disks_read(disk, &d) < 0)
        return -1;
    disk = d.name;
    struct disks_part *p = NULL;
    for (int i = 0; i < d.nparts; i++)
        if (d.parts[i].n == n)
            p = &d.parts[i];
    char num[12];
    snprintf(num, sizeof num, "%d", n);
    if (!p)
        return fail("'%s' has no partition %s", disk, num);
    if (p->system)
        return fail("%s is one of the system's partitions: it stays", p->device, NULL);
    if (p->at[0])
        return fail("%s is mounted at %s: unmount it first", p->device, p->at);
    if (p->in_use)
        return fail("%s is in use (a check or another program)", p->device, NULL);
    if (!strcmp(p->fs, "extended"))
        return fail("%s is an extended partition: LeptOS does not read the ones in it, so it stays",
                    p->device, NULL);

    int64_t dev = lookup(disk);
    int64_t c = block(dev, BLOCK_CLAIM, 0, 0, NULL, NULL);
    if (c == RAT_EBUSY)
        return fail("'%s' is in use by another program", disk, NULL);
    /* Its diskpart goes first: nobody may reach sectors that are free. */
    int64_t pd = lookup(p->device);
    if (pd >= 0) {
        sys_kill((uint64_t)pd);
        wait_name(p->device, 0, 3000);
    }
    static struct pt_table t;
    int r, kind = pt_read(read_fn, &dev, d.sectors, &t);
    if (kind != d.table)
        r = fail("the partition table of '%s' could not be read again: nothing was changed", disk, NULL);
    else if (kind == PT_MBR)
        r = rewrite_mbr(dev, n, 0, 0, 0);
    else
        r = rewrite_gpt(dev, d.sectors, &t, n, NULL);
    if (c == 0)
        block(dev, BLOCK_RELEASE, 0, 0, NULL, NULL);
    return r;
}

/* ------------------------------------------------------------------------ */
/* Filesystems                                                              */
/* ------------------------------------------------------------------------ */

int disks_format(const char *dev, const char *fs, const char *label)
{
    if (is_disc(dev))
        return fail("'%s' is a CD or DVD drive: a disc is written with mkiso and burned, not formatted",
                    dev, NULL);
    if (check_fs(fs, label) < 0)
        return -1;
    struct disks_disk *d;
    struct disks_part *p = find_part(dev, &d);
    if (!p)
        return fail("'%s' is not a partition of a disk (disks list)", dev, NULL);
    if (p->system)
        return fail("%s is one of the system's partitions: it stays", dev, NULL);
    if (p->at[0])
        return fail("%s is mounted at %s: unmount it first", dev, p->at);
    if (p->in_use)
        return fail("%s is in use (a check or another program)", dev, NULL);
    if (!strcmp(p->fs, "extended"))
        return fail("%s is an extended partition: LeptOS does not read the ones in it, so it stays", dev, NULL);
    if (serve(d->name, p->n, dev) < 0)
        return -1;
    int code;
    if (!strcmp(fs, "ext2")) {
        const char *argv[] = { "/bin/mkfs.ext2", "-f", "-L", label ? label : "", dev, NULL };
        if (!label || !label[0]) {
            argv[2] = dev;
            argv[3] = NULL;
        }
        code = run(argv);
    } else if (is_fat(fs)) {
        const char *argv[] = { "/bin/mkfs.fat", "-f", "-t", fs, "-L", label ? label : "", dev, NULL };
        if (!label || !label[0]) {
            argv[4] = dev;
            argv[5] = NULL;
        }
        code = run(argv);
    } else {
        const char *argv[] = { "/bin/mkfs.ratfs", "-f", "-j", dev, NULL };
        code = run(argv);
    }
    if (code != 0)
        return fail("formatting %s failed (mkfs.%s)", dev, fs);
    return 0;
}

/* The mount point of the volume on `dev`, if it is mounted. */
static int mount_of(const char *dev, char *at, size_t n)
{
    static struct disks_list l;
    read_mounts(&l);
    const struct disks_part *m = mounted(&l, dev);
    if (!m)
        return 0;
    snprintf(at, n, "%s", m->at);
    return 1;
}

int disks_mount(const char *dev, char *at, size_t at_n)
{
    struct disks_disk *d;
    struct disks_part *p = find_part(dev, &d);
    if (!p)
        return fail("'%s' is not a partition of a disk (disks list)", dev, NULL);
    if (p->at[0])
        return fail("%s is mounted already, at %s", dev, p->at);
    if (p->in_use)
        return fail("%s is in use (a check or another program)", dev, NULL);
    if (!p->fs[0])
        return fail("%s holds no filesystem (disks format)", dev, NULL);
    if (!disks_can_mount(p->fs))
        return fail(!strcmp(p->fs, "unknown") ? "%s holds something LeptOS does not know"
                    : "%s holds %s, which LeptOS cannot mount", dev, p->fs);
    if (serve(d->name, p->n, dev) < 0)
        return -1;
    int ext2 = !strcmp(p->fs, "ext2"), fat = is_fat(p->fs), iso = !strcmp(p->fs, "iso9660");

    /* What an interrupted server left behind is put right first, as at
       boot (FAT has no checker here, and a disc needs none). */
    if (!fat && !iso) {
        const char *check[] = { ext2 ? "/sbin/fsck.ext2" : "/sbin/fsck.ratfs", "-p", dev, NULL };
        int code = run(check);
        if (code != 0 && code != 1)
            return fail("%s needs a check first: fsck.%s -y (it found problems it left)", dev, p->fs);
    }

    char server[DISKS_NAME];
    snprintf(server, sizeof server, "%s-%s", ext2 ? "ext2" : fat ? "fat" : iso ? "iso" : "fs", dev);
    if (lookup(server) >= 0)
        return fail("a server named '%s' runs already", server, NULL);
    /* A FAT volume keeps no owners: its files are the user's at the screen. */
    const char *argv[] = { ext2 ? "/sbin/ext2fs" : fat ? "/sbin/fatfs" : iso ? "/sbin/isofs" : "/sbin/fs",
                           dev, server, fat ? "session" : NULL, NULL };
    if (start(argv) < 0)
        return fail("cannot start the %s server", p->fs, NULL);
    for (int t = 0; t < 10000; t += 100) {
        if (mount_of(dev, at, at_n))
            return 0;
        usleep(100000);
    }
    return fail("%s did not come up (the system log says why)", server, NULL);
}

int disks_unmount(const char *dir)
{
    char want[DISKS_AT];
    snprintf(want, sizeof want, "%s", dir);
    size_t len = strlen(want);
    while (len > 1 && want[len - 1] == '/')
        want[--len] = '\0';
    static struct disks_list l;
    read_mounts(&l);
    const struct disks_part *m = NULL;
    for (int i = 0; i < l.nvols; i++)
        if (!strcmp(l.vols[i].at, want))
            m = &l.vols[i];
    if (!m)
        return fail("nothing from a disk is mounted at %s", want, NULL);
    if (m->system)
        return fail("%s is the system's own: it stays", want, NULL);
    char server[DISKS_NAME];
    snprintf(server, sizeof server, "%s", m->server);
    int64_t r = fs_shutdown(server);
    if (r == RAT_EBUSY)
        return fail("files are open on %s: close the programs using them first", want, NULL);
    if (r == RAT_EINVAL)
        return fail("the server at %s cannot be stopped", want, NULL);
    if (r < 0)
        return fail("the server at %s refused to stop", want, NULL);
    if (wait_name(server, 0, 5000) < 0)
        return fail("the server at %s did not end", want, NULL);
    return 0;
}

int disks_eject(const char *disk)
{
    static struct disks_disk d;
    if (disks_read(disk, &d) < 0)
        return -1;
    disk = d.name;
    if (d.system)
        return fail("'%s' is the system's disk: it stays", disk, NULL);
    for (int i = 0; i < d.nparts; i++)
        if (d.parts[i].system)
            return fail("the system stands on %s: it stays", d.parts[i].device, NULL);
    /* Every volume on it goes first: each server writes out what it holds
       and ends (open files refuse it). */
    for (int i = 0; i < d.nparts; i++) {
        const struct disks_part *p = &d.parts[i];
        if (p->at[0] && disks_unmount(p->at) < 0)
            return -1;
        if (!p->at[0] && p->in_use)
            return fail("%s is in use (a check or another program)", p->device, NULL);
    }
    int64_t dev = lookup(disk);
    if (dev < 0)
        return fail("no disk '%s'", disk, NULL);
    int64_t r = block(dev, BLOCK_EJECT, 0, 0, NULL, NULL);
    for (int t = 0; r == RAT_EBUSY && t < 20; t++) {  /* a server that just ended lets go */
        usleep(100000);
        r = block(dev, BLOCK_EJECT, 0, 0, NULL, NULL);
    }
    if (r == RAT_EINVAL || r == RAT_ENOPROC)
        return fail("'%s' cannot be ejected (not a USB stick or drive)", disk, NULL);
    if (r == RAT_EBUSY)
        return fail("'%s' is in use by another program", disk, NULL);
    if (r == RAT_EIO)
        return fail("'%s' could not write out its last data: do not pull it out yet, and try again",
                    disk, NULL);
    if (r < 0)
        return fail("'%s' did not eject", disk, NULL);
    wait_name(disk, 0, 3000);           /* the device ends, its partitions with it */
    return 0;
}

/* ------------------------------------------------------------------------ */
/* Sizes                                                                    */
/* ------------------------------------------------------------------------ */

int disks_sectors(const char *dev, uint64_t first, uint32_t count, void *out)
{
    int64_t d = lookup(dev);
    if (d < 0)
        return fail("no block device '%s'", dev, NULL);
    if (count < 1 || count > BLOCK_MAX_PER_REQUEST || read_fn(&d, first, count, out) < 0)
        return fail("cannot read '%s'", dev, NULL);
    return 0;
}

void disks_size_text(uint64_t bytes, char *out, size_t n)
{
    static const char *const unit[] = { "bytes", "KiB", "MiB", "GiB", "TiB" };
    int u = 0;
    uint64_t whole = bytes, tenth = 0;
    while (whole >= 1024 && u < 4) {
        tenth = (whole % 1024) * 10 / 1024;
        whole /= 1024;
        u++;
    }
    if (u && whole < 10 && tenth)
        snprintf(out, n, "%llu.%llu %s", (unsigned long long)whole, (unsigned long long)tenth, unit[u]);
    else
        snprintf(out, n, "%llu %s", (unsigned long long)whole, unit[u]);
}

uint64_t disks_parse_size(const char *s)
{
    uint64_t v = 0;
    const char *p = s;
    if (*p < '0' || *p > '9')
        return 0;
    for (; *p >= '0' && *p <= '9'; p++) {
        if (v > (~0ull >> 4))
            return 0;
        v = v * 10 + (uint64_t)(*p - '0');
    }
    int shift = 0;
    switch (*p) {
    case 'k': case 'K': shift = 10; break;
    case 'm': case 'M': shift = 20; break;
    case 'g': case 'G': shift = 30; break;
    case 't': case 'T': shift = 40; break;
    case '\0': return v;
    default: return 0;
    }
    p++;
    if (*p == 'i' || *p == 'I')
        p++;
    if (*p == 'b' || *p == 'B')
        p++;
    if (*p || v > (~0ull >> shift))
        return 0;
    return v << shift;
}
