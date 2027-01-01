#pragma once

#include <stdint.h>

/*
 * x87 FPU, SSE and AVX state.
 *
 * User programs may use floating point and SSE (the C compiler uses SSE for
 * double, memcpy and more), and AVX where the CPU has it (FFmpeg, dav1d and
 * SDL pick it up by themselves). The registers belong to the program, so
 * every task has its own copy of them: saved when the task stops running,
 * loaded when it runs again.
 *
 * Two ways to save them:
 *   - fxsave/fxrstor: x87 and SSE (the 16 xmm registers), a fixed 512-byte
 *     area. Every x86-64 CPU has them.
 *   - xsave/xrstor: the same 512 bytes, a 64-byte header, then one part per
 *     "state component" the OS turned on in XCR0. We turn on x87, SSE and
 *     AVX (the upper halves of the ymm registers): 832 bytes. The CPU says
 *     the size (CPUID leaf 0xD), so it is never hard-coded.
 * A CPU without XSAVE or AVX gets the first way, and programs see no AVX:
 * they ask the CPU (CPUID's OSXSAVE bit, then XGETBV) whether the OS saves
 * the ymm registers, and only use AVX if it does.
 *
 * AVX-512 is left off: its state is 2 KiB more per thread, and its code
 * often runs at lower clock speeds.
 *
 * The kernel itself never uses these registers (it is compiled with
 * -mgeneral-regs-only), so interrupts and system calls leave them alone.
 */

#define FPU_STATE_ALIGN 64      /* xsave needs 64; fxsave 16 */
#define FPU_STATE_MAX   4096    /* larger than any area we turn on */

extern uint32_t fpu_state_size;     /* bytes of one task's area */
extern int fpu_xsave;               /* 1: xsave/xrstor; 0: fxsave/fxrstor */
extern uint64_t fpu_xcr0;           /* the state components saved (xsave) */

void fpu_init(void);                        /* enable FPU, SSE (AVX), make the template */
void fpu_init_cpu(void);                    /* another core: the same settings as CPU 0 */
void fpu_init_state(uint8_t *state);        /* a clean state for a new task */

/* A task's area: fpu_state_size bytes, aligned, already a clean state.
   *raw is what to hand to fpu_state_free. */
uint8_t *fpu_state_alloc(void **raw);
void fpu_state_free(void *raw);

/* One line for the boot log: "xsave, 832 bytes: x87 SSE AVX". */
const char *fpu_describe(void);

static inline void fpu_save(uint8_t *state)
{
    if (fpu_xsave)
        __asm__ volatile("xsave64 (%0)" : : "r"(state),
                         "a"((uint32_t)fpu_xcr0), "d"((uint32_t)(fpu_xcr0 >> 32))
                         : "memory");
    else
        __asm__ volatile("fxsave64 (%0)" : : "r"(state) : "memory");
}

static inline void fpu_restore(const uint8_t *state)
{
    if (fpu_xsave)
        __asm__ volatile("xrstor64 (%0)" : : "r"(state),
                         "a"((uint32_t)fpu_xcr0), "d"((uint32_t)(fpu_xcr0 >> 32))
                         : "memory");
    else
        __asm__ volatile("fxrstor64 (%0)" : : "r"(state) : "memory");
}
