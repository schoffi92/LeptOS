/*
 * watchtest - watch() slots of watchers that ended are used again (K9 of
 * the kernel review).
 *
 * A process can be watched by 8 others at a time. The test starts a
 * long-lived "target" (it blocks forever), then ten short-lived programs
 * one after the other, each of which watches the target and ends. All ten
 * must get their watch: the ones before them have ended. (It used to be
 * RAT_EFULL from the ninth on, until the target itself ended.)
 * Then the test watches the target twice, kills it, and must hear of its
 * end exactly once.
 * Last, somebody calls the test while it does not listen, and then another
 * target ends: accept must tell of the end first, then give the call. (Pipes
 * need it: a write after the reader's end must find that out.) And the same
 * with a server asleep in accept: the end wakes it, and the call comes
 * before it has run.
 * Run with `wait` from launch.list, so its PASS/FAIL lands in the log.
 */

#include <rat/abi.h>

#include "rat.h"
#include "fs.h"

#define SELF "/apps/tests/bin/watchtest"
#define IMAGE_MAX (256 * 1024)
#define WATCHERS 10
#define ROUNDS 100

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

/* watchtest <mode> [<pid>]: "t" target, "w <pid>" watch pid and end, "c <pid>"
   call pid, "s" a server: watches the pid it is sent, 0 asks how many of them
   have ended */
static int64_t spawn_self(const char *mode, uint64_t pid)
{
    char args[48] = "watchtest";
    uint64_t len = 10;
    int argc = 2;
    while (*mode)
        args[len++] = *mode++;
    args[len++] = 0;
    if (pid) {
        char digits[24];
        int n = 0;
        do
            digits[n++] = (char)('0' + pid % 10);
        while ((pid /= 10) != 0);
        while (n)
            args[len++] = digits[--n];
        args[len++] = 0;
        argc = 3;
    }
    struct rat_spawn s = {
        .image = (uint64_t)image, .image_size = image_size, .name = (uint64_t)"watchtest",
        .args = (uint64_t)args, .args_size = len, .argc = (uint64_t)argc,
    };
    return sys_spawn_full(&s);
}

static int serve(void)
{
    uint64_t ended = 0;
    for (;;) {
        uint64_t pid = 0, length;
        struct rat_message msg;
        int64_t client = sys_accept_or_message(&pid, sizeof pid, &length);
        if (client == RAT_EMSG) {
            if (sys_receive(&msg) >= 0 && msg.type == RAT_MSG_EXITED)
                ended++;
        } else if (client >= 0) {
            if (pid)
                sys_watch(pid);
            sys_reply((uint64_t)client, &ended, sizeof ended);
        }
    }
}

/* In how many rounds did the server not know yet that a process had ended? */
static int late_rounds(void)
{
    int late = 0;
    int64_t server = spawn_self("s", 0);
    for (uint64_t i = 1; i <= ROUNDS; i++) {
        int64_t t = spawn_self("t", 0);
        uint64_t request = (uint64_t)t, ended = 0;
        if (server < 0 || t < 0 ||
            sys_call((uint64_t)server, &request, sizeof request, &ended, sizeof ended) < 0)
            return -1;
        if (i % 2)
            sys_sleep(2);                   /* the server sleeps in accept */
        sys_kill((uint64_t)t);              /* wakes it; no wait: it would run */
        request = 0;
        sys_call((uint64_t)server, &request, sizeof request, &ended, sizeof ended);
        sys_wait((uint64_t)t);
        late += ended != i;
    }
    sys_kill((uint64_t)server);
    sys_wait((uint64_t)server);
    return late;
}

