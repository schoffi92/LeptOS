/*
 * mmaptest - memory the kernel places never lands on a program's own pages
 * (K3 of the kernel review).
 *
 * The kernel places mmap(0), shared memory, DMA and TLS one after another
 * from a moving point (mmap_next), with one unmapped page between regions.
 * A program may map a page itself (mmap with an address) exactly where the
 * next region would go. Then:
 * 1. shm_create must put the shared memory elsewhere, and the program's page
 *    keeps its bytes (the kernel used to map over it: the page was lost);
 * 2. mmap(0) must also go elsewhere (it used to fail with RAT_EEXIST, and
 *    still move the point on, past the size asked for).
 * Run with `wait` from launch.list, so its PASS/FAIL lands in the log.
 */

#include <rat/abi.h>

#include "rat.h"

#define PAGE 4096

static int filled(const uint8_t *p, uint8_t v)
{
    for (int i = 0; i < PAGE; i++)
        if (p[i] != v)
            return 0;
    return 1;
}

/* Put a page of ours where the kernel's next region would go; 0 if that
   did not work. The point is one page past the end of the last region. */
static uint8_t *trap(uint8_t v)
{
    int64_t probe = sys_mmap(0, PAGE);
    if (probe < 0)
        return 0;
    uint64_t next = (uint64_t)probe + 2 * PAGE;
    if (sys_mmap(next, PAGE) != (int64_t)next)
        return 0;
    memset((void *)next, v, PAGE);
    return (uint8_t *)next;
}

int main(void)
{
    int failures = 0;

    /* 1. Shared memory. */
    uint8_t *mine = trap(0x5A);
    struct rat_shm info = { 0 };
    int64_t id = mine ? sys_shm_create(PAGE, &info) : -1;
    if (!mine || id < 0) {
        rat_printf("mmaptest: FAIL setup: trap %p, shm_create %ld\n", (void *)mine, (long)id);
        failures++;
    } else if (info.address != (uint64_t)mine && filled(mine, 0x5A)) {
        memset((void *)info.address, 0x77, PAGE);      /* it is usable */
        rat_printf("mmaptest: PASS shared memory went past our page; it kept its bytes\n");
    } else {
        rat_printf("mmaptest: FAIL shared memory at %p, on our page %p, which %s\n",
                   (void *)info.address, (void *)mine,
                   filled(mine, 0x5A) ? "kept its bytes" : "LOST its bytes");
        failures++;
    }

    /* 2. mmap(0). */
    mine = trap(0x6B);
    int64_t got = mine ? sys_mmap(0, PAGE) : -1;
    if (!mine)
        rat_printf("mmaptest: FAIL setup of the mmap(0) trap\n"), failures++;
    else if (got > 0 && got != (int64_t)mine && filled(mine, 0x6B))
        rat_printf("mmaptest: PASS mmap(0) went past our page\n");
    else {
        rat_printf("mmaptest: FAIL mmap(0) next to our page %p: %ld\n", (void *)mine, (long)got);
        failures++;
    }

    if (!failures)
        rat_printf("mmaptest: all passed\n");
    return failures ? 1 : 0;
}
