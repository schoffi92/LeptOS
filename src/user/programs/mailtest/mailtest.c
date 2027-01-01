/*
 * mailtest - the kernel's notices are never lost to a full mailbox
 * (K5 of the kernel review).
 *
 * The test spawns a "watcher": it starts a child of its own that blocks
 * forever, tells the test that child's pid, watches it (sys_watch), and
 * reads nothing for a second. Meanwhile the test fills the watcher's
 * mailbox with junk until the kernel refuses (RAT_EFULL after 16), then
 * kills the watched child. The watcher then reads its mailbox: the exit
 * notice (RAT_MSG_EXITED from the kernel) must be there, after the junk.
 * It used to be dropped: anyone could fill anyone's mailbox, and then a
 * server never heard that a client had died, and a driver never heard its
 * interrupt.
 * Run with `wait` from launch.list, so its PASS/FAIL lands in the log.
 */

#include <rat/abi.h>

#include "rat.h"
#include "fs.h"

#define SELF "/apps/tests/bin/mailtest"
#define IMAGE_MAX (256 * 1024)
#define MSG_PID 0x4D31
#define MSG_JUNK 0x4A55
#define USER_MAX 16                     /* what other processes may queue */

static uint8_t image[IMAGE_MAX];
static uint64_t image_size;

static int read_self(void)
{
    struct fs_stat st;
    int64_t h = fs_open(SELF, FS_READ_ACCESS, 0, &st);
    if (h < 0 || st.size > IMAGE_MAX)
        return 1;
    while (image_size < st.size) {
        int64_t got = fs_read((uint32_t)h, image_size, image + image_size, st.size - image_size);
        if (got <= 0)
            break;
        image_size += (uint64_t)got;
    }
    fs_close((uint32_t)h);
    return image_size != st.size;
}

static int64_t spawn_self(const char *mode)
{
    char args[32] = "mailtest";
    uint64_t len = 9;
    while (*mode)
        args[len++] = *mode++;
    args[len++] = 0;
    struct rat_spawn s = {
        .image = (uint64_t)image, .image_size = image_size, .name = (uint64_t)"mailtest",
        .args = (uint64_t)args, .args_size = len, .argc = 2,
    };
    return sys_spawn_full(&s);
}

/* Exit 0: the exit notice was there; 1: it was not; 2+: setup. */
static int watcher(void)
{
    if (read_self())
        return 2;
    int64_t child = spawn_self("child");
    if (child < 0)
        return 3;
    sys_watch((uint64_t)child);
    struct rat_message msg = { .type = MSG_PID };
    memcpy(msg.data, &child, sizeof child);
    sys_send((uint64_t)sys_parent((uint64_t)sys_getpid()), &msg);

    sys_sleep(1000);                    /* the test fills our mailbox, kills child */

    int junk = 0, found = 0;
    while (sys_receive_poll(&msg) >= 0) {
        if (msg.type == MSG_JUNK)
            junk++;
        else if (msg.sender == RAT_KERNEL_PID && msg.type == RAT_MSG_EXITED) {
            uint64_t dead;
            memcpy(&dead, msg.data, sizeof dead);
            found |= dead == (uint64_t)child;
        }
    }
    rat_printf("mailtest: the watcher read %d junk messages, and %s exit notice\n",
               junk, found ? "the" : "NO");
    return found ? 0 : 1;
}

int main(int argc, char **argv)
{
    if (argc >= 2 && argv[1][0] == 'c') {   /* the watched child: block */
        struct rat_message msg;
        for (;;)
            sys_receive(&msg);
    }
    if (argc >= 2 && argv[1][0] == 'w')
        return watcher();

    if (read_self()) {
        rat_printf("mailtest: FAIL cannot read %s\n", SELF);
        return 1;
    }
    int64_t w = spawn_self("watcher");
    int64_t child = -1;
    for (int tries = 0; w >= 0 && tries < 50 && child < 0; tries++) {
        struct rat_message msg;
        if (sys_receive_timeout(&msg, 100) == w && msg.type == MSG_PID)
            memcpy(&child, msg.data, sizeof child);
    }
    if (child < 0) {
        rat_printf("mailtest: FAIL setup: watcher %ld, its child %ld\n", (long)w, (long)child);
        return 1;
    }

    int failures = 0;
    struct rat_message junk = { .type = MSG_JUNK };
    int sent = 0;
    int64_t r = 0;
    while (sent < 100 && (r = sys_send((uint64_t)w, &junk)) == 0)
        sent++;
    if (sent == USER_MAX && r == RAT_EFULL)
        rat_printf("mailtest: PASS another process may queue %d messages, then RAT_EFULL\n", sent);
    else {
        rat_printf("mailtest: FAIL junk accepted: %d (want %d), then %ld\n", sent, USER_MAX, (long)r);
        failures++;
    }

    sys_kill((uint64_t)child);
    int64_t code = sys_wait((uint64_t)w);
    if (code == 0)
        rat_printf("mailtest: PASS the exit notice got through a mailbox full of junk\n");
    else {
        rat_printf("mailtest: FAIL the exit notice was lost (watcher: %ld)\n", (long)code);
        failures++;
    }
    if (!failures)
        rat_printf("mailtest: all passed\n");
    return failures ? 1 : 0;
}
