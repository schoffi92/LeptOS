# Checking and repairing filesystems

LeptOS has two checkers, one for each filesystem it writes:

| Program | Checks | Library | On the build machine |
|---|---|---|---|
| `/sbin/fsck.ratfs` | RatFS (`docs/ratfs_spec.md`) | `src/user/lib/ratfs/ratfsck.c` | `tools/ratfsck` |
| `/sbin/fsck.ext2` | ext2 (`docs/ext2.md`) | `src/user/lib/ext2/ext2fsck.c` | `tools/ext2fsck` |

Each checker is one freestanding C file with no library underneath. The
device is reached through callbacks, so the same code is built into the
LeptOS program and into the host tool. Both are LeptOS's own code, written
from the on-disk formats. They work in e2fsck's passes, take its options and
give its exit codes, so they are used the same way.

## Usage

```
fsck.ratfs [-n | -p | -y] [-f] <device>       e.g. fsck.ratfs -fn disk1
fsck.ext2  [-n | -p | -y] [-f] <device>       e.g. fsck.ext2 -fn disk2
ratfsck    [-n | -p | -y] [-f] <image>[:<partition>]    (build machine)
ext2fsck   [-n | -p | -y] [-f] <image>[:<partition>]    (build machine)
```

| Option | What may be changed |
|---|---|
| `-n` (the default) | nothing: report only. The device is not claimed, so it can be checked while it is being served |
| `-p` ("preen") | what a server stopped in the middle of a change leaves behind; anything else is reported and left |
| `-y` | everything the checker knows how to repair |
| `-f` | check even a volume that says it is clean (without it, a clean volume is skipped with one line) |

`<device>` is a block device name: a partition such as `disk1`, `disk2` or
`part4`. On the build machine, `image:N` checks partition `N` of an image
with an MBR.

A report has one line per problem, saying what was found and what was done
about it ("fixed", "freed", "moved to /lost+found", "left"). More than 20
lines of one kind are summed up in a single line. The last line is a
summary: the counts, and "repaired" or "PROBLEMS LEFT" when there was
something to say:

```
fsck.ext2: disk2: clean, 11/196608 inodes, 6209/786176 blocks
fsck.ratfs: disk1: 412/65536 inodes (380 files, 30 directories, 1 links), 9310/262143 blocks; repaired
```

### Exit codes (as e2fsck's)

| Code | Meaning |
|---:|---|
| 0 | nothing wrong, or clean and skipped |
| 1 | problems found, and all of them fixed |
| 4 | problems left as they are (the volume is marked as having errors) |
| 8 | not checked: no such filesystem, a read error, a feature the checker does not know, or a device another program has claimed |

## When the checkers run

**At boot.**

- `fsck.ratfs -p` checks the root before `fs` mounts it. The kernel starts
  it (it is also a GRUB module, `ratfsck`) after `diskpart` and before
  `fs`, with no command line. It checks partition 1 of the SATA disk
  (`disk1`), or the whole disk on a disk laid out before partitions.
- `fsck.ext2 -p disk2` checks the SATA disk's ext2 partition. It is a
  `wait` line in `/kernel/launch.list`, just before the line that starts
  `ext2fs disk2`.
- Volumes on the other SATA and NVMe disks are checked with `-p` by
  `disks automount` before it mounts them.
- Without a SATA disk there is nothing to check. `fsck.ratfs` prints
  nothing, and `fsck.ext2 -p` says "no block device 'disk2': nothing to
  check" and exits with 0.

A volume that was left clean takes one line ("clean") and no time. One that
was not, because the machine stopped while its server was changing it, is
checked in full and repaired. Anything worse is reported and left: the
volume is marked as having errors, and its server mounts it with a warning
to run the checker with `-y`.

The RAM drive and the partitions of the in-memory disk image (`part1` to
`part4`) are not checked at boot. They come fresh from the build at every
boot, and the build has already checked them (below).

**At build time.** Every image the build makes is checked with `-fn`, and
the build fails on any finding:

- the RAM drive and `parts.img` partition 1 (RatFS), by `ratfsck`;
- `parts.img` partition 2 and the tests pack's `share/fsck/ext2.img` (ext2),
  by `ext2fsck`.

**By hand.** As root: `fsck.ratfs -fn disk1` or `fsck.ext2 -fn disk2` while
the volume is served, to look. To repair, the volume's server must not be
running (see the claim, below).

## The claim

Repairing a volume under a live server would undo the server's writes, and
the server would undo the checker's. So writers take turns, through
`BLOCK_CLAIM` (`src/include/rat/block.h`):

- The first process to claim a device is its only writer until it ends. A
  write or a second claim from anyone else gets `RAT_EBUSY`. Reading stays
  open to every root process. Users other than root may only ask a block
  device its size (`block_refused`, `rat/block.h`): its sectors hold every
  file, whatever the files' own permissions say.
