# RatFS specification

This document defines the RatFS on-disk format and the algorithms a handler
(anything that reads or writes a RatFS filesystem) must implement. It is written
to be followed directly, and to be used as a reference to check an existing
handler against — a disagreement between an implementation and this document is
a bug in one of them.

The authoritative C declarations live in `src/include/rat/ratfs.h`. The
reference handler is the `fs` server (`src/user/programs/fs/fs.c`). Outside the
server, `src/user/lib/ratfs/` reads volumes (`ratfs_rd.c`), formats and fills
them (`ratfs_fmt.c`, used by `mkratfs`, `mkfs.ratfs` and `diskinit`) and checks
and repairs them (`ratfsck.c`, see `docs/fsck.md`). Where this document says "the
reference handler", that is a choice of `fs`, not a requirement of the format;
everything else is the format itself.

Current version: **11**, which is 0.11. Oldest version a handler must still
read: **8** (0.8).

**Version numbers.** The high 16 bits of the superblock's `version` are the
major number, the low 16 bits the minor one: 11 is 0.11, 0x10000 will be 1.0,
and 0x1007A would be 1.122. This document writes 0.x without the "0.".

- **0.x:** a new version may be incompatible with the ones before it.
- **From 1.0 on:** changes are optional or backward compatible. Every later
  1.x handler reads and writes a 1.0 volume.
- **1.0 is the 0.x of its day:** the version 0.x that is current at LeptOS
  2027.3 becomes 1.0, with the same format.
- **0.x may go on after that**, to try what is new. So a higher number is not
  always the newer format: a 0.x made after 1.0 is not an older 1.0, and a
  handler must not take it for one.

---

## 1. Conventions

- **Endianness.** Every multi-byte integer is little-endian.
- **Sector.** 512 bytes. The superblock and all atomicity guarantees are stated
  in sectors.
- **Block.** The filesystem's allocation unit: 512, 2048 or 4096 bytes, fixed at
  format time (`block_size`). A block is `block_size / 512` consecutive sectors.
  All block numbers below are in blocks unless a sector is named.
- **Block 0 means "none".** Block 0 is the superblock, so no file or pointer may
  reference it; a block number of 0 in a pointer slot means "no block here".
- **Inode 0 means "none".** Inode 0 is never allocated, so 0 in a directory entry
  means "free slot". The root directory is inode 1.
- **Unused bytes are zero.** Every reserved field and every byte of padding is
  written as 0, and a handler must write new structures into zeroed space. This
  is what lets later versions add fields in formerly-reserved bytes.

---

## 2. On-disk layout

A filesystem is a run of `block_count` blocks:

```
block 0                                superblock (in its first 512 bytes)
blocks bitmap_start  .. +bitmap_blocks  block bitmap (1 bit per block)
blocks ibitmap_start .. +ibitmap_blocks inode bitmap (1 bit per inode)
blocks inode_start   .. +inode_blocks   inode table (64-byte inodes)
blocks journal_start .. +journal_blocks journal        (present iff journal_blocks > 0)
blocks data_start    .. block_count-1   file data and pointer blocks
```

The regions are contiguous and in this order. The journal region is optional; if
absent (`journal_blocks == 0`) the data area begins immediately after the inode
table. Every region boundary is named by the superblock, so a handler never
assumes a size — it reads and validates the fields.

Block numbers are 32-bit, so a filesystem has at most 2³² − 1 blocks: 16 TiB at
4 KiB. (An MBR partition stops at 2 TiB, which is the real limit today.) No
region has a size limit of its own; a handler must not hold a region whole in
memory unless it knows the volume is small.

A deployment also keeps a **backup superblock** in the device's last sector
(see §4). That sector is outside `block_count` and is not part of the
filesystem image.

---

## 3. Superblock

Stored in the first 512 bytes of block 0.

