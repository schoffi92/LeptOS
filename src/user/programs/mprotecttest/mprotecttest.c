/*
 * mprotecttest - a boot self-test for SYS_MPROTECT, which the dynamic
 * loader uses to make a library's code executable once it has copied and
 * fixed it up.
 *
 * Checks:
 *   - code written into a fresh (read/write) page runs once the page is
 *     made read+execute, and runs anew after a rewrite (the CPU must not
 *     keep using the old permissions: the kernel flushes the TLB entry);
 *   - write and execute together are refused (W^X);
 *   - bad arguments, pages that are not there, and shared memory are
 *     refused, and a refused call changes nothing;
 *   - writing to a page made read-only, and running a page that is not
 *     executable, kill the program: two children try it, and must end
 *     with 128 + 14 (a page fault).
 *
 * Run with `wait` from launch.list, so its PASS/FAIL lands in the kernel log.
 */

#include <rat/abi.h>

#include "rat.h"
#include "fs.h"

#define SELF      "/apps/tests/bin/mprotecttest"
#define IMAGE_MAX (256 * 1024)
#define PAGE      4096
#define KILLED_BY_PAGE_FAULT (128 + 14)

static uint8_t image[IMAGE_MAX];
static int failures;

static void check(int ok, const char *what)
{
    rat_printf("mprotecttest: %s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok)
        failures++;
}

/* "mov eax, value; ret": the smallest function there is. */
static void write_function(uint8_t *page, uint32_t value)
{
    page[0] = 0xB8;
    memcpy(page + 1, &value, 4);
    page[5] = 0xC3;
}

static int call(uint8_t *page)
{
    return ((int (*)(void))page)();
}

/* Child: do something that must fault. Returning means it did not. */
static int child(char what)
{
    int64_t a = sys_mmap(0, PAGE);
    if (a < 0)
        return 1;
    uint8_t *page = (uint8_t *)a;
    write_function(page, 1);
    if (what == 'w') {                      /* write to a read-only page */
        sys_mprotect((uint64_t)page, PAGE, RAT_PROT_READ);
        page[0] = 0x90;
    } else {                                /* run a read/write page */
        call(page);
    }
    return 0;
}

static int read_self(uint64_t *size)
{
    struct fs_stat st;
    int64_t h = fs_open(SELF, FS_READ_ACCESS, 0, &st);
    if (h < 0 || st.size > IMAGE_MAX)
        return 0;
    uint64_t n = 0;
    while (n < st.size) {
        int64_t got = fs_read((uint32_t)h, n, image + n, st.size - n);
        if (got <= 0)
            break;
        n += (uint64_t)got;
    }
    fs_close((uint32_t)h);
    *size = n;
    return n == st.size;
}

/* Start a copy of this program as a child that must be killed. */
static int64_t run_child(uint64_t size, const char *arg, uint64_t arg_len)
{
    char args[16];
    memcpy(args, "mprotecttest", 13);
    memcpy(args + 13, arg, arg_len);
    struct rat_spawn s = {
        .image = (uint64_t)image, .image_size = size,
        .name = (uint64_t)"mprotecttest",
        .args = (uint64_t)args, .args_size = 13 + arg_len, .argc = 2,
    };
    int64_t pid = sys_spawn_full(&s);
    return pid < 0 ? pid : sys_wait((uint64_t)pid);
}

int main(int argc, char **argv)
{
    if (argc >= 2)
        return child(argv[1][0]);

    int64_t a = sys_mmap(0, 2 * PAGE);
    if (a < 0) {
        rat_printf("mprotecttest: FAIL mmap (%ld)\n", (long)a);
        return 1;
    }
    uint8_t *page = (uint8_t *)a;

    write_function(page, 42);
    check(sys_mprotect((uint64_t)page, PAGE, RAT_PROT_READ | RAT_PROT_EXEC) == 0,
          "read+execute accepted");
    check(call(page) == 42, "code in the page runs");

    check(sys_mprotect((uint64_t)page, PAGE, RAT_PROT_READ | RAT_PROT_WRITE | RAT_PROT_EXEC) == RAT_EPERM,
          "write+execute refused (W^X)");
    check(sys_mprotect((uint64_t)page, PAGE, RAT_PROT_READ | RAT_PROT_WRITE) == 0,
          "back to read+write");
    write_function(page, 7);
    sys_mprotect((uint64_t)page, PAGE, RAT_PROT_READ | RAT_PROT_EXEC);
    check(call(page) == 7, "rewritten code runs (no stale permissions)");

    check(sys_mprotect((uint64_t)page, 0, RAT_PROT_READ) == RAT_EINVAL, "length 0 refused");
    check(sys_mprotect((uint64_t)page + 1, PAGE, RAT_PROT_READ) == RAT_EINVAL,
          "unaligned address refused");
    check(sys_mprotect((uint64_t)page, PAGE, 8) == RAT_EINVAL, "unknown bits refused");
    /* Two pages, the second one past the mapping: refused, and the first
       page must keep its permissions (still runs). */
    check(sys_mprotect((uint64_t)page + PAGE, 2 * PAGE, RAT_PROT_READ) == RAT_EFAULT,
          "pages that are not there refused");
    check(call(page) == 7, "a refused call changes nothing");

    struct rat_shm shm;
    if (sys_shm_create(PAGE, &shm) == 0) {
        check(sys_mprotect(shm.address, PAGE, RAT_PROT_READ) == RAT_EPERM,
              "shared memory refused");
        sys_shm_unmap(shm.address);
    } else {
        check(0, "shared memory refused (no shm object)");
    }

    uint64_t size;
    if (read_self(&size)) {
        check(run_child(size, "w", 2) == KILLED_BY_PAGE_FAULT,
              "writing a read-only page kills the program");
        check(run_child(size, "x", 2) == KILLED_BY_PAGE_FAULT,
              "running a non-executable page kills the program");
    } else {
        check(0, "cannot read " SELF " for the fault children");
    }

    rat_printf("mprotecttest: %s\n", failures ? "FAIL" : "PASS all");
    return failures != 0;
}
