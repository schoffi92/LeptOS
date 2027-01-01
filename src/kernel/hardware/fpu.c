#include "fpu.h"
#include "cpu.h"
#include "../kernel.h"
#include "../memory/heap.h"

#define CR0_MP (1ull << 1)      /* "monitor coprocessor": wait/fwait obeys TS */
#define CR0_EM (1ull << 2)      /* "no FPU": every FPU/SSE instruction faults */
#define CR0_TS (1ull << 3)      /* "task switched": next FPU use faults (#NM) */
#define CR0_NE (1ull << 5)      /* report x87 errors as exception 16 */
#define CR4_OSFXSR     (1ull << 9)   /* the OS saves SSE state: SSE allowed */
#define CR4_OSXMMEXCPT (1ull << 10)  /* SIMD errors as exception 19 */
#define CR4_OSXSAVE    (1ull << 18)  /* xsave, xgetbv/xsetbv allowed; XCR0 used */

#define CPUID1_ECX_XSAVE (1u << 26)
#define CPUID1_ECX_AVX   (1u << 28)
#define CPUID1_EDX_FXSR  (1u << 24)

/* XCR0's bits: which state components xsave saves and the CPU allows. */
#define XCR0_X87 (1ull << 0)
#define XCR0_SSE (1ull << 1)
#define XCR0_AVX (1ull << 2)    /* the upper 128 bits of ymm0-15 */

#define MXCSR_DEFAULT 0x1F80    /* all SSE exceptions masked, round to nearest */

uint32_t fpu_state_size = 512;
int fpu_xsave;
uint64_t fpu_xcr0;

/* State of a task that has never used the FPU. */
static uint8_t template_state[FPU_STATE_MAX] __attribute__((aligned(FPU_STATE_ALIGN)));

static char description[48];

static inline void xsetbv(uint32_t reg, uint64_t v)
{
    __asm__ volatile("xsetbv" : : "c"(reg), "a"((uint32_t)v), "d"((uint32_t)(v >> 32)));
}

static void describe(void)
{
    const char *how = fpu_xsave ? "xsave" : "fxsave";
    const char *what = (fpu_xcr0 & XCR0_AVX) ? "x87 SSE AVX" : "x87 SSE";
    /* No snprintf in the kernel: put it together by hand. */
    char num[12];
    int n = 0;
    uint32_t v = fpu_state_size;
    do { num[n++] = (char)('0' + v % 10); v /= 10; } while (v);
    size_t at = 0;
    for (const char *s = how; *s; s++) description[at++] = *s;
    description[at++] = ',';
    description[at++] = ' ';
    while (n) description[at++] = num[--n];
    for (const char *s = " bytes: "; *s; s++) description[at++] = *s;
    for (const char *s = what; *s; s++) description[at++] = *s;
    description[at] = 0;
}

void fpu_init(void)
{
    /* fxsave/fxrstor exist on every x86-64 CPU (CPUID 1, EDX bit 24),
       but check anyway: without them there is no way to save SSE state. */
    uint32_t a, b, c, d;
    cpuid(1, &a, &b, &c, &d);
    if (!(d & CPUID1_EDX_FXSR))
        panic("fpu: CPU without fxsave/fxrstor");

    write_cr0((read_cr0() & ~(CR0_EM | CR0_TS)) | CR0_MP | CR0_NE);
    write_cr4(read_cr4() | CR4_OSFXSR | CR4_OSXMMEXCPT);

    /* XSAVE and AVX: turn on xsave, then tell the CPU (XCR0) which state
       it is to keep. The CPU reports how big an area that needs only
       after XCR0 is set (CPUID 0xD, sub-leaf 0, EBX). */
    if ((c & CPUID1_ECX_XSAVE) && (c & CPUID1_ECX_AVX)) {
        uint32_t supported, sa, sb, sc, sd;
        cpuid(0xD, &supported, &sb, &sc, &sd);     /* sub-leaf 0: EAX = what XCR0 may hold */
        uint64_t want = XCR0_X87 | XCR0_SSE | XCR0_AVX;
        if ((supported & want) == want) {
            write_cr4(read_cr4() | CR4_OSXSAVE);
            xsetbv(0, want);
            cpuid(0xD, &sa, &sb, &sc, &sd);
            if (sb >= 576 && sb <= FPU_STATE_MAX) {
                fpu_xcr0 = want;
                fpu_xsave = 1;
                fpu_state_size = sb;
            } else {
                /* Not a size we can trust: back to fxsave, AVX off. */
                xsetbv(0, XCR0_X87 | XCR0_SSE);
                write_cr4(read_cr4() & ~CR4_OSXSAVE);
            }
        }
    }

    uint32_t mxcsr = MXCSR_DEFAULT;
    __asm__ volatile("fninit; ldmxcsr %0" : : "m"(mxcsr));
    if (fpu_xsave) {
        /* vzeroall: the ymm registers' upper halves in their initial
           state, so the template marks AVX as "nothing in use". */
        __asm__ volatile("vzeroall");
    }
    memset(template_state, 0, sizeof template_state);
    fpu_save(template_state);
    describe();
}

void fpu_init_cpu(void)
{
    write_cr0((read_cr0() & ~(CR0_EM | CR0_TS)) | CR0_MP | CR0_NE);
    write_cr4(read_cr4() | CR4_OSFXSR | CR4_OSXMMEXCPT);
    if (fpu_xsave) {
        write_cr4(read_cr4() | CR4_OSXSAVE);
        xsetbv(0, fpu_xcr0);
    }
    uint32_t mxcsr = MXCSR_DEFAULT;
    __asm__ volatile("fninit; ldmxcsr %0" : : "m"(mxcsr));
}

void fpu_init_state(uint8_t *state)
{
    memcpy(state, template_state, fpu_state_size);
}

uint8_t *fpu_state_alloc(void **raw)
{
    /* kmalloc gives 16-byte alignment; xsave wants 64. */
    uint8_t *p = kmalloc(fpu_state_size + FPU_STATE_ALIGN);
    if (!p)
        return NULL;
    *raw = p;
    uint8_t *state = (uint8_t *)(((uint64_t)p + FPU_STATE_ALIGN - 1) & ~(uint64_t)(FPU_STATE_ALIGN - 1));
    fpu_init_state(state);
    return state;
}

void fpu_state_free(void *raw)
{
    kfree(raw);
}

const char *fpu_describe(void)
{
    return description;
}