- `diskpart` keeps the claims for the partitions it serves, and releases
  one when its holder ends.
- `fs`, `ext2fs`, `mkfs.ratfs`, and a checker in `-p` or `-y` mode claim
  the device first. A checker that cannot claim it says the device is in
  use, that only `-n` works on it, and exits with 8.
- `-n` does not claim, so it works on a served volume. What it reports
  there may be a change the server is in the middle of; a volume the server
  has marked clean (2 seconds idle) is consistent.

## The clean state

Both filesystems keep a state in the superblock, and both servers use it in
the same way:

1. Just before the first change to a clean volume, the server writes
   "in use".
2. After 2 seconds without requests, everything is on the disk, and the
   server writes "clean" (with the exact free counts, on RatFS).
3. A checker that finds nothing left writes "clean", the time of the check,
   and (on ext2) a mount count of 0. If it left something, it writes
   "errors".

A volume that is not clean at boot was stopped between 1 and 2, so it is
checked. ext2 also counts mounts and has a check interval: a volume that is
past either is checked even if it is clean, as e2fsck does.

A checker that repairs writes "in use" before its first change too, so one
that is cut off leaves a volume that is checked again.

## What a server can leave behind

Both servers write a request's blocks before they answer it, but a crash in
the middle of a request can leave part of it on the disk. The write order
(`docs/ratfs_spec.md` §11.4) means the part that lands is always one of
these:

- a block marked used that no file has (a leak), or one a file has that is
  marked free;
- an inode marked used that no directory names (an orphan);
- a free count that does not match the bitmaps;
- on ext2: a link count one off, a file type byte not yet written, an inode
  in use with a deletion time, `i_blocks` or a size not yet updated;
- on RatFS: a finished journal transaction not yet written to its home
  blocks.

These are the "safe" kinds. `-p` repairs them, because the repair only
completes what the server was doing. Everything else (a pointer into the
metadata, a block claimed by two files, a broken directory block) is not
something a crash makes. It means damage from outside, so `-p` leaves it
for someone to look at, and `-y` repairs it.

**The hold rule.** Some kinds of damage leave the checker unsure what the
rest of the volume looks like: a damaged superblock, a broken directory
block, a root that is not a directory, a bad `.` or `..`. If such a problem
is left (in `-p` mode), nothing else is fixed in that run either. Freeing a
"leaked" block, for example, could free a block that a file in the broken
directory still uses. The checker says "nothing more is fixed in this run",
reports the rest, and exits with 4.

## The passes

The two checkers share their structure. Each pass works from what the one
before it found.

| Pass | RatFS | ext2 |
|---|---|---|
| 0 | the superblock, else the backup in the device's last sector; its geometry; a waiting journal transaction | the superblock and the group descriptors, else the backup copies at the start of group 1 (tried for each block size); the features |
| 1 | every inode: its type and size; every block pointer must be in the data area, inside the file's size, and claimed once | every inode: type and flags, the deletion time; every block pointer must be on the volume, not on its metadata, and claimed once; `i_blocks` and the size against the blocks found; the attribute block |
| 1b | a block claimed twice is copied, so each claimant has its own; a pointer block claimed twice is copied for all of them, before anything in it changes | the same |
| 1c | the bad pointers inside pointer blocks are cleared (pass 1 only notes them) | the same |
| 2 | directories: `.` and `..`, the names, entries naming free inodes, a second name for any inode (RatFS has no hard links) | directories: every entry's length and name, the file type byte, `.` and `..`, entries naming free inodes, a second name for a directory |
| 3 | connectivity: every inode must be reachable from the root; `..` must name the directory that names it | the same, for directories |
| 4 | the block bitmap, the inode bitmap and the free counts, rebuilt from passes 1-3 | link counts; files no entry names; attribute block reference counts |
| 5 | the superblock's state, and the backup copy | the block and inode bitmaps, each group's counts, the superblock's free counts |

What a checker holds while it works is small and does not grow with file
sizes:

- **RatFS:** about 5 bytes per inode and 2 bits per block.
- **ext2:** about 7 bytes per inode and 2 bits per block.

Two more bits per block are added only if a block is claimed twice. On a
1 GiB RatFS root this is under half a MiB. Inodes are read one table block
at a time.

## What each repair does

### Both

| Problem | Repair | `-p` |
|---|---|---|
| Primary superblock damaged | written again from the backup | no |
| Root is not a directory | made again, empty; what it held turns up as orphans | no |
| Block pointer outside the volume or onto metadata | the pointer is cleared (the file gets a hole) | no |
| Block claimed twice | the second claimant gets a copy of the block, so both keep their data, also when a damaged file takes another's data for its pointer block | no |
| Bad `.` or `..` | rewritten; `..` gets the directory that names it | no |
| Entry naming a free inode | the entry is removed | yes |
| Orphan (an inode no directory reaches) | moved to `/lost+found` as `#<inode>`, which is made if missing; an empty file is freed instead, and on RatFS a directory or link that was never finished | yes |
| Bitmap bits, free counts | rebuilt from what the passes found | yes |

