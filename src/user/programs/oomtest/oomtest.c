/*
 * oomtest - running out of memory is an error, not a kernel panic
 * (K4 of the kernel review).
 *
 * It maps single pages 2 MiB apart: each needs a page of its own and a new
 * page table. When memory is gone it gives one page back and maps once
 * more: that page is then taken for the data, and the page table finds
 * nothing (the kernel used to panic there). Then, with memory still gone,
 * it spawns a program (its copy) and starts a thread: errors, no panic.
 * Ending gives everything back: the boot tests after it run as before.
 * Run with `wait` from launch.list, so its PASS/FAIL lands in the log.
 */

#include <rat/abi.h>

#include "rat.h"
#include "fs.h"

#define SELF "/apps/tests/bin/oomtest"
#define IMAGE_MAX (256 * 1024)
#define PAGE 4096
#define STEP ((uint64_t)2 << 20)                    /* a page table each */
#define BASE ((uint64_t)0x300000000000)             /* 48 TiB: nobody's */
#define SPARE (BASE + PAGE)                         /* a second page in the first table */
#define LIMIT ((uint64_t)1 << 20)                   /* steps: 2 TiB of room */

static uint8_t image[IMAGE_MAX];

static void thread_fn(void *arg)
{
    (void)arg;
    sys_thread_exit(0);
}

int main(int argc, char **argv)
{
    (void)argv;
    if (argc >= 2)                                  /* the spawned copy */
        return 0;

    struct fs_stat st;
    int64_t h = fs_open(SELF, FS_READ_ACCESS, 0, &st);
    if (h < 0 || st.size > IMAGE_MAX) {
        rat_printf("oomtest: FAIL cannot read %s\n", SELF);
        return 1;
    }
    uint64_t size = 0;
    while (size < st.size) {
        int64_t got = fs_read((uint32_t)h, size, image + size, st.size - size);
        if (got <= 0)
            break;
        size += (uint64_t)got;
    }
    fs_close((uint32_t)h);

    /* Fill memory. */
    uint64_t n = 0;
    int64_t r = sys_mmap(SPARE, PAGE) == (int64_t)SPARE ? 0 : 1;
    for (; r >= 0 && r != 1 && n < LIMIT; n++) {
        r = sys_mmap(BASE + n * STEP, PAGE);
        if (r < 0)
            break;
    }
    if (n == LIMIT || r != RAT_ENOSPC) {
        rat_printf("oomtest: FAIL filling memory: %lu pages, then %ld (want %d)\n",
                   (unsigned long)n, (long)r, (int)RAT_ENOSPC);
        return 1;
    }
    rat_printf("oomtest: PASS memory ran out after %lu pages (%lu MiB with their tables): RAT_ENOSPC\n",
               (unsigned long)n, (unsigned long)(n * 2 * PAGE >> 20));

    /* One page free: the data takes it, the table has none. (Of a table's
       only page the table would come back, too.) Something else in the system
       may free memory in between (then the page and its table both fit): fill
       up again and retry. */
    int failures = 0;
    int tries = 0;
    for (; tries < 10; tries++) {
        sys_munmap(SPARE, PAGE);
        r = sys_mmap(BASE + n * STEP, PAGE);
        if (r == RAT_ENOSPC)
            break;
        sys_mmap(SPARE, PAGE);
        for (n++; n < LIMIT && sys_mmap(BASE + n * STEP, PAGE) >= 0; n++)
            ;                                       /* full again */
    }
    if (r == RAT_ENOSPC)
        rat_printf("oomtest: PASS no memory for a page table: RAT_ENOSPC (try %d)\n", tries + 1);
    else {
        rat_printf("oomtest: FAIL the last page, with no room for its table: %ld (want %d)\n",
                   (long)r, (int)RAT_ENOSPC);
        failures++;
    }

    /* Spawn and a thread, with memory still gone. */
    char args[] = "oomtest\0child";
    struct rat_spawn sp = {
        .image = (uint64_t)image, .image_size = size, .name = (uint64_t)"oomtest",
        .args = (uint64_t)args, .args_size = sizeof args, .argc = 2,
    };
    int64_t pid = sys_spawn_full(&sp);
    if (pid >= 0)
        sys_wait((uint64_t)pid);
    static uint8_t stack[8192] __attribute__((aligned(16)));
    int64_t tid = sys_thread_create(thread_fn, stack + sizeof stack, 0, 0);
    rat_printf("oomtest: PASS with no memory: spawn %ld, a thread %ld; the kernel goes on\n",
               (long)pid, (long)tid);
    if (tid >= 0)
        sys_sleep(50);                              /* let it end */

    if (!failures)
        rat_printf("oomtest: all passed\n");
    return failures ? 1 : 0;                        /* everything goes back */
}
