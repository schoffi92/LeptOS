# Booting on a PC: the kernel's first second

What the lept kernel does between GRUB and the first program, the parts
that differ from one PC to the next, and the kernel arguments that change
them. `install.md` says how to try a new PC; `interrupts.md` covers the
interrupt controllers.

## Where the kernel is loaded

GRUB loads `kernel.elf` (Multiboot2). The kernel is linked at physical
2 MiB, but its header carries the *relocatable* tag: GRUB may put it at
any 2 MiB boundary from 2 MiB to 3 GiB, wherever the firmware's memory map
has room. That matters on PCs whose firmware keeps the low megabytes for
itself.

`start.asm` runs before there is a stack or any page table of the kernel's
own, so it is position independent. It finds the load-base tag in the boot
information and keeps the shift. It adds the shift to every address it
uses, and maps the higher half (`0xFFFFFFFF80000000`) onto wherever the
image really is. C code asks `kernel_image_phys()` (`memory/vmm.h`). The
`PMM:` line says `kernel at physical 200000-...`, plus "moved by the boot
loader" when GRUB chose elsewhere.

`make KERNEL_LOAD=high` asks GRUB for the highest place instead, to test
the relocation.

## Memory

The physical memory manager (`memory/pmm.c`) uses every range the firmware
calls usable, also above 4 GiB. Its bitmap lives in usable RAM below 4 GiB.
Pages come from three zones: ISA (below 16 MiB), DMA32 (below 4 GiB) and
high. Ordinary pages come from the highest zone that has one. DMA buffers
(`SYS_DMA_ALLOC`) stay below 4 GiB, for devices that take only 32-bit
addresses.

The direct map (`0xFFFF800000000000`) covers the first 4 GiB, and above
that the RAM ranges only. It uses 1 GiB pages when the CPU has them, else
2 MiB pages, and 4 KiB pages at the ragged ends, so the device memory next
to RAM stays unmapped. The boot log prints `PMM: 6124 MiB usable (2624 MiB
above 4 GiB) ...` and a `VMM:` line on how it is mapped.

The low 1 MiB is never used.

## The clock and the tick

Two jobs, two timers (`hardware/timer.c`):

- **The clock** says how much time has passed, in nanoseconds
  (`SYS_CLOCK`). It is the first of these that works: the HPET, the ACPI
  PM timer, or, failing both, the ticks counted.
- **The tick** (100 Hz) drives the scheduler and every sleep and timeout.
  It is the local APIC timer, measured against the clock at boot. Failing
  that it is the old PIT on IRQ 0.

Some new PCs leave the PIT and the HPET off or gated. The local APIC timer
and the PM timer are there on every PC with ACPI. The boot log says what
was chosen: `Timer: local APIC timer at 100 Hz (measured on the HPET),
clock: HPET (100.000 MHz)`.

A sleep is never shorter than asked: it waits the ticks rounded up, plus
one. A timeout is rounded up only.

## Disks

The kernel finds the storage controllers on PCI and starts one driver per
disk. For each AHCI controller it reads which ports have a disk and which
have a CD/DVD drive. It then starts one `ahcid` per disk, plus one for the
drives, and one `nvmed` per NVMe controller (its first namespace). Their
names count across controllers: `sata0`...`sata7`, `nvme0`...`nvme3`. The
log lists them:

```
AHCI controller 0 at 00:1f.2, ...
  disks on ports: 0 2; CD/DVD drives on: 1
```

The system's disk is also served as `disk`. It is the one whose MBR
signature matches `root=` (the installer writes that into `grub.cfg`).
Without `root=`, it is the first SATA disk, or else the first NVMe SSD.
`root=ram` uses no disk at all. Volumes on the other disks are mounted at
boot by `disks automount --fixed` (`/mnt/<label>`).

## When the kernel panics

A panic (a kernel bug, or an exception in kernel code) clears the screen to
blue (`crash.c`). The screen shows:

- the message (`KERNEL PANIC: Page fault`);
- when it happened: the PC's clock, and the seconds since the boot;
- a backtrace, by function name, read from the kernel's own symbol table
  (the boot module `kernel`; the kernel is built with frame pointers);
- the last 20 lines of the kernel log, the exception's registers among
  them.

The same text goes into a **crash record** in RAM. The record also holds
the last 10 KiB of the log, with a checksum, at two fixed places in the
middle of RAM: 256 MiB and 512 MiB, else 1, 2 or 3 GiB. The middle is
chosen because GRUB and the firmware overwrite the top of RAM and the low
megabytes on the way back up (tried with SeaBIOS and OVMF). The kernel
reserves both places at every boot.

