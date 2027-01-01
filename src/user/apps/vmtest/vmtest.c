/*
 * vmtest - a boot self-test for virtual machines (docs/virtual-machines.md).
 * Where the processor cannot run them it checks that LeptOS says so.
 * Runs as root: most checks grant themselves a guest, as virtd would; the
 * ones about who may have one use an account made for them.
 */

#include <errno.h>
#include <hvm.h>
#include <pthread.h>
#include <pwd.h>
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/random.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "rat.h"

static int checks, failures;

static void check(int ok, const char *what)
{
    checks++;
    if (getenv("VMTEST_VERBOSE")) printf("vmtest: %s %s\n", ok ? "ok" : "BAD", what);
    if (!ok) {
        failures++;
        printf("vmtest: FAIL %s\n", what);
    }
}

/* ---- Memory ---------------------------------------------------------------- */

#define MIB (1ul << 20)

static sigjmp_buf back;

static void on_segv(int sig)
{
    (void)sig;
    siglongjmp(back, 1);
}

/* Does reading p fault? */
static int faults(const volatile char *p)
{
    if (sigsetjmp(back, 1))
        return 1;
    (void)*p;
    return 0;
}

static long free_kb(void)
{
    char text[1024] = "";
    FILE *f = fopen("/proc/meminfo", "r");
    size_t n = f ? fread(text, 1, sizeof text - 1, f) : 0;
    if (f)
        fclose(f);
    text[n] = '\0';
    const char *at = strstr(text, "MemFree:");
    return at ? atol(at + 8) : -1;
}

static char *give(uint64_t guest, uint64_t size, uint64_t flags, int64_t *result)
{
    struct rat_hvm_memory m = { .guest = guest, .size = size, .flags = flags };
    *result = sys_hvm(RAT_HVM_MEMORY, (uint64_t)&m, 0);
    return *result == 0 ? (char *)m.address : NULL;
}

static int64_t give_result(uint64_t guest, uint64_t size, uint64_t flags)
{
    int64_t r;
    give(guest, size, flags, &r);
    return r;
}

/* Run fn in a child: its exit code, or 1000 + the signal that ended it. */
static int in_child(int (*fn)(char *), char *arg)
{
    fflush(stdout);
    pid_t pid = fork();
    if (pid == 0)
        _exit(fn(arg));
    int status = 0;
    waitpid(pid, &status, 0);
    return WIFEXITED(status) ? WEXITSTATUS(status) : 1000 + WTERMSIG(status);
}

/* Allow this process a guest, as virtd does. */
static int64_t allow(uint64_t guest_max, uint64_t all_max)
{
    struct rat_hvm_grant g = { .pid = (uint64_t)getpid(), .guest_max = guest_max, .all_max = all_max };
    return sys_hvm(RAT_HVM_GRANT, (uint64_t)&g, 0);
}

static int child_looks(char *mem)
{
    if (!faults(mem) || !faults(mem + 8 * MIB))
        return 1;                           /* the guest's memory is not ours */
    if (sys_hvm(RAT_HVM_DESTROY, 0, 0) != RAT_ENOENT)
        return 2;
    if (sys_hvm(RAT_HVM_CREATE, 0, 0) != RAT_EPERM)
        return 3;                           /* the grant is not ours either */
    allow(MIB, MIB);
    return sys_hvm(RAT_HVM_CREATE, 0, 0) == 0 ? 0 : 4;
}

/* Ends with a guest and 64 MiB of it in use. */
static int child_leaves(char *unused)
{
    (void)unused;
    int64_t r;
    allow(64 * MIB, 72 * MIB);
    if (sys_hvm(RAT_HVM_CREATE, 0, 0) != 0)
        return 1;
    char *m = give(0, 64 * MIB, 0, &r);
    if (!m)
        return 2;
    memset(m, 1, 64 * MIB);
    return 0;
}

