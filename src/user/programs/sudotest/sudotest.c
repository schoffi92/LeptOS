/*
 * sudotest - what the sudo service and the trusted prompt must refuse,
 * checked without anyone at the keyboard. Started by init (as root, from
 * /kernel/launch.list) after the desktop.
 *
 *   1. as root: sudo runs /bin/id without asking;
 *   2. as root: a program that is not runnable is refused; a program runs
 *      in the folder the request names, and one that is not an absolute
 *      path, or not ended inside the request, is refused;
 *   3. as guest (1001, group users, not in wheel): refused without a
 *      prompt;
 *      SUDO_RUN_AS: as root, a program runs as the user named (daisy), an
 *      unknown one is refused; as guest it is refused as well;
 *   4. as guest: asking the display server for the prompt directly is
 *      refused (only root may: otherwise any program could show the red
 *      strip and collect passwords);
 *   5. as guest: starting a program as another user (RAT_SPAWN_AS, what
 *      init uses) is refused by the kernel.
 */

#include "rat.h"
#include "fs.h"
#include <rat/sudo.h>
#include <rat/window.h>

static int failures;

static void check(int ok, const char *what)
{
    if (!ok) {
        rat_printf("FAILED: %s\n", what);
        failures++;
    }
}

static struct sudo_reply sudo_run(int64_t sudo, const char *path)
{
    static struct sudo_request rq;
    rq.op = SUDO_RUN;
    rq.argc = 1;
    size_t len = strlen(path) + 1;
    memcpy(rq.args, path, len);
    struct sudo_reply rp = { .result = -1 };
    if (sys_call((uint64_t)sudo, &rq, sizeof(rq) - SUDO_ARGS_MAX + len, &rp, sizeof(rp)) !=
        sizeof(rp))
        rp.result = -1;
    return rp;
}

/* /bin/touch NAME in the folder cwd (size bytes of it). */
static struct sudo_reply sudo_touch(int64_t sudo, const char *name, const char *cwd, size_t size)
{
    static struct sudo_request rq;
    memset(&rq, 0, sizeof(rq));
    rq.op = SUDO_RUN;
    rq.argc = 2;
    rq.flags = SUDO_IN_CWD;
    size_t len = 0;
    memcpy(rq.args, "/bin/touch", 11);
    len += 11;
    memcpy(rq.args + len, name, strlen(name) + 1);
    len += strlen(name) + 1;
    memcpy(rq.args + len, cwd, size);
    len += size;
    struct sudo_reply rp = { .result = -1 };
    if (sys_call((uint64_t)sudo, &rq, sizeof(rq) - SUDO_ARGS_MAX + len, &rp, sizeof(rp)) !=
        sizeof(rp))
        rp.result = -1;
    return rp;
}

/* /bin/touch PATH as user (size bytes of the name). */
static struct sudo_reply touch_as(int64_t sudo, const char *path, const char *user, size_t size)
{
    static struct sudo_request rq;
    memset(&rq, 0, sizeof(rq));
    rq.op = SUDO_RUN_AS;
    rq.argc = 2;
    memcpy(rq.args, "/bin/touch", 11);
    size_t len = 11, n = strlen(path) + 1;
    memcpy(rq.args + len, path, n);
    len += n;
    memcpy(rq.args + len, user, size);
    len += size;
    struct sudo_reply rp = { .result = -1 };
    if (sys_call((uint64_t)sudo, &rq, sizeof(rq) - SUDO_ARGS_MAX + len, &rp, sizeof(rp)) !=
        sizeof(rp))
        rp.result = -1;
    return rp;
}

int main(void)
{
    int64_t sudo = -1, display = -1;
    for (int tries = 0; (sudo < 0 || display < 0) && tries < 300; tries++) {
        sys_sleep(10);
        sudo = sys_lookup("sudo");
        display = sys_lookup("display");
    }
    if (sudo < 0 || display < 0) {
        print("FAILED: no sudo service or display server\n");
        return 1;
    }

    struct sudo_reply rp = sudo_run(sudo, "/bin/id");
    check(rp.result == SUDO_STARTED && rp.pid > 0, "root runs /bin/id without a prompt");
    rp = sudo_run(sudo, "/welcome.txt");
    check(rp.result == SUDO_NO_PROGRAM, "a file without an x bit is not run");

    struct fs_stat st;
    int made = 0;
    fs_delete("/tmp/sudotest.here");
    rp = sudo_touch(sudo, "sudotest.here", "/tmp", 5);
    for (int i = 0; i < 300 && !made; i++) {
        sys_sleep(10);
        made = fs_stat("/tmp/sudotest.here", &st) == 0;
    }
    check(rp.result == SUDO_STARTED && made, "a program runs in the folder named");
    fs_delete("/tmp/sudotest.here");
    check(sudo_touch(sudo, "x", "tmp", 4).result == SUDO_BAD_REQUEST, "a relative folder is refused");
    check(sudo_touch(sudo, "x", "/tmp", 4).result == SUDO_BAD_REQUEST, "a folder without its end is refused");
    check(sudo_touch(sudo, "x", "/t\np", 5).result == SUDO_BAD_REQUEST, "a folder with a line end in it is refused");

    fs_delete("/tmp/sudotest.as");
    rp = touch_as(sudo, "/tmp/sudotest.as", "daisy", 6);
    made = 0;
    for (int i = 0; i < 300 && !made; i++) {
        sys_sleep(10);
        made = fs_stat("/tmp/sudotest.as", &st) == 0;
    }
    check(rp.result == SUDO_STARTED && made && st.uid == 1002, "a program runs as the user named");
    fs_delete("/tmp/sudotest.as");
    check(touch_as(sudo, "/tmp/sudotest.as", "nobody-here", 12).result == SUDO_NO_USER, "an unknown user is refused");
    check(touch_as(sudo, "/tmp/sudotest.as", "daisy", 5).result == SUDO_BAD_REQUEST, "a user without an end is refused");
    check(touch_as(sudo, "/tmp/sudotest.as", "da\nsy", 6).result == SUDO_BAD_REQUEST, "a user with a line end in it is refused");

    check(sys_setcred(1001, 100) == 0, "becoming guest");
    rp = sudo_run(sudo, "/bin/id");
    check(rp.result == SUDO_NOT_ALLOWED, "guest (not in wheel) is refused");
    check(touch_as(sudo, "/tmp/sudotest.as", "guest", 6).result == SUDO_NOT_ALLOWED, "... as another user, or itself, too");

    struct win_prompt_request prq = { .op = WIN_PROMPT, .title = "Fake prompt" };
    struct win_prompt_reply prp = { .status = 1 };
    int64_t n = sys_call((uint64_t)display, &prq, sizeof(prq), &prp, sizeof(prp));
    check(n == sizeof(prp) && prp.status == RAT_EPERM, "a non-root prompt request is refused");

    /* The kernel refuses before it even looks at the image. */
    static const char not_a_program[16];
    struct rat_spawn s = { .image = (uint64_t)not_a_program, .image_size = sizeof(not_a_program),
                           .name = (uint64_t)"x", .flags = RAT_SPAWN_AS, .uid = 0, .gid = 0 };
    check(sys_spawn_full(&s) == RAT_EPERM, "a non-root process cannot spawn as root");

    if (failures)
        return 1;
    print("sudo: root runs without a prompt, in the folder asked for and as the user asked for, no x bit refused, guest (not in wheel) "
          "refused; as non-root, the trusted prompt and spawning as another user refused\n");
    return 0;
}
