/*
 * fsinfo - what a RatFS or ext2 volume is: its version and features, block
 * size, largest file, sizes, and whether it has a journal.
 *
 *   fsinfo                 the volumes, each with its UUID
 *   fsinfo UUID...         about the volume with that UUID
 *
 * A block device (disk1), a mount point (/) or an ext2 label does as well.
 * ext2 keeps a UUID of its own; RatFS has none, so its volumes go by their
 * partition's (GPT; on an MBR disk the disk's signature and the partition's
 * number, 1a2b3c4d-01, as Linux writes it). An ext2 volume answers to both.
 *
 * It reads the superblock from the disk and writes nothing, so a mounted
 * volume is fine. Only root may read disks. Exit code: 0, or 1 if a volume
 * was not found, not readable, or something else than these two.
 */

#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include "disks.h"
#include "ext2/ext2.h"
#include <rat/block.h>
#include <rat/ratfs.h>

/* A volume, and its superblock as it is on the disk. */
struct volume {
    const struct disks_part *p;
    enum { OTHER, RATFS, EXT2 } kind;
    struct ratfs_super rat;
    struct ext2_super ext;
    char uuid[37];              /* its own, else the partition's, or "" */
    char label[17];
};

static struct disks_list list;
static struct volume vols[DISKS_MAX * 4];
static int nvols;

static void uuid_text(const uint8_t u[16], char out[37])
{
    int any = 0, o = 0;
    for (int i = 0; i < 16; i++)
        any |= u[i];
    for (int i = 0; any && i < 16; i++)
        o += sprintf(out + o, "%s%02x", i == 4 || i == 6 || i == 8 || i == 10 ? "-" : "", u[i]);
    out[o] = '\0';
}

/* Read what is on p: from the partition's own device, or, when none serves
   it, from its disk. Returns -1 if it cannot be read. */
static int look(struct volume *v, const struct disks_part *p, const char *disk)
{
    static union { uint8_t b[4 * BLOCK_SIZE]; uint64_t align; } s;
    memset(v, 0, sizeof *v);
    v->p = p;
    if ((!disk || disks_sectors(disk, p->first, 4, s.b) < 0) &&
        disks_sectors(p->device, 0, 4, s.b) < 0)
        return -1;
    memcpy(&v->rat, s.b, sizeof v->rat);
    memcpy(&v->ext, s.b + EXT2_SUPER_OFFSET, sizeof v->ext);
    if (!memcmp(v->rat.magic, RATFS_MAGIC, 8)) {
        v->kind = RATFS;
    } else if (v->ext.s_magic == EXT2_MAGIC) {
        v->kind = EXT2;
        if (v->ext.s_rev_level >= EXT2_DYNAMIC_REV) {
            uuid_text(v->ext.s_uuid, v->uuid);
            memcpy(v->label, v->ext.s_volume_name, 16);
        }
        for (char *c = v->label; *c; c++)
            if ((unsigned char)*c < 32 || *c == 127)
                *c = '_';
    }
    if (!v->uuid[0])
        snprintf(v->uuid, sizeof v->uuid, "%s", p->uuid);
    return 0;
}

static void add(const struct disks_part *p, const char *disk)
{
    if (nvols < (int)(sizeof vols / sizeof vols[0]) && look(&vols[nvols], p, disk) == 0)
        nvols++;
}

/* Every volume on the disks, then those mounted from elsewhere (the RAM
   drive an installer disc runs from). */
static void find_volumes(void)
{
    disks_scan(&list);
    for (int i = 0; i < list.n; i++)
        for (int j = 0; j < list.d[i].nparts; j++)
            add(&list.d[i].parts[j], list.d[i].name);
    for (int i = 0; i < list.nvols; i++) {
        int seen = 0;
        for (int k = 0; k < nvols; k++)
            seen |= !strcmp(vols[k].p->device, list.vols[i].device);
        if (!seen)
            add(&list.vols[i], NULL);
    }
}

static void line(const char *what, const char *value)
{
    printf("%-19s %s\n", what, value);
}

static void size_line(const char *what, uint64_t bytes)
{
    char t[32], out[80];
    disks_size_text(bytes, t, sizeof t);
    if (bytes < 1024)
        snprintf(out, sizeof out, "%s", t);
    else
        snprintf(out, sizeof out, "%s (%llu bytes)", t, (unsigned long long)bytes);
    line(what, out);
}

static void feature(char *out, size_t n, const char *name)
{
    size_t len = strlen(out);
    snprintf(out + len, n - len, "%s%s", len ? ", " : "", name);
}

/* The bits of one ext2 feature word, by the names mke2fs has for them. */
struct bit { uint32_t bit; const char *name; };

static void ext2_bits(char *out, size_t n, uint32_t word, const struct bit *names, const char *kind)
{
    for (; names->bit; names++) {
        if (word & names->bit)
            feature(out, n, names->name);
        word &= ~names->bit;
    }
    if (word) {
        char t[40];
        snprintf(t, sizeof t, "%s 0x%x", kind, (unsigned)word);
        feature(out, n, t);
    }
}

