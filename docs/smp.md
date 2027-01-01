# Several processors

A PC's processor has several cores, and to the system each one is a
processor of its own. Firmware starts only one of them, the *bootstrap
processor*. The others, the *application processors*, wait until the
system starts them.

LeptOS starts every core at boot, and the cores share the work: user
threads run on any of them, at the same time. The kernel itself still runs
on one core at a time, under the *big kernel lock*. Each core has its own
queue of tasks ready to run, and a program can say which cores a thread
may use (its *affinity*).

## At boot

```
SMP: CPU 1 (APIC id 1) online, APIC timer 1003 MHz
SMP: CPU 2 (APIC id 2) online, APIC timer 1001 MHz
SMP: CPU 3 (APIC id 3) online, APIC timer 1000 MHz
SMP: 4 processors listed, 4 running
...
SMP: CPU 1 runs tasks
SMP: CPU 3 runs tasks
SMP: CPU 2 runs tasks
```

1. **Which cores there are.** The ACPI MADT (the "APIC" table) lists each
   core's local APIC ID and whether it is enabled. LeptOS takes up to 32.
   The core the system booted on is CPU 0; the others are numbered in the
   table's order.
2. **Starting one.** CPU 0 sends the core an INIT interrupt, waits 10 ms,
   then sends a Startup interrupt (SIPI). Its vector names a page below
   1 MiB, where the core starts in 16-bit real mode. If the core has not
   answered within 1 ms, a second SIPI follows, as Intel's MultiProcessor
   Specification asks. The cores are started one at a time.
3. **The trampoline** (`src/kernel/asm/trampoline.asm`) is the code on that
   page. It takes the core to 32-bit protected mode, then to long mode, on
   small page tables of its own. These hold the kernel's half of the
   address space, and the first 1 GiB at its own address, so the page keeps
   running when paging goes on. It ends with a jump to `ap_main` on the
   core's own stack.
4. **`ap_main`** (`src/kernel/hardware/smp.c`) switches to the kernel's
   page tables, then sets up the core's own copy of what CPU 0 has:
   - a GDT and TSS of its own, with its own double-fault stack;
   - the shared IDT;
   - the PAT (write-combining for video memory);
   - the FPU, SSE and AVX settings;
   - SMEP and UMIP;
   - its local APIC, with every entry masked.

   The PIC's interrupts keep going to CPU 0 only. The core then measures
   its own local APIC timer against the HPET or the PM timer, reading the
   counter only, since CPU 0 uses the clock meanwhile. It says it is
   online, then waits for the scheduler.
5. **Joining.** Once the scheduler is set up, each core takes the big
   kernel lock, makes its own idle task, starts its own local APIC timer
   as its tick, and from then on picks tasks to run ("CPU n runs tasks").

