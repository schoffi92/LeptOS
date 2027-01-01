/*
 * nametest - who may register a service name (K7 of the kernel review).
 *
 * System names are root's; a user's program may only register names that
 * start with '@' (the desktop's is "@desktop"), at most 8 per process, and
 * users can never fill the name table: root's services always find room.
 * Its children run as uid 1000 (RAT_SPAWN_AS: the test runs as root):
 * 1. a user's plain name ("nametest-u"): RAT_EPERM; '@' names: 8, then
 *    RAT_EFULL;
 * 2. eight user processes register all the '@' names they can and keep
 *    them; then root registers a plain name: there is room.
 * Run with `wait` from launch.list, so its PASS/FAIL lands in the log.
 */

#include <rat/abi.h>

#include "rat.h"
#include "fs.h"

#define SELF "/apps/tests/bin/nametest"
#define IMAGE_MAX (256 * 1024)
#define MSG_REPORT 0x4E31
#define PER_PROCESS 8
#define FILLERS 8

static uint8_t image[IMAGE_MAX];
static uint64_t image_size;

struct report {
    int64_t plain;              /* registering a plain name */
    int64_t count;              /* '@' names registered */
    int64_t last;               /* what the next one got */
};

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

static int64_t spawn_user(const char *mode)
{
    char args[32] = "nametest";
    uint64_t len = 9;
    while (*mode)
        args[len++] = *mode++;
    args[len++] = 0;
    struct rat_spawn s = {
        .image = (uint64_t)image, .image_size = image_size, .name = (uint64_t)"nametest",
        .args = (uint64_t)args, .args_size = len, .argc = 2,
        .flags = RAT_SPAWN_AS, .uid = 1000, .gid = 1000,
    };
    return sys_spawn_full(&s);
}

/* A child (uid 1000): register what it can, tell the parent, keep the
   names for a while (`hold` ms). */
static int child(int try_plain, uint64_t hold)
{
    struct report r = { .plain = 1 };
    if (try_plain)
        r.plain = sys_register("nametest-u");
    int64_t me = sys_getpid();
    for (int i = 0; i <= PER_PROCESS; i++) {
        char name[RAT_NAME_MAX];
        rat_snprintf(name, sizeof name, "@n%ld-%d", (long)me, i);
        r.last = sys_register(name);
        if (r.last < 0)
            break;
        r.count++;
    }
    struct rat_message msg = { .type = MSG_REPORT };
    memcpy(msg.data, &r, sizeof r);
    sys_send((uint64_t)sys_parent((uint64_t)me), &msg);
    sys_sleep(hold);
    return 0;
}

static int report_from(int64_t pid, struct report *r)
{
    for (int tries = 0; tries < 50; tries++) {
        struct rat_message msg;
        if (sys_receive_timeout(&msg, 100) == pid && msg.type == MSG_REPORT) {
            memcpy(r, msg.data, sizeof *r);
            return 1;
        }
    }
    return 0;
}

int main(int argc, char **argv)
{
    if (argc >= 2 && argv[1][0] == 'u')
        return child(1, 0);
    if (argc >= 2 && argv[1][0] == 'f')
        return child(0, 1500);

    if (read_self()) {
        rat_printf("nametest: FAIL cannot read %s\n", SELF);
        return 1;
    }
    int failures = 0;

    /* 1. One user process. */
    struct report r;
    int64_t pid = spawn_user("user");
    if (pid < 0 || !report_from(pid, &r)) {
        rat_printf("nametest: FAIL setup: spawn as uid 1000: %ld\n", (long)pid);
        return 1;
    }
    sys_wait((uint64_t)pid);
    if (r.plain == RAT_EPERM)
        rat_printf("nametest: PASS a user's program may not take a system name: RAT_EPERM\n");
    else {
        rat_printf("nametest: FAIL a user's program registered \"nametest-u\": %ld (want %d)\n",
                   (long)r.plain, (int)RAT_EPERM);
        failures++;
    }
    if (r.count == PER_PROCESS && r.last == RAT_EFULL)
        rat_printf("nametest: PASS a user's program: %d '@' names, then RAT_EFULL\n", PER_PROCESS);
    else {
        rat_printf("nametest: FAIL '@' names of one program: %ld, then %ld (want %d, then %d)\n",
                   (long)r.count, (long)r.last, PER_PROCESS, (int)RAT_EFULL);
        failures++;
    }

    /* 2. Users try to fill the table. */
    int64_t fillers[FILLERS];
    int64_t taken = 0;
    for (int i = 0; i < FILLERS; i++) {
        fillers[i] = spawn_user("fill");
        if (fillers[i] >= 0 && report_from(fillers[i], &r))
            taken += r.count;
    }
    int64_t mine = sys_register("nametest");
    if (mine == 0)
        rat_printf("nametest: PASS users took %ld names, root still found room\n", (long)taken);
    else {
        rat_printf("nametest: FAIL users took %ld names, and root's registration got %ld\n",
                   (long)taken, (long)mine);
        failures++;
    }
    for (int i = 0; i < FILLERS; i++)
        if (fillers[i] >= 0)
            sys_wait((uint64_t)fillers[i]);

    if (!failures)
        rat_printf("nametest: all passed\n");
    return failures ? 1 : 0;
}
