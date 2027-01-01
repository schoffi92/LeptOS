/*
 * cpuprot.c: CPU features that protect the kernel from user programs.
 *
 * - SMEP (Supervisor Mode Execution Prevention): the CPU refuses to run
 *   code from a user page while in kernel mode. A kernel bug that jumps
 *   through a bad pointer cannot land in code a program put in its own
 *   memory.
 * - UMIP (User-Mode Instruction Prevention): sgdt, sidt, sldt, smsw and str
 *   fault in user mode. They show where the kernel keeps its tables (kernel
 *   addresses: a help to an attacker), and no program needs them.
 * - EFER.SCE off: the syscall instruction is not ours (system calls are int
 *   0x80); with SCE off it is an invalid instruction, not an entry into the
 *   kernel nobody set up.
 */

#include "cpuprot.h"
#include "cpu.h"
#include "../kernel.h"

#include <stdint.h>

#define EFER_SCE (1ull << 0)

/* SMEP and UMIP on this core; what it turned on in *smep, *umip. */
static void protect(int *smep, int *umip)
{
    uint32_t a, b, c, d;
    cpuid(0, &a, &b, &c, &d);
    if (a >= 7) {
        cpuid(7, &a, &b, &c, &d);
        if (b & (1u << 7)) {            /* SMEP */
            write_cr4(read_cr4() | (1ull << 20));
            *smep = 1;
        }
        if (c & (1u << 2)) {            /* UMIP */
            write_cr4(read_cr4() | (1ull << 11));
            *umip = 1;
        }
    }
}

void cpu_protect_init_cpu(void)
{
    uint64_t efer = rdmsr(MSR_EFER);
    if (efer & EFER_SCE)
        wrmsr(MSR_EFER, efer & ~EFER_SCE);
    int smep = 0, umip = 0;
    protect(&smep, &umip);
}

void cpu_protect_init(void)
{
    uint64_t efer = rdmsr(MSR_EFER);
    if (efer & EFER_SCE)
        wrmsr(MSR_EFER, efer & ~EFER_SCE);

    int smep = 0, umip = 0;     /* 1 once turned on */

    /* What the CPU has: cpuid leaf 7 (if there is one: leaf 0 gives the
       highest), SMEP in ebx bit 7, UMIP in ecx bit 2. Each turned on by
       its own CR4 bit (SMEP 20, UMIP 11): a CPU may have one and not the
       other (SMEP came years before UMIP). */
    protect(&smep, &umip);

    kprintf("CPU protections: SMEP %s, UMIP %s\n", smep ? "on" : "not offered",
            umip ? "on" : "not offered");
}