| Offset | Type      | Field          | Meaning |
|-------:|-----------|----------------|---------|
| 0      | char[8]   | magic          | `"RATFS01"` (7 chars + NUL) |
| 8      | u32       | version        | format version (currently 11) |
| 12     | u32       | block_size     | 512, 2048 or 4096 |
| 16     | u32       | block_count    | blocks in the whole filesystem |
| 20     | u32       | bitmap_start   | first block-bitmap block (always 1) |
| 24     | u32       | bitmap_blocks  | block bitmap size in blocks |
| 28     | u32       | inode_start    | first inode block |
| 32     | u32       | inode_blocks   | inode table size in blocks |
| 36     | u32       | inode_count    | total inodes (incl. 0 and root) |
| 40     | u32       | data_start     | first block files may use |
| 44     | u32       | journal_start  | first journal block, 0 if none |
| 48     | u32       | journal_blocks | journal size in blocks, 0 if none |
| 52     | u32       | ibitmap_start  | first inode-bitmap block (v7) |
| 56     | u32       | ibitmap_blocks | inode bitmap size in blocks (v7) |
| 60     | u32       | free_inodes    | free inodes (v7) |
| 64     | u32       | free_blocks    | free blocks (v7) |
| 68     | u32       | state          | how the volume was left (v9, §11.3) |
| 72     | u32       | mount_count    | mounts to write since the format (v9) |
| 76     | —         | (padding)      | 0 |
| 80     | u64       | last_check     | when a checker last found it whole, seconds since 1970 (v9) |
| 88     | u32       | features       | feature bits (v9); none are defined, so 0 |

Total 96 bytes (the C struct, with its padding).

- **The layout fields** (`block_size` up to `ibitmap_blocks`) are fixed at
  format time and never change.
- **The counts, the state and the mount count change while the volume is
  used.**
  - `free_blocks` counts the clear bits of the block bitmap below
    `block_count`.
  - `free_inodes` counts the clear bits of the inode bitmap from 1 to
    `inode_count - 1`.
  - Both are exact whenever the state is clean. Otherwise they may be off,
    and a checker recomputes them.
- **The v9 fields were zeros in a version 8 superblock.** A zero `state`
  reads as "clean", so a version 8 volume reads as a clean version 9 one with
  small files.
- **`features`.** A handler must refuse a volume with a `features` bit it does
  not know.

The journal fields need no version of their own: an image written without a
journal has zeros there, which means "no journal".

### 3.1 Validation (every field, at mount)

Reject the filesystem (treat as not mountable) unless **all** hold:

- `magic == "RATFS01"`.
- `8 <= version <= 11`.
- `block_size` is 512, 2048 or 4096.
- `block_count <= device_sectors / (block_size/512)` (fits the device).
- `bitmap_start == 1`.
- `bitmap_blocks >= 1`, `bitmap_blocks * block_size * 8 >= block_count` (enough
  bits for every block) and `bitmap_blocks <= block_count`.
- `ibitmap_start == bitmap_start + bitmap_blocks`.
- `ibitmap_blocks >= 1`, `ibitmap_blocks * block_size * 8 >= inode_count` and
  `ibitmap_blocks <= block_count`.
- `inode_start == ibitmap_start + ibitmap_blocks`.
- `inode_blocks >= 1`.
- `inode_count > 1` (room for inode 0 and the root) and
  `inode_count <= inode_blocks * (block_size / 64)`.
- `journal_start == (journal_blocks ? inode_start + inode_blocks : 0)`.
- `data_start == inode_start + inode_blocks + journal_blocks`.
- `data_start < block_count` (at least one data block).
- `free_inodes < inode_count` and `free_blocks <= block_count`.
- `features == 0` (no feature this version knows).

`ratfs_geometry_ok()` in `rat/ratfs.h` is these checks in C.

---

## 4. Backup superblock

A copy of the superblock is kept in the **device's last sector**
(`device_sectors - 1`). That is far from block 0 and outside the filesystem
extent, so the allocator never touches it.

- **What it is for.** A deployment that lays a filesystem onto a device leaves
  that sector out of `block_count` and writes the copy there. `diskinit`,
  `mkfs.ratfs` and the checker do this; `mkratfs` does not, since a bare image
  has no device.
- **What it is trusted for.** Only the layout fields (§3) are trusted from it.
  The counts, the state and the mount count in it may be old: the server
  updates them in block 0 only.
- **Mounting from it.** If the primary (sector 0) fails validation, a handler
  may read the last device sector and validate it as a superblock. If it is
  good, the handler uses it and rewrites block 0 from it (self-heal). A handler
  mounting from the backup should treat the volume as not clean.