The next boot finds the record: `Crash record: ... one from the last
boot`. `/sbin/crashsave` (from `launch.list`) writes it to
`/var/log/crash-<date>-<time>.txt`, shows a notification, and lets the
kernel forget it (`commands.md`).

The record survives a restart that keeps the power on: the reset button,
or `panic=<s>`. It does not survive switching off. VirtualBox clears a
VM's RAM on reset unless `VBoxInternal/PGM/ZeroRamPagesOnReset` is 0
(`VBoxManage setextradata <vm> VBoxInternal/PGM/ZeroRamPagesOnReset 0`).
QEMU keeps the RAM.

`panic=<s>` restarts the PC that many seconds after a panic. Without it,
the screen stays until the reset button. `sudo crashsave --panic` and
`--fault` cause a test panic.

## Kernel arguments

Given on GRUB's `multiboot2` line (press `e` in the menu to add one for a
single boot), or in a menu entry of `src/boot/grub.cfg`:

| Argument | What it does |
|---|---|
| `root=<8 hex digits>` | the system's disk: the one with this MBR signature (written by the installer) |
| `root=ram` | no disk used: the system runs from its RAM drive (to install over any disk) |
| `rootsize=<n>%` or `<n>G` | a blank disk's first layout: the RatFS root's share (default 10%, at least 1 GiB) |
| `nomsi` | no MSI or MSI-X: devices use their IRQ lines (or are polled) |
| `timer=pit` | the tick from the PIT, not the local APIC timer |
| `nopit` | never touch the PIT (the local APIC timer is measured on the clock) |
| `clock=pmtimer` | the ACPI PM timer as the clock, not the HPET |
| `clock=tick` | the clock counts ticks (no HPET or PM timer used) |
| `nogpu` | the graphics card is left alone: the display keeps the firmware's framebuffer |
| `ncpus=<n>` | start at most n processors in all; `ncpus=1`: only the first. Without it all, in VirtualBox all but the last (docs/smp.md) |
| `patcher` | with `root=ram`: the System Patcher's window in place of the login screen (`upgrading.md`) |
| `tests` | The boot tests run once the system is up (GRUB: Tests > Boot tests) |
| `nosvm`, `novmx` | AMD's SVM or Intel's VT-x stays off (either word does): no virtual machines |
| `panic=<s>` | restart that many seconds after a panic |
| `fbmap` | a test: map the framebuffer as if it were above 4 GiB |
| `test=...`, `demo=sched` | the boot tests of GRUB's Tests menu |

**Safe mode** is the menu entry "LeptOS, safe mode", on the CD and on
installed disks. It boots with `nomsi timer=pit clock=pmtimer nogpu ncpus=1`: the
simplest way of doing each thing. If it starts where the usual entry
hangs, take out its words one at a time (`e` in the menu) to find the one
that matters, and say which.

## What has been tried

Every row passes the whole boot self-test (about 1665 checks; failures
only from the test setup, such as a site on the internet that was down):

| Machine | Firmware | Tried |
|---|---|---|
| VirtualBox, PIIX3, 2 GiB, IDE CD + SATA | BIOS | the default; PM timer clock, local APIC tick |
| VirtualBox, ICH9, 6 GiB, HPET | UEFI | RAM above 4 GiB, HPET clock; legacy interrupts unrouted, so the sound and VMMDev drivers poll |
| VirtualBox, 3 SATA disks + NVMe | BIOS | `sata0-2`, `nvme0` |
| VirtualBox, kernel loaded high | BIOS, UEFI | the relocation (at `0x7FC00000`, `0xBF000000`) |
| VirtualBox with RAM kept on reset | BIOS | panic, restart, crash record saved |
| QEMU, OVMF and SeaBIOS | UEFI, BIOS | 6 and 8 GiB (1 GiB pages with `-cpu max`); two AHCI and two NVMe controllers; `root=` naming `sata1`; `nopit`, `timer=pit`, `clock=tick`; panic and fault records; safe mode; `hwreport` onto a FAT stick on xHCI |

Not yet tried on a real PC. When one is, `install.md`, "Trying a real PC",
says what to send back.

## After the kernel: init

The kernel starts `init`, which runs `/kernel/launch.list` line by line:
what must come first and in order (a cut-off patch finished, disks checked
and mounted, the registry, the daemon manager). Everything else that runs
in the background is a daemon in `/etc/daemons`, started by `svcd`
(`daemons.md`).

The boot tests are not part of a normal boot. With the kernel option
`tests`, `init` goes on with `/apps/tests/share/tests.list`
(`src/packs/tests/tests.list`), a list of the same format, once the packs
are mounted and the daemons started. Choose Tests > Boot tests in GRUB's
menu, or make an ISO that always does it: `make iso TESTS=1`. The results
are in the kernel log, which ends with `init: the boot tests are over`.