static void test_memory(void)
{
    struct sigaction sa = { .sa_handler = on_segv }, old;
    sigaction(SIGSEGV, &sa, &old);
    int64_t r;
    check(give_result(0, MIB, 0) == RAT_ENOENT, "memory without a guest");
    check(sys_hvm(RAT_HVM_CREATE, 0, 0) == RAT_EPERM, "a guest without a grant");
    check(allow(64 * MIB, 65 * MIB) == 0 && sys_hvm(RAT_HVM_CREATE, 0, 0) == 0, "a guest");
    check(sys_hvm(RAT_HVM_CREATE, 0, 0) == RAT_EEXIST, "a second guest");

    char *mem = give(0, 16 * MIB, 0, &r);
    check(mem != NULL, "16 MiB");
    if (!mem)
        return;
    char *rom = give(0xFFFF0000, 0x10000, RAT_HVM_MEM_READONLY, &r);
    check(rom != NULL && rom != mem, "a read-only piece below 4 GiB");
    check(give_result(16 * MIB - 4096, 8192, 0) == RAT_EEXIST, "two pieces at one address");
    check(give_result(32 * MIB + 1, 4096, 0) == RAT_EINVAL &&
          give_result(32 * MIB, 100, 0) == RAT_EINVAL && give_result(32 * MIB, 0, 0) == RAT_EINVAL &&
          give_result(32 * MIB, 4096, 0x80) == RAT_EINVAL &&
          give_result(RAT_HVM_GUEST_END - 4096, 8192, 0) == RAT_EINVAL &&
          give_result(~0ul << 12, 8192, 0) == RAT_EINVAL, "odd sizes, addresses and flags");
    check(give_result(1ul << 32, 49 * MIB, 0) == RAT_ENOSPC &&
          give_result(1ul << 32, 1ul << 38, 0) == RAT_ENOSPC, "more than its grant");
    check(sys_hvm(RAT_HVM_MEMORY, 0xFFFF800000000000ul, 0) == RAT_EFAULT, "a kernel address");

    int zero = 1;
    for (size_t i = 0; i < 16 * MIB; i += 4096 * 7)
        zero &= mem[i] == 0;
    check(zero, "new memory is zero");
    memset(mem, 0x5A, 3 * MIB);
    rom[0xFFF0] = 0x11;
    /* A page nobody touched, as a system call's buffer. */
    check(getentropy(mem + 8 * MIB + 100, 64) == 0, "a system call writes to it");

    check(munmap(mem, 4096) == -1 && munmap(mem - 4096, 16 * MIB) == -1 &&
          mprotect(mem, 4096, PROT_READ) == -1 && madvise(mem, 4096, MADV_DONTNEED) == -1 &&
          mmap(mem, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) ==
              MAP_FAILED && mmap(mem + 12 * MIB, 4096, PROT_NONE,
              MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED | MAP_NORESERVE, -1, 0) == MAP_FAILED,
          "munmap, mprotect and mmap leave it alone");
    char *other = mmap(NULL, 32 * MIB, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    check(other != MAP_FAILED && (other + 32 * MIB <= mem || other >= mem + 16 * MIB),
          "mmap goes elsewhere");
    munmap(other, 32 * MIB);

    allow(MIB, MIB);
    check(in_child(child_looks, mem) == 0, "a forked child has no guest");
    check(in_child(child_leaves, NULL) == 2, "no more than all guests together may have");
    check(mem[2 * MIB] == 0x5A && rom[0xFFF0] == 0x11, "the memory is still ours");

    check(sys_hvm(RAT_HVM_DESTROY, 0, 0) == 0 && faults(mem) && faults(rom), "the guest gone");
    check(sys_hvm(RAT_HVM_DESTROY, 0, 0) == RAT_ENOENT, "gone once");

    /* Everything comes back, also from a program that just ends. (The
       first round warms up the kernel's heap.) */
    int ended = in_child(child_leaves, NULL);
    long before = free_kb();
    for (int i = 0; i < 4; i++)
        ended |= in_child(child_leaves, NULL);
    long after = free_kb();
    check(ended == 0 && before > 0 && before - after < 8 * 1024, "the memory comes back");
    printf("vmtest: free memory %ld KiB before, %ld KiB after four guests of 64 MiB\n", before, after);
    sigaction(SIGSEGV, &old, NULL);
}

/* ---- Running guests ---------------------------------------------------------- */

/* The guests' code, copied to CODE in their memory. Data goes to absolute
   addresses there: DATA is 0x200000. */
#define CODE 0x1000
#define DATA 0x200000
__asm__(
    ".section .rodata\n"
    ".code16\n"
    /* Real mode: a word to a port, one back, a byte of memory. */
    "vt_real: mov $0xE9, %dx; mov $'L', %al; out %al, %dx; mov $'P', %al; out %al, %dx\n"
    "  in $0x60, %al; mov %al, 0x3000; hlt\n"
    "vt_real_end:\n"
    "vt_reset: ljmp $0x100, $0\n"           /* at FFFF:0, to CODE */
    "vt_reset_end:\n"
    "vt_spin16: jmp vt_spin16\n"
    "vt_spin16_end:\n"
    ".code64\n"
    /* 64-bit mode: what stops the guest and what does not. */
    "vt_long: movabs $0x1122334455667788, %rax; mov %rax, 0x200000; mov %rax, 0xA00000\n"
    "  mov $0x1B, %ecx; rdmsr; mov %eax, 0x200008\n"
    "  mov $0x40000000, %eax; cpuid; mov %ebx, 0x200010\n"
    "  mov $0xC0000100, %ecx; mov $0x200000, %eax; xor %edx, %edx; wrmsr\n"
    "  mov %fs:0, %rbx; mov %rbx, 0x200018\n"
    "  mov $0xC0000102, %ecx; mov $0x77, %eax; wrmsr\n"
    "  movq %rax, %xmm7; mov %rax, %dr1; out %al, $0x10; movq %xmm7, %rcx; mov %rcx, 0x200020\n"
    "  mov %dr1, %rcx; mov %rcx, 0x200028\n"
    "  mov $0xFEE00000, %esi\n"
    "vt_long_dev: mov 0x20(%rsi), %eax\n"
    "vt_long_dev_end: mov %eax, 0x200030\n"
    "  mov $0xFFFF0000, %esi\n"
    "vt_long_rom: movb $1, (%rsi)\n"
    "vt_long_rom_end: mov 0x10(%rsi), %al; mov %al, 0x200038\n"
    "vt_long_call: vmmcall; wbinvd; vmsave\n"
    "vt_long_end:\n"
    /* Interrupts: the handlers count at DATA + 0x100. */
    "vt_irq: cli; out %al, $0x11; xor %ebx, %ebx\n"
    "1: inc %ebx; cmp $100000, %ebx; jne 1b; out %al, $0x12\n"
    "  sti\n"
    "2: cmpl $1, 0x200100; jne 2b; out %al, $0x13\n"
    "  hlt; nop; out %al, $0x14\n"      /* (QEMU takes it an instruction late) */
    "  nop; out %al, $0x15\n"
    "  int3; ud2\n"
    "vt_irq_end:\n"
    "vt_isr: incl 0x200100; iretq\n"
    "vt_isr_end:\n"
    "vt_isr_code: mov (%rsp), %rax; mov %rax, 0x200108; add $8, %rsp; incl 0x200100; iretq\n"
    "vt_isr_code_end:\n"
    "vt_isr_ud: mov $0xDD, %al; out %al, $0x16; hlt\n"
    "vt_isr_ud_end:\n"
    /* Several processors, one counter; each says when it is done. */
    "vt_count: mov $200000, %ecx\n"
    "1: lock incq 0x200200; incq 0x200208; dec %ecx; jnz 1b; out %al, $0x20; hlt\n"
    "vt_count_end:\n"
    "vt_spin: jmp vt_spin\n"
    "vt_spin_end:\n"
    "vt_tsc: rdtsc; out %eax, $0x30\n"
    "vt_tsc_end:\n"
    "vt_ud: ud2\n"
    "vt_ud_end:\n"
    /* #DB on every instruction, with a handler that is stepped too. */
    "vt_step: pushfq; orl $0x100, (%rsp); popfq\n"
    "1: jmp 1b\n"
    "vt_step_end:\n"
    ".previous\n");

#define GUEST(name) extern const uint8_t vt_##name[], vt_##name##_end[]
extern const uint8_t vt_long_call[];
GUEST(real); GUEST(reset); GUEST(spin16); GUEST(long); GUEST(long_dev); GUEST(long_rom); GUEST(irq);
GUEST(isr); GUEST(isr_code); GUEST(isr_ud); GUEST(count); GUEST(spin); GUEST(tsc); GUEST(ud); GUEST(step);
#define PUT(at, name) memcpy((at), vt_##name, (size_t)(vt_##name##_end - vt_##name))

static char *gmem, *grom;
static struct rat_hvm_run run0;
static struct rat_hvm_info vm;

static int64_t enter(int cpu, struct rat_hvm_run *r)
{
    return sys_hvm(RAT_HVM_RUN, (uint64_t)cpu, (uint64_t)r);
}

static volatile int alarms;
static void on_alarm(int sig) { (void)sig; alarms++; }

/* The same, but not for ever: a guest that hangs fails the test. */
static int64_t go(int cpu, struct rat_hvm_run *r)
{
    int before = alarms;
    alarm(10);
    int64_t e = enter(cpu, r);
    alarm(0);
    if (alarms != before)
        printf("vmtest: hung at %lx, flags %lx, irq %x, counter %u\n", r->rip, r->rflags, r->irq,
               *(uint32_t *)(gmem + DATA + 0x100));
    return e;
}

/* Go on after the instruction it stopped at. */
static uint32_t step(int cpu, struct rat_hvm_run *r)
{
    r->rip = r->next_rip;
    return go(cpu, r) == 0 ? r->exit : 0;
}

/* A new guest: 16 MiB, a ROM below 4 GiB, one processor. */
static int new_guest(void)
{
    int64_t r;
    sys_hvm(RAT_HVM_DESTROY, 0, 0);
    allow(64 * MIB, 64 * MIB);
    if (sys_hvm(RAT_HVM_CREATE, 0, 0) != 0 || !(gmem = give(0, 16 * MIB, 0, &r)) ||
        !(grom = give(0xFFFF0000, 0x10000, RAT_HVM_MEM_READONLY, &r)))
        return -1;
    memset(&run0, 0, sizeof run0);
    return (int)sys_hvm(RAT_HVM_CPU_ADD, 0, 0);
}

/* Processor cpu into 64-bit mode at CODE, the first 4 GiB mapped as they
   are, interrupt handlers for all vectors. */
static void to_long(int cpu, struct rat_hvm_run *r)
{
    uint64_t *pml4 = (uint64_t *)(gmem + 0x10000), *pdpt = pml4 + 512, *pd = pdpt + 512;
    pml4[0] = 0x11000 | 7;
    for (uint64_t i = 0; i < 4; i++)
        pdpt[i] = (0x12000 + i * 4096) | 7;
    for (uint64_t i = 0; i < 2048; i++)
        pd[i] = i << 21 | 0x87;
    uint64_t *gdt = (uint64_t *)(gmem + 0x6000);
    gdt[1] = 0x00AF9B000000FFFFul;
    gdt[2] = 0x00CF93000000FFFFul;
    PUT(gmem + 0x8000, isr);
    PUT(gmem + 0x8100, isr_code);
    PUT(gmem + 0x8200, isr_ud);
    uint64_t *idt = (uint64_t *)(gmem + 0x7000);
    for (int v = 0; v < 256; v++) {
        uint64_t to = v == 13 ? 0x8100 : v == 6 ? 0x8200 : 0x8000;
        idt[v * 2] = (to & 0xFFFF) | 8ul << 16 | 0x8E00ul << 32;
        idt[v * 2 + 1] = 0;
    }
    struct rat_hvm_state s;
    sys_hvm(RAT_HVM_GET_STATE, (uint64_t)cpu, (uint64_t)&s);
    s.cs = (struct rat_hvm_segment){ 8, 0xA9B, 0xFFFFFFFF, 0 };
    s.ss = s.ds = s.es = (struct rat_hvm_segment){ 16, 0xC93, 0xFFFFFFFF, 0 };
    s.gdtr = (struct rat_hvm_segment){ 0, 0, 23, 0x6000 };
    s.idtr = (struct rat_hvm_segment){ 0, 0, 4095, 0x7000 };
    s.cr3 = 0x10000;
    s.cr4 = 1 << 5 | 3 << 9;                /* PAE, SSE */
    s.cr0 = 0x80000033;                     /* PG NE ET MP PE */
    s.efer = 1 << 8 | 1 << 10;              /* LME LMA */
    sys_hvm(RAT_HVM_SET_STATE, (uint64_t)cpu, (uint64_t)&s);
    memset(r, 0, sizeof *r);
    r->rip = CODE;
    r->regs[RAT_HVM_RSP] = 0x9000 + 0x1000 * (uint64_t)(cpu + 1);
}

static uint64_t data(uint64_t offset)
{
    return *(volatile uint64_t *)(gmem + DATA + offset);
}

static void test_real(void)
{
    struct rat_hvm_run *r = &run0;
    int cpu = new_guest();
    check(cpu == 0, "a processor");
    struct rat_hvm_state s;
    check(sys_hvm(RAT_HVM_GET_STATE, 0, (uint64_t)&s) == 0 && s.cs.base == 0xFFFF0000 && s.efer == 0,
          "it is as after a reset");
    check(sys_hvm(RAT_HVM_GET_STATE, 1, (uint64_t)&s) == RAT_ENOENT &&
          sys_hvm(RAT_HVM_RUN, 7, (uint64_t)r) == RAT_ENOENT, "no other processor");
    check(sys_hvm(RAT_HVM_RUN, 0, 0xFFFF800000000000ul) == RAT_EFAULT &&
          sys_hvm(RAT_HVM_SET_STATE, 0, 0x10) == RAT_EFAULT, "bad addresses");

    /* From the reset vector, in the ROM. */
    PUT(grom + 0xFFF0, reset);
    PUT(gmem + CODE, real);
    r->rip = 0xFFF0;
    check(go(0, r) == 0 && r->exit == RAT_HVM_EXIT_IO && r->address == 0xE9 && r->size == 1 &&
          r->access == RAT_HVM_ACCESS_WRITE && (uint8_t)r->regs[RAT_HVM_RAX] == 'L',
          "from the reset vector to a port");
    check(step(0, r) == RAT_HVM_EXIT_IO && (uint8_t)r->regs[RAT_HVM_RAX] == 'P', "and again");
    check(step(0, r) == RAT_HVM_EXIT_IO && r->address == 0x60 && !(r->access & RAT_HVM_ACCESS_WRITE),
          "in from a port");
    r->regs[RAT_HVM_RAX] = 0x42;
    check(step(0, r) == RAT_HVM_EXIT_HALT && gmem[0x3000] == 0x42, "its memory is ours; hlt");
}

static void test_long(void)
{
    struct rat_hvm_run *r = &run0;
    new_guest();
    to_long(0, r);
    PUT(gmem + CODE, long);
    if (vm.vendor == RAT_HVM_VENDOR_INTEL)          /* its own two: vmcall, vmxoff */
        memcpy(gmem + CODE + (vt_long_call - vt_long), "\x0F\x01\xC1\x0F\x09\x0F\x01\xC4", 8);
    grom[0x10] = 0x33;
    struct rat_hvm_state s;
    check(go(0, r) == 0 && r->exit == RAT_HVM_EXIT_MSR && r->address == 0x1B && !r->access &&
          data(0) == 0x1122334455667788ul && *(uint64_t *)(gmem + 0xA00000) == data(0),
          "64-bit mode; its page tables; rdmsr");
    r->regs[RAT_HVM_RAX] = 0xFEE00900;
    check(step(0, r) == RAT_HVM_EXIT_CPUID && r->regs[RAT_HVM_RAX] == 0x40000000 &&
          (uint32_t)data(8) == 0xFEE00900, "cpuid");
    r->regs[RAT_HVM_RBX] = 0xCAFE;
    /* Our own SSE registers stay ours, and the guest's its. */
    uint64_t mine = 0xABCDEF, after;
    __asm__ volatile("movq %0, %%xmm7" : : "r"(mine) : "xmm7");
    uint32_t e = step(0, r);
    __asm__ volatile("movq %%xmm7, %0" : "=r"(after));
    check(e == RAT_HVM_EXIT_IO && r->address == 0x10 && (uint32_t)data(16) == 0xCAFE &&
          data(24) == data(0), "its FS base needs no stop");
    check(after == mine, "the program's SSE registers");
    sys_hvm(RAT_HVM_GET_STATE, 0, (uint64_t)&s);
    check(s.kernel_gs_base == 0x77 && s.fs.base == DATA && s.dr[1] == 0x77 && s.efer == 0x500 && s.cpl == 0,
          "GET_STATE");
    check(step(0, r) == RAT_HVM_EXIT_MEMORY && r->address == 0xFEE00020 && !r->access &&
          data(32) == 0x77 && data(40) == 0x77, "a device's address; its SSE and debug registers");
    r->regs[RAT_HVM_RAX] = 0x1234;
    r->rip += (uint64_t)(vt_long_dev_end - vt_long_dev);
    check(go(0, r) == 0 && r->exit == RAT_HVM_EXIT_MEMORY && r->address == 0xFFFF0000 &&
          r->access == RAT_HVM_ACCESS_WRITE && (uint32_t)data(48) == 0x1234 && grom[0] == 0,
          "a write to the read-only piece");
    r->rip += (uint64_t)(vt_long_rom_end - vt_long_rom);
    check(go(0, r) == 0 && r->exit == RAT_HVM_EXIT_HYPERCALL && (uint8_t)data(56) == 0x33,
          "a read from it; a hypercall");
    check(step(0, r) == RAT_HVM_EXIT_INSTRUCTION && r->instruction == RAT_HVM_I_WBINVD &&
          step(0, r) == RAT_HVM_EXIT_INSTRUCTION && r->instruction == RAT_HVM_I_OTHER,
          "wbinvd, vmsave or vmxoff");
}

static void test_irq(void)
{
    struct rat_hvm_run *r = &run0;
    new_guest();
    to_long(0, r);
    PUT(gmem + CODE, irq);
    check(go(0, r) == 0 && r->address == 0x11, "interrupts off");
    r->irq = RAT_HVM_IRQ | 0x41;
    check(step(0, r) == RAT_HVM_EXIT_IO && r->address == 0x12 && (uint32_t)data(0x100) == 0 &&
          r->irq == (RAT_HVM_IRQ | 0x41), "an interrupt waits for sti");
    check(step(0, r) == RAT_HVM_EXIT_IO && r->address == 0x13 && r->irq == 0, "and comes");
    check(step(0, r) == RAT_HVM_EXIT_HALT, "hlt");
    r->irq = RAT_HVM_IRQ | 0x42;
    check(step(0, r) == RAT_HVM_EXIT_IO && r->address == 0x14 && (uint32_t)data(0x100) == 2,
          "an interrupt after hlt");
    r->event = RAT_HVM_EVENT(2, RAT_HVM_EVENT_NMI, 0, 0);
    check(step(0, r) == RAT_HVM_EXIT_IO && r->address == 0x15 && (uint32_t)data(0x100) == 3 && r->event == 0,
          "an NMI");
    r->event = RAT_HVM_EVENT(13, RAT_HVM_EVENT_EXCEPTION, 1, 0x1238);
    check(step(0, r) == RAT_HVM_EXIT_IO && r->address == 0x16 && (uint32_t)data(0x100) == 5 &&
          data(0x108) == 0x1238, "an exception with its code; int3 and ud2 of its own");

    /* The clock: what we add to it. */
    to_long(0, r);
    PUT(gmem + CODE, tsc);
    struct rat_hvm_state s;
    sys_hvm(RAT_HVM_GET_STATE, 0, (uint64_t)&s);
    s.tsc_offset = 0ul - __builtin_ia32_rdtsc();
    sys_hvm(RAT_HVM_SET_STATE, 0, (uint64_t)&s);
    check(go(0, r) == 0 && r->address == 0x30 && r->size == 4 && r->regs[RAT_HVM_RDX] < 4,
          "its time stamp counter starts from 0");
}

/* ---- Guests that will not stop, and mean ones --------------------------------- */

static void *kicker(void *cpu)
{
    usleep(100000);
    sys_hvm(RAT_HVM_KICK, (uint64_t)cpu, 0);
    return NULL;
}

static volatile int busy_result;
static void *meddler(void *unused)
{
    (void)unused;
    usleep(50000);
    struct rat_hvm_state s;
    int64_t r;
    busy_result = sys_hvm(RAT_HVM_GET_STATE, 0, (uint64_t)&s) == RAT_EBUSY &&
                  sys_hvm(RAT_HVM_RUN, 0, (uint64_t)&s) == RAT_EBUSY &&
                  sys_hvm(RAT_HVM_DESTROY, 0, 0) == RAT_EBUSY && give(32 * MIB, MIB, 0, &r) != NULL;
    sys_hvm(RAT_HVM_KICK, 0, 0);
    return NULL;
}

static long now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

/* A guest that spins, in a child to be killed. */
static int child_spins(char *unused)
{
    (void)unused;
    new_guest();
    to_long(0, &run0);
    PUT(gmem + CODE, spin);
    for (;;)
        enter(0, &run0);
    return 0;
}

static void test_mean(void)
{
    struct rat_hvm_run *r = &run0;
    pthread_t t;
    new_guest();
    to_long(0, r);
    PUT(gmem + CODE, spin);
    pthread_create(&t, NULL, kicker, (void *)0);
    check(go(0, r) == 0 && r->exit == RAT_HVM_EXIT_INTERRUPTED && r->rip == CODE, "KICK stops a loop");
    pthread_join(t, NULL);
    sys_hvm(RAT_HVM_KICK, 0, 0);
    check(go(0, r) == 0 && r->exit == RAT_HVM_EXIT_INTERRUPTED, "a KICK before RUN counts");

    alarms = 0;
    struct itimerval it = { .it_value = { 0, 100000 } };
    setitimer(ITIMER_REAL, &it, NULL);
    check(enter(0, r) == 0 && r->exit == RAT_HVM_EXIT_INTERRUPTED && alarms == 1, "so does a signal");

    pthread_create(&t, NULL, meddler, NULL);
    go(0, r);
    pthread_join(t, NULL);
    check(busy_result, "a running processor is busy; memory can be added");

    /* Two spinning guests, killed. The rest of the system goes on meanwhile. */
    pid_t pid[2];
    fflush(stdout);
    for (int i = 0; i < 2; i++)
        if ((pid[i] = fork()) == 0)
            _exit(child_spins(NULL));
    long start = now_ms();
    usleep(300000);
    long slept = now_ms() - start;
    int status[2] = { 0, 0 };
    for (int i = 0; i < 2; i++) {
        kill(pid[i], SIGKILL);
        waitpid(pid[i], &status[i], 0);
    }
    check(slept < 1500 && WIFSIGNALED(status[0]) && WIFSIGNALED(status[1]), "spinning guests, killed");

    to_long(0, r);
    PUT(gmem + CODE, ud);
    struct rat_hvm_state s, bad;
    sys_hvm(RAT_HVM_GET_STATE, 0, (uint64_t)&s);
    bad = s;
    bad.idtr.limit = 0;
    sys_hvm(RAT_HVM_SET_STATE, 0, (uint64_t)&bad);
    check(go(0, r) == 0 && r->exit == RAT_HVM_EXIT_SHUTDOWN, "a triple fault");

    /* Registers that make no sense: refused, or an odd guest; not our end. */
    int refused = 0;
    for (int i = 0; i < 8; i++) {
        to_long(0, r);
        sys_hvm(RAT_HVM_GET_STATE, 0, (uint64_t)&bad);
        if (i == 0) bad.cr0 = 0x80000000;               /* paging without protection */
        if (i == 1) bad.cr0 = 1ul << 40;
        if (i == 2) bad.cr4 = ~0ul;
        if (i == 3) bad.cr3 = ~0ul;
        if (i == 4) bad.efer = ~0ul;
        if (i == 5) memset(&bad, 0xFF, sizeof bad);
        if (i == 6) r->event = ~0ul;
        if (i == 7) bad.lstar = bad.cstar = bad.kernel_gs_base = bad.fs.base = 1ul << 63;
        sys_hvm(RAT_HVM_SET_STATE, 0, (uint64_t)&bad);
        pthread_create(&t, NULL, kicker, (void *)0);
        refused += go(0, r) == 0 && r->exit == RAT_HVM_EXIT_INVALID;
        pthread_join(t, NULL);
        sys_hvm(RAT_HVM_KICK, 0, 0);
        go(0, r);                                       /* use the kick up */
    }
    printf("vmtest: %d of 8 senseless states refused by the processor\n", refused);

    /* Single steps for ever, in the handler too. */
    new_guest();
    to_long(0, r);
    PUT(gmem + CODE, step);
    pthread_create(&t, NULL, kicker, (void *)0);
    check(go(0, r) == 0 && r->exit == RAT_HVM_EXIT_INTERRUPTED && (uint32_t)data(0x100) > 10,
          "a guest stepping through itself");
    pthread_join(t, NULL);
}

/* ---- Several processors ------------------------------------------------------- */

#define CPUS 4
static struct rat_hvm_run runs[CPUS];

static void *processor(void *arg)
{
    long cpu = (long)arg;
    struct rat_hvm_run *r = &runs[cpu];
    if (enter((int)cpu, r) != 0 || r->exit != RAT_HVM_EXIT_IO || r->address != 0x20)
        return NULL;
    r->rip = r->next_rip;
    return enter((int)cpu, r) == 0 && r->exit == RAT_HVM_EXIT_HALT ? r : NULL;
}

static void test_smp(void)
{
    new_guest();
    for (int i = 1; i < CPUS; i++)
        check(sys_hvm(RAT_HVM_CPU_ADD, 0, 0) == i, "another processor");
    for (int i = 0; i < CPUS; i++)
        to_long(i, &runs[i]);
    PUT(gmem + CODE, count);
    pthread_t t[CPUS];
    int good = 1;
    for (long i = 0; i < CPUS; i++)
        pthread_create(&t[i], NULL, processor, (void *)i);
    for (int i = 0; i < CPUS; i++) {
        void *ok;
        pthread_join(t[i], &ok);
        good &= ok != NULL;
    }
    check(good && data(0x200) == 200000 * CPUS, "four processors, one counter");
    printf("vmtest: four processors counted to %lu with lock, %lu without\n", data(0x200), data(0x208));
    int more = 0;
    while (sys_hvm(RAT_HVM_CPU_ADD, 0, 0) >= 0)
        more++;
    check(more == RAT_HVM_CPU_MAX - CPUS && sys_hvm(RAT_HVM_CPU_ADD, 0, 0) == RAT_EFULL,
          "so many processors, no more");
    sys_hvm(RAT_HVM_DESTROY, 0, 0);
}

/* ---- Who may have one: virtd ------------------------------------------------- */

#define CONF  "/etc/virt.conf"
#define ASIDE "/etc/virt.conf.vmtest"      /* the real one, while ours is there */
#define USER  "vmtester"

static int run(const char *command)
{
    fflush(stdout);
    int r = system(command);
    return WIFEXITED(r) ? WEXITSTATUS(r) : -1;
}

/* As the test's user: 0 it got a guest, 1 refused, else what went wrong. */
static int child_asks(char *want)
{
    struct passwd *pw = getpwnam(USER);
    if (!pw || setgid(pw->pw_gid) != 0 || setuid(pw->pw_uid) != 0)
        return 10;
    if (allow(MIB, MIB) != RAT_EPERM)
        return 11;                          /* only root grants */
    uint64_t max = 0;
    int64_t r = sys_hvm_ask(&max);
    if (r == RAT_EPERM)
        return sys_hvm(RAT_HVM_CREATE, 0, 0) == RAT_EPERM ? 1 : 12;
    struct rat_procstat ps = { .max = 0 };
    sys_procstat(&ps);
    uint64_t expected = ps.mem_total_kib * 1024 / strtoul(want, NULL, 10);
    if (r != 0 || max > expected || expected - max > MIB)
        return 13;
    if (sys_hvm(RAT_HVM_CREATE, 0, 0) != 0)
        return 14;
    max &= ~4095ul;
    if (give_result(0, max + 4096, 0) != RAT_ENOSPC)
        return 15;
    return give_result(0, max, 0) == 0 ? 0 : 16;
}

/* <hvm.h>, as a program of a member uses it. */
static int child_library(char *unused)
{
    (void)unused;
    struct passwd *pw = getpwnam(USER);
    if (!pw || setgid(pw->pw_gid) != 0 || setuid(pw->pw_uid) != 0)
        return 10;
    struct rat_hvm_info info;
    if (hvm_info(&info) != 0 || info.state != RAT_HVM_READY)
        return 11;
    if (hvm_cpu_add() != -1 || errno != ENOENT)
        return 12;
    uint64_t max = 0;
    if (hvm_create(&max) != 0 || max < MIB || hvm_cpu_add() != 0)
        return 13;
    if (hvm_memory(0, max + 4096 * 4096, 0) != NULL || errno != ENOMEM)
        return 14;
    char *m = hvm_memory(0, MIB, 0);
    if (!m)
        return 15;
    static const unsigned char code[] = { 0x0F, 0xA2, 0xF4, 0x90 };     /* cpuid; hlt; nop */
    memcpy(m + 0x8000, code, sizeof code);
    *(uint64_t *)(m + 0x1000) = 0x2003;
    *(uint64_t *)(m + 0x2000) = 0x3003;
    *(uint64_t *)(m + 0x3000) = 0x83;                                   /* the first 2 MiB */
    struct rat_hvm_state s;
    if (hvm_get_state(0, &s) != 0)
        return 16;
    hvm_long_mode(&s, 0x1000);
    if (hvm_set_state(0, &s) != 0)
        return 17;
    struct rat_hvm_run r = { .rip = 0x8000, .rflags = 2, .regs[RAT_HVM_RAX] = 1 };
    alarm(20);
    if (hvm_run(0, &r) != 0 || r.exit != RAT_HVM_EXIT_CPUID)
        return 18;
    hvm_cpuid(&r, 0, 1);
    if (r.rip != 0x8002 || !(r.regs[RAT_HVM_RCX] >> 31 & 1) || (r.regs[RAT_HVM_RDX] >> 9 & 1))
        return 19;                          /* a virtual machine, no local APIC */
    if (hvm_run(0, &r) != 0 || r.exit != RAT_HVM_EXIT_HALT)
        return 20;
    r.regs[RAT_HVM_RAX] = 0x80000001;
    r.next_rip = r.rip;
    hvm_cpuid(&r, 0, 1);
    if (r.regs[RAT_HVM_RCX] & 4)
        return 21;                          /* no SVM in it */
    hvm_exception(&r, 13, 1, 0);            /* no IDT: a triple fault */
    if (hvm_run(0, &r) != 0 || r.exit != RAT_HVM_EXIT_SHUTDOWN)
        return 22;
    if (hvm_kick(0) != 0 || hvm_kick(1) != -1 || hvm_destroy() != 0 || hvm_destroy() != -1)
        return 23;
    return 0;
}

static void test_who(void)
{
    if (access(ASIDE, F_OK) == 0)           /* a test cut off: put it back */
        rename(ASIDE, CONF);
    check(sys_hvm_ask(NULL) == RAT_EPERM, "root is not in the group virt");
    run("/bin/userdel -r " USER " > /dev/null 2>&1");
    if (run("/bin/useradd " USER " > /dev/null") != 0) {
        check(0, "an account for the test");
        return;
    }
    check(in_child(child_asks, "3") == 1, "a user not in the group is refused");
    check(run("/bin/usermod -v " USER " > /dev/null") == 0, "usermod -v");

    /* Ours, so that the test does not depend on what somebody wrote. */
    int had = rename(CONF, ASIDE) == 0;
    int r = in_child(child_asks, "3");
    check(r == 0, "a member may have a guest, of a third of the RAM without a file");
    r = in_child(child_library, NULL);
    if (r)
        printf("vmtest: child_library: %d\n", r);
    check(r == 0, "<hvm.h>");
    FILE *f = fopen(CONF, "w");
    if (f) {
        fputs("# vmtest\nguest_memory=1/5\nall_guests=50%\n", f);
        fclose(f);
    }
    r = in_child(child_asks, "5");
    check(r == 0, "the file's limit counts at once");
    remove(CONF);
    if (had)
        rename(ASIDE, CONF);

    check(run("/bin/usermod -V " USER " > /dev/null") == 0 && in_child(child_asks, "3") == 1,
          "usermod -V: refused again");
    run("/bin/userdel -r " USER " > /dev/null");
}

int main(void)
{
    memset(&vm, 0xFF, sizeof vm);
    check(sys_hvm_info(&vm) == 0 && vm.state <= RAT_HVM_NO_MEMORY, "RAT_HVM_INFO");

    /* No more than the caller has room for. */
    uint32_t part[2] = { 0xFFFFFFFF, 0xFFFFFFFF };
    check(syscall3(SYS_HVM, RAT_HVM_INFO, (uint64_t)part, 4) == 0 && part[0] == vm.state &&
          part[1] == 0xFFFFFFFF, "a short record");
    check(syscall3(SYS_HVM, RAT_HVM_INFO, (uint64_t)part, 0) == RAT_EINVAL, "an empty record");
    check(syscall3(SYS_HVM, RAT_HVM_INFO, 0xFFFF800000000000ul, sizeof vm) == RAT_EFAULT,
          "a kernel address");
    check(syscall3(SYS_HVM, 0xFFFF, 0, 0) == RAT_EINVAL, "an unknown operation");

    char text[8192] = "";
    FILE *f = fopen("/proc/cpuinfo", "r");
    size_t n = f ? fread(text, 1, sizeof text - 1, f) : 0;
    if (f)
        fclose(f);
    text[n] = '\0';
    check(strstr(text, vm.state != RAT_HVM_READY ? "virtualization\t: none"
                 : vm.vendor == RAT_HVM_VENDOR_INTEL ? "virtualization\t: Intel VT-x"
                                                     : "virtualization\t: AMD SVM") != NULL,
          "/proc/cpuinfo agrees");

    if (vm.state == RAT_HVM_READY) {
        check(vm.asids >= 2 && vm.cpus == (uint32_t)sysconf(_SC_NPROCESSORS_ONLN),
              "it is on, on every processor");
        printf("vmtest: %s revision %u, %u ASIDs, features %x, on %u processors\n",
               vm.vendor == RAT_HVM_VENDOR_INTEL ? "Intel VT-x" : "AMD SVM", vm.revision, vm.asids, vm.features, vm.cpus);
        test_memory();
        struct sigaction sa = { .sa_handler = on_alarm };
        sigaction(SIGALRM, &sa, NULL);
        test_real();
        test_long();
        test_irq();
        test_mean();
        test_smp();
        test_who();
    } else {
        check(vm.cpus == 0 || vm.state == RAT_HVM_SOME_CPUS || vm.state == RAT_HVM_NO_MEMORY,
              "none switched on");
        check(sys_hvm(RAT_HVM_CREATE, 0, 0) == RAT_ENXIO, "no guest here");
        printf("vmtest: no virtual machines on this computer (state %u)\n", vm.state);
    }

    if (failures)
        printf("vmtest: FAILED %d of %d checks\n", failures, checks);
    else
        printf("vmtest: all %d checks passed\n", checks);
    return failures != 0;
}
