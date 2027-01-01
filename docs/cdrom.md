# CDs and DVDs

LeptOS reads CDs and DVDs in SATA drives and in USB drives, mounts a disc
when it is put in, makes ISO images of folders (`mkiso`), and writes them
to discs (`burn`).

## The pieces

| Piece | What it does | Where |
|---|---|---|
| `ahcid` | runs the SATA controller: the disk, and the CD/DVD drives (ATAPI: SCSI commands in a PACKET command); serves the drives on `ahci` | `src/user/programs/ahcid/`, `rat/ahci.h` |
| `satacd` | gives each SATA drive a block device, `cd0`..`cd3`; asks every 2 s what is in them | `src/user/programs/satacd/` |
| `xhcid` | USB drives (mass storage, SCSI over Bulk-Only Transport), next to sticks; asks each drive every 2 s what is in it | `src/user/programs/xhcid/stor.c` |
| `usbstor` | gives each USB drive a block device, `cd4`..`cd7` | `src/user/programs/usbstor/`, `rat/usb.h` |
| `isofs` | serves a disc's ISO 9660 filesystem, read-only | `src/user/programs/isofs/` |
| `disks` | mounts a disc (`disks automount cdN`) and ejects it (`disks eject cdN`) | `src/user/apps/disks/` |
| `mkiso` | an ISO image of a folder | `src/user/apps/mkiso/` |
| `imgdev` | an image file as a read-only block device, to mount it | `src/user/programs/imgdev/` |
| `burn` | writes an image to a disc; blanks a rewritable one | `src/user/apps/burn/` |

## A disc comes and goes

A drive's block device is there whether a disc is in or not: with none,
it answers `BLOCK_INFO` with 0 blocks. A disc's 2048-byte sectors are
served as four 512-byte blocks each, like every other disk.

Every two seconds the drive is asked what is in it (TEST UNIT READY):

- **ready**, or "unit attention, medium may have changed": a disc came.
  Its size is read (READ CAPACITY) and the drive's `medium` count goes
  up;
- "not ready, no medium" after a disc: it was taken out, and `medium`
  goes up too;
- "not ready, becoming ready": the disc is spinning up; it is asked again
  next time.

When `medium` changes, `satacd` or `usbstor` ends the drive's block device
and starts it anew. The `isofs` serving the old disc watches its device,
so it takes its mount away and ends: nothing goes on reading a disc that
is not there. For a disc that came, `disks automount cdN` starts an
`isofs`, and the desktop offers to open it in Files.

A read that meets "medium changed" fails (`RAT_ENOENT` from the SATA
drive, `RAT_EIO` from a USB one): the data would come from another disc
than the one the filesystem knows.

**Eject.** `disks eject cdN`, Files' **Eject**, or the Disks window's
**Eject**: the disc is unmounted (refused while a file on it is open),
the tray opens (START STOP UNIT), and the drive's device starts anew,
empty. The user at the screen may eject without a password: `satacd` and
`usbstor` run `disks eject` as root for them.

## The filesystem: ISO 9660

A disc's filesystem is ISO 9660, with names from one of three sets, in
this order:

- **Rock Ridge**: the real names, modes, owners, symbolic links and
  times, in SUSP entries on each directory record. What Unix-like systems
  write (`mkiso`, `xorriso`, `genisoimage -R`).
- **Joliet**: a second tree with names in UCS-2, up to 64 characters.
  What Windows writes.
- **ISO 9660**: short upper-case names. `;1` is taken off and the name
  lower-cased.

Without Rock Ridge every folder is `0555` and every file `0444`, root's.
With it the modes on the disc count. Nothing can be changed: every change
is `RAT_EROFS`. The volume is mounted at `/mnt/<volume id>`: the boot
ISO's is `LEPTOS`.

Not served: files of several extents (over 4 GiB: the first extent is
read), interleaved files, and a disc's later sessions.

## Making an image: mkiso

```
mkiso [-V LABEL] [-no-rock] [-q] -o IMAGE.iso FOLDER
```

The image carries three sets of names for the same files, so every
system finds one it reads:

- ISO 9660's own: level 2, up to 31 characters, `A-Z 0-9 _`, made unique
  in each folder (`a b.txt` and `a_b.txt` become `A_B.TXT;1` and
  `A_B~1.TXT;1`);
- Rock Ridge on the same records: the real names (up to 150 bytes),
  modes and owners, symbolic links and modification times, with the SP
  and ER entries readers look for;
- a Joliet tree.

`-no-rock` leaves Rock Ridge out. `-V` sets the label: `A-Z 0-9 _`, 32
characters at most; the folder's name if none is given. A file of 4 GiB
or more is left out, with a message.

The layout, in 2048-byte sectors: 16 empty, the primary volume
descriptor, Joliet's, the terminator; the path tables; the folders of
each tree; then the files, which both trees share.

A record has no room for a long name and a long target together (names
up to about 190 bytes are kept whole). A link whose target does not fit
becomes an empty file, and `mkiso` says so.

**Checking an image before it is burned:**

```
$ mkiso -V PHOTOS -o /tmp/photos.iso ~/Photos
$ sudo imgdev /tmp/photos.iso img0 &
$ sudo isofs img0 iso-img0 &             (mounted at /mnt/PHOTOS)
```

`imgdev` ends when its device is ejected (`BLOCK_EJECT`), and `isofs`,
which watches it, takes its mount away.

## Writing a disc: burn

