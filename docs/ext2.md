# ext2 on LeptOS

LeptOS reads and writes ext2, the classic Linux filesystem, as a **data
volume**: a disk area other systems can read too. The system itself stays on
RatFS (`docs/ratfs_spec.md`), which is small enough to trust as the root.
ext2 is there for capacity and for sharing; `docs/ratfs_vs_ext2.md` compares
the two.

None of it is borrowed code. The server (`ext2fs`), the formatter
(`mkfs.ext2`, and `mkext2` on the build machine), the checker (`fsck.ext2`,
and `ext2fsck` on the build machine) and the partition server (`diskpart`)
are LeptOS's own, written from the on-disk format. Linux's e2fsprogs serve
only as the referee during development: `e2fsck` must find what LeptOS wrote
clean, and agree with what `fsck.ext2` repaired.

## Where volumes appear

A volume mounts itself under `/mnt` when its server starts, under the first
of these names that is free:

1. its label (`/mnt/data`); `/`, control characters and a leading dot
   become `_`;
2. else its UUID (`/mnt/20261e37-a67f-4925-b81b-4d8231f589be`);
3. else the name of the partition it lives on (`/mnt/part1`).

A clash adds `-2`, `-3` and so on. A RatFS on a partition has no label or
UUID, so it takes the partition's name. `/etc/fstab` does not list these
volumes: the servers mount themselves (`src/user/lib/automount.c`), and
`ls /mnt` shows them.

On a standard boot:

| Path | What | Where |
|---|---|---|
| `/mnt/data` | ext2, labelled `data` | the disk's partition 2 (made by diskinit) |

Started with the boot tests (GRUB: Tests, Boot tests), three more:

| Path | What | Where |
|---|---|---|
| `/mnt/ext2test` | ext2, a small test volume with files | partition 2 of the RAM disk image |
| `/mnt/fresh` | ext2, formatted at every boot by LeptOS's `mkfs.ext2` | partition 3 of the RAM disk image |
| `/mnt/part1` | RatFS, a second one | partition 1 of the RAM disk image |

The RAM disk image is a GRUB module; whatever is written there is gone at the
next boot. `/mnt/data` is on the disk and stays. Volumes on other disks and
USB sticks mount themselves too (`docs/usb.md`).

## The disk layout

