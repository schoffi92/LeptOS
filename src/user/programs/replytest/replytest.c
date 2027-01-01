/*
 * replytest - a server's reply goes only where the client may write
 * (K2 of the kernel review).
 *
 * The test spawns a copy of itself as a server ("replytest server"): it
 * accepts a call, waits 300 ms, and replies with 16 bytes of 0xAA. Then:
 * 1. a normal call: the request comes from read-only memory (.rodata,
 *    which the server may read), the reply lands in a writable page;
 * 2. the reply page is made read-only (mprotect, from another thread)
 *    while the call waits: the kernel checked it was writable when the call
 *    was made, but must check again when it writes the reply. The call
 *    gets RAT_EFAULT and the page keeps what it had.
 * Run with `wait` from launch.list, so its PASS/FAIL lands in the log.
 */

#include <rat/abi.h>

#include "rat.h"
#include "fs.h"

#define SELF "/apps/tests/bin/replytest"
#define IMAGE_MAX (256 * 1024)
#define PAGE 4096
#define THREAD_STACK (16 * 1024)
#define REPLY_LEN 16

static uint8_t image[IMAGE_MAX];
static const char request[] = "a request from read-only memory";

static int serve(void)
{
    char buf[64];
    uint8_t reply[REPLY_LEN];
    memset(reply, 0xAA, sizeof reply);
    for (int calls = 0; calls < 2; calls++) {
        uint64_t len;
        int64_t client = sys_accept(buf, sizeof buf, &len);
        if (client < 0)
            return 1;
        sys_sleep(300);                 /* the client's other thread acts now */
        sys_reply((uint64_t)client, reply, sizeof reply);
    }
    return 0;
}

static int read_self(uint64_t *size)
{
    struct fs_stat st;
    int64_t h = fs_open(SELF, FS_READ_ACCESS, 0, &st);
    if (h < 0 || st.size > IMAGE_MAX)
        return 1;
    uint64_t n = 0;
    while (n < st.size) {
        int64_t got = fs_read((uint32_t)h, n, image + n, st.size - n);
        if (got <= 0)
            break;
        n += (uint64_t)got;
    }
    fs_close((uint32_t)h);
    *size = n;
    return n != st.size;
}

static uint8_t *reply_page;
static volatile int64_t protect_result = 1;

static void protector(void *arg)
{
    (void)arg;
    sys_sleep(100);                     /* the call is waiting by then */
    protect_result = sys_mprotect((uint64_t)reply_page, PAGE, RAT_PROT_READ);
    sys_thread_exit(0);
}

static int all(const uint8_t *p, uint8_t v)
{
    for (int i = 0; i < REPLY_LEN; i++)
        if (p[i] != v)
            return 0;
    return 1;
}

int main(int argc, char **argv)
{
    if (argc >= 2 && argv[1][0] == 's')
        return serve();

    uint64_t size;
    if (read_self(&size)) {
        rat_printf("replytest: FAIL cannot read %s\n", SELF);
        return 1;
    }
    char args[] = "replytest\0server";
    struct rat_spawn sp = {
        .image = (uint64_t)image, .image_size = size, .name = (uint64_t)"replytest",
        .args = (uint64_t)args, .args_size = sizeof args, .argc = 2,
    };
    int64_t server = sys_spawn_full(&sp);
    if (server < 0) {
        rat_printf("replytest: FAIL spawn (%ld)\n", (long)server);
        return 1;
    }
    int failures = 0;

    /* 1. A normal call. */
    int64_t page = sys_mmap(0, PAGE);
    if (page < 0) {
        rat_printf("replytest: FAIL mmap (%ld)\n", (long)page);
        return 1;
    }
    reply_page = (uint8_t *)page;
    memset(reply_page, 0x11, PAGE);
    int64_t r = sys_call((uint64_t)server, request, sizeof request, reply_page, REPLY_LEN);
    if (r == REPLY_LEN && all(reply_page, 0xAA))
        rat_printf("replytest: PASS a call: request from read-only memory, reply in a writable page\n");
    else {
        rat_printf("replytest: FAIL a normal call: %ld (want %d), reply %s\n", (long)r,
                   REPLY_LEN, all(reply_page, 0xAA) ? "written" : "not written");
        failures++;
    }

    /* 2. The reply page turns read-only while the call waits. */
    memset(reply_page, 0x11, PAGE);
    int64_t stack = sys_mmap(0, THREAD_STACK);
    if (stack < 0 || sys_thread_create(protector, (void *)(stack + THREAD_STACK), 0, 0) < 0) {
        rat_printf("replytest: FAIL thread\n");
        return 1;
    }
    r = sys_call((uint64_t)server, request, sizeof request, reply_page, REPLY_LEN);
    for (int i = 0; i < 50 && protect_result == 1; i++)
        sys_sleep(10);
    if (protect_result != 0) {
        rat_printf("replytest: FAIL mprotect (%ld)\n", (long)protect_result);
        failures++;
    } else if (r == RAT_EFAULT && all(reply_page, 0x11))
        rat_printf("replytest: PASS a reply into a page made read-only: RAT_EFAULT, the page unchanged\n");
    else {
        rat_printf("replytest: FAIL a reply into a read-only page: %ld (want %d), the page %s\n",
                   (long)r, (int)RAT_EFAULT,
                   all(reply_page, 0x11) ? "unchanged" : "WRITTEN by the kernel");
        failures++;
    }

    sys_wait((uint64_t)server);
    if (!failures)
        rat_printf("replytest: all passed\n");
    return failures ? 1 : 0;
}