```
burn info  cdN                        the drive, the discs it writes, the disc in it, its room
burn blank [-full] cdN                erase a CD-RW or DVD-RW (quick: just the table of contents)
burn write [-speed N] [-dummy] [-verify] [-noeject] [-q] cdN IMAGE.iso
```

`burn` speaks to the drive in the drive's own command set, the SCSI
MultiMedia Commands (MMC), one command at a time through the drive's
block device (`BLOCK_SCSI`, below). For each kind of disc:

| Disc | How it is written |
|---|---|
| CD-R, CD-RW | Track At Once: the write parameters page (one data track, Mode 1, no next session), WRITE(10)s from the track's next writable address, SYNCHRONIZE CACHE, CLOSE TRACK, CLOSE SESSION. The disc is closed: it reads anywhere. A track is at least 300 sectors: a smaller image is followed by zeros |
| DVD-R, DVD-RW (sequential) | the same, written incrementally |
| DVD+R | written, the track closed, the disc finalized |
| DVD+RW, DVD-RAM, DVD-RW (restricted overwrite) | written over from sector 0 (a new DVD+RW is formatted first), then SYNCHRONIZE CACHE |

Blu-ray discs are not written.

The disc must be blank, or overwritable. A CD-RW or DVD-RW with something
on it is blanked first (`burn blank`). A mounted disc is refused: `sudo
disks unmount /mnt/LABEL` first. A blank disc is never mounted, so this
only matters for one being blanked.

- `-dummy`: the drive goes through it all with the laser off, and the
  disc stays blank (CD-R/RW, DVD-R/RW).
- `-verify`: the disc is read back and compared with the image.
- `-speed N`: N x, as near as the drive can.
- `-noeject`: the tray stays shut. The drive is left alone for 15 s
  after `burn`'s last command, and then the new disc is found and mounted.

Exit codes: 0 done; 1 usage or a failure; 2 no such drive, or no disc;
3 the disc cannot be written (pressed, or not blank); 4 the drive is
busy (mounted); 5 the image does not fit; 6 the drive refused a write, or
the verify found a difference.

```
$ sudo burn info cd4
cd4: ASUS SDRW-08U9M-U
  reads and writes: CD-ROM, CD-R, CD-RW, DVD-ROM, DVD-R, ...
  the disc: CD-R, blank
  room for: 359846 sectors (702 MiB)
$ sudo burn write -dummy cd4 /tmp/photos.iso     (a rehearsal: the disc stays blank)
$ sudo burn write -verify cd4 /tmp/photos.iso
```

(The drive in this example is made up: `burn` has not run on a real
drive yet. See Limits.)

## Drive commands: BLOCK_SCSI

A drive takes its commands through the block protocol (`rat/block.h`):
`BLOCK_SCSI` carries one SCSI command (up to 16 bytes, an ATAPI drive
takes 12), its direction, and up to 8 KiB of data. The reply carries the
status, the sense (key, ASC, ASCQ) and the data that came. `satacd`
passes it to `ahcid`, which sends it in an ATAPI PACKET; `usbstor` passes
it to `xhcid`, which sends it over Bulk-Only Transport.

Only root sends drive commands. While another process holds the drive's
claim (a mounted disc's `isofs`), only commands that just ask go through
(`block_scsi_asks`: INQUIRY, GET CONFIGURATION, READ DISC INFORMATION,
READ TRACK INFORMATION, READ CAPACITY, MODE SENSE...). So `burn info`
works on a mounted disc, and nothing writes under a filesystem.

While commands come, and for 15 seconds after the last, the driver does
not ask the drive what is in it. During a burn the drive answers "not
ready, long write in progress", which would look like a disc taken out.

## Testing

- **VirtualBox**: the test machine has a DVD drive on SATA port 0 with
  the boot ISO in it, so every file on the disc has a twin in
  `/proc/boot`. `cdtest` checks:
  - the drive and disc listed, `cd0` the disc's size, writes refused;
  - mounted at `/mnt/LEPTOS`, iso9660 on `cd0`, Rock Ridge names;
  - files that read the same as `/proc/boot`'s, read-only, a pack that
    verifies;
  - the drive commands and `burn info`; `burn write` refused when
    mounted and with no disc;
  - eject refused while a file is open, then the tray opens.
- **QEMU** (WSL): a USB drive with the boot ISO (`usb-bot` with a
  `scsi-cd`). `usbtest` checks `cd4` in the same way, and that `burn
  write` on a pressed disc is refused (3). Then the monitor swaps the disc
  (`change`, `eject -f`), and it is mounted and unmounted.
- **mkisotest** (boot) makes an image of a folder of hard cases:
  - long and UTF-8 names, two names that clash in ISO 9660's form;
  - 40 records spanning sectors, 9 levels of folders, links, a `0600`
    file.

  It mounts the image through `imgdev` and `isofs` and compares every
  file, then does the same with Joliet only. On the build machine,
  `xorriso` extracts the image identical to the folder (`diff -r`).

## Limits

- **Burning has not been tried.** Neither VirtualBox nor QEMU has a drive
  that writes, so blanking, writing, closing and verifying have not run
  against a real drive. Try `burn write -dummy` first on a real one.
- No audio CDs (reading or writing), no multisession discs (a later
  session is not read, and none is added), no Blu-ray writing.
- `isofs` reads files of one extent only (up to 4 GiB).
- A drive on an IDE controller is not driven (QEMU's default CD drive is
  IDE).
