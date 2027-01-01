/*
 * hello - LeptOS's test program.
 *
 * Besides saying hello it checks that the ELF loader set the program up
 * correctly, and that the kernel protects itself and other processes.
 *
 * Arguments (from the kernel, until there is a real command line):
 *   mode      0 = normal run
 *             1 = read kernel memory   (must be killed: page fault)
 *             2 = read an I/O port     (must be killed: general protection)
 *   instance  a number that is different for every copy of the program
 */

#include "rat.h"
#include <rat/log.h>

#define KERNEL_ADDRESS 0xFFFFFFFF80101000ul    /* inside the kernel's code */

static const char greeting[] = "Hello from an ELF program in ring 3!\n";  /* .rodata */
static char data_text[] = "xhe .data section was loaded and is writable\n"; /* .data */
/* volatile: otherwise gcc sees the array is never written, knows it must be
   zero, and removes it, so the check below would test nothing. */
static volatile uint64_t zero_filled[64];                          /* .bss */
static volatile uint64_t marker;                                   /* .bss */

/* Send a line to the log service and wait for its answer. */
static int talk_to_log_service(void)
{
    /* The service may not have registered yet: it is a separate process
       that started at about the same time. */
    int64_t log = sys_lookup("log");
    for (int tries = 0; log < 0 && tries < 100; tries++) {
        sys_sleep(10);
        log = sys_lookup("log");
    }
    if (log < 0) {
        print("no log service found\n");
        return 3;
    }

    struct rat_message msg = { .type = LOG_WRITE };
    rat_snprintf((char *)msg.data, sizeof(msg.data),
                 "process %ld finished all its checks", sys_getpid());
    int64_t err = sys_send((uint64_t)log, &msg);
    if (err < 0) {
        rat_printf("sending to the log service failed: %ld\n", err);
        return 3;
    }

    /* The kernel must refuse bad sends without harming anyone. */
    int64_t no_proc = sys_send(9999, &msg);
    int64_t bad_ptr = sys_send((uint64_t)log, (const struct rat_message *)KERNEL_ADDRESS);
    if (no_proc != RAT_ENOPROC || bad_ptr != RAT_EFAULT) {
        print("a bad send was not refused!\n");
        return 4;
    }

    struct rat_message reply;
    int64_t from = sys_receive(&reply);        /* sleeps until the answer */
    if (from != log || reply.type != LOG_ACK) {
        print("unexpected reply\n");
        return 3;
    }
    rat_printf("log service (pid %ld) confirmed; bad sends were refused (%ld, %ld)\n",
               from, no_proc, bad_ptr);
    return 0;
}

int main(uint64_t mode, uint64_t instance)
{
    print(greeting);

    if (mode == 1) {
        (void)*(volatile uint64_t *)KERNEL_ADDRESS;
        return 1;
    }
    if (mode == 2) {
        uint8_t value;
        __asm__ volatile("inb $0x60, %0" : "=a"(value));
        (void)value;
        return 1;
    }

    /* The loader copied .data from the file, and mapped it writable. */
    data_text[0] = 'T';
    print(data_text);

    /* .bss is not in the file at all: the loader must provide zeroed pages. */
    uint64_t bits = 0;
    for (int i = 0; i < 64; i++)
        bits |= zero_filled[i];
    print(bits == 0 ? "the .bss section is zero-filled\n"
                    : "the .bss section is NOT zero-filled!\n");

    /* The kernel must not print kernel memory for us. */
    if (sys_write((const char *)KERNEL_ADDRESS, 16) != RAT_EFAULT)
        return 1;
    print("write() of kernel memory was refused, good\n");

    /* Every copy stores its own number in `marker`, at the same address,
       and in the SSE register xmm7, then waits while the other copies run
       (and use xmm7 for their own numbers). Without the kernel saving and
       restoring SSE registers per task, xmm7 would hold someone else's. */
    marker = instance;
    uint64_t xmm_value = 0x1111111111111111ull * instance;
    __asm__ volatile("movq %0, %%xmm7" : : "r"(xmm_value) : "xmm7");
    for (volatile uint64_t i = 0; i < 50000000; i++)
        ;
    uint64_t xmm_back;
    __asm__ volatile("movq %%xmm7, %0" : "=r"(xmm_back));
    if (marker != instance) {
        print("my variable was CHANGED by someone else!\n");
        return 2;
    }
    rat_printf("my variable at %p still holds %lu: address spaces are separate\n",
               (void *)&marker, instance);
    if (xmm_back != xmm_value) {
        rat_printf("xmm7 was CHANGED: %lx instead of %lx\n", xmm_back, xmm_value);
        return 5;
    }

    /* Ordinary floating point: 1 + 1/2 + ... + 1/1000 = 7.485470860550345. */
    volatile double sum = 0;
    for (int i = 1; i <= 1000; i++)
        sum += 1.0 / i;
    uint64_t micro = (uint64_t)(sum * 1000000.0);
    if (micro != 7485470) {
        rat_printf("double arithmetic gave %lu millionths\n", micro);
        return 6;
    }
    rat_printf("xmm7 still holds %lx, and 1 + 1/2 + ... + 1/1000 = 7.485470 (doubles work)\n",
               xmm_back);

    return talk_to_log_service();
}