Nothing is deleted silently. An orphan with data always goes to
`/lost+found`, and every line of the report names the inode.

### RatFS only

| Problem | Repair | `-p` |
|---|---|---|
| Journal holds a finished transaction | replayed to its home blocks | yes |
| Blocks past the end of a file | freed | yes |
| Inode of no known type | cleared | no |
| Size bigger than the format allows | cut to the largest size | no |
| Name that is not a name (empty, `/`, a control character) | the entry is removed | no |
| Second name for a file or directory | the second entry is removed (a directory loop is cut) | no |
| Backup superblock missing or out of date | written again | yes |

### ext2 only

| Problem | Repair | `-p` |
|---|---|---|
| Bad inode (no type, extents or inline data, a directory without a first block) | cleared | no |
| Inode in use with a deletion time | the time is cleared | yes |
| `i_blocks` wrong | set to the blocks found | yes |
| Size that does not fit the blocks | set (a directory to its blocks, a file to at least its last block) | yes |
| Broken directory entry (`rec_len`, `name_len`) | the rest of that directory block is emptied | no |
| A second `.` or `..`, a name with `/` or a 0 byte | the entry is removed; the byte is made `.` | no |
| File type byte wrong | set from the inode | yes |
| Second name for a directory | the entry is removed | no |
| Link count wrong | set to the entries counted | yes |
| Attribute block reference count wrong | set to the inodes counted | yes |
| A group's free counts | set from the bitmaps | yes |

An indexed directory (`dir_index`) is checked as the linear directory it
also is. If it is changed, its index flag is cleared, as `ext2fs` does
(`e2fsck -D` can index it again). `/lost+found` is made with mode 0700, and
an entry added to it uses its direct blocks only.

### What they refuse

- **ext2:** an unknown `INCOMPAT` feature (extents, 64-bit, ...) means the
  volume is not ext2 as LeptOS knows it, so it is not checked (exit 8). An
  unknown `RO_COMPAT` feature allows `-n` only.
- **RatFS:** a superblock with any `features` bit, or a version other than
  8 to 11, is not checked (exit 8). An older volume is checked as version
  11 (a named pipe that holds data is cleared).

## Tests

`fscktest` and `ext2fscktest` (tests pack, run at boot) work on partition 4
of the in-memory disk image, which each serves with a `diskpart` of its
own. For each kind of damage they:

1. make a small volume with files in two levels of directories, a file
   past the direct blocks and a symbolic link;
2. damage it with raw block writes;
3. run the checker:
   - `-p` must fix the safe kinds (exit 1) and leave the rest (exit 4);
   - `-y` must then fix the rest (exit 1);
   - `-fn` must find nothing (exit 0);
4. read every file back and compare it.

| RatFS (`fscktest`) | ext2 (`ext2fscktest`) |
|---|---|
| a leaked block | a leaked block |
| a wrong free count | a wrong superblock free count |
| | a wrong group free count |
| an entry naming a free inode | an entry naming a free inode |
| an orphan | an orphan |
| | a wrong link count |
| | a wrong file type byte |
| a block claimed twice | a block claimed twice |
| a file's data taken for a pointer block | the same |
| a folder and a link never finished | |
| a pointer outside the data area | a pointer outside the volume |
| a wrong `..` | a wrong `..` |
| a damaged primary superblock | a broken `rec_len` |

Then each runs the real programs with the real server on the partition:

- the checker with `-y` must be refused while the server runs (exit 8);
- with `-fn` it must find nothing once the server has marked the volume
  clean;
- then the server is killed while the volume is in use. `-p` must repair
  what it left, `-fn` must then be clean, and the server must serve the
  volume again with the file it wrote.

**The referee.** During development, Linux's `e2fsck` judged the ext2
checker:

- on mkext2 images at block sizes of 1, 2 and 4 KiB, the two agreed on the
  counts;
- on 26 kinds of damage, made with `debugfs` and raw writes on images with
  1 KiB and 2 KiB blocks, `e2fsck -fn` found nothing after `fsck.ext2 -y`;
- on a volume made by Linux's `mke2fs`, the two agreed;
- on the SATA disk's partition 2, after a boot that repaired a simulated
  crash, the two agreed on the counts.

**Damage at random.** On 2026-12-31 both checkers repaired small volumes with
1 to 3 files' pointers and sizes overwritten at random (about 1500 volumes
of ext2 and 3000 of RatFS). Afterwards each volume was clean, and every
file that had not been damaged read back the same.

To repeat the comparison, cut the partition out of the disk image as
`docs/ext2.md` shows, then run `e2fsck -fn data.img` and
`build/tools/ext2fsck -fn data.img`.