- **Keeping it current.** The checker compares the backup's layout with the
  primary's, and writes it again when it is missing or differs.

---

## 5. Block bitmap

`bitmap_blocks` blocks starting at `bitmap_start`, one bit per block of the whole
filesystem. Block `b` is bit `b % 8` of byte `b / 8` (LSB-first within a byte);
`1` = used, `0` = free.

- Blocks `[0, data_start)` — superblock, bitmaps, inode table and journal — are
  **always** marked used; a handler never allocates them.
- Bits for block numbers `>= block_count` (the tail of the last bitmap block) are
  don't-care; a handler must not allocate above `block_count` regardless.

**Allocate a block:**

1. Search the bitmap for a clear bit in `[data_start, block_count)`. The
   search may start anywhere and wrap around. The reference handler keeps a
   rotating hint, the block after the last one it allocated, and reads the
   bitmap one block at a time through its cache.
2. Zero that block on disk: new data and new pointer blocks must read as
   zeros.
3. Set the bit, decrement `free_blocks`, and return the block.

**Free a block:** clear the bit (only for a block in `[data_start, block_count)`)
and increment `free_blocks`.

### 5.1 Inode bitmap (v7)

`ibitmap_blocks` blocks starting at `ibitmap_start`, one bit per inode, in the
same bit order. `1` = used.

- Bit 0 (inode 0) is always set.
- An inode's bit is set if and only if its `type` is not 0.
- Bits at or past `inode_count` are don't-care.

Allocating an inode searches for a clear bit in `[1, inode_count)`. The
reference handler uses a rotating hint here too, so nothing reads the inode
table to find a free inode. Allocation sets the bit and decrements
`free_inodes`. Freeing an inode clears its bit, sets the inode's `type` to 0,
and increments `free_inodes`.

---

## 6. Inodes

The inode table is `inode_count` entries of 64 bytes, packed `block_size / 64`
per block, starting at `inode_start`. Inode `n` is in block
`inode_start + n / (block_size/64)` at offset `(n % (block_size/64)) * 64`.

| Offset | Type   | Field           | Meaning |
|-------:|--------|-----------------|---------|
| 0      | u16    | type            | 0 free, 1 file, 2 dir, 3 symlink, 4 FIFO (v10: no data, size 0) |
| 2      | u16    | mode            | permission bits (§8) |
| 4      | u32    | size_lo         | length in bytes, the low 32 bits |
| 8      | u32[6] | direct[6]       | first 6 data blocks (0 = none) |
| 32     | u32    | indirect        | block of block-numbers |
| 36     | u32    | double_indirect | block of indirect-block numbers |
| 40     | u32    | uid             | owner |
| 44     | u32    | gid             | group |
| 48     | u32    | size_hi         | length in bytes, the high 32 bits (v9) |
| 52     | u32    | triple_indirect | block of double-indirect-block numbers (v9) |
| 56     | u32    | mtime           | when the contents last changed: seconds since 1970, UTC, unsigned; 0 = not known (v11) |
| 60     | u32    | reserved        | 0 |

- **Inode 0** is never used. **Inode 1 (`RATFS_ROOT`)** is the root directory and
  must have type 2.
- **The modification time** changes when bytes are written to the file, when
  it is emptied or made longer, and when it is made. A directory's contents
  are its entries, so creating, deleting or renaming in it changes its
  time; a directory that is itself moved keeps its time, though its `..` is
  rewritten. Changing the mode, the owner or the name of a file does not
  change its time. A handler without a clock writes 0, never a guess. The
  time is part of the inode and is written with it, in the same journal
  transaction. `stat` answers it for the access and change times too.
- **The size** is `size_hi << 32 | size_lo`. A version 8 inode has 0 in
  `size_hi` and `triple_indirect`, so it reads unchanged.
- `type == 0` (free) means the inode is unallocated. Allocating an inode sets
  its type and mode and zeroes the rest.
- A file's size is authoritative for how many bytes and blocks it has. Blocks
  past `ceil(size / block_size)` are not part of the file, even if a stale
  pointer is non-zero. A hole (a 0 pointer within range) reads as zeros.

---

## 7. Block addressing

