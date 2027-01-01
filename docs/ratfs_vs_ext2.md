# RatFS vs ext2

LeptOS writes two filesystems of its own making: **RatFS** (format version
11), which holds the system, and **ext2**, which holds data that other
systems should be able to read too. This page compares them: what each
format can store, and what LeptOS's two servers make of it.

The details are elsewhere: `docs/ratfs_spec.md` specifies RatFS,
`docs/ext2.md` describes the ext2 server and its tools, and `docs/fsck.md`
the two checkers. The RatFS figures come from `src/include/rat/ratfs.h` and
the server, `src/user/programs/fs/fs.c`; the ext2 figures from the standard
on-disk format.

**Decided in December 2026, and done:** RatFS stays the system's root, and
ext2 is a data volume beside it. A blank disk gets both: RatFS on
partition 1, and ext2 on partition 2, mounted at `/mnt/data`.

## Feature comparison

| Feature | RatFS v11 | ext2 |
|---|---|---|
| Purpose | LeptOS's own: small, easy to read, fully specified | The classic Linux filesystem, read nearly everywhere |
| Block sizes | 512, 2048, 4096 (4096 by default) | 1024, 2048, 4096 |
| Layout | Flat: superblock, block bitmap, inode bitmap, inode table, journal (if it has one), data | Block groups, each with its own bitmaps and a part of the inode table, so a file lies near its inode |
| Superblock backup | One, in the device's last sector | Several, at the start of some groups |
| Inode size | 64 bytes | 128 bytes, or larger (256 is usual on Linux) |
| Number of files | Fixed at format: one inode per 16 KiB, at least 256 and at most 1,048,576; another number by `mkfs.ratfs -i` | Fixed at format: one inode per 4 to 64 KiB, by the volume's size; another ratio by `mkfs.ext2 -i` |
| Blocks of a file | 6 direct, then single, double and triple indirect (v9) | 12 direct, then single, double and triple indirect |
| Largest file | 1 GiB (512-byte blocks), 256 GiB (2 KiB), 4 TiB (4 KiB) | About 16 GiB (1 KiB blocks), 256 GiB (2 KiB), 2 TiB (4 KiB) |
| Largest volume | 16 TiB (4 KiB blocks; 32-bit block numbers) | 16 TiB (4 KiB blocks; 32-bit block numbers) |
| Holes in files | Yes | Yes |
| Names | 123 bytes (v8) | 255 bytes |
| Directories | Entries of 128 bytes each, searched from the start | Entries of varying length with the file's type; searched from the start (Linux can add an index) |
| Times | Modification only, whole seconds to 2106 (v11); the access and change times read the same | Access, change, modification and deletion, whole seconds |
| Owner and permissions | uid, gid (32 bits), rwx for owner, group and others, sticky, set-user-ID, set-group-ID | The same |
| Hard links | No: a file has one name | Yes, up to 32,000 |
| Symbolic links | Yes (v6), the target in a data block | Yes, a short target in the inode itself |
| Named pipes | Yes (v10) | Yes |
| Device files, sockets | No | In the format; LeptOS lists them but cannot open them |
| Extended attributes, ACLs | No | Optional; LeptOS keeps them but does not use them |
| Blocks kept for root | No | Yes, 5% by default |
| Label, UUID | No: it mounts under its partition's name | Yes, and it mounts under them |
| Journal | Optional, for metadata; the system's root has one | No (that is ext3) |
| Clean flag | Yes (v9): clean, in use, or errors | Yes |
| Checker on LeptOS | `fsck.ratfs`, at boot if the volume was not left clean | `fsck.ext2`, the same |
| Read by other systems | No | Linux, the BSDs; Windows and macOS with extra drivers |
| Size of the server (`fs.c`, `ext2fs.c`) | about 2,700 lines | about 2,400 lines |

Set-user-ID and set-group-ID bits are kept on both, but count only for
programs on the system's root volume (`docs/posix.md`).

A partition in an MBR (the older kind of partition table) ends at 2 TiB,
whatever filesystem is on it. New disks get a GPT, which has no such limit.

## Memory

Neither server keeps a whole table of its volume in memory. Inodes and
bitmaps are read when they are needed, so the time to mount and the memory
used do not grow with the volume.

- **RatFS** (`fs`) has a block cache of up to 1/64 of the computer's memory,
  64 MiB at most, and takes it in pieces of 256 KiB as it fills. The cache
  holds what was read and written; a write goes to the disk at once, too.
- **ext2** (`ext2fs`) has a cache of 64 blocks.

## After a crash

Both servers write a change to the disk before they answer the request, in
an order that leaves no name pointing at a file that is not there. So what
was answered is stored, and a crash in the middle of a change leaves, at
worst, blocks or inodes that are marked used but belong to no file, and
counts that are off. The checker puts that right at the next boot.

RatFS has one thing more. Changes that must happen whole or not at all go
through its **journal**: renaming (the new name, the old name and a moved
directory's `..`) and cutting a file shorter. On ext2, a crash in the middle
of a rename can leave a file with both names.

Neither journals the contents of files.

## Which one for what

**RatFS for the system.** It is small enough to read in an evening, its
specification is complete, and its rename is safe against a crash, which
matters when the system replaces its own files. What it cannot do, the
system does not need: no program on the root has two names, and no other
system has to read it.

**ext2 for data to share.** What counts there:

- **Other systems can read it.** This is the reason it is there. Take the
  disk to Linux, and it mounts.
- **It keeps what other systems store:** long names, hard links, access and
  change times, attributes. Copying such files to RatFS and back loses them.

Size is no longer a reason to choose. Until version 8, RatFS files ended at
4 GiB, and before version 7 a volume held 256 files at most. Both now reach
16 TiB, and a RatFS file may even be the larger one.

Either can be made on any partition with the Disks window or with
`mkfs.ratfs` and `mkfs.ext2`. For a USB stick that Windows or macOS should
read, use FAT32 or exFAT instead (`docs/fat.md`).

## Since the first comparison

This page was first written for RatFS version 5, to decide whether LeptOS
needed ext2. What has changed since then:

| Version | |
|---|---|
| 6 | symbolic links; the optional journal and the superblock's backup came in the same time, without a version of their own |
| 7 | an inode bitmap and free counts: no more limit of 256 files |
| 8 | names of up to 123 characters (27 before) |
| 9 | files of up to 4 TiB, volumes of up to 16 TiB; the clean flag and the checker, in place of a scan at every mount |
| 10 | named pipes |
| 11 | modification times |

LeptOS 2027.1 reads versions 8 to 11, and stores 11 in an older one when it
mounts it to write; an older LeptOS then refuses the volume.
