# RatFS v7: scaling the file count (block cache + inode bitmap)

> **Status: done.** v7 brought the inode bitmap and the superblock free
> counts. In v9 (2026-12) the server lost its last whole-volume structures:
>
> - the bitmaps are read a block at a time through a small cache;
> - allocation starts from a rotating hint;
> - open-handle counts come from the handle table;
> - the mount-time scan is replaced by a clean flag and a checker
>   (`docs/fsck.md`).
>
> Files can reach 4 TiB (64-bit sizes, a triple-indirect block), and a
> volume 16 TiB. `diskinit` formats the root partition at its real size
> (`rootsize=`, `docs/ext2.md`). `docs/ratfs_spec.md` is the specification.
> What follows is the original design note, kept for its reasoning: "today"
> in it is version 6, and the numbers are of that time.

> Version note: v6 shipped symbolic links (a new inode type only, no
> superblock change). The scaling work here changes the superblock, so it is
> the next bump, v7.

The `fs` server today keeps **all metadata resident** and **scans it linearly**,
so the number of files is capped by a fixed in-RAM array (currently 256 inodes).
This note describes how to lift that cap without holding the whole inode table in
memory. It is the RatFS-internal answer to capacity; interop with other operating
systems is a separate question (see `ratfs_vs_ext2.md`).

## Why it is capped today

From `src/user/programs/fs/fs.c`:

```c
static uint8_t bitmap[MAX_BITMAP_BYTES];     // whole block bitmap, resident
static struct ratfs_inode inodes[256];       // whole inode table, resident  <- the cap
static uint8_t inode_refs[256];              // per-inode open-handle refcounts, resident
```

- At mount it reads *every* inode block into `inodes[]`.
- `alloc_inode` scans the entire table (`for i < inode_count`) reading `inodes[i].type`.
- `statfs` and `fsck` also walk all inodes.

So two things force everything into RAM: the table is a full resident mirror,
**and** allocation/accounting must read inode *contents* to find free ones. File
*data* is already uncached (it streams through `dev_read`/`dev_write`); only the
metadata is pinned.

## The fix

Three independent changes, all needed:

1. **Inode bitmap (removes the scan).** RatFS has only a *block* bitmap today.
   Add an *inode* bitmap -- one bit per inode -- so `alloc_inode` finds a free
   slot without reading any inode. It stays cheap to keep resident even when
   scaled: 64K inodes = 8 KB.

2. **On-demand inodes (removes the mirror).** Replace `inodes[i]` with
   read-modify-write of just the inode's block:

   ```c
   read_inode(n, &local);   // dev_read(inode_start + n/ipb), copy out the 64-byte inode
   ... modify local ...
   write_inode(n, &local);  // read block, splice the inode back, dev_write
   ```

   Then `inode_count` is limited by disk, not RAM.

3. **Free counts in the superblock** (`free_inodes`, `free_blocks`), maintained
   incrementally, so `df` and "is there room?" never scan.

## The main hazard: pointer lifetimes

This is where most of the work and risk is. Today the code freely does
`struct ratfs_inode *ino = &inodes[f]` and keeps the pointer. Once inodes live in
a shared or evictable buffer, a held inode pointer **must not survive another
block read** -- it would clobber the buffer. Every such site must become
**copy-in -> modify a 64-byte local -> copy-out**. Auditing those sites is the
bulk of the refactor.

## Two levels of ambition

| Approach | What it is | RAM footprint | Effort |
|---|---|---|---|
| Targeted | inode bitmap + copy-in/out inodes + superblock free counts; no general cache | block bitmap + inode bitmap + a few scratch blocks | smaller |
| Proper | a **block buffer cache** (bounded LRU pool, dirty write-back) that inodes, bitmaps, directory blocks *and* file data all flow through | one fixed cache, independent of fs size | larger, but the right foundation |

The **proper** version is the destination, because Phase 2 (a real disk) needs a
block cache anyway: today every file op hits the device, fine for a RAM `blockd`
but painful on real hardware. So inode scaling and the disk cache are the same
project -- build the block cache during/after Phase 2, then the inode bitmap
drops in on top.

`inode_refs[256]` (open-handle counts) should also become a small table keyed by
inode number, sized to *max open handles* (few), not to `inode_count`.

## Caveats

- **Format bump.** An inode bitmap + free counts change the superblock and
  layout -> `RATFS_VERSION` 6, update `mkratfs`, reformat (as past bumps did).
  The block bitmap still grows with volume, but at 1 bit/block it is 64x denser
  than the inode table, so it is not the urgent one; a very large volume would
  page it too.
- **Crash consistency.** On-demand writes widen the window where
  bitmap/inode/counts can desync on a crash. Mitigation: the ordering discipline
  the code already uses ("inode before the directory entry") plus treating the
  free counts as a hint that `fsck` rebuilds from the inode bitmap. This is the
  same interrupted-write / backup-superblock durability item already on the
  storage-phase list, so it belongs with Phase 2.

## Where it fits in the roadmap

Slot this with **Phase 2 (SATA/AHCI storage)**: the block buffer cache it
introduces is needed for a real disk regardless, and the durability items
(backup superblock, interrupted writes) are already part of that phase.

- Build the block buffer cache as part of Phase 2's disk work.
- Add the inode bitmap, on-demand inodes, and superblock free counts on top
  (RatFS v7), lifting the file-count cap.

## Relation to ext2

This scales RatFS as the simple, trusted system root; it does **not** provide
interop. ext2 remains the answer for a disk other OSes can read and write. The
two tracks are complementary: scale RatFS for the root, add ext2 for a shared
data volume.