Let `ppb = block_size / 4` (128, 512 or 1024 pointers per block). File block
index `i` (0-based) maps to a disk block as:

- `i < 6`: `direct[i]`.
- `6 <= i < 6 + ppb`: entry `i - 6` of the `indirect` block.
- The next `ppb²` blocks go through `double_indirect`. Let
  `j = i - 6 - ppb`. Entry `j / ppb` of the `double_indirect` block names a
  middle block, and that block's entry `j % ppb` is the data block.
- The next `ppb³` blocks go through `triple_indirect` (v9). Let
  `j = i - 6 - ppb - ppb²`. Entry `j / ppb²` of the `triple_indirect` block
  names a block whose entry `(j / ppb) % ppb` names a block whose entry
  `j % ppb` is the data block.

`ratfs_block_path()` in `rat/ratfs.h` does this mapping.

Pointer blocks are allocated lazily (only when first needed) and a 0 pointer
anywhere means "hole" (reads as zeros; a read must not touch block 0).

- **Max blocks per file:** `6 + ppb + ppb² + ppb³`.
- **Max file size:** `max_blocks * block_size`, which is 1 GiB at 512 bytes,
  256 GiB at 2048 and 4 TiB at 4096.

Freeing a file walks the direct blocks, then the indirect, double- and
triple-indirect trees, freeing every data block and every pointer block.

---

## 8. Permissions

Each inode has `uid`, `gid` and `mode`. `mode` uses POSIX bit values: three rwx
triples (owner `<< 6`, group `<< 3`, other `<< 0`), where r=4, w=2, x=1, plus the
sticky bit `01000` and, on files, set-user-ID `04000` and set-group-ID `02000`
(the system runs such a program with the file's owner or group as its effective
ID: docs/posix.md). A handler clears both set-ID bits when a file is given to
another owner or group, and when anyone but root writes to it; an owner who is
not root and not in the file's group cannot set `02000`. These bits need no new
version: an older handler keeps the `mode` word as it is and ignores them.

**Access check** for a wanted set of r/w/x bits on inode `f` by a caller with
`(uid, gid)`:

```
if caller.uid == 0 (root):           allow
shift = 6 if caller.uid == f.uid
        else 3 if caller.gid == f.gid
        else 0
allow iff ((f.mode >> shift) & want) == want
```

Directory semantics:

- **x** on a directory = permission to traverse it (resolve a name through it).
- **w + x** on a directory = permission to create, delete or rename entries in
  it. (Write permission is on the *directory*, not the file — a name is a
  property of the directory that holds it.)
- **Sticky** directory (e.g. `/tmp`, mode `1777`): an entry may be removed or
  renamed out only by the owner of that entry, the owner of the directory, or
  root — write permission alone is not enough.
- **root (uid 0)** bypasses all checks.

Defaults at format: directories `0755`, files `0644`, owner `0:0`.

---

## 9. Directories

A directory's data is an array of 128-byte entries (v8; 32 bytes before):

| Offset | Type    | Field | Meaning |
|-------:|---------|-------|---------|
| 0      | u32     | inode | target inode, 0 = free slot |
| 4      | char[124]| name | NUL-terminated, 1–123 characters |

Rules:

- The first two entries are always `"."` (the directory itself) and `".."` (its
  parent; the root's `".."` is the root). Handlers treat entry indices 0 and 1 as
  `.`/`..` and never rename or delete them directly.
- `inode == 0` is a free slot; adding an entry reuses the first free slot, else
  appends at the end (growing the directory's data).
- Names are unique within a directory. A valid user name is 1–123 characters, is
  not `"."` or `".."`, and contains no `/`, no control character (byte < 0x20)
  and no DEL (0x7F). Create, delete, rename and symlink reject any other name.
- Every inode except the root is named by exactly one entry: RatFS has no hard
  links. A second entry for the same inode is damage.
- An entry whose inode is non-zero but points to a free inode is **damage**
  (see §11.4).
- A directory may be removed only when it holds nothing but `.`/`..`.

---

## 10. Symbolic links

A symlink is an inode of type 3 whose file data is the target path (its `size`
bytes, no NUL required). Reading the link returns that path. During path
resolution a symlink is replaced by its target:

- Resolution follows at most **25** symlinks (`SYMLOOP_MAX`); exceeding that is
  an `ELOOP` error.
- An absolute target restarts resolution at the root; a relative target resolves
  against the directory containing the link.
- Operations that act on the link itself (lstat, readlink, remove, rename) do not
  follow the final component.

---

## 11. Mounting

1. **Read and validate the superblock** from sector 0 (§3.1). The block size is
   unknown until read, so read sector 0 as a single 512-byte sector.
2. **On failure, try the backup** (§4) at the device's last sector; if it
   validates, adopt it and rewrite block 0.
3. **Replay the journal** if active (§12.3).
4. **Look at the state** (§11.3). A handler does no repair of its own: a volume
   that is not clean should have been checked before it was mounted. If it
   was not, the handler may mount it anyway with a warning, as the reference
   handler does.
5. **Up to the current version.** A handler that mounts a version 8, 9 or 10
   volume to write it stores 11 in `version` (§11.1).
6. On a persistent device, add 1 to `mount_count`.
7. The root (inode 1) must be a directory, or the filesystem is invalid.

Nothing in mounting reads more than the superblock, the journal header and the
root inode, so mount time does not depend on the volume's size.

### 11.1 Version 8 to 11

A version 8 volume is a version 9 one whose files are all under 4 GiB and whose
superblock says clean: every v9 field was zero in v8. A version 9 volume is a
version 10 one without named pipes (inode type 4, which only version 10 has). A version 10
volume is a version 11 one whose times are all "not known": the field was 0.
A handler that will write to the volume stores 11 in `version` before it writes
anything else. An older handler refuses the newer version, so it cannot then
read a big file or a FIFO wrongly, or change a file and leave its old time. Read-only access needs no change.

(Versions before 8 have 32-byte directory entries. They are not readable by a
version 11 handler, and are made fresh.)

### 11.2 Crash model

A handler assumes a single **sector** (512-byte) write is atomic — it either
lands fully or not at all — and makes no assumption about multi-sector or
multi-block writes. All durability below is built on that one assumption (the
same one the backup superblock and the journal commit rely on).

### 11.3 The clean state (v9)

`state` says how the volume was left:

| Value | Name | Meaning |
|---:|---|---|
| 0 | clean | everything is on the disk, and the counts are exact |
| 1 | in use | a handler was changing it; a stop now leaves the §11.4 states |
| 2 | errors | a checker found something it did not fix |

The protocol, on a persistent device:

1. Before its first change to a clean volume, a handler writes `state = 1`.
2. When it has written everything it was asked to (the reference handler
   waits for 2 seconds without requests), it writes `state = 0` with the
   exact free counts.
3. A checker that leaves nothing wrong writes `state = 0` and `last_check`.
   If it leaves something, it writes `state = 2`.

A volume that is not clean at boot is checked before it is mounted:
`fsck.ratfs -p` (`docs/fsck.md`). A volatile device (the reference handler's
RAM drive) does not keep the state: it is made fresh at every boot.

### 11.4 Write-ordering invariants

A handler orders its on-disk writes so that a crash leaves only states a checker
in `-p` mode repairs (§11.5), never a dangling reference:

- **Create:** write the fully-initialized inode first, then add the directory
  entry. (Crash between → orphan inode.)
- **Unlink/rmdir:** clear the directory entry first, then free the inode and its
  blocks. (Crash between → orphan inode.)
- **Rename:** make the new name point at the source inode with one entry write
  (so the target name names the old file right up to that write and the new file
  after it — never a half-written file), fix a moved directory's `".."`, then drop
  the old name; a replaced inode becomes an orphan. The one window ordering can't
  close — the source named twice between adding the new name and dropping the old
  — needs the journal (§12).
- **Replay:** if a journal transaction cannot be written to its home blocks,
  its header stays, and the volume stays "in use": the next mount or check
  replays it.
- **Bitmaps and counts** may lag the inodes and entries. A crash can leave a
  block or inode marked used that nothing uses (a leak), or counts that do not
  match the bitmaps.

### 11.5 Checking

The checker (`src/user/lib/ratfs/ratfsck.c`; `docs/fsck.md`) is what makes a
volume whole again. Up to version 8 the server did this itself, by scanning
everything at every mount. A crash can leave these states, and `-p` repairs
them:

- **Dangling entry** (an entry naming a free inode): the entry is removed.
- **Orphan inode** (a used inode no directory reaches): moved to
  `/lost+found/#<inode>`, or freed if it is an empty file.
- **Leaked block** (marked used, used by no file): the bit is cleared.
- **Wrong bitmaps or counts:** rebuilt from the inodes.
- **Blocks past a file's size:** freed.
- **A committed journal transaction:** replayed.

Anything else (a pointer outside the data area, a block claimed twice, a bad
`.` or `..`, a second name) is damage a crash does not make, and only `-y`
repairs it.

---

## 12. Metadata journal (optional)

The journal makes a *group* of metadata-block writes atomic across a crash.
Ordering and the checker cannot give that guarantee, and it is what closes
rename's double-name window. The journal is present iff `journal_blocks > 0`,
and the reference handler uses it only on a persistent device, never on a
volatile one. It covers metadata only: file *data* blocks are not journaled (a
lost data block is a leak, which the checker reclaims).

### 12.1 Region and header

One transaction slot. The region's first block (`journal_start`) holds the
header; the `count` block images follow in `journal_start + 1 ..`.

| Offset | Type    | Field     | Meaning |
|-------:|---------|-----------|---------|
| 0      | char[8] | magic     | `"RATJRN1"` when committed |
| 8      | u64     | seq       | increments each commit; 0 = empty |
| 16     | u32     | count     | number of block images that follow |
| 20     | u32[15] | target[]  | the fs block number each image belongs to |
| 80     | u32     | csum      | FNV-1a over the fields + images (below) |

84 bytes — within one sector, so writing the header is the atomic commit point.
`count` is at most 15 (`RATFS_JRN_MAX`) and must be `< journal_blocks`.

**Checksum.** 32-bit FNV-1a (offset basis `2166136261`, prime `16777619`) folded
in this order: the 8 bytes of `seq`, the 4 bytes of `count`, `count` × 4 bytes of
`target[]`, then each image block in order (`block_size` bytes each). It covers
the images, so a torn image write is detected even though the header is intact.

### 12.2 Commit protocol (redo logging)

An operation updates its in-memory metadata as usual, but instead of writing each
changed block to its home it stages `(target, image)` pairs, then commits:

```
1. write the images              -> journal_start + 1 ..      (redo data)
2. barrier
3. write the header (magic+csum) -> journal_start             [COMMIT]
4. barrier
5. write each image              -> its home (bitmap/inode/dir)
6. barrier
7. clear the header (zero it)    -> journal_start             (checkpoint)
```

A transaction must fit the region (`count < journal_blocks`) and holds only
metadata blocks whose home passes §12.4. With the journal off, staging is a
direct home write and steps 1–4,6–7 do nothing — i.e. identical to a non-journaled
handler.

### 12.3 Replay (at mount, or by the checker)

Read the header. Ignore it if any of these holds:

- `magic != "RATJRN1"`;
- `count` is 0, more than 15, or at least `journal_blocks`;
- the checksum recomputed over the on-disk images (§12.1) differs from
  `csum`.

Such a transaction was not committed or was torn, and the filesystem is
untouched. Otherwise **redo** it: write each image to its `target` home
(skipping any target that fails §12.4), then clear the header.

The handler replays at mount. The checker replays in its pass 0, before it
looks at anything else, so a checked volume never has a transaction waiting.

### 12.4 Targets a replay must refuse

A replay never writes to block 0 (the superblock), to a block `>= block_count`,
or into the journal region itself (`[journal_start, data_start)`). The checksum
already protects the target list from corruption; this is a second guard.

### 12.5 Concurrency

The reference handler serves one request at a time, so one slot suffices. A
concurrent handler turns the slot into a circular log of N slots ordered by
`seq`; the on-disk header already carries `seq`, so that extension does not change
the on-disk shape, only how many slots replay scans.

---

## 13. Constants

| Name | Value |
|------|------:|
| magic | `"RATFS01"` |
| version / oldest readable | 11 / 8 |
| sector size | 512 |
| block sizes | 512, 2048, 4096 |
| inode size | 64 bytes |
| directory entry size | 128 bytes |
| name max | 123 chars (+ NUL) |
| path max | 255 chars (+ NUL) |
| root inode | 1 |
| direct blocks | 6 |
| max file size (4 KiB blocks) | 4 TiB |
| max blocks | 2³² − 1 |
| states | 0 clean, 1 in use, 2 errors |
| symlink loop limit | 25 |
| journal header magic | `"RATJRN1"` |
| journal images per txn (max) | 15 |
| journal region (mkratfs `-j`) | 16 blocks |
| FNV-1a basis / prime | 2166136261 / 16777619 |

The formatter's defaults (`ratfs_fmt.c`) are 4 KiB blocks and one inode per
16 KiB, with at least 256 and at most 1048576 inodes. These are not part of the
format.

---

## 14. Version history

| Ver | Change | Compatibility |
|----:|--------|---------------|
| 1 | 512-byte blocks; direct + single indirect | — |
| 2 | double-indirect block (in a field v1 left 0) | v1 reads as before |
| 3 | block size may be 512/2048/4096 (`block_size`) | — |
| 4 | directories: names move to entries, inodes get a type | not readable by <4; converted forward |
| 5 | permissions: uid/gid/mode (fields v4 left 0) | v4 converted at mount |
| 6 | symbolic links: new inode type only, no layout change | v5 images read either way |
| — | optional journal (version-neutral): `journal_start`/`journal_blocks`, 0 = none | pre-journal images read as "no journal" |
| 7 | inode bitmap and superblock free counts (see `ratfs_scaling.md`) | reformat |
| 8 | directory entries 128 bytes: names up to 123 characters (git needs 50 for its own files; real source trees have names up to ~80) | reformat |
| 9 | big files and volumes: `size_hi` and `triple_indirect` in the inode; `state`, `mount_count`, `last_check` and `features` in the superblock. The server no longer scans at mount; a checker repairs (§11.3–11.5) | v8 reads as v9 (all new fields were 0); stamped 9 when mounted to write |
| 10 | named pipes: inode type 4 (FIFO), no data; its bytes go through the pty service | v9 reads as v10; stamped 10 when mounted to write |
| 11 | modification times: `mtime` in the inode | v10 reads as v11 with every time 0, "not known"; stamped 11 when mounted to write |

---

## 15. Conformance checklist

A handler is RatFS-correct when it:

1. Reads/writes all integers little-endian and treats block 0 / inode 0 as
   "none".
2. Validates every superblock field (§3.1) and refuses a filesystem that fails
   any check — including the journal-aware `data_start` rule and an unknown
   `features` bit.
3. Maps file block indices through direct, indirect, double- and
   triple-indirect blocks exactly as §7, reads holes (0 pointers) as zeros, and
   honours the 64-bit size as the authoritative length.
4. Allocates through the bitmaps, zeroing a new block before use, never hands
   out a block `< data_start` or `>= block_count` or inode 0, and keeps
   `free_blocks`/`free_inodes` in step with the bitmaps.
5. Keeps `.`/`..` as entries 0 and 1, enforces name rules and uniqueness, gives
   every inode one name, and treats an entry to a free inode as damage.
6. Follows symlinks with the 25-link limit and `ELOOP`.
7. Enforces the permission rule (§8) including directory w+x, sticky, and the
   root bypass.
8. Orders create/unlink/rename writes per §11.4, so that a crash leaves only
   states the checker's `-p` mode repairs (§11.5).
9. On a persistent device, keeps the clean state per §11.3: "in use" before
   the first change, "clean" only once everything is written.
10. If it writes a journaled filesystem, commits metadata transactions per §12.2
    and replays them per §12.3–12.4; if it only reads, it still replays a
    committed transaction at mount before trusting the metadata.
11. Stamps a version 8, 9 or 10 volume as 11 before writing to it (§11.1).
12. Keeps `mtime` as §6 says, and writes 0 when it has no clock.

A disagreement between a handler and any clause above is a defect to be fixed —
this checklist is the intended way to catch `fs` errors early. The checker
(`ratfsck -fn`, `docs/fsck.md`) is the other way: the build runs it on every
image it makes, and `fscktest` on every kind of damage it repairs.
