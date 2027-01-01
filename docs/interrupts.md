# Interrupts: the PIC, the local APIC and MSI

A device tells the CPU it needs attention with an interrupt. LeptOS's
drivers are user-space programs, so the kernel only catches the interrupt
and passes it on: the driver that owns the line gets a `RAT_MSG_IRQ`
message, does the work, and says `sys_irq_ack` when it is done. This page
is about how interrupts reach the kernel in the first place, which is the
part that differs between a VM and a real PC.

## Three ways in

| Way | Where it comes from | IRQ numbers | Ends with |
|---|---|---|---|
| The 8259 PIC (two of them, chained) | the legacy lines: the PIT (IRQ 0, when it gives the tick), PS/2 keyboard (1) and mouse (12), and the PCI line a device's config space names (often 9, 10, 11) | 0-15 | an EOI to the PIC |
| MSI | the device writes a message to the local APIC's address | 16-31 | an EOI to the local APIC |
| MSI-X | the same, from a table in the device's memory (we use its entry 0) | 16-31 | an EOI to the local APIC |

IRQ *n* always arrives on vector 32 + *n* (`IRQ_VECTOR` in
`src/kernel/hardware/irq.h`), so the IDT, the dispatcher and the drivers
see one numbering. `IRQ_MSI_FIRST` (16) separates the two kinds.

### Why MSI matters on a PC