static void show_ratfs(const struct volume *v)
{
    const struct ratfs_super *s = &v->rat;
    uint32_t bs = s->block_size;
    char t[256] = "";
    snprintf(t, sizeof t, "RatFS, version %u%s", (unsigned)s->version,
             s->version > RATFS_VERSION ? " (newer than this LeptOS knows)" :
             s->version < RATFS_OLDEST_VERSION ? " (too old for this LeptOS)" : "");
    line("File system:", t);
    if ((bs != 512 && bs != 2048 && bs != 4096) || s->version > RATFS_VERSION ||
        s->version < RATFS_OLDEST_VERSION)
        return;                     /* the rest may mean something else */

    /* RatFS has no feature bits yet: the version says what there is. */
    t[0] = '\0';
    feature(t, sizeof t, "permissions, symbolic links, names of 123 bytes");
    if (s->version >= 9) feature(t, sizeof t, "big files");
    if (s->version >= 10) feature(t, sizeof t, "named pipes");
    if (s->version >= 11) feature(t, sizeof t, "modification times");
    if (s->features) {
        char f[32];
        snprintf(f, sizeof f, "unknown 0x%x", (unsigned)s->features);
        feature(t, sizeof t, f);
    }
    line("Features:", t);
    size_line("Block size:", bs);
    size_line("Maximum file size:", s->version >= 9 ? ratfs_max_file_size(bs) :
              (RATFS_DIRECT + (uint64_t)ratfs_ptrs_per_block(bs) +
               (uint64_t)ratfs_ptrs_per_block(bs) * ratfs_ptrs_per_block(bs)) * bs);
    size_line("Partition size:", v->p->bytes);
    size_line("File system size:", (uint64_t)s->block_count * bs);
    if (s->journal_blocks) {
        char size[32];
        disks_size_text((uint64_t)s->journal_blocks * bs, size, sizeof size);
        snprintf(t, sizeof t, "on (%s)", size);
    } else {
        snprintf(t, sizeof t, "off");
    }
    line("Journal:", t);
    line("State:", s->state == RATFS_STATE_CLEAN ? "clean" :
                   s->state == RATFS_STATE_IN_USE ? (v->p->at[0] ? "in use" : "not left clean") :
                   "has errors (fsck.ratfs)");
}

static void show_ext2(const struct volume *v)
{
    static const struct bit compat[] = {
        { 0x0001, "dir_prealloc" }, { 0x0002, "imagic_inodes" }, { 0x0004, "has_journal" },
        { 0x0008, "ext_attr" }, { 0x0010, "resize_inode" }, { 0x0020, "dir_index" },
        { 0x0200, "sparse_super2" }, { 0x0400, "fast_commit" }, { 0x1000, "orphan_file" }, { 0, 0 } };
    static const struct bit incompat[] = {
        { 0x0001, "compression" }, { 0x0002, "filetype" }, { 0x0004, "needs_recovery" },
        { 0x0008, "journal_dev" }, { 0x0010, "meta_bg" }, { 0x0040, "extent" }, { 0x0080, "64bit" },
        { 0x0100, "mmp" }, { 0x0200, "flex_bg" }, { 0x0400, "ea_inode" },
        { 0x2000, "metadata_csum_seed" }, { 0x4000, "large_dir" }, { 0x8000, "inline_data" },
        { 0x10000, "encrypt" }, { 0x20000, "casefold" }, { 0, 0 } };
    static const struct bit ro_compat[] = {
        { 0x0001, "sparse_super" }, { 0x0002, "large_file" }, { 0x0004, "btree_dir" },
        { 0x0008, "huge_file" }, { 0x0010, "uninit_bg" }, { 0x0020, "dir_nlink" },
        { 0x0040, "extra_isize" }, { 0x0100, "quota" }, { 0x0200, "bigalloc" },
        { 0x0400, "metadata_csum" }, { 0x2000, "project" }, { 0x8000, "verity" }, { 0, 0 } };
    const struct ext2_super *s = &v->ext;
    int dynamic = s->s_rev_level >= EXT2_DYNAMIC_REV;
    uint32_t c = dynamic ? s->s_feature_compat : 0, i = dynamic ? s->s_feature_incompat : 0,
             r = dynamic ? s->s_feature_ro_compat : 0;
    /* What only ext4 has: any of these makes the volume one. */
    int ext4 = (i & ~0x001Fu) || (r & ~0x0007u);
    int journal = (c & EXT3_FEATURE_COMPAT_HAS_JOURNAL) != 0;
    char t[512];
    snprintf(t, sizeof t, "%s, revision %u.%u", ext4 ? "ext4" : journal ? "ext3" : "ext2",
             (unsigned)s->s_rev_level, (unsigned)s->s_minor_rev_level);
    line("File system:", t);
    t[0] = '\0';
    ext2_bits(t, sizeof t, c, compat, "compat");
    ext2_bits(t, sizeof t, i, incompat, "incompat");
    ext2_bits(t, sizeof t, r, ro_compat, "ro_compat");
    line("Features:", t[0] ? t : "none");
    if (s->s_log_block_size > 6)
        return;                     /* no block size there is */
    uint64_t bs = 1024ull << s->s_log_block_size, ptrs = bs / 4;
    size_line("Block size:", bs);
    /* What a file's block tree maps and i_blocks (32 bits, in 512 bytes)
       counts; ext4's extents: 2^32 blocks. */
    uint64_t max = (EXT2_NDIR_BLOCKS + ptrs + ptrs * ptrs + ptrs * ptrs * ptrs) * bs;
    if (max > 0xFFFFFFFFull * 512)
        max = 0xFFFFFFFFull * 512;
    if (i & EXT4_FEATURE_INCOMPAT_EXTENTS)
        max = (bs << 32) - bs;
    size_line("Maximum file size:", dynamic ? max : 0x7FFFFFFF);
    size_line("Partition size:", v->p->bytes);
    uint64_t blocks = s->s_blocks_count;
    if (i & EXT4_FEATURE_INCOMPAT_64BIT) {
        uint32_t high;              /* s_blocks_count_hi, at 0x150 */
        memcpy(&high, s->s_rest, sizeof high);
        blocks |= (uint64_t)high << 32;
    }
    size_line("File system size:", blocks * bs);
    line("Journal:", !journal ? "off" : ext4 || (i & EXT3_FEATURE_INCOMPAT_RECOVER) ?
         "on" : "on (LeptOS uses the volume as ext2, without it)");
    line("State:", s->s_state & EXT2_ERROR_FS ? "has errors (fsck.ext2)" :
                   s->s_state & EXT2_VALID_FS ? "clean" :
                   v->p->at[0] ? "in use" : "not left clean");
}

