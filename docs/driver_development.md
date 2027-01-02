# Writing a driver

A driver in LeptOS is an ordinary program in C, outside the kernel. It may
touch only the hardware the kernel gave it before it started. If it crashes,
it ends and the rest of the system goes on.

Only the kernel gives out hardware, and only at boot. So a driver is built
into LeptOS's image: it cannot be an app pack, and root cannot give a program
hardware later either.

- [What belongs to a driver](#what-belongs-to-a-driver)
- [A first driver: the PC speaker](#a-first-driver-the-pc-speaker)
- [Makefiles](#makefiles)
- [Into the image](#into-the-image)
- [Started by the kernel](#started-by-the-kernel)
- [Build and try it](#build-and-try-it)
- [A PCI device: registers and an interrupt](#a-pci-device-registers-and-an-interrupt)
- [DMA](#dma)
- [Joining the rest of the system](#joining-the-rest-of-the-system)
- [Rules](#rules)
- [When it does not work](#when-it-does-not-work)

## What belongs to a driver

| What | Where |
|---|---|
| The program | `src/user/programs/<name>/<name>.c` |
| Its protocol, what programs send it | `src/include/rat/<service>.h` |
| A line that loads it at boot | `src/boot/grub.cfg` |
| Its start, with its hardware | `src/kernel/main.c` |

At boot:

```
GRUB       loads kernel.elf and every module2 line of grub.cfg into memory
kernel     boot_module_find("beepd")      finds the program among them
           process_create(...)            makes the process; it does not run yet
           driver_grant_...(...)          gives it its hardware
           process_start(...)             now it runs
driver     sys_register("beep")           programs can find it
```

## A first driver: the PC speaker

The whole of a small driver, and a command that uses it. Neither is part of
LeptOS: make the files to follow along.

`src/include/rat/beep.h`, the protocol:

```c
#pragma once

#include <stdint.h>

/* Protocol of beepd ("beep"), the PC speaker's driver. */

struct beep_request {
    uint32_t hz;        /* 20..20000 */
    uint32_t ms;        /* 1..2000 */
};
/* The reply: int64_t, 0 or a RAT_E* code. A new beep ends the one before. */
```

`src/user/programs/beepd/beepd.c`, the driver:

```c
/*
 * beepd - driver for the PC speaker.
 *
 * Counter 2 of the timer chip (ports 0x42, 0x43) makes a square wave; port
 * 0x61 starts the counter (bit 0), lets the wave through to the speaker
 * (bit 1), and shows the wave (bit 5). The kernel grants us these ports.
 */
#include "rat.h"
#include "io.h"
#include <rat/beep.h>

#define PIT_COUNTER2 0x42
#define PIT_COMMAND  0x43
#define PORT_B       0x61
#define GATE         0x01
#define SPEAKER      0x02
#define WAVE         0x20
#define PIT_HZ       1193182

static uint64_t now_ms(void) { return (uint64_t)sys_clock() / 1000000; }

static void start(uint32_t hz, uint8_t bits)
{
    uint32_t divisor = PIT_HZ / hz;
    outb(PIT_COMMAND, 0xB6);            /* counter 2, low then high byte, square wave */
    outb(PIT_COUNTER2, (uint8_t)divisor);
    outb(PIT_COUNTER2, (uint8_t)(divisor >> 8));
    outb(PORT_B, (uint8_t)((inb(PORT_B) & ~(GATE | SPEAKER)) | bits));
}

static void quiet(void)
{
    outb(PORT_B, (uint8_t)(inb(PORT_B) & ~(GATE | SPEAKER)));
}

/* Is it there? The wave must be seen both high and low (never wait for ever). */
static int present(void)
{
    int high = 0, low = 0;
    start(1000, GATE);
    for (uint64_t end = now_ms() + 20; now_ms() < end && !(high && low); )
        *(inb(PORT_B) & WAVE ? &high : &low) = 1;
    quiet();
    return high && low;
}

int main(void)
{
    if (!present()) {
        print("beepd: no PC speaker\n");
        return 1;
    }
    if (sys_register("beep") < 0) {
        print("beepd: cannot register as 'beep'\n");
        return 1;
    }
    print("beepd: PC speaker ready\n");

    uint64_t end = 0;                   /* when the beep ends; 0: it is quiet */
    for (;;) {
        uint64_t wait = 0;              /* 0: no time limit */
        if (end) {
            uint64_t now = now_ms();
            if (now >= end) {
                quiet();
                end = 0;
            } else {
                wait = end - now;
            }
        }
        struct beep_request rq;
        uint64_t len;
        uint32_t uid, gid;
        int64_t client = sys_accept_timeout(&rq, sizeof rq, &len, 0, &uid, &gid, wait);
        if (client < 0)
            continue;                   /* RAT_ETIMEOUT: the beep is over */
        int64_t r = RAT_EINVAL;         /* never trust what a client sends */
        if (len == sizeof rq && rq.hz >= 20 && rq.hz <= 20000 && rq.ms >= 1 && rq.ms <= 2000) {
            start(rq.hz, GATE | SPEAKER);
            end = now_ms() + rq.ms;
            r = 0;
        }
        sys_reply((uint64_t)client, &r, sizeof r);
    }
}
```

- `rat.h` has the system calls and `rat_printf`; `io.h` has `inb`, `outb` and
  their 16 and 32 bit forms. There is no C library here: no `malloc`, no
  `stdio.h`. Use static buffers, or `sys_mmap` for more.
- What it prints goes to the kernel's log, with its name in front.
- `sys_register` makes the name known. Names without `@` are for root's
  programs, which drivers are. At most 15 characters.
- A program's request is one `sys_call`, at most 16 KiB. The driver takes it
  with one of the `sys_accept` calls and must answer each with `sys_reply`:
  until then the program waits. With `uid` from the kernel the driver can
  refuse users.

`src/user/apps/beep/beep.c`, the command (apps have the C library):

```c
/* beep [HZ [MS]] - a tone from the PC speaker (beepd). */
#include <stdio.h>
#include <stdlib.h>
#include "rat.h"
#include <rat/beep.h>

int main(int argc, char **argv)
{
    struct beep_request rq = { argc > 1 ? strtoul(argv[1], NULL, 10) : 880,
                               argc > 2 ? strtoul(argv[2], NULL, 10) : 200 };
    int64_t server = sys_lookup("beep"), r = -1;
    if (server < 0) {
        fputs("beep: no PC speaker driver\n", stderr);
        return 1;
    }
    if (sys_call((uint64_t)server, &rq, sizeof rq, &r, sizeof r) != sizeof r || r < 0) {
        fputs("beep: refused (20 to 20000 Hz, 1 to 2000 ms)\n", stderr);
        return 1;
    }
    return 0;
}
```

## Makefiles

**The driver needs no change.** `src/user/Makefile` builds every folder in
`src/user/programs/`, all `.c` files in it, into `build/user/<folder>.elf`,
and `mk/iso.mk` copies all of these into the ISO's `/boot/`. The program's
name is the folder's. Files in `src/user/lib/` are linked in by themselves
when used.

If a driver needs flags of its own, put a file into `src/user/mk/` with

```make
$(BUILD_DIR)/programs/beepd/%.o: CFLAGS += -DBEEP_LOUD
```

and add its name, without `.mk`, to `LIB_MK` in `src/user/Makefile`.

**The command** is built by itself too (`src/user/apps/`), but it is on the
system's drive only if `mk/drive.mk` names it. Add it to one of the two lists:

```make
DRIVE_PROGRAMS := hello id sh ... sleep clip beep \          # in /bin
DRIVE_SYSTEM_PROGRAMS := svcd sudod ...                      # in /sbin, for root's services
```

A driver the kernel starts is not in these lists: it comes from the boot
modules.

If you remove a program, delete its `.elf` in the build folder's `user/` and
`iso/boot/` too: the ISO takes every program it finds there.

## Into the image

Add a line to `load_ratkernel` in `src/boot/grub.cfg`, next to the other
drivers:

```
    module2 /boot/rtc.elf rtc
    module2 /boot/beepd.elf beepd
```

First the file, then the name by which the kernel finds it (up to 31
characters; the kernel takes 96 modules). All menu entries use this function.

The order of the lines does not matter: the order in `main.c` decides what
starts first.

That is also all an installed system needs. The installer copies the modules
the disc was started with into the disk's boot partition; a system patch
(`patching.md`) and the System Patcher (`upgrading.md`) bring new ones to
computers that have LeptOS already.

## Started by the kernel

In `src/kernel/main.c`, where the other drivers are started (look for
`boot_module_find("rtc")`):

```c
    /* The PC speaker: the timer's counter 2 and its gate. */
    const struct boot_module *beepd = boot_module_find("beepd");
    struct process *beep_process = beepd ? process_create("beepd", boot_module_data(beepd),
                                                          boot_module_size(beepd), 0, 0)
                                         : NULL;
    if (beep_process) {
        if (driver_grant_ports(beep_process, 0x42, 2) == 0 &&
            driver_grant_ports(beep_process, 0x61, 1) == 0) {
            process_start(beep_process);
            kprintf("Driver 'beepd' (pid %lu): ports 0x42, 0x43 and 0x61\n", beep_process->pid);
            process_detach(beep_process);
        } else {
            kprintf("beepd could not be granted its ports\n");
            process_discard(beep_process);      /* created, never started: freed */
        }
    }
```

Without the module nothing happens: LeptOS must start without your driver too.
Check every grant, and start the driver only when it has all of them.

| Call, before `process_start` | Gives |
|---|---|
| `driver_grant_ports(p, first, count)` | I/O ports; at most 4 ranges for a driver |
| `driver_grant_mmio(p, phys, size, virt)` | device registers in memory, at address `virt` of the driver, not cached |
| `driver_grant_irq(p, irq)` | an interrupt, as messages |
| `driver_grant_pci(p, bus, dev, fn)` | the PCI device: when the driver ends, the kernel stops the device. At most 2 |
| `driver_grant_video(p, phys, size, virt)` | a graphics card's memory (write-combining) |
| `driver_grant_memory(p, phys, size, virt, writable)` | other physical memory |

Give it the smallest range that works. The last two arguments of
`process_create` are numbers of your choice: the driver's
`main(uint64_t a, uint64_t b)` gets them.

`process_detach` says that nobody waits for its end. A driver that ended is
not started again until the next boot.

## Build and try it

```sh
make iso                # build/ratkernel.iso
make run                # the same, and starts it in QEMU, log on the terminal
```

(The public repository needs `third_party/fetch.py` once before.) Start the ISO
in a virtual machine. In the Terminal:

```
beep 440 500
logview                 # the log: Driver 'beepd' (pid 5): ports 0x42, 0x43 and 0x61
                        #          [beepd] beepd: PC speaker ready
cat /proc/interrupts    # which driver has which interrupt, and how many came
```

In VirtualBox, give the machine's serial port a file (Settings > Serial Ports):
the log goes there from the first line on, also when nothing is on the screen.

## A PCI device: registers and an interrupt

QEMU has a device for learning, `edu`: it works out factorials and interrupts
when it is done. Its registers are in QEMU's documentation ("EDU device").

`src/user/programs/edud/edud.c`:

```c
/*
 * edud - driver for QEMU's teaching device "edu" (PCI 1234:11e8).
 * It works out factorials and interrupts when it is done.
 */
#include "rat.h"

#define REG_ID         0x00             /* 0x010000ED */
#define REG_FACTORIAL  0x08             /* write n, read n! */
#define REG_STATUS     0x20             /* bit 0: working, bit 7: interrupt when done */
#define REG_IRQ_STATUS 0x24             /* why it interrupts */
#define REG_IRQ_ACK    0x64             /* write that back: it stops */

static volatile uint8_t *regs;

/* volatile: every access really happens, in this order, 32 bits at once. */
static uint32_t rd(uint32_t at) { return *(volatile uint32_t *)(regs + at); }
static void wr(uint32_t at, uint32_t v) { *(volatile uint32_t *)(regs + at) = v; }

static void quiet_device(void)
{
    uint32_t why = rd(REG_IRQ_STATUS);
    if (why)
        wr(REG_IRQ_ACK, why);
}

int main(uint64_t registers, uint64_t irq)      /* as the kernel's start gave them */
{
    regs = (volatile uint8_t *)registers;
    if ((rd(REG_ID) & 0xFF) != 0xED) {
        print("edud: not an edu device\n");
        return 1;
    }
    if (sys_register("edu") < 0)
        return 1;
    rat_printf("edud: ready, IRQ %u\n", (unsigned)irq);

    uint64_t client = 0;                        /* who waits for the result; 0: nobody */
    for (;;) {
        uint32_t n;
        uint64_t len;
        uint32_t uid, gid;
        /* Calls and messages; after 1 s we look at the device ourselves. */
        int64_t from = sys_accept_timeout(&n, sizeof n, &len, 1, &uid, &gid, client ? 1000 : 0);
        if (from == RAT_EMSG) {                 /* a message: our interrupt? */
            struct rat_message m;
            if (sys_receive(&m) == RAT_KERNEL_PID && m.type == RAT_MSG_IRQ) {
                quiet_device();                 /* first the device, */
                sys_irq_ack(m.data[0]);         /* then the kernel */
            }
        } else if (from >= 0) {
            int64_t err = client ? RAT_EFULL : RAT_EINVAL;
            if (!client && len == sizeof n && n <= 12) {
                wr(REG_STATUS, 0x80);
                wr(REG_FACTORIAL, n);
                client = (uint64_t)from;        /* answered when it is done */
            } else {
                sys_reply((uint64_t)from, &err, sizeof err);
            }
        }
        if (client && !(rd(REG_STATUS) & 1)) {
            int64_t result = rd(REG_FACTORIAL);
            sys_reply(client, &result, sizeof result);
            client = 0;
        }
    }
}
```

The kernel finds the device on the PCI bus and hands it over
(`src/kernel/hardware/pci.h` has these functions):

```c
    /* QEMU's teaching device: registers in BAR 0, one interrupt. */
    {
        const uint64_t EDU_REGS_VBASE = 0x40000000;     /* where the driver sees them */
        const struct boot_module *edud = boot_module_find("edud");
        struct pci_device edu;
        int found = 0;
        for (int n = 0; !found && pci_find_class_nth(0x00, 0xFF, PCI_ANY, n, &edu) == 0; n++)
            found = edu.vendor == 0x1234 && edu.device == 0x11E8;
        if (found && edud && edu.bar[0].kind == PCI_BAR_MEM) {
            pci_enable(&edu, PCI_ENABLE_MEMORY | PCI_ENABLE_MASTER);
            int how = pci_irq_setup(&edu);              /* after pci_enable; sets edu.irq */
            struct process *p = process_create("edud", boot_module_data(edud),
                                               boot_module_size(edud), EDU_REGS_VBASE, edu.irq);
            if (p &&
                driver_grant_mmio(p, edu.bar[0].base, edu.bar[0].size, EDU_REGS_VBASE) == 0 &&
                driver_grant_pci(p, edu.bus, edu.dev, edu.fn) == 0 &&
                (how == PCI_IRQ_POLL || driver_grant_irq(p, edu.irq) == 0)) {
                process_start(p);
                kprintf("Driver 'edud' (pid %lu): %s %u\n", p->pid, pci_irq_kind_name(how), edu.irq);
                process_detach(p);
            } else {
                kprintf("edud could not be created or granted its device\n");
                if (p)
                    process_discard(p);
            }
        }
    }
```

And `module2 /boot/edud.elf edud` in `grub.cfg`. To try it:

```sh
make iso
qemu-system-x86_64 -cpu max -m 2048 -cdrom build/ratkernel.iso -device edu -serial stdio
```

A program asks it with
`sys_call(sys_lookup("edu"), &n, sizeof n, &result, sizeof result)`, where `n`
is a `uint32_t` and `result` an `int64_t`.

**Interrupts.** The kernel sends a message `RAT_MSG_IRQ`, the number in
`data[0]`. `sys_accept_timeout` with its fourth argument 1 returns `RAT_EMSG`
when one waits; get it with `sys_receive`. Then, in this order:

1. Read from the device why it interrupts, and make it stop.
2. `sys_irq_ack(irq)`. Until then no other interrupt comes. Before step 1, an
   old line would fire again at once.

An old line (1 to 15) may be shared by up to 4 drivers: "it was not my device"
is a normal answer, and `sys_irq_ack` is needed then too. `pci_irq_setup`
chooses MSI-X, MSI, the line or none (`PCI_IRQ_POLL`): without one, the driver
has to look at its device from time to time. It is good to do that anyway when
an answer is late, as above: interrupts do get lost on some computers.
More: `interrupts.md`.

## DMA

A device that reads and writes memory by itself needs memory at a known
physical address:

```c
struct rat_dma ring;
if (sys_dma_alloc(4096, &ring) < 0)     /* at most 64 KiB each; whole pages */
    return 1;
uint32_t *mine = (uint32_t *)ring.vaddr;        /* for the driver */
wr(REG_RING_BASE, (uint32_t)ring.paddr);        /* for the device */
```

The pages are in one piece and not cached. Only drivers may ask for them. The
kernel must have called `pci_enable` with `PCI_ENABLE_MASTER`, and
`driver_grant_pci`, so that the device is stopped before the memory goes to
somebody else. They are always below 4 GiB, for devices with 32 bit addresses.

**DMA is the one thing that can harm the whole system.** LeptOS uses no IOMMU:
a device writes wherever the driver says. Check every address and length before
it goes to the device, and never take one from a program.

## Joining the rest of the system

If the driver speaks a protocol LeptOS has, everything works with it at once:

| Device | Protocol | Name | Example |
|---|---|---|---|
| Network card | `rat/nic.h` (and its PCI numbers in `rat/nic_ids.h`) | `eth0` | `e1000d`, `rtl8168d` |
| Disk | `rat/block.h` | `sata0`, `nvme0`... | `ahcid`, `nvmed` |
| Sound card | `rat/audio.h`, with `src/user/lib/snddrv.c` | `sound` | `ac97d`, `hdad`, `sb16d` |
| Keyboard, mouse | `rat/input.h`, sent to the service `input` | | `ps2` |
| Clock | `rat/rtc.h` | `rtc` | `rtc`, the smallest |

A network card of a family that has a driver often needs only its PCI number in
`rat/nic_ids.h`.

USB devices belong to `xhcid`, which drives the controller: support for a new
kind of device goes in there (`src/user/programs/xhcid/`, `usb.md`).

A driver that touches no hardware itself, such as `usbstor`, which asks `xhcid`,
or a virtual sound card, needs no grant. It is a normal service: in
`DRIVE_SYSTEM_PROGRAMS`, started by `/kernel/launch.list` or as a daemon
(`daemons.md`), or even in a pack.

## Rules

- **Trust no request.** Check its length first, then every value. Say who may
  ask: raw disks and raw network frames are root's only.
- **Never wait for ever for the device.** Every loop that waits for a bit needs
  a time limit (`sys_clock` counts nanoseconds since boot).
- **Answer every request**, also with an error (`RAT_E...` in `rat/abi.h`).
  Nothing in a driver may block for long: everybody else waits meanwhile.
- **Check that the device is there**, and end with a line in the log if not.
- Registers in memory need `volatile`, and the access size the device's
  documentation says.
- Put the device into a known state first: the firmware or the last system may
  have left it running.
- A driver cannot `fork` or `exec`; what it starts gets none of its hardware.
- A driver with I/O ports always runs on the first processor (`smp.md`).
- Write down in `docs/` what it supports and on what it was tried.

## When it does not work

| What you see | Why |
|---|---|
| No `Driver '...'` line in the log | the `module2` line is missing or names it differently from `boot_module_find`; or the device was not found |
| `beepd` ended with a General Protection Fault | it used a port it was not given |
| ... with a Page Fault at the registers' address | `driver_grant_mmio` is missing, too small, or at another address |
| `sys_register` fails | another program has the name, or it is longer than 15 characters |
| One interrupt, then none | no `sys_irq_ack`, or the device was not made to stop first |
| No interrupt at all | look at `/proc/interrupts`; try the menu's safe mode, which uses no MSI |
| `sys_dma_alloc` returns `RAT_EPERM` | the kernel granted the process nothing |
| A program that asks it hangs | a request without its `sys_reply` |

Examples to read, from small to large: `rtc`, `serial` (an interrupt), `ps2`,
`e1000d` (PCI, interrupt, DMA), `ahcid`, `hdad`, `xhcid`, all in
`src/user/programs/`.
