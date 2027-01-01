# RatFS vs ext2

A feature comparison, to decide how ext2 support should fit into LeptOS.
RatFS figures are taken from `src/include/rat/ratfs.h` (v5) and the `fs`
server (`src/user/programs/fs/fs.c`). ext2 figures are from the standard
on-disk format.

**Decided (December 2026), and done:** RatFS stays the system root, and
ext2 is a data volume beside it, as recommended below. LeptOS has its own
ext2 server and formatter, and a blank SATA disk gets an ext2 partition at
`/mnt/data`. See `docs/ext2.md`. The comparison below still holds for
RatFS itself, with one change: since version 11 it keeps modification
times. It has no hard links; the file protocol carries them, for ext2.

**Context:** the question was whether to add ext2 so LeptOS has a
filesystem other operating systems can also read and write (a shared data
volume). See the roadmap notes on the storage and mounts phases.

## Feature comparison

| Feature | RatFS v5 | ext2 |
|---|---|---|
| Purpose | Purpose-built, minimal, teachable | Production Unix fs, broadly interoperable |
| Block sizes | 512, 2048, 4096 | 1024, 2048, 4096 |
| On-disk layout | Flat: one superblock, one block bitmap, one inode table, then data | Block groups, each with its own block+inode bitmaps and inode-table slice (locality, scales) |
| Superblock backups | None (durability is future work) | Sparse backups across groups |
| Inode size | 64 bytes | 128 (rev0) / 256 (rev1) |
| Max number of files | inode_count, capped at 256 by the server (fixed in-RAM table) | Millions (grows with volume) |
| File block map | 6 direct + single + double indirect (no triple) | 12 direct + single + double + triple indirect |
| Max file size | `uint32_t` size, so 4 GiB - 1 (and only ~8 MiB at 512-byte blocks) | ~16 GiB (1K) up to ~2 TiB (4K) |
| Max volume | Small in practice (256 inodes, metadata kept in RAM) | Up to ~16 TiB (4K blocks) |
| Filename length | 123 chars (128-byte entry, v8; 27 before) | 255 bytes, variable-length entries |
| Directory format | Fixed 32-byte name -> inode records | Variable-length records with `rec_len` + `file_type` |
| Timestamps | mtime, in whole seconds to 2106 (v11) | atime, ctime, mtime, dtime |
| Permissions | uid, gid, rwx (0777) + sticky | uid/gid (32-bit) + rwx + suid/sgid/sticky |
| Hard links | No (no link count) | Yes (`i_links_count`) |
| Symlinks | Yes (v6; target stored as the inode's data) | Yes (fast inline + slow) |
| Device nodes / FIFO / socket | No (only FILE and DIR) | Yes |
| Extended attrs / ACLs | No | Yes (optional) |
| Reserved-for-root blocks | No | Yes (avoids full-disk lockout) |
| Journaling | No | No (that is ext3) -- a tie, and keeps ext2 simpler than ext3 |
| Atomic rename | Yes | Yes |
| Consistency check | `fs_check` (used vs referenced blocks) | Mature `e2fsck` |
| Metadata in RAM | Whole bitmap + inode table resident | Read on demand per group |
| Interop with other OSes | None knows it | Linux, BSD, macOS/Windows via drivers |
| Implementation complexity | Low (its whole point) | Moderate-high |

## What matters for a shared data volume

The differences that actually matter for "store data usable by other OSes":

- **Interop** -- the whole reason to do this. Only ext2 is readable elsewhere.
- **Capacity** -- RatFS tops out at 256 files and 4 GiB per file; a real data
  disk needs ext2's scale.
- **Filenames** -- 123 vs 255 chars; since v8 (27 before) practically every real file fits.
- **Metadata (hard links, access and change times, device files)** -- other
  OSes expect these; a round-trip through RatFS would lose them.

## What RatFS is deliberately better at

For its actual job -- the trusted system root -- RatFS wins on simplicity:
tiny, auditable, metadata-in-RAM (fast, no per-group seeking), and its v5
permission model is woven into the microkernel's uid/gid design. That is why
the recommended plan keeps RatFS as the root and adds ext2 only as the shared
**data** volume, where its scale and interop are needed.

## Correctness note if we adopt ext2

Neither filesystem journals, but ext2's maturity (backup superblocks,
`e2fsck`) makes it far more recoverable than RatFS is today -- and *other*
OSes will run `fsck` on the volume, so the ext2 writer must be strictly
spec-correct. That is where most of the ext2 write-path effort goes.