A blank disk (its first MiB and its end all zeros) is laid out once, at its
first boot, by `diskinit`. It gets a GPT. Two of its partitions matter here;
the other three are for starting from the disk (`docs/install.md`, "The
disk"):

| Partition | Type | Where | Size | Contents |
|---|---|---|---|---|
| 1 | LeptOS root | after the boot partitions | `rootsize=`, else 10% of the disk but at least 1 GiB | the RatFS root, formatted at that size and filled from the RAM drive |
| 2 | Linux | after partition 1 | the rest of the disk | ext2, labelled `data`, a random UUID |

**The root's size** is the user's choice, made once, when the disk is laid
out. diskinit runs before there is a screen or a keyboard, so it cannot ask.
The choice is given on the kernel's command line in GRUB, as a share of the
disk or as a size:

```
load_ratkernel rootsize=25%
load_ratkernel rootsize=8G        # also 512M; a bare number is MiB
```

The LeptOS entry in `src/boot/grub.cfg` gives the example in a comment. To
use it, add it to `load_ratkernel` there, or edit the entry once at the GRUB
menu (`e`) before the first boot of a new disk. Whatever is asked for, partition 1 is
never smaller than what the RAM drive holds plus 16 MiB. If partition 2 would get less than 16 MiB,
partition 1 takes the whole disk but the boot partitions.

**Filling it.** diskinit formats partition 1 with the RatFS library
(`src/user/lib/ratfs/`) at its full size, with a journal as the RAM drive
has. It then copies the
RAM drive's tree into it file by file, with modes, owners and symbolic links.
A backup superblock goes into the partition's last sector. Disks laid out
before this change (a 48 MiB RatFS in a 256 MiB partition) keep working as
they are; a new disk gets the new layout.

The partition table is written last: until it is there, the disk still reads as blank and
the next boot starts again, so an interrupted layout never leaves half a disk.
A disk too small even for partition 1 gets RatFS from sector 0, as before
partitions.

Other disks are left alone:

- A disk with an MBR and the same partitions (the layout before this one):
  used as it is.
- RatFS at sector 0 (the layout before partitions): kept as it is, as the
  root, without an ext2 volume. To get the new layout, give the VM a new
  disk.
- Anything else (someone else's partitions, a filesystem LeptOS does not
  know): untouched. The system then runs from the RAM drive.

At boot the kernel starts `diskpart` for partitions 1 and 2 of `"disk"` (as
`disk1` and `disk2`). `fsck.ratfs -p` checks `disk1` if it was not left
clean, then `fs` mounts it as the root when the disk has this layout, else the
whole disk or the RAM drive, as before. In `/kernel/launch.list`,
`fsck.ext2 -p disk2` checks partition 2 in the same way, and then
`ext2fs disk2 ext2data` serves it.

`diskpart <device> <n> <name>` serves partition `n` of any whole-disk block
device under its own name, checking every request against the partition's
bounds. A file server on top cannot reach past its partition.

## What the server takes

`ext2fs <device> <name>` serves one volume.

| | |
|---|---|
| Revisions | 0 and 1 |
| Block sizes | 1, 2 and 4 KiB |
| Inode sizes | any (128, 256, ...); the bytes past the first 128 are left as they are |
| Features it writes | `filetype`, `sparse_super`, `large_file` |
| Features it serves as they are | `dir_index` (an indexed directory reads as the plain directory it also is), `ext_attr` (attribute blocks are kept, and freed by reference count), `resize_inode` (its reserved blocks are never touched), `has_journal` with a clean journal (an unmounted ext3, used as ext2) |
| Other `RO_COMPAT` features | served read-only (`RAT_EROFS` on any change) |
| Other `INCOMPAT` features | not served: an ext3 with a journal to replay, ext4 (extents, 64bit, ...) |
| Volume size | the format's 32-bit block numbers: 16 TiB with 4 KiB blocks, 4 TiB with 1 KiB |
| File size | the indirect tree's limit: about 16 GiB with 1 KiB blocks, 2 TiB with 4 KiB |
| Names | 255 bytes a component; a whole path is 255 bytes in the file protocol |
| Hard links | up to 32000 a file |

What it does:

- Everything the file protocol asks (`src/include/rat/fs.h`): open,
  read, write, append, truncate to any length, list, stat, mkdir, delete,
  rename (replacing a file or an empty directory; directories move with
  their `..`), hard links, symbolic links (under 60 bytes in the inode,
  longer ones in a block), chmod, chown, utimes, statfs.
- Permissions as on RatFS: owner, group and others, the sticky bit on
  shared directories, root may do anything. uid and gid are 32-bit.
- Times: mtime and ctime as files change. Access times are not updated (as
  Linux's `noatime`).
- Allocation from the group bitmaps: a new inode near its parent's group, a
  file's blocks near its inode. The free counts in the groups and the
  superblock are kept exact; the 5% kept for root is enforced.
- Changing an indexed directory clears its index flag, as old ext2 drivers
  do. The directory stays correct; `e2fsck -D` can index it again.
- Named pipes: `mkfifo` makes them, and their bytes go through the pty
  service.
- Devices and sockets made elsewhere are listed (as files) but cannot be
  opened, and LeptOS makes none.

### Writing safely

There is no journal. Instead:

- **A request is on the disk before it is answered.** The blocks it changes,
  superblock and group descriptors included, collect in a 64-block cache and
  are written when the request is done. When a write returns, its data is
  stored: the same promise RatFS makes (`fsync` has nothing left to do).
- **A crash in the middle of a request.** Its blocks go out together at the
  end: first the new blocks (what they hold), then the inodes and bitmaps,
  then the directories. So a crash while they are being written can leave
  part of one change, but nothing that points at a block not yet written:
  a leaked block or inode, or a wrong free count. `fsck.ext2 -p` repairs
  all of these, at the next boot (and so would `e2fsck`). Requests already
  answered are whole.
- **The clean flag.** The superblock's state says "in use" from just before
  the first change, and "clean" again after 2 seconds without requests. A
  volume that was idle when the machine stopped is clean for `e2fsck` and
  for Linux, which then mount it without a check. A volume that arrived
  unclean stays marked unclean: only a checker (`fsck.ext2`, or Linux's
  `e2fsck`) may call it clean.
- Each mount adds one to the mount count and sets the mount time.
- **The claim.** `ext2fs` claims its device (`BLOCK_CLAIM`), so nothing else
  writes to it while it runs, not even a checker.

## mkfs.ext2

```
mkfs.ext2 [-f] [-b block_size] [-L label] [-i bytes_per_inode] <device>
```

Formats a block device (a partition, such as `disk2` or `part3`); root
only. It refuses a device that holds a filesystem it knows the look of
(also NTFS, XFS, LVM, LUKS and the like: `lib/blkprobe.h`) or a partition
table, unless given `-f`: all on it is lost. A device with something mounted
from it is refused with `-f` too. The primary superblock is written last, so
a format cut short does not look like a volume. Without options it picks:

| Volume | Block size | One inode per |
|---|---|---|
| under 512 MiB | 1 KiB | 4 KiB |
| under 16 GiB | 4 KiB | 16 KiB |
| larger | 4 KiB | 64 KiB |

5% of the blocks are kept for root. The volume gets a random UUID, the
features `filetype`, `sparse_super` and `large_file`, 128-byte inodes, and a
`lost+found` of 16 KiB (as `e2fsck` likes it).

The formatter is one freestanding C file (`src/user/lib/ext2/ext2fmt.c`)
built three times: into `/bin/mkfs.ext2`, into `diskinit` (for the data
partition), and into `tools/mkext2`, which makes the build's test volume and
can add files to it:

```
mkext2 [-b block_size] [-L label] [-i bytes_per_inode] image size[K|M] [item ...]
    path[:mode[:uid[:gid]]]=hostfile    a file
    path/[:mode[:uid[:gid]]]            a directory
    path@target                         a symbolic link
```

## fsck.ext2

```
fsck.ext2 [-n | -p | -y] [-f] <device>
```

Checks an ext2 volume and repairs it, in e2fsck's passes and with its exit
codes. `-n` (the default) only reports. `-p` fixes what an interrupted server
leaves behind. `-y` fixes everything. `-f` checks a volume that says it is
clean. It runs at boot on `disk2`. To repair a volume by hand, its `ext2fs`
must not be running: `fsck.ext2` claims the device first, and gives up on one
in use. The checker is one freestanding C file
(`src/user/lib/ext2/ext2fsck.c`), also built as `tools/ext2fsck`, which checks
the build's ext2 images. `docs/fsck.md` describes both checkers: the passes,
the repairs, the claim and the tests.

## Sharing the disk with Linux

The data volume is an ordinary ext2 partition; Linux mounts it with no
options. With the VM shut down (or the volume idle for 2 seconds, so it is
clean):

- **Another VM:** attach the same `.vdi` to a Linux VM as a second disk and
  `mount /dev/sdb2 /mnt`.
- **WSL or a Linux host:** convert the disk to a raw image and cut the
  partition out at its first sector, which `fdisk -l` shows:

  ```
  VBoxManage clonemedium disk leptos.vdi leptos.raw --format RAW
  fdisk -l leptos.raw           # partition 2: START and SECTORS
  dd if=leptos.raw of=data.img bs=512 skip=START count=SECTORS
  e2fsck -fn data.img
  sudo mount -o loop data.img /mnt
  ```

  Changes made there go back with the reverse: `dd ... seek=START
  conv=notrunc`, then `VBoxManage convertfromraw`.

Linux may write things LeptOS then serves as described above: an indexed
directory, attribute blocks, 256-byte inodes. Do not let it turn the volume
into ext3 or ext4 (`tune2fs -j`, `-O extents`): LeptOS would then refuse it.

## Tests

`ext2test` (tests pack, run at boot) checks it all:

- **Reading** `/mnt/ext2test`, a volume the build makes with `mkext2`:
  a 349 KB file byte for byte (through double-indirect blocks), stat times
  and link counts, owners and modes, a 200-byte name, symbolic links,
  statfs and the consistency check by path.
- **Writing** in its `tmp/`: 300 KiB into the double-indirect blocks read
  back (exactly 303 blocks used), append, truncate both ways, mkdir and
  rmdir, renames (replacing, moving a directory), hard and symbolic links,
  utimes, chmod, chown, a directory growing a block. All of it is removed
  again, and the free counts end where they began.
- **mkfs.ext2** on LeptOS: `/mnt/fresh`, formatted this boot, takes a file.
- **The SATA data volume**: one line per boot in `/mnt/data/boots.txt`, and a
  tree (a big file, a cut one, a hard link, a symlink, a moved directory)
  that the next boot finds intact.

`ext2fscktest` checks `fsck.ext2`: eleven kinds of damage, each repaired; the
claim; and a killed `ext2fs` whose volume the next check repairs
(`docs/fsck.md`).

During development, `e2fsck -fn` and `debugfs` in WSL judged the results:
mkext2's images at all three block sizes, and the SATA volume after LeptOS
had written to it over several boots, were clean; a volume made by Linux's
`mke2fs` (256-byte inodes, `resize_inode`, `ext_attr`, an indexed directory)
passed every ext2test check.

## The file protocol grew for it

ext2 stores more than RatFS, so the file protocol (`src/include/rat/fs.h`)
gained, for every filesystem:

- 64-bit sizes, the link count, and atime, mtime and ctime in every stat;
- names of up to 255 bytes;
- `FS_LINK` (hard links) and `FS_UTIMES` (set times, by path or handle);
- `FS_TRUNCATE` to any length, not only 0;
- `FS_STATFS` sent to the filesystem that owns a path (each mount answers
  for itself);
- the errors `RAT_ENAMETOOLONG`, `RAT_EXDEV` (rename or link across two
  filesystems), `RAT_EROFS` and `RAT_EMLINK`.

RatFS answers what it can: one link, the modification time for all three
(since its version 11), and `RAT_EPERM` for a hard link. The POSIX layer passes it all on
(`stat`, `link`, `utimes`/`utimensat`, `truncate`, `statvfs`), so ported
programs see real times and link counts on ext2.
