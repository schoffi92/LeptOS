# RatFS metadata journal (optional, minimal)

> Status (v9): the server's mount-time `repair()` below is gone. Its work is
> done by the checker, `fsck.ratfs`, which the kernel runs on the root at boot
> when the volume was not left clean (`docs/fsck.md`). The checker also replays
> a committed transaction, in its pass 0. Wherever this note says `repair()`,
> read "the checker". The journal itself is unchanged, and
> `docs/ratfs_spec.md` §12 is its specification.
>
> The journal is done, and two operations use it: `rename`, and cutting a
> file shorter (the inode and the pointer blocks at the cut). `mkratfs -j`
> and `mkfs.ratfs -j` reserve it, always 16 blocks; the system's root has
> one. What follows is the original design note: "today" in it is version 6,
> and the option `--journal[=N]` and the compile-time switch were not made.

> Version note: journaling is **optional and self-describing** — a filesystem
> either reserves a journal region or does not. An image without one is exactly
> a v6 image and mounts unchanged, so this needs **no version bump**: the
> presence of a journal is signalled by `journal_blocks > 0`, not by the
> version. (If we later want an old `fs` to *refuse* a journaled image outright
> instead of failing the layout check, we can bump the version too; see below.)

Today `fs` gets **structural consistency** two ways: it orders every metadata
operation so a crash leaves only *reclaimable* leaks (orphan inodes, leaked
blocks), and a mount-time `repair()` reclaims them. The one hole that ordering
cannot close is the *multi-write* operation — `rename`, which between "add the
new name" and "drop the old name" leaves the source inode named twice. A journal
closes exactly that hole, by making a group of metadata writes **atomic**: after
a crash the whole group is either present or absent, never half-applied.

This note sketches the smallest journal that does the job.

## Goals and non-goals

- **Atomic metadata transactions** — a set of metadata-block writes commits all
  or nothing. This is what `repair()` cannot provide.
- **Optional** — off by default; turned on when the filesystem is formatted.
- **Backward compatible** — v6 images (no journal) mount and behave exactly as
  now. The code path with journaling off *is* today's code path.
- **Not for the RAM drive** — the volatile `drive` image has nothing to survive;
  `fs` runs it with the journal inactive even if a region is present.

Non-goals: journaling *file data* (data blocks still stream straight through, as
today — a crash there leaks a block, which `repair()` reclaims); multiple
in-flight transactions; crash-safety against torn *sector* writes (we assume a
512-byte sector write is atomic, the same assumption `diskinit` and the backup
superblock already make).

## On-disk additions

Two new superblock fields, placed in the zero padding that already follows the
superblock inside block 0 — so an old image reads them back as `0`:

```c
struct ratfs_super {
    /* ... existing fields, unchanged ... */
    uint32_t data_start;
    uint32_t journal_start;    /* first journal block, 0 if none */
    uint32_t journal_blocks;   /* journal size in blocks, 0 = no journal */
};
```

The region sits **between the inode table and the data area**, so the layout
stays one contiguous run and remains fully described by the superblock:

```
block 0      superblock (+ backup copy in the device's last sector)
bitmap_start block bitmap
inode_start  inode table
journal_start journal           <-- new, only if journal_blocks > 0
data_start   data blocks
```

`load_superblock()` gains two lines; with `journal_blocks == 0` they reduce to
today's exact checks:

```c
uint32_t j = sb.journal_blocks;                    /* 0 on a v6 image */
... /* bitmap and inode checks unchanged */
sb.journal_start != (j ? sb.inode_start + sb.inode_blocks : 0) ||
sb.data_start    != sb.inode_start + sb.inode_blocks + j ||
...
```

A **minimal journal is tiny** — one transaction at a time is enough, because
`fs` serves one request at a time. 16–32 blocks is plenty.

## Transaction format (physical / block-level)

We journal *whole metadata blocks* (the simplest, most robust style — no logical
replay to get wrong). The journal is one slot: a header block followed by the
block images it protects.

```
journal_start + 0   header:
                        magic   "RATJRN1"
                        seq     u64, incremented each commit
                        count   how many block images follow (<= region-1)
                        target[count]  the fs block number each image belongs to
                        csum    checksum over seq, count, target[], and the images
journal_start + 1 .. +count   the new contents of each target block, in order
```

The header is one sector, so writing it is the **atomic commit point**: a header
whose `magic` and `csum` validate means "this transaction is complete and may be
replayed"; anything else means "ignore."

## Commit protocol (redo logging)

An operation updates the in-RAM bitmap/inodes as it does today, but instead of
writing each changed block straight to its home, it records `(target, image)`
into the open transaction. `jcommit()` then does:

```
1. write the images          -> journal_start+1 ..            (the redo data)
2. barrier
3. write the header w/ csum   -> journal_start      [COMMIT]   (one sector)
4. barrier
5. write each image           -> its home block (bitmap/inode/dir)
6. barrier
7. clear the header (seq=0)   -> journal_start      (checkpoint: slot free)
```

Crash analysis — the whole point:

| Crash between steps | Header on next mount | Action | Result |
|---|---|---|---|
| before 3 | invalid | ignore | filesystem unchanged — op never happened |
| 3 … 7 | valid | **replay** step 5, then clear | op completed |
| after 7 | invalid | ignore | op already fully applied |

So the operation is atomic across a crash: all of its metadata blocks land, or
none do.

## Replay at mount

Before serving, right where `repair()` runs:

```c
if (journal_on) jreplay();   /* finish a committed-but-not-checkpointed txn */
repair();                    /* still the backstop for leaks outside the journal */
```

`jreplay()` reads the header; if `magic` and `csum` validate, it copies each
image to its `target` home block and then clears the header. `repair()` still
runs afterwards — the journal makes *structural* changes atomic, while `repair()`
continues to reclaim the *non-atomic* leftovers the journal deliberately leaves
outside a transaction (see `rename` below).

## Hooking into `fs.c`

The mutating helpers change from "write home now" to "stage into the txn":

```c
static int jbegin(void);                 /* start a transaction (no-op if !journal_on) */
static int jstage(uint32_t block, const void *image);  /* record a changed block */
static int jcommit(void);                /* the 7-step protocol, or direct writes */
```

With `journal_on == 0`, `jstage` *is* `dev_write(block, image)` and `jbegin` /
`jcommit` do nothing — i.e. **exactly today's behaviour**, which is what keeps
v6 images and the RAM drive working with no special case. `set_used()`,
`write_inode()` and `dir_write_entry()` route their writes through `jstage`.

A high-level op wraps its writes:

```c
jbegin();
dir_write_entry(dd, tidx, f, dname);     /* new name   -> staged */
dir_write_entry(f, 1, dd, "..");         /* new parent -> staged */
dir_write_entry(sd, sidx, 0, "");        /* drop old   -> staged */
jcommit();                               /* all three land together, or none */
```

### Keeping transactions small

`rename`'s *structural* change is just those three directory-entry writes (≤ 3
dir blocks + their inode-size updates) — that fits a tiny transaction and is the
part that must be atomic. Freeing the **replaced** inode's data blocks is *not*
in the transaction: on commit that inode simply becomes an orphan, and its blocks
are freed afterwards (or, if we crash first, reclaimed by `repair()`). This is
the division of labour: the **journal** gives atomicity to the handful of blocks
that define the directory structure; **repair** handles bulk block/inode
reclamation, which never needed to be atomic. It also bounds every transaction to
a few blocks regardless of how large the files involved are.

## Optional, and off for the RAM drive

Three switches, all driven by data already present:

1. **Format time.** `mkratfs --journal[=N]` reserves an N-block region and sets
   `journal_start`/`journal_blocks`; without the flag both stay 0 and the image
   is an ordinary v6 image. The system `drive` image is built **with** the flag
   so the seeded disk inherits a region (`diskinit` byte-copies the image, so the
   region must exist in the source).

2. **Mount time.** `mount(device_sectors, int persistent)` sets
   `journal_on = persistent && sb.journal_blocks > 0`. `fs` already chooses the
   persistent `disk` over the volatile `drive`, so it passes `persistent = 1`
   for `disk` and `0` for `drive`. The RAM drive therefore never journals even
   though its image carries the (unused) region — matching "we don't need it in
   memory." A freshly built image has an empty header (`seq = 0`), so skipping
   replay on the drive is safe.

3. **Compile time (optional).** Guard the journal code with `#ifdef RATFS_JOURNAL`
   if we want to drop it from a build entirely; the `journal_on == 0` fallback
   means the rest of `fs` is identical with the feature compiled out.

## What it buys, and what it still doesn't

Closes the `rename` double-name window — the one crash hole `repair()` cannot
reason about. Everything else (orphan inodes, leaked blocks) is still handled by
ordering + `repair()`, now with the journal as the atomicity primitive underneath
the operations that need it.

Still out of scope: torn-sector atomicity (we trust a sector write), file-data
journaling, and concurrent transactions. If `fs` ever serves requests
concurrently, the single slot becomes a circular log of N slots keyed by `seq` —
the header format already carries `seq`, so that extension does not change the
on-disk shape, only how many slots are scanned at replay.

## Smallest first step

If we implement this, the first testable increment is **replay with a hand-written
transaction**: add the fields, teach `mkratfs --journal` to reserve the region,
write `jreplay()`, and prove it by planting a valid committed header on disk (a
throwaway tool, as with the backup-superblock and leaked-block tests) and seeing
`fs` apply it at mount. Only then wire `jbegin/jstage/jcommit` into `rename`.