int main(int argc, char **argv)
{
    if (argc >= 2 && argv[1][0] == 's')
        return serve();
    if (argc >= 2 && argv[1][0] == 't') {   /* the target: block */
        struct rat_message msg;
        for (;;)
            sys_receive(&msg);
    }
    if (argc >= 3) {                        /* a watcher: watch, then end; or a caller */
        uint64_t pid = 0;
        for (const char *c = argv[2]; *c >= '0' && *c <= '9'; c++)
            pid = pid * 10 + (uint64_t)(*c - '0');
        if (argv[1][0] == 'c') {
            char request = 'x', reply = 0;
            return sys_call(pid, &request, 1, &reply, 1) == 1 && reply == 'y' ? 0 : 1;
        }
        int64_t r = sys_watch(pid);
        return r == 0 ? 0 : r == RAT_EFULL ? 1 : 2;
    }

    if (read_self()) {
        rat_printf("watchtest: FAIL cannot read %s\n", SELF);
        return 1;
    }
    int failures = 0;
    int64_t target = spawn_self("t", 0);
    if (target < 0) {
        rat_printf("watchtest: FAIL cannot start the target (%ld)\n", (long)target);
        return 1;
    }

    int ok = 0, first_full = 0;
    for (int i = 1; i <= WATCHERS; i++) {
        int64_t w = spawn_self("w", (uint64_t)target);
        int64_t code = w >= 0 ? sys_wait((uint64_t)w) : -1;
        if (code == 0)
            ok++;
        else if (code == 1 && !first_full)
            first_full = i;
    }
    if (ok == WATCHERS)
        rat_printf("watchtest: PASS %d programs watched one process, one after the other\n", ok);
    else {
        rat_printf("watchtest: FAIL %d of %d watches worked (RAT_EFULL from watcher %d on)\n",
                   ok, WATCHERS, first_full);
        failures++;
    }

    int64_t r1 = sys_watch((uint64_t)target), r2 = sys_watch((uint64_t)target);
    sys_kill((uint64_t)target);
    sys_wait((uint64_t)target);
    int notices = 0;
    struct rat_message msg;
    while (sys_receive_timeout(&msg, 300) >= 0)
        if (msg.sender == RAT_KERNEL_PID && msg.type == RAT_MSG_EXITED) {
            uint64_t dead;
            memcpy(&dead, msg.data, sizeof dead);
            notices += dead == (uint64_t)target;
        }
    if (r1 == 0 && r2 == 0 && notices == 1)
        rat_printf("watchtest: PASS watched twice, told of the end once\n");
    else {
        rat_printf("watchtest: FAIL watch twice: %ld, %ld; told of the end %d times\n",
                   (long)r1, (long)r2, notices);
        failures++;
    }

    int64_t caller = spawn_self("c", sys_getpid());
    target = spawn_self("t", 0);
    sys_watch((uint64_t)target);
    sys_sleep(500);                         /* the call is waiting now */
    sys_kill((uint64_t)target);
    sys_wait((uint64_t)target);
    char request = 0, reply = 'y';
    uint64_t length;
    int64_t first = sys_accept_or_message(&request, 1, &length);
    int64_t told = first == RAT_EMSG ? sys_receive_timeout(&msg, 300) : -1;
    int64_t second = first == RAT_EMSG ? sys_accept_or_message(&request, 1, &length) : first;
    if (second >= 0)
        sys_reply((uint64_t)second, &reply, 1);
    int64_t code = sys_wait((uint64_t)caller);
    if (first == RAT_EMSG && told >= 0 && msg.type == RAT_MSG_EXITED && second == caller &&
        request == 'x' && code == 0)
        rat_printf("watchtest: PASS an end before a call that was waiting already\n");
    else {
        rat_printf("watchtest: FAIL an end and a call: accept %ld, message %ld, accept %ld, caller %ld\n",
                   (long)first, (long)told, (long)second, (long)code);
        failures++;
    }

    int late = late_rounds();
    if (late == 0)
        rat_printf("watchtest: PASS %d ends, each known to a server before the next call\n", ROUNDS);
    else {
        rat_printf("watchtest: FAIL %d of %d ends not known to the server yet\n", late, ROUNDS);
        failures++;
    }

    if (!failures)
        rat_printf("watchtest: all passed\n");
    return failures ? 1 : 0;
}
