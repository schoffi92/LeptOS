# FAT and exFAT

USB sticks, memory cards and cameras come formatted as FAT32 or exFAT,
and every other system reads them. LeptOS reads and writes FAT12, FAT16,
FAT32 and exFAT with **`fatfs`**, a filesystem server like `ext2fs`, and
formats them with **`mkfs.fat`**. The FAT code itself is ChaN's
[FatFs](http://elm-chan.org/fsw/ff/) (R0.16), vendored unmodified in
`third_party/fatfs` (checksums in `third_party/README.md`).

## The pieces

- **`third_party/fatfs/`**: FatFs as it is published.
- **`src/user/lib/fatfs/`**: its configuration (`ffconf.h`: long names in
  UTF-8, exFAT, `f_mkfs`, one volume per process, no locking) and its disk
  layer (`diskio.c`): 512-byte blocks through the block protocol
  (`rat/block.h`), and FAT's local times converted with the system's time
  zone.
- **`fatfs`** (`src/user/programs/fatfs/`) serves one volume on one block
  device with the file protocol every LeptOS filesystem speaks
  (`rat/fs.h`), and mounts itself at `/mnt/<label>`, or `/mnt/<device>`
  for a volume without a label.
- **`mkfs.fat`** (`src/user/programs/mkfs.fat/`) makes an empty volume
  with FatFs's `f_mkfs`.
- **`disks`** starts `fatfs` for a FAT or exFAT partition it finds
  (`disks mount`, `disks automount`), and formats one (`disks new` and
  `disks format` with `fat` or `exfat`).

## What FAT has not, and what LeptOS makes of it

FAT was made for DOS. A Unix-like system needs more than it keeps:

| Unix has | FAT has | `fatfs` serves |
|---|---|---|
| owners, groups | nothing | everything belongs to one user: the one given when the server starts (a plugged-in stick: whoever is at the screen) |
| permissions | a read-only attribute | files `rw-r--r--`, folders `rwxr-xr-x`; the owner's `w` bit is the read-only attribute, the other bits are not kept |
| links | nothing | symbolic and hard links are refused (`RAT_EPERM`) |
| three times | a modification time, 2-second steps, local time | the modification time, converted with the system's zone; access and change times read as it |
| inode numbers | nothing | a number made from the path, stable while the name is |
| any byte but `/` in a name | no `\ : * ? " < > \|`, no control characters; case does not count | those are refused (`RAT_EINVAL`); `readme.TXT` and `README.txt` are one file |

A **read-only** file (the attribute set by `chmod a-w`, or by another
system) cannot be written, by root either (`RAT_EACCES`). Deleting it is
the folder's business, as on Unix: it goes.

**Who owns a stick.** `fatfs <device> <name> session` gives the files to
whoever is at the screen, asked anew for each request: a stick plugged in
before anyone logs in becomes the user's who does. `fatfs <device> <name>
<uid> [<gid>]` gives them to one user. With neither they are root's.
Only the owner and root change anything.

## Writing, and a crash

Every request is on the disk before it is answered: each write is
followed by `f_sync`, and FatFs writes the folders and the FAT as it
changes them. So a stick pulled out without ejecting has everything that
was answered.

FAT has no journal, and LeptOS has no checker for it yet. A crash in the
middle of a change can leave lost clusters (space marked used that no
file has); Windows' `chkdsk` or Linux's `fsck.fat` give them back. A
rename over an existing file is two steps on FAT (delete, then rename): a
crash between them loses the old file.

FAT32 files end at 4 GiB - 1 byte (`RAT_ENOSPC` past it); exFAT's do not.

A **write-protected** stick or card (a switch on its side): the first
refused write tells the disk layer, which then reports the medium
protected (`RAT_EROFS`), and files open for reading only.

## Formatting

```
mkfs.fat [-t fat|fat32|exfat] [-L LABEL] [-f] DEVICE

  -t fat     FAT12, FAT16 or FAT32, whichever suits the size (the default)
  -t fat32   FAT32 (at least about 33 MiB)
  -t exfat   exFAT: files over 4 GiB, big cards
  -L LABEL   the volume's label, at most 11 characters: its folder in /mnt
  -f         even if the device holds a filesystem now
```

The volume fills the device with no partition table inside it: the
device is normally a partition (`usb0p1`). `mkfs.fat` claims the device
while it writes, so nothing mounted can be under it. Without `-f` it
refuses a device that holds any filesystem it recognises, or a partition
table. What was at the device's start and end is wiped first, so the old
filesystem is not found there afterwards. Root only.

`disks format usb0p1 fat PHOTOS` and the Disks window's **Format...** do
the same, and mount the new volume. `disks new usb0 rest exfat` makes a
partition first (type 0x0C, or 0x07 for exFAT, on an MBR; Microsoft's
basic data type on a GPT).

## Testing

`fattest` (boot, root) formats partition 4 of the test disk (4 MiB) with
`mkfs.fat` and checks it through `fatfs`: FAT (FAT12 at that size)
labelled `FATTEST`, mounted at `/mnt/FATTEST`; a long name written in
pieces and read back, and by another case (one file); a write past the
end leaves zeros; truncating; renaming and deleting an open file; a UTF-8
name; a name FAT forbids; the read-only attribute as the `w` bit; the
modification time; `statfs`; links refused; unmounting and mounting
again. Then exFAT: made, mounted at `/mnt/part4` (no label), a file
written and read back. `usbtest` (QEMU) formats a whole stick with
4096-byte sectors as FAT (no partition table), mounts it
with `disks automount`, and checks that a file written there reads back
and is root's, since no one is at the screen during the boot tests.

## Limits

- No checker (`fsck.fat`): use another system's.
- No FAT journalling (FAT has none) and no TRIM.
- One volume per server, one request at a time.