On a PC, a PCI device's legacy line goes through the I/O APIC, and on most
modern chipsets its number is 16 or more: the 8259 cannot deliver it at
all. UEFI firmware may also leave the chipset's PCI interrupt router
unprogrammed, so even a line below 16 never fires (QEMU's OVMF and
VirtualBox's ICH9 chipset do this). MSI avoids both: the device itself
writes "vector *v*" to the CPU's local APIC, with no line and no router in
between. Every PCIe device must support MSI.

LeptOS does not program the I/O APIC; a PCI device without MSI whose line
is above 15 has no interrupt ("Setting a device up", below, says what
happens then).

## The local APIC

`src/kernel/hardware/lapic.c`. Each CPU has a local APIC; MSI messages
land in it. At boot, after the PIT (`main.c`):

1. CPUID says whether there is one, and whether it can run in x2APIC mode
   (registers as MSRs instead of memory). IA32_APIC_BASE gives its
   address; the registers are mapped uncached (`vmm_map_mmio`).
2. Every local interrupt source (thermal, error, performance counter) is
   masked; its timer is set up later, for the tick (below). LINT0 is set to ExtINT, "virtual wire": the 8259's
   output still reaches the CPU through it, so the PIC keeps working
   beside MSI. LINT1 is NMI.
3. The spurious-interrupt vector is 0xFF, with its own stub that returns
   at once (no EOI, as the architecture asks), and the APIC is enabled.

The log says `Local APIC: id 0, version 14, xAPIC, at fee00000: MSI
available` (or why not). Without a local APIC there is no MSI, and
everything works as before on the PIC.

### The tick

The local APIC's own timer gives the scheduler's tick: 100 Hz, periodic,
on its own vector, ending with an EOI to the local APIC. Its rate differs
from one CPU to the next, so at boot `hardware/timer.c` counts how far it
runs in a known time measured on the clock (the HPET or the ACPI PM
timer, else the PIT). Without a local APIC, or with `timer=pit`, the tick
is the PIT on IRQ 0, as before. `boot.md` has the clock, the tick and
their kernel arguments.

## Setting a device up: `pci_irq_setup`

`src/kernel/hardware/pci.c`. The kernel calls it for each device it gives
a driver (the network card, the sound card, the USB controller, VMMDev)
before starting the driver. (The disk drivers get no interrupt: they
poll.) It picks, in order:

1. **MSI-X**, if the device has the capability: entry 0 of its table gets
   the local APIC's address and the vector; the function is masked while
   the entry is written, then MSI-X is enabled.
2. **MSI**: the address and data registers in the capability; one
   message, vector 0 unmasked if the device can mask vectors.
3. **The legacy line**, if it is below 16.
4. **Polling**: no interrupt at all (`PCI_IRQ_POLL`); the driver of a
   network card or the USB controller checks the device on a timer. A
   sound card or VMMDev is left alone then: its driver is not started.

With MSI or MSI-X the device's legacy line is turned off (the command
register's "interrupt disable" bit), so it cannot also raise the old line.
The result is in the log: `Ethernet card 82574L ... MSI-X 17`, `... IRQ line
11`.

The kernel option `nomsi` (on the GRUB command line) turns MSI off: every
device uses its line, as before this existed. It is for finding out
whether a problem is MSI's.

## Several processors

An MSI's address names the local APIC it goes to: bits 19..12 are that
processor's APIC ID. A PIC line always comes to CPU 0, the processor the
system booted on, as does CPU 0's own APIC timer. The other processors
each have their own APIC timer as their tick (`docs/smp.md`).

`pci_irq_setup` addresses an MSI to the processor that runs it, CPU 0
during boot. The code that set it up remembers where its address register
is (`irq_set_retarget`). When the last processor has joined the
scheduler, `irq_spread()` (`src/kernel/hardware/irq.c`) deals the MSIs
out over the processors that run tasks, CPU 1 first and CPU 0 last. CPU 0
already has the tick and the PIC lines. An MSI set up after that gets the
next processor in the deal at once. (The others can join while boot is
still starting drivers: CPU 0 lets go of the lock whenever boot waits.)
To send one elsewhere, its address is written again:

- **MSI-X**: its table entry is masked, the address written, the entry
  unmasked.
- **MSI**: the address register in its capability, in one 32-bit write.
  The device sends to the old address or the new, never half of each.

The data (the vector) stays the same, so the IRQ number does too. Where
an interrupt arrives makes no difference to its driver. The kernel takes
it under the big kernel lock on that processor and sends the driver its
message as before. The driver then runs wherever the scheduler puts it.

With `ncpus=1` (and in safe mode) nothing moves.

## Seeing them: `/proc/interrupts`

Linux's shape: a column for each running processor, a row for each
interrupt in use. From QEMU with 4 processors, half an hour after boot:

```
           CPU0       CPU1       CPU2       CPU3
  1:          1          0          0          0  PIC   vector 33, to CPU0  ps2
  3:          0          0          0          0  PIC   vector 35, to CPU0  serial
  5:          0          0          0          0  PIC   vector 37, to CPU0  sb16d
 11:          0          0          0          0  PIC   vector 43, to CPU0  e1000d
 12:          2          0          0          0  PIC   vector 44, to CPU0  ps2
 16:     199180          0          0          0  LAPIC vector 48, to CPU0  timer
LOC:     199180     169901     209462     192446  timer ticks
RES:     100293     111105     106329     107935  reschedule IPIs
TLB:       1008        964       1040       1024  TLB shootdowns
```

- The interrupt's number, how many came on each processor, its kind
  (`PIC`, `MSI`, or `LAPIC` for CPU 0's own timer), its vector, the
  processor it is sent to now, and whose it is: the drivers granted it,
  or `timer`. An MSI's row says the processor it was dealt, `to CPU1` for
  the first. QEMU's machine has no MSI device LeptOS drives, and its
  e1000 card here polls, hence the zeros.
- `LOC`: each processor's timer ticks. `RES`: the reschedule IPIs it
  took (a woken task, a stopped thread, a signal). `TLB`: page
  translations it was asked to drop.

The system call underneath is `SYS_IRQINFO` (`<rat/cpuinfo.h>`): the
index-th interrupt in use, one `struct rat_irq` each. Anyone may ask.
Each processor's totals are in its `struct rat_cpu` (`SYS_CPUINFO`).
`hwreport` puts the file in its report.

## Delivering one to the driver

`src/kernel/process/driver.c`. A driver is granted its IRQ number
(`driver_grant_irq`) when the kernel starts it; an MSI number can be
granted only after `pci_irq_setup` set it up. Then:

- **A PIC line** is level-triggered and may be shared. The kernel masks it
  at the PIC, tells every owner, and unmasks it when the last one has
  acknowledged. A device that keeps its line asserted cannot flood the CPU
  meanwhile.
- **An MSI** is a single message, edge-like, never shared. It is never
  masked; the kernel tells the owner and sends the EOI to the local APIC
  at once. If another arrives before the driver acknowledged the first,
  the kernel remembers it ("again") and tells the driver once more when it
  acknowledges, so nothing is lost and nothing piles up in the mailbox.

For the driver the difference is invisible: it gets `RAT_MSG_IRQ`, does
its work, and calls `sys_irq_ack(irq)`.

## Drivers that poll until the first interrupt

The network drivers (`e1000d`, `rtl8168d`) and `vmmdevd` look at their
device every 10 ms until the first interrupt has arrived, and then only
when told. VirtualBox with UEFI and the ICH9 chipset leaves the legacy
lines unrouted, and real UEFI PCs may too.

The sound drivers (`ac97d`, `hdad`) always look when no interrupt has come
for 10 ms. If none comes in the first second, or later ones often come
late (a virtual machine may hold them back while its processor is busy),
they change to longer buffers and ask `audiod` for a bigger ring. AC'97
has no MSI, so with unrouted lines `ac97d` polls for good.

A network card whose interrupt never comes (no MSI and an unprogrammed
router) still works, a little slower; after three looks that found work,
the driver says so once: `e1000d: IRQ 11 does not arrive; checking the
card every 10 ms`.

## Later

- The I/O APIC, for legacy lines above 15 (devices without MSI), and to
  send those to other processors too.
- Moving an interrupt to follow the load, and an affinity a driver can set.
