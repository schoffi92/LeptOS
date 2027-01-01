/*
 * avxtest - a boot self-test: the kernel keeps every thread's SSE and AVX
 * registers apart (src/kernel/hardware/fpu.c).
 *
 * Checks:
 *   - what the CPU and the kernel offer: CPUID's AVX and OSXSAVE bits, and
 *     XCR0 through XGETBV (the kernel turned on x87, SSE and AVX);
 *   - SSE: two threads each load xmm0-15 with their own pattern, are
 *     switched out by the timer many times while they spin, and find their
 *     own pattern again;
 *   - AVX: the same with the full 256-bit ymm0-15, and the upper halves
 *     too (an fxsave-only kernel would lose those);
 *   - AVX2, where the CPU has it: vpaddd on ymm gives the right sums.
 * Without AVX (or a kernel that does not save it) the AVX checks say SKIP,
 * which is right: a program must not use AVX then.
 *
 * Run with `wait` from launch.list, so its PASS/FAIL lands in the kernel log.
 */

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#define ROUNDS 40           /* load, spin through several time slices, compare */
#define SPIN_NS 30000000    /* 30 ms: three ticks of the 100 Hz timer */

static int failures;

static void check(int ok, const char *what)
{
    printf("avxtest: %s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok)
        failures++;
}

static void cpuid(uint32_t leaf, uint32_t sub, uint32_t r[4])
{
    __asm__ volatile("cpuid" : "=a"(r[0]), "=b"(r[1]), "=c"(r[2]), "=d"(r[3])
                     : "a"(leaf), "c"(sub));
}

static uint64_t xgetbv0(void)
{
    uint32_t lo, hi;
    __asm__ volatile("xgetbv" : "=a"(lo), "=d"(hi) : "c"(0));
    return ((uint64_t)hi << 32) | lo;
}

static uint64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

/* Spin without touching any vector register (the compiler might use xmm
   for a plain C loop, so the loop is in asm): long enough for the timer
   to switch to the other thread several times. */
static void spin(void)
{
    uint64_t end = now_ns() + SPIN_NS;
    while (now_ns() < end) {
        uint64_t n = 200000;
        __asm__ volatile("1: dec %0; jnz 1b" : "+r"(n));
    }
}

/* ---- SSE: xmm0-15 ------------------------------------------------------ */

static void sse_load(const uint8_t *src)      /* 16 x 16 bytes */
{
    __asm__ volatile(
        "movdqu   0(%0), %%xmm0\n movdqu  16(%0), %%xmm1\n"
        "movdqu  32(%0), %%xmm2\n movdqu  48(%0), %%xmm3\n"
        "movdqu  64(%0), %%xmm4\n movdqu  80(%0), %%xmm5\n"
        "movdqu  96(%0), %%xmm6\n movdqu 112(%0), %%xmm7\n"
        "movdqu 128(%0), %%xmm8\n movdqu 144(%0), %%xmm9\n"
        "movdqu 160(%0), %%xmm10\n movdqu 176(%0), %%xmm11\n"
        "movdqu 192(%0), %%xmm12\n movdqu 208(%0), %%xmm13\n"
        "movdqu 224(%0), %%xmm14\n movdqu 240(%0), %%xmm15\n"
        : : "r"(src) : "memory");
}

static void sse_store(uint8_t *dst)
{
    __asm__ volatile(
        "movdqu %%xmm0,   0(%0)\n movdqu %%xmm1,  16(%0)\n"
        "movdqu %%xmm2,  32(%0)\n movdqu %%xmm3,  48(%0)\n"
        "movdqu %%xmm4,  64(%0)\n movdqu %%xmm5,  80(%0)\n"
        "movdqu %%xmm6,  96(%0)\n movdqu %%xmm7, 112(%0)\n"
        "movdqu %%xmm8, 128(%0)\n movdqu %%xmm9, 144(%0)\n"
        "movdqu %%xmm10, 160(%0)\n movdqu %%xmm11, 176(%0)\n"
        "movdqu %%xmm12, 192(%0)\n movdqu %%xmm13, 208(%0)\n"
        "movdqu %%xmm14, 224(%0)\n movdqu %%xmm15, 240(%0)\n"
        : : "r"(dst) : "memory");
}

/* ---- AVX: ymm0-15 ------------------------------------------------------ */

static void avx_load(const uint8_t *src)      /* 16 x 32 bytes */
{
    __asm__ volatile(
        "vmovdqu   0(%0), %%ymm0\n vmovdqu  32(%0), %%ymm1\n"
        "vmovdqu  64(%0), %%ymm2\n vmovdqu  96(%0), %%ymm3\n"
        "vmovdqu 128(%0), %%ymm4\n vmovdqu 160(%0), %%ymm5\n"
        "vmovdqu 192(%0), %%ymm6\n vmovdqu 224(%0), %%ymm7\n"
        "vmovdqu 256(%0), %%ymm8\n vmovdqu 288(%0), %%ymm9\n"
        "vmovdqu 320(%0), %%ymm10\n vmovdqu 352(%0), %%ymm11\n"
        "vmovdqu 384(%0), %%ymm12\n vmovdqu 416(%0), %%ymm13\n"
        "vmovdqu 448(%0), %%ymm14\n vmovdqu 480(%0), %%ymm15\n"
        : : "r"(src) : "memory");
}

static void avx_store(uint8_t *dst)
{
    __asm__ volatile(
        "vmovdqu %%ymm0,   0(%0)\n vmovdqu %%ymm1,  32(%0)\n"
        "vmovdqu %%ymm2,  64(%0)\n vmovdqu %%ymm3,  96(%0)\n"
        "vmovdqu %%ymm4, 128(%0)\n vmovdqu %%ymm5, 160(%0)\n"
        "vmovdqu %%ymm6, 192(%0)\n vmovdqu %%ymm7, 224(%0)\n"
        "vmovdqu %%ymm8, 256(%0)\n vmovdqu %%ymm9, 288(%0)\n"
        "vmovdqu %%ymm10, 320(%0)\n vmovdqu %%ymm11, 352(%0)\n"
        "vmovdqu %%ymm12, 384(%0)\n vmovdqu %%ymm13, 416(%0)\n"
        "vmovdqu %%ymm14, 448(%0)\n vmovdqu %%ymm15, 480(%0)\n"
        "vzeroupper\n"
        : : "r"(dst) : "memory");
}

/* ---- the two threads --------------------------------------------------- */

struct worker {
    int avx;            /* ymm (512 bytes) or xmm (256 bytes) */
    uint8_t seed;
    int bad;            /* rounds whose registers came back changed */
};

static void *work(void *arg)
{
    struct worker *w = arg;
    uint8_t want[512], got[512];
    size_t n = w->avx ? 512 : 256;
    for (int round = 0; round < ROUNDS; round++) {
        for (size_t i = 0; i < n; i++)
            want[i] = (uint8_t)(w->seed * 31 + round * 7 + i * 13);
        if (w->avx) avx_load(want); else sse_load(want);
        spin();
        if (w->avx) avx_store(got); else sse_store(got);
        if (memcmp(want, got, n))
            w->bad++;
    }
    return NULL;
}

static int run_pair(int avx)
{
    struct worker a = { avx, 0x11, 0 }, b = { avx, 0xA7, 0 };
    pthread_t ta, tb;
    if (pthread_create(&ta, NULL, work, &a) || pthread_create(&tb, NULL, work, &b))
        return 0;
    pthread_join(ta, NULL);
    pthread_join(tb, NULL);
    if (a.bad || b.bad)
        printf("avxtest: %d and %d of %d rounds lost their registers\n", a.bad, b.bad, ROUNDS);
    return !a.bad && !b.bad;
}

/* ---- AVX2 arithmetic --------------------------------------------------- */

static int avx2_add(void)
{
    int32_t x[8], y[8], z[8];
    for (int i = 0; i < 8; i++) { x[i] = i * 1000 - 3; y[i] = 7 - i * i; }
    __asm__ volatile(
        "vmovdqu (%0), %%ymm0\n"
        "vmovdqu (%1), %%ymm1\n"
        "vpaddd %%ymm1, %%ymm0, %%ymm2\n"
        "vmovdqu %%ymm2, (%2)\n"
        "vzeroupper\n"
        : : "r"(x), "r"(y), "r"(z) : "memory", "xmm0", "xmm1", "xmm2");
    for (int i = 0; i < 8; i++)
        if (z[i] != x[i] + y[i])
            return 0;
    return 1;
}

int main(void)
{
    uint32_t r[4];
    cpuid(1, 0, r);
    int cpu_avx = (r[2] >> 28) & 1;
    int osxsave = (r[2] >> 27) & 1;
    cpuid(0, 0, r);
    int avx2 = 0;
    if (r[0] >= 7) {
        cpuid(7, 0, r);
        avx2 = (r[1] >> 5) & 1;
    }
    uint64_t xcr0 = osxsave ? xgetbv0() : 0;
    int os_avx = osxsave && (xcr0 & 6) == 6;    /* SSE and AVX state saved */
    printf("avxtest: CPU AVX %s, AVX2 %s; OSXSAVE %s, XCR0 %llx\n",
           cpu_avx ? "yes" : "no", avx2 ? "yes" : "no",
           osxsave ? "on" : "off", (unsigned long long)xcr0);

    if (cpu_avx)
        check(os_avx, "the kernel saves AVX state (XCR0 has SSE and AVX)");

    check(run_pair(0), "two threads keep their own xmm0-15 across switches");

    if (os_avx) {
        check(run_pair(1), "two threads keep their own ymm0-15 (upper halves too)");
        if (avx2)
            check(avx2_add(), "AVX2 vpaddd on ymm");
        else
            printf("avxtest: SKIP AVX2 (the CPU has none)\n");
    } else {
        printf("avxtest: SKIP AVX (not offered: programs use SSE only)\n");
    }

    printf("avxtest: %s (%d failures)\n", failures ? "FAIL" : "PASS all", failures);
    return failures ? 1 : 0;
}
