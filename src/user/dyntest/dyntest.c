/*
 * dyntest - checks the dynamic loader with two native libraries:
 * libdyn1.so, which needs libdyn2.so, and libdyn3.so (thread-locals). The
 * program names them (DT_NEEDED); the loader finds them in /lib.
 *
 *   - calls across libraries (program -> libdyn1 -> libdyn2);
 *   - a variable of libdyn2 the program uses: the program has its own copy
 *     (R_X86_64_COPY), with the library's initial value, and the library
 *     must see the program's copy, not its own;
 *   - a pointer in a library's data (R_X86_64_RELATIVE);
 *   - one function, one address: the program and libdyn1 take the address
 *     of libdyn2's function and must get the same;
 *   - the constructors ran, the more deeply needed library's first;
 *   - code pages are not writable (a child tries, and must be killed);
 *   - a program whose library is missing does not start: exit code 127;
 *   - thread-local variables: the program's own, a library's the program
 *     uses, one private to a library, with their initial values; and a
 *     second thread, with a block from ld.so's tls_new, has its own copies.
 *
 * Run with `wait` from launch.list, so its PASS/FAIL lands in the kernel log.
 */

#include <rat/abi.h>

#include "rat.h"
#include "fs.h"
#include "ldso_api.h"

int dyn1_add(int a, int b);
const char *dyn1_greeting(void);
void *dyn1_twice_ptr(void);
int dyn2_twice(int x);
int dyn2_get_counter(void);
extern int dyn2_counter;
extern int dyn_init_order[4];
extern int dyn_init_count;
extern __thread int dyn3_tls;
int *dyn3_tls_ptr(void);
int dyn3_tls_zero_get(void);
int dyn3_local_bump(void);

__thread int prog_tls = 42;             /* the program's own ("local exec") */
__thread int prog_tls_zero;

static uint64_t thread_pointer(void)
{
    uint64_t tp;
    __asm__ volatile("mov %%fs:0, %0" : "=r"(tp));
    return tp;
}

/* The second thread: what it sees of the thread-locals. */
static struct {
    int prog, dyn3, local, zero;
    int *dyn3_addr;
    volatile uint32_t done;
} seen;

static void second_main(void *arg)
{
    (void)arg;
    seen.prog = prog_tls;               /* the initial values, not main's */
    seen.dyn3 = dyn3_tls;
    seen.local = dyn3_local_bump();
    seen.zero = dyn3_tls_zero_get();
    seen.dyn3_addr = dyn3_tls_ptr();
    prog_tls = 1000;                    /* must not touch main's copy */
    dyn3_tls = 2000;
    __atomic_store_n(&seen.done, 1, __ATOMIC_RELEASE);
    sys_futex_wake(&seen.done, 1);
    sys_thread_exit(0);
}

#define IMAGE_MAX (1024 * 1024)
static uint8_t image[IMAGE_MAX];
static int failures;

static void check(int ok, const char *what)
{
    rat_printf("dyntest: %s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok)
        failures++;
}

static uint64_t read_file(const char *path)
{
    struct fs_stat st;
    int64_t h = fs_open(path, FS_READ_ACCESS, 0, &st);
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
    return n == st.size ? n : 0;
}

/* Start a program file with one optional argument; its exit code. */
static int64_t run(const char *path, const char *arg)
{
    uint64_t size = read_file(path);
    if (!size)
        return -1000;
    char args[64];
    size_t a = strlen(path) + 1, b = arg ? strlen(arg) + 1 : 0;
    memcpy(args, path, a);
    if (arg)
        memcpy(args + a, arg, b);
    struct rat_spawn s = {
        .image = (uint64_t)image, .image_size = size, .name = (uint64_t)"dyntest",
        .args = (uint64_t)args, .args_size = a + b, .argc = arg ? 2 : 1,
    };
    int64_t pid = sys_spawn_full(&s);
    return pid < 0 ? pid : sys_wait((uint64_t)pid);
}

int main(int argc, char **argv, const struct ldso_api *api)
{
    (void)argv;
    if (argc >= 2) {                    /* child: write into library code */
        *(volatile uint8_t *)(void *)dyn1_add = 0xC3;
        return 0;
    }

    check(dyn1_add(2, 3) == 5, "a call through two libraries");
    check(dyn2_counter == 100, "the program's copy of a library variable has its value");
    dyn2_counter = 101;
    check(dyn2_get_counter() == 101, "the library sees the program's copy");
    const char *g = dyn1_greeting();
    check(g && !strcmp(g, "hello from libdyn1"), "a pointer in library data");
    check(dyn1_twice_ptr() == (void *)dyn2_twice, "one function, one address");
    check(dyn_init_count == 2 && dyn_init_order[0] == 2 && dyn_init_order[1] == 1,
          "constructors ran, libdyn2's first");
    uint64_t tp = thread_pointer();
    check(tp && *(uint64_t *)tp == tp, "the thread control block points at itself (%fs:0)");
    check(prog_tls == 42 && prog_tls_zero == 0, "the program's thread-locals have their values");
    check(dyn3_tls == 7 && *dyn3_tls_ptr() == 7 && dyn3_tls_ptr() == &dyn3_tls,
          "a library's thread-local, the same seen from the program and the library");
    check(dyn3_local_bump() == 12 && dyn3_local_bump() == 13, "a thread-local private to a library");
    prog_tls = 43;
    dyn3_tls = 8;
    void *tp2 = api && api->version >= 2 ? api->tls_new() : NULL;
    int64_t stack = sys_mmap(0, 64 * 1024);
    if (tp2 && stack > 0 &&
        sys_thread_create(second_main, (void *)(stack + 64 * 1024), NULL, (uint64_t)tp2) > 0) {
        while (!__atomic_load_n(&seen.done, __ATOMIC_ACQUIRE))
            sys_futex_wait(&seen.done, 0, 0);
        check(seen.prog == 42 && seen.dyn3 == 7 && seen.local == 12 && seen.zero == 0,
              "a second thread's thread-locals start from their initial values");
        check(seen.dyn3_addr != &dyn3_tls && prog_tls == 43 && dyn3_tls == 8 &&
              dyn3_local_bump() == 14, "... and are its own: the main thread's are untouched");
        api->tls_free(tp2);
    } else {
        check(0, "a second thread with ld.so's tls_new");
    }

    check(run("/apps/tests/bin/dyntest", "write") == 128 + 14,
          "library code is not writable");
    check(run("/apps/tests/bin/dynmissing", NULL) == 127,
          "a missing library stops the program (exit 127)");

    rat_printf("dyntest: %s\n", failures ? "FAIL" : "PASS all");
    return failures != 0;
}
