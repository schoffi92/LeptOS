# Installing LeptOS

LeptOS boots from its ISO (a CD in a VM, or a USB stick) and runs from
memory or from a disk. **Installing** makes a disk start LeptOS by itself,
with no ISO: GRUB goes on the disk, and a small boot partition holds the
kernel and its modules. The installer copies the system that is running,
so what is installed is exactly what was booted.

The ISO and an installed disk both start with **UEFI** and with a **BIOS**
(on a PC: "Legacy" or "CSM" boot). With UEFI, **Secure Boot must be off**:
LeptOS's GRUB is not signed, so a firmware with Secure Boot on refuses to
start it and shows its own message (LeptOS never runs, so it cannot say
why).

## In VirtualBox

1. Make a VM with the ISO in its optical drive and a disk on its SATA
   (AHCI) or NVMe controller, and boot the ISO's first entry, "LeptOS".
   The VM may use BIOS or EFI firmware (System, "Enable EFI"). A blank
   disk is laid out by itself on that first boot (`diskinit`): the root,
   a boot partition, an ext2 data volume and the partitions GRUB needs
   (see [The disk](#the-disk)).
2. Double-click **Install LeptOS** on the desktop, then **Find disks**. It
   asks for a password: installing runs as root (through sudo). On the disc
   the user is `jack` and the password is `jack`; the prompt says so.
3. Pick the disk. Below it are the apps that come with the system, each
   with a box: untick the ones not wanted (Doom is 8 MiB, say). The two
   test packs, Self-tests and Greet, start unticked; the total size is
   shown under the list. See [Packs](#packs).
4. Press **Install**. On a LeptOS disk the installer asks once and then
   writes only what starts the system (the boot partition and GRUB) and
   puts the ticked apps into the root; the other files on the disk stay.
5. Remove the ISO from the VM and restart. The disk starts LeptOS, with
   the apps that were ticked and no others, and asks who you are: see
   [The first start](#the-first-start). An app left out can be added
   later from the ISO: boot it with the disk attached ("LeptOS" takes the
   installed disk as its root) and run `sudo pkg install
   /proc/boot/<name>.lapp`; it stays on the disk.

VirtualBox's BIOS cannot start a VM from an NVMe disk; its EFI can. An
installed NVMe disk therefore needs "Enable EFI" in VirtualBox.

### The first start

The disc's accounts (`jack`, `daisy`, `guest`) and their known passwords are
for trying LeptOS. A new system does not keep them: before its first login
screen it shows **Welcome to LeptOS** and asks for

- the language and the keyboard layout. Both count at once, on that very
  screen, so the password is typed on the keyboard you will use. People
  added later start with the same (`/etc/skel/.config`);
- your name, the name to log in with (made from the first, and yours to
  change), and a password, twice.

**Create the account** makes you the system's administrator: you may use
`sudo`, install apps and add other people (Settings, Users). `jack` becomes
your account, with the settings and icons the disc had; `daisy` and `guest`
are removed; nobody is logged in by themselves any more. If the power goes
while it works, the next start does the rest.

How it works: `leptinstall` writes the empty file `/etc/firstrun` when the
accounts on the disk still have the disc's passwords. The greeter finds it,
shows the screen, calls `users_first` (`lib/users.c`) and deletes the file.
Installing again on a system whose passwords were changed leaves its
accounts alone.

### A disk that is not LeptOS's

A disk with another system on it is never touched by itself. To install
over it:

1. Boot the ISO's entry **LeptOS from RAM, disks untouched (to install over
   a disk)**. It passes `root=ram`: the system runs from memory and no disk
   is in use.
2. In Install LeptOS, pick the disk. The installer shows what is on it and
   asks you to type the disk's size in MiB (the number in the list): only
   that number erases it.

The installer never erases the disk the system is running from; it says to
use the "from RAM" entry instead.

## On a PC

1. Write `build/ratkernel.iso` to a USB stick as a raw image (`dd` on
   Linux, Rufus in "DD image" mode on Windows). `grub-mkrescue` makes a
   hybrid ISO that boots from a CD and from a stick, with UEFI or a BIOS.
2. In the firmware setup (often F2 or Del at power-on): turn **Secure Boot
   off**, and pick the stick in the boot menu (often F12, F11 or Esc). Its
   UEFI entry and, if the firmware has a CSM, its legacy entry both work.
   A USB keyboard and mouse work (xHCI, `docs/usb.md`); so do PS/2 ones.
3. Pick "LeptOS from RAM, disks untouched" unless the disk is blank, then
   Install LeptOS as above. LeptOS sees every SATA disk (`sata0`,
   `sata1`, ...) and every NVMe SSD (`nvme0`, `nvme1`, ...).
4. Restart without the stick. The firmware starts the disk by itself: it
   finds `EFI/BOOT/BOOTX64.EFI` on the disk's EFI System Partition, the
   path firmware looks for on any disk. If it does not, pick the disk in
   the boot menu.

The installer adds no entry to the firmware's own boot list (that would
need the firmware's runtime services, which LeptOS does not use), so the
firmware shows the disk by its name, not as "LeptOS".

This path has been tried in VirtualBox (BIOS and EFI, SATA and NVMe) and
in QEMU with OVMF, not yet on a real PC. See [Trying a real PC](#trying-a-real-pc).

## The installer

The window runs `/sbin/leptinstall` and shows what it prints. The command
can be used directly, as root:

| Command | What it does |
|---|---|
| `leptinstall list` | every disk: its size and what is on it, and "in use" for the disk the system runs from |
| `leptinstall packs` | the application packs that come with the system: name, version, size, title |
| `leptinstall install <disk>` | on a blank or LeptOS disk: lays a blank one out, then writes the boot partition and GRUB |
| `leptinstall install <disk> --erase <MiB>` | on any disk, one with LeptOS too: erases it and installs. What is mounted from it is unmounted first; the disk the system runs from is refused. `<MiB>` must be the disk's size as `list` shows it |
| `... --packs <a,b,...>` | with `install`: the packs to install, by name, or `all` or `none`. Without it, all but the test packs, `tests` and `greet` |
| `... --name <name>` | with `install`: the computer's name (`/etc/hostname`, [networking.md](networking.md)). Without it, the name the running system has on its drive. A LeptOS disk that is not the running system's keeps its root, and its name |
| `leptinstall list --packs [--lang <ll>]` | `list`, then a line `packs` and what `packs` says, titles in that language: the window reads both with one password |
| `leptinstall update <disk>` | a LeptOS disk: the boot partition and GRUB again, from the running system. Like `install`, it refuses a disk whose root is another version: [upgrading.md](upgrading.md) |

### The machine's ID

`/etc/machine-id` names the installation: 128 random bits as 32 lowercase
hex digits and a newline (Linux's form, systemd's `machine-id(5)`), with
the bits of a version-4 UUID. It is 0444, root's, and never changes. The
installer writes a fresh one on the disk it installs, never the live
system's; `init` writes one at any boot that finds none (a live system,
whose root is in memory, gets a new one each time). libgame gives it as a
UUID (`lgame_machine_id`, [games.md](games.md)) and libc's `gethostid`
returns its first 8 digits ([posix.md](posix.md)). Nothing sends it
anywhere.

### Packs

The ISO's application packs are boot modules, which its registry names
as `/proc/boot/<name>.lapp`. An installed disk loads none of them: each
pack chosen with `--packs` is checked (`pkg verify`: signed by a trusted
key) and copied into the root's `/var/lib/pkg`, as `pkg install` does;
the others are left out, and their launchers leave the desktop. On a
disk whose root is the running system's (the ISO's "LeptOS" entry on a
disk it laid out, or on LeptOS's), this goes through `pkg` and the
registry while the system runs; with `--erase`, or on a blank disk from
RAM, the packs go into the new root as it is made. Packs installed with
`pkg` otherwise are not touched. `update` keeps the root's packs, and
moves any it still has from `/proc/boot` (a disk installed before packs
were chosen) into `/var/lib/pkg`. A pack left out can be installed later
from the ISO: `sudo pkg install /proc/boot/<name>.lapp`.

What `list` says:

| Text | Meaning |
|---|---|
| `blank` | nothing on it: its first MiB and its last sectors are all zeros |
| `LeptOS (GPT: starts with UEFI or a BIOS)` | layout 3, the current one |
| `LeptOS (MBR: starts with a BIOS only)` | layout 2, from before; installed on and updated as it is |
| `LeptOS without boot partitions` | a GPT disk too small for them; erase to reinstall |
| `LeptOS from before the installer` | layout 1: no boot partition |
| `LeptOS without partitions` | RatFS from sector 0 (the first layout) |
| `something else ...` | another system's disk: its partition types, "GPT partitions", or the filesystem on all of it. Also a disk whose contents are not known ("no partition table") |

`install` over a LeptOS disk and `update` change only what starts the
system: the boot partition, and GRUB (on a GPT disk also the EFI System
Partition). The kernel and the boot modules become the running ones, but
the files in the root (the programs in `/bin`, the installed packs, home
folders) stay as they were. For a fresh root, install from RAM with
`--erase`, or tick **Erase it and install fresh** in the window; that is
also how an MBR disk becomes a GPT disk that UEFI can start.

On an erase, the installer claims the whole disk (`BLOCK_CLAIM`), so
nothing else can write to it meanwhile, and writes sector 0 last: a disk
whose install was cut short does not look like LeptOS.

## The disk

Layout 3, a GPT disk (what new disks get). The partition numbers keep
their meaning from layout 2, so the root is always partition 1 and data
partition 2; on the disk they lie in the order 5, 4, 3, 1, 2.

| Where | What |
|---|---|
| sector 0 | the protective MBR: GRUB's `boot.img` code, the disk's signature (byte 440), one partition of type `0xEE` covering the disk |
| sectors 1-33 | the GPT: its header and 128 entries (a copy is in the last 33 sectors) |
| partition 5, from sector 2048 | BIOS boot, 1 MiB: GRUB's `core.img`, for a BIOS |
| partition 4 | the EFI System Partition, FAT32 labelled `LEPTESP`, 128 MiB: `EFI/BOOT/BOOTX64.EFI`, GRUB for UEFI |
| partition 3 | the boot partition, ext2 labelled `LEPTBOOT`, 256 MiB: `/boot/<version>/` (the kernel and the modules), `/boot/grub/grub.cfg` |
| partition 1 | the root, RatFS, of LeptOS's own type (`4e39068f-71c6-49fd-8b80-aedb4b108939`): 10% of the disk, at least 1 GiB, or what `rootsize=` says (`docs/fsck.md`) |
| partition 2 | the data volume, ext2 labelled `data`, the rest of the disk (`/mnt/data`, `docs/ext2.md`) |

On a disk too small for the boot partitions and a 1 GiB root, the root
takes what is left after them, and there is no data partition.

Layout 2, an MBR disk (still installed on, updated and booted with a
BIOS):

| Where | What |
|---|---|
| sector 0 | the MBR: GRUB's `boot.img` code, then the partition table (signature at byte 440) |
| sectors 1 to ~300 | GRUB's `core.img`, before the first partition |
| partition 1, from sector 2048 | the root, RatFS (type `0x7F`) |
| partition 3 | the boot partition, `LEPTBOOT`, 256 MiB, active |
| partition 2 | the data volume, the rest of the disk, up to 2 TiB |

The libraries that read and write these are `src/user/lib/parttable` (MBR
and GPT, with the GPT's checksums and its backup copy) and
`src/user/lib/fat32` (a FAT32 volume holding a few files);
`src/user/lib/install` has the layouts. `diskpart` serves any MBR or GPT
partition as a block device.

### How it boots

With a BIOS:

1. The BIOS runs `boot.img` in sector 0, which loads `core.img`: from the
   BIOS boot partition on a GPT disk, from sector 1 on an MBR disk.
2. `core.img` carries a three-line config (`src/boot/grub-early.cfg`): find
   the partition labelled `LEPTBOOT` (partition 3 of the disk it started
   from, first) and read its `grub.cfg`. That config runs in GRUB's rescue
   parser, which is why it has no comments.

With UEFI:

1. The firmware reads the EFI System Partition's FAT32 and starts
   `EFI/BOOT/BOOTX64.EFI`, GRUB for UEFI.
2. Its prefix is `(,gpt3)/boot/grub`: partition 3 of the disk it was
   started from. It reads `grub.cfg` there, the same file the BIOS's GRUB
   reads. With LeptOS on two disks, each starts its own system.

Either way, the installer's `grub.cfg` loads `/boot/<version>/kernel`
(the running system's `VERSION_ID`; a patch adds the next version beside
it, `docs/patching.md`) with
`root=<the disk's signature>` and every module in the order the ISO
loads them, but two kinds: the RAM drive (`drive`), whose files the
root has already, and the packs, which are in the root's
`/var/lib/pkg`. So an installed system keeps neither in memory, and has
no "from RAM" entry: to erase or reinstall its disk, start the ISO's
"LeptOS from RAM, disks untouched". (A disk image from `make disk` loads
the drive and the packs like the ISO, and has the entry.) GRUB gives the kernel the firmware's ACPI tables in the boot
information (UEFI PCs have them nowhere a BIOS would).

### Which disk is the system's

Each disk has a storage driver of its own, serving it under its own
name: `sata0`, `sata1`, ... (one `ahcid` per disk, numbered controller by
controller, port by port; the drivers of one controller share its
registers) and `nvme0`, `nvme1`, ... (one `nvmed` per NVMe controller,
its first namespace). One of them also serves `"disk"`, the system's
disk, which `diskinit`, the partitions and the root filesystem use:

- with `root=<signature>`, the driver whose disk has that signature (bytes
  440-443 of sector 0, on a GPT disk as on an MBR disk);
- with `root=ram`, none: the system runs from memory;
- with no `root=` (the ISO), `sata0`, or `nvme0` if there is no SATA
  disk: the kernel starts the `ahcid`s, waiting for each, before the
  `nvmed`s.

The volumes on the other disks are mounted at boot, at `/mnt/<label>`, as
a USB stick's are (`disks automount --fixed`, from `/kernel/launch.list`).
One controller's CD/DVD drives are served (the first controller that has
any), by an `ahcid` of their own, so a slow disc does not hold up a disk.
If one of a controller's drivers ends, the others go on.

A disk that does not answer (20 s on SATA, 30 s on NVMe) is reset. An NVMe
command is then tried once more; otherwise the request fails with an I/O
error. SATA disks with 4096-byte *logical* sectors are not supported, and
are refused (nearly all disks show 512).

The kernel waits for each storage driver in turn (at most 10 s) before
anything looks for `"disk"`.

### Making a disk image on the build machine

`make disk` builds `build/leptos-disk.img`, a complete installed disk
(`DISK_MB`, default 4096; layout 3, or layout 2 with `DISK_LAYOUT=mbr`),
with the same library the installer uses (`src/user/lib/install`). For
VirtualBox:

    VBoxManage convertfromraw build/leptos-disk.img leptos.vdi

`make run-efi` starts the ISO in QEMU with UEFI firmware (OVMF, from the
`ovmf` package).

## NVMe

`nvmed` (`src/user/programs/nvmed`) serves the first namespace of one
NVMe controller (`nvme0`, `nvme1`, ...: one `nvmed` each), with the same
block protocol as the SATA driver, so nothing above it changes. It
resets the controller, sets up the admin queue and one I/O queue pair,
and polls for completions (as `ahcid` does). A namespace with 4 KiB
blocks is still served in 512-byte blocks: a write that covers part of a
block reads the block first. With a volatile write cache, every write is
followed by a FLUSH, so a write that returned is on the disk.

## Trying a real PC

LeptOS has not met a real PC yet. This is how to try one, and what to
send back. `boot.md` explains what the kernel does at boot and the
arguments named here.

**Before you start.** Have a USB stick formatted FAT32 (by any system)
ready for the report, besides the stick LeptOS boots from. Turn Secure
Boot off. If the firmware has a SATA mode setting, choose AHCI, not RAID
or IDE.

1. Boot the stick with UEFI. The kernel's first lines should include
   `ACPI: RSDP 2.0+ from the boot loader`, the `PMM:` line with all the
   RAM, and `Timer: local APIC timer ...`. Choose "LeptOS, the firmware's
   screen mode (UEFI)" for the panel's own resolution.
2. **If it hangs or misbehaves**, restart and choose "LeptOS, safe mode"
   (`nomsi timer=pit clock=pmtimer nogpu ncpus=1`). If that starts, find the word
   that matters: press `e` on the usual entry and add one word at a time.
   Then try with a BIOS (CSM) if the firmware has one.
3. **Write the report** once the desktop is up (in safe mode if need
   be). Put in the FAT stick. Then open Settings > Hardware Report, or run
   `sudo hwreport` in the Terminal. It writes a folder
   `leptos-hwreport-<date>-<time>` onto the stick: the PCI devices with
   the driver of each, the memory map, the timers, the ACPI tables and
   the kernel log (`commands.md`). Eject the stick, and send the folder.
4. The keyboard and mouse (USB through `xhcid`; PS/2 if the PC has it).
5. The network: the log names the card (`Ethernet card I219-V ...` or
   `RTL8111/8168 ...`), its interrupt (`MSI` or `MSI-X`), then the
   driver's line, then `netd: DHCP: ...`. Both drivers were written
   without the hardware (`networking.md`).
6. The disks: every SATA disk and NVMe SSD should be listed (`disks`;
   Settings > Disks), and volumes on the ones LeptOS is not on should be
   mounted at `/mnt/<label>`.
7. Install to the NVMe SSD or SATA disk, restart without the stick, and
   check the disk starts by itself. It has the safe-mode entry too.
8. Restart from the menu ("Restart"): it uses the ACPI reset register.
9. A USB stick or memory card formatted by another system (FAT32 or
   exFAT): it should be mounted at `/mnt/<label>`, and the desktop should
   offer to open it. Write a file, eject it (Files, right click,
   **Eject**), and read the file on another computer (`usb.md`,
   `fat.md`).
10. A CD/DVD drive, SATA or USB: a disc should be mounted when it is put
    in. With a blank CD-R or DVD-R: `sudo burn info cdN`, then `sudo burn
    write -dummy cdN some.iso` (the laser stays off), and only then a real
    `burn write -verify`. Send `burn`'s output and the `[ahcid]` or
    `[xhcid]` lines (`cdrom.md`).

**If the kernel panics,** the screen turns blue and says why, with a
backtrace and the last kernel messages. Take a photo of it. Then restart
with the reset button, not by switching off: the next
boot finds the crash record in RAM and saves it to
`/var/log/crash-*.txt`, and `hwreport` copies it. Adding `panic=10` to
the kernel arguments restarts by itself ten seconds after a panic.

Known risks, untried:

- No I/O APIC: a PCI device without MSI whose line is above 15 has no
  interrupt. A network card or the USB controller is then polled, which
  works but costs time; a sound card is not used (`interrupts.md`).
- On an I219, Linux applies chip-specific workarounds that e1000d does
  not. If the link comes up but frames are lost at gigabit speed, that is
  the first suspect.
- Graphics: Intel only, display 7 to 10, 12 and 13 (Haswell to Comet Lake,
  Tiger to Raptor Lake; `display.md`); other cards keep the firmware's
  framebuffer, at the firmware's resolution.
- Wi-Fi and Bluetooth: none.

## Limits

- Secure Boot must be off.
- No entry in the firmware's boot list; the disk starts through the
  removable-media path `EFI/BOOT/BOOTX64.EFI`.
- Up to 8 SATA disks and 4 NVMe SSDs; of an NVMe controller, its first
  namespace only (an SSD has one); SATA port multipliers are not used.
- A USB stick boots LeptOS through the firmware, and the running system
  reads and writes sticks (`docs/usb.md`), but LeptOS is not installed
  onto a stick, nor does it keep its root on one.
- MBR (layout 2) disks start with a BIOS only, up to 2 TiB.