static int show(const struct volume *v)
{
    char t[160];
    if (v->kind == OTHER) {
        fprintf(stderr, "fsinfo: %s: %s%s, not RatFS or ext2\n", v->p->device,
                v->p->fs[0] ? "it is " : "no file system known here", v->p->fs);
        return 1;
    }
    snprintf(t, sizeof t, "%s%s%s", v->p->device, v->p->at[0] ? ", mounted at " : "", v->p->at);
    line("Volume:", t);
    if (v->label[0])
        line("Label:", v->label);
    line(v->kind == EXT2 ? "UUID:" : "Partition's UUID:", v->uuid[0] ? v->uuid : "none");
    if (v->kind == RATFS)
        show_ratfs(v);
    else
        show_ext2(v);
    return 0;
}

static int is_named(const struct volume *v, const char *name)
{
    return (v->uuid[0] && !strcasecmp(name, v->uuid)) ||
           (v->p->uuid[0] && !strcasecmp(name, v->p->uuid)) ||
           !strcmp(name, v->p->device) || (v->p->at[0] && !strcmp(name, v->p->at)) ||
           (v->label[0] && !strcmp(name, v->label));
}

int main(int argc, char **argv)
{
    if (argc > 1 && argv[1][0] == '-') {
        int help = !strcmp(argv[1], "--help") || !strcmp(argv[1], "-h");
        fprintf(help ? stdout : stderr,
                "usage: fsinfo [UUID | DEVICE | MOUNT POINT | LABEL]...\n"
                "       fsinfo                  the volumes with their UUIDs\n");
        return !help;
    }
    if (geteuid() != 0) {
        fprintf(stderr, "fsinfo: only root may read a disk: sudo fsinfo%s%s\n",
                argc > 1 ? " " : "", argc > 1 ? argv[1] : "");
        return 1;
    }
    find_volumes();
    if (argc < 2) {
        printf("%-10s %-6s %-36s  %s\n", "DEVICE", "TYPE", "UUID", "MOUNTED AT");
        for (int i = 0; i < nvols; i++)
            if (vols[i].kind != OTHER)
                printf("%-10s %-6s %-36s  %s\n", vols[i].p->device,
                       vols[i].kind == RATFS ? "ratfs" : "ext2",
                       vols[i].uuid[0] ? vols[i].uuid : "-", vols[i].p->at[0] ? vols[i].p->at : "-");
        return 0;
    }
    int bad = 0, shown = 0;
    for (int a = 1; a < argc; a++) {
        int found = 0;
        for (int i = 0; i < nvols; i++) {       /* a copied disk has the same UUIDs: all */
            if (!is_named(&vols[i], argv[a]))
                continue;
            found = 1;
            if (shown++)
                printf("\n");
            bad |= show(&vols[i]);
        }
        if (!found) {
            fprintf(stderr, "fsinfo: no volume '%s' (fsinfo alone lists them)\n", argv[a]);
            bad = 1;
        }
    }
    return bad;
}