A core that does not answer within a second is reported ("did not
start") and left alone, and no further one is started: it may still come
late, and would take the next one's stack. The system goes on with those
that run. A core without a tick of its own (no measured APIC timer, or
no hardware clock: `clock=tick`) stays halted.

## Each core's own

Each core has a `struct cpu` (`src/kernel/hardware/smp.h`): its task, its
idle task, whether it should switch tasks soon, its idle ticks, the
address space it has loaded. The kernel finds it through the GS register:
the GS base points at it, and the struct's first field points at itself,
so `mov %gs:0` gives its address (`this_cpu()`).

User programs have a GS of their own, so the way into the kernel swaps
them. `swapgs` trades the GS base with a second register,
`KERNEL_GS_BASE`. An interrupt from user mode does it first thing; the
way back to user mode does it last thing (`asm/isr.asm`,
`asm/usermode.asm`). NMI, double fault and machine check can come between
those two, so they read the GS base itself to decide.

## The big kernel lock

One core at a time runs kernel code. A core takes the lock when it enters
the kernel:
- a system call or interrupt from user mode;
- an interrupt while it halts in its idle loop.

It lets go when it returns to user mode, or halts in the idle loop. A task
switch keeps the lock: it belongs to the core, not the task. So the
kernel's old rule still holds: with interrupts off, nothing else changes
what we look at. That kept every driver, queue and table in the kernel
correct unchanged.

The lock is a ticket lock: each core takes the next number and waits its
turn, so they are served in the order they asked. The wait goes on with
interrupts off. A handler that wanted the lock on top of a waiter would
wait behind itself.

The other cores run user threads only. Kernel tasks stay on CPU 0: some
wait for the tick, and the tick happens on CPU 0, which needs the lock to
count it. A driver with I/O ports also stays on CPU 0, since each core has
its own TSS and port bitmap.

## Run queues

Each core keeps its own queue of ready tasks (`struct cpu`'s `rq_head`),
and runs them in turn: at each tick the task it ran goes to the back.
Woken tasks (next) and urgent threads (below) do not wait their turn. A
ready task is on exactly one queue; one that runs, sleeps or waits is on
none. Every task is still on one list of all tasks too: sleepers are
woken from it, and `ps` reads it.

**Where a task goes** when it becomes ready (made, woken, its sleep over):
1. the core it ran on last, if that one idles. Its cache may still hold
   the task's memory;
2. otherwise an idle core;
3. otherwise the core with the least work (its queue, plus the task it
   runs).

An idle core it lands on is sent the reschedule IPI, so it starts at once.

**Woken tasks first.** A task that was just woken is *fresh* until a tick
finds it running: it goes before those that compute, and interrupts one
that runs (which then finishes its tick). One read from a disk wakes half a
dozen services in turn, each for microseconds; if each waited a whole tick
behind a program that computes, reading 4 KB would take 26 ms beside one
such program and 82 ms beside two, instead of 0.1 ms (measured on one core
before this).

Those that compute still get their share. One that has waited two ticks
(`BEHIND_TICKS`) runs next, and until the tick no fresh task interrupts it
(`undisturbed`): at most one such turn in three ticks. The turn ends by the
clock, not when a tick finds the task running: a device that interrupts
just before each tick has the tick find its driver instead.

**Evening out.** Each time a core picks its next task, it may first take
one from the busiest queue: always when its own queue is empty, and when
it is two or more tasks shorter. An idle core picks at every tick, so
work does not pile up on one core while another sits idle.

## Urgent threads

Sound cannot wait: a block that is not ready when the card needs it is a
click. In turn behind a few busy threads, a thread would wait for tens of
milliseconds. So root may make a thread *urgent*, level 1 to 3 (0: like all
others):

```c
sys_procctl(RAT_PROC_SETRT, tid, 2);        /* tid 0: this thread */
sys_procctl(RAT_PROC_GETRT, tid, 0);        /* anybody may ask */
```

- A core picks the most urgent ready thread first; equals take turns.
- When one becomes ready, it goes to an idle core, or else to the one with
  the least urgent work, which switches to it at once, not at the next tick.
- A new thread, a child and a program started by `exec` are not urgent.

**The limit.** A thread that never stops would keep everything else from
running, so urgent threads have a budget in every window of 100 ms: 50 ms for
each thread, and 80 ms for all of them on one core. A thread that has used it
up is like all others until the next window: slower, not stopped. The rule is
in `rtlimit.c`, without the rest of the kernel, and `make rtlimit-check` tests
it on the build machine.

**Long system calls.** They run with interrupts off, so an urgent thread would
have to wait for their end. `mmap` can take that long, because it zeroes every
page: after every 16 it lets the others run (`sched_pause`). The pages hang on
the thread until all are ready and go into the address space together; a
thread ended meanwhile gives them back.

The sound's threads use it (docs/sound.md, "In time"). `SCHED_FIFO` and
`SCHED_RR` for POSIX programs are not there yet.

## Affinity

A thread's affinity is the set of cores it may run on, a bit each. It
starts as every core, and a new thread or child gets its creator's. The
calls are Linux's (declared with `_GNU_SOURCE`):

```c
#define _GNU_SOURCE
#include <sched.h>

cpu_set_t set;
CPU_ZERO(&set);
CPU_SET(2, &set);
sched_setaffinity(0, sizeof set, &set);    /* this thread: core 2 only */
int here = sched_getcpu();                  /* 2 */
```

- `sched_setaffinity(pid, ...)`, `sched_getaffinity(pid, ...)`: pid is a
  thread ID, 0 the calling thread. A process's pid is its main thread's.
  Another user's threads need root (`EPERM`). A set with no running core in
  it is refused (`EINVAL`). A thread that is gone is `ESRCH`.
- `pthread_setaffinity_np`, `pthread_getaffinity_np`: the same, for a
  `pthread_t`.
- `sched_getcpu()`: the core the caller runs on right now. It may move the
  next moment, unless it is pinned.
- `CPU_SET`, `CPU_CLR`, `CPU_ISSET`, `CPU_ZERO`, `CPU_COUNT`.

A thread moved off the core it runs on leaves it at once. A waiting
thread moves to a core it may use. The kernel knows 32 cores at most; a
set's bits past those are ignored. Underneath, these are three `SYS_PROCCTL`
operations: `RAT_PROC_GETAFFINITY`, `RAT_PROC_SETAFFINITY`,
`RAT_PROC_GETCPU` (`<rat/abi.h>`).

A kernel task or an I/O-port driver can run only on CPU 0, whatever its
affinity says.

## Between the cores

The cores interrupt each other (IPIs, sent through the local APIC):

| Vector | What for |
|---|---|
| `0xF0` reschedule | a task woke and this core is idle, or a thread here must stop or see a signal |
| `0xF1` TLB shootdown | drop a page translation that changed |
| `0xF2` | a core's own timer tick (not an IPI, but its own vector) |
| NMI | a panic: every other core stops |

**TLB shootdown.** A core keeps recent page translations in its TLB.
When the kernel changes or removes a page table entry, every core that
has that address space loaded must forget the old entry. Kernel
addresses are in every address space, so all cores must. The kernel
flushes its own TLB, sends the others `0xF1`, and waits until each has
answered. A core waiting for the lock cannot take the interrupt, so its
wait loop looks for flush requests itself.

Page tables that are empty after an unmapping are freed too
(`vmm_trim_tables`): taken out first, then the same flush, because the cores
also remember the way to a table, and freed after it.

**Ending threads elsewhere.** When a process exits, is killed or calls
exec, its other threads must stop first. A thread running on another core
right now is marked and sent `0xF0`. Its next way into the kernel ends
it, and the ender waits until it has, letting the lock go meanwhile. Only
one such ending runs at a time. When two threads of one process end it
together, the second finds itself ended.

**A panic** sends every other core an NMI, and they halt. Only the first
core to panic writes the crash record.

**Devices' interrupts.** A PIC line always comes to CPU 0. Once the cores
have joined, the MSIs are dealt out over them, CPU 1 first.
`docs/interrupts.md` has how, and `/proc/interrupts` shows where each
one goes and how many came on each core.

## Time on every core

The clock is one counter that every core reads: the HPET, or else the
ACPI PM timer. A core reads it under the big kernel lock, so the time
never goes back, whichever core asks. `clock_gettime` gives the same time
on every core.

Each core also has its own time stamp counter (TSC). It is fast to read,
but each one started counting when its core did. As each core starts,
it and CPU 0 bounce a flag 16 times, and the core works out how far
ahead of CPU 0's its TSC is. The fastest round trip is kept as the
margin. The boot log says the result:

```
SMP: TSC 3590 MHz, not invariant; the cores within 155 ns of CPU 0 (give or take 385)
```

An *invariant* TSC (CPUID 0x80000007) keeps its rate in every power
state; QEMU's emulated one does not say it is. The clock does not use the
TSC yet. These numbers say whether it could, on a given PC:
`/proc/cpuinfo` has each core's offset, and `hwreport` lists them.

## Programs using them

A program with several threads uses several cores by itself. libGL does so
for every GL program: it shares a picture's rows among one thread per core
(`docs/opengl.md`, "Threads").

## `ncpus=`

The kernel argument `ncpus=<n>` starts at most n processors in all, CPU 0
included. `ncpus=1` starts none of the others, as LeptOS did before. The
safe-mode menu entry has it (`docs/boot.md`, "Kernel arguments").

## VirtualBox

In VirtualBox LeptOS leaves the **last** processor off, so a machine with
four runs programs on three, and one with two on one:

```
SMP: 4 processors listed, 3 running (the last one is left to VirtualBox's timers)
```

Measured with VirtualBox 7.2.22 on Windows with Hyper-V in use (its log
says `Attempting fall back to NEM`): while a program computed on the last
processor without a system call, no processor got timer interrupts, for up
to several seconds. Sleeps, window timers and sound stopped; the pointer
and the keys, which come as interrupts of their own, went on. A program
computing on any other processor did no harm, and with the last one off
there is not one stall. It is not known whether VirtualBox does the same
where it uses the processor's virtualisation itself; a guest cannot tell
the two apart. `ncpus=<n>` with the number of processors the machine has
starts them all.

`lagtest` (in the tests pack) checks it: a thread sleeps 10 ms again and
again while others compute on each processor in turn, then on all.

## Seeing them

- `/proc/cpuinfo`: one paragraph per processor, in Linux's `key : value`
  shape: number, APIC ID, vendor, name, family, model, stepping, the APIC
  timer's clock, and whether it runs.
- `sysconf(_SC_NPROCESSORS_CONF)`: how many the firmware lists;
  `sysconf(_SC_NPROCESSORS_ONLN)`: how many run. Libraries that size
  thread pools by it (dav1d, FFmpeg) use these.
- The system call `SYS_CPUINFO` (`<rat/cpuinfo.h>`) gives one processor's
  record; anyone may ask. It has the core's ticks and idle ticks too: its
  busy share between two calls.
- The System Monitor shows a small bar per core beside its CPU graph. A
  process with threads on several cores can show more than 100%.
- `struct rat_procinfo` (`sys_procstat`) has each process's thread count,
  and the core its first thread runs or ran on.
- `/proc/interrupts`: each interrupt in use, how many came on each core,
  and where it goes now; each core's ticks, reschedule IPIs and TLB
  shootdowns (`docs/interrupts.md`).
- `/proc/cpuinfo` also has each core's TSC rate and offset, and whether
  it runs tasks.
- `hwreport` has a section for the cores: which started, which run tasks,
  their APIC timers and TSC offsets, and `/proc/interrupts`.

## Testing

`smptest` is one of the boot tests (GRUB: Tests > Boot tests). It checks
that:
- the two `sysconf` counts agree with each other;
- `SYS_CPUINFO` has a record for every processor, with distinct APIC IDs,
  CPU 0 running, and nothing past the last;
- `/proc/cpuinfo` has a paragraph per processor;
- without `ncpus=`, every listed processor runs (in VirtualBox all but the
  last);
- as many threads as processors finish in far less time than one after
  another (4 threads took 425 ms where one took 319 ms, in QEMU with 4);
- atomic and mutex counters shared by threads on several cores come out
  exact;
- a fork while another thread keeps writing gives the child a copy that
  holds still: the TLB shootdown reached the writer's core;
- exit, exec and SIGKILL of a process whose threads spin on other cores
  all end it;
- a thread's affinity starts as every running core; pinned to each core in
  turn, `sched_getcpu` says that one; another thread, moved while it
  spins, ends up there; an empty set, or one with no running core, is
  refused; a thread that is gone is `ESRCH`;
- as many spinning threads as cores are seen on every core;
- a stress run: rounds of short threads that sleep, yield and lock, with
  children forking and exiting meanwhile. The counters come out exact;
- `SYS_IRQINFO` lists the timer and the interrupts come; `/proc/interrupts`
  has a column per core and the LOC, RES and TLB rows; the other cores
  took reschedule IPIs; any MSI is sent elsewhere than CPU 0 (it prints
  `/proc/interrupts` into the boot log);
- each core's TSC offset was measured; two threads pinned to different
  cores read `CLOCK_MONOTONIC` in turn for 300 ms and never see it go back.

`lagtest` also has two threads wake each other through pipes beside
threads that compute: both must get on.

`rttest` tests urgent threads, on one core: only root gives and takes them;
beside two busy threads one runs at once when woken, an ordinary one after
some ticks; one that never stops, and three, leave time to the others; one
runs in the middle of an `mmap` of 64 MiB; four threads that map at once each
get their own zeroed pages; and programs killed in the middle of an `mmap`
lose no memory.

Only routing could be checked in QEMU, not an MSI arriving on another
core. QEMU's Intel HDA card gives LeptOS's `hdad` no interrupts even on
one processor (`ffplay` in `fftest` then waits forever), and QEMU
emulates none of the other cards LeptOS drives with MSI. With an HDA card
added, its MSI was addressed to CPU 1, as dealt. The other cores take
IPIs through the same local APIC an MSI arrives at.

Several cores are tested in VirtualBox (see "VirtualBox" above) and in
QEMU in WSL:

```
qemu-system-x86_64 -accel tcg,thread=multi -cpu max -smp 4 -m 3072 \
    -cdrom build/ratkernel.iso -boot d -display none -serial file:/tmp/q.log
```

Add the OVMF firmware (`-drive if=pflash,...` and `-machine q35`) to boot
with UEFI.

## Files

| File | What |
|---|---|
| `src/kernel/hardware/smp.c`, `smp.h` | the MADT, starting the cores, `ap_main`, `ncpus=`, the big kernel lock, IPIs, TLB shootdown, the TSC offsets |
| `src/kernel/hardware/irq.c`, `pci.c` | dealing the MSIs out over the cores, counting interrupts per core, `SYS_IRQINFO` |
| `src/kernel/hardware/isr.c`, `asm/isr.asm` | `swapgs`, taking and letting go of the lock on each entry |
| `src/kernel/process/sched.c` | each core's task, idle task and run queue, where a ready task goes, evening out, affinity, ending threads on other cores |
| `src/kernel/process/rtlimit.c`, `rtlimit.h` | how long urgent threads may run |
| `src/kernel/process/usermem.c` | `mmap`, with its pauses |
| `src/user/posix/thread.c`, `include/sched.h` | `sched_setaffinity`, `sched_getcpu`, `pthread_setaffinity_np` |
| `src/kernel/asm/trampoline.asm` | real mode to long mode, on the page below 1 MiB |
| `src/kernel/hardware/lapic.c` | INIT and SIPI, each core's local APIC |
| `src/kernel/hardware/gdt.c` | a GDT and TSS per core |
| `src/kernel/hwinfo.c`, `src/include/rat/cpuinfo.h` | `SYS_CPUINFO` |
| `src/user/programs/procfs/procfs.c` | `/proc/cpuinfo`, `/proc/interrupts` |
| `src/user/apps/hwreport/hwreport.c` | the report's cores section |
| `src/user/apps/smptest/`, `src/user/apps/rttest/` | the tests |
