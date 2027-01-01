/*
 * poweroff - turn the computer off, or restart it.
 *
 *   poweroff      turn it off now
 *   reboot        restart it now (the same program, by its name)
 *
 * Asks powerd (<rat/power.h>), which does it for root and the members of
 * the group wheel, without sudo, as the desktop's menu does. Nothing is
 * asked first, and programs are not waited for: save your work before.
 *
 * Exit status: 1 if it was refused, 2 on wrong usage.
 */

#include <stdio.h>
#include <string.h>
#include <rat/power.h>
#include "rat.h"

int main(int argc, char **argv)
{
    const char *name = strrchr(argv[0], '/');
    name = name ? name + 1 : argv[0];
    int restart = !strcmp(name, "reboot");
    if (argc != 1) {
        fprintf(stderr, "usage: %s\n%s the computer now (root, or the group wheel)\n", name,
                restart ? "restarts" : "turns off");
        return 2;
    }
    int64_t powerd = sys_lookup(POWERD_NAME);
    if (powerd < 0) {
        fprintf(stderr, "%s: the power service (powerd) is not running\n", name);
        return 1;
    }
    struct powerd_request rq = { .op = restart ? RAT_POWER_REBOOT : RAT_POWER_OFF };
    struct powerd_reply rp = { 0 };
    int64_t r = sys_call((uint64_t)powerd, &rq, sizeof rq, &rp, sizeof rp);
    if (r < 0 || rp.status < 0) {
        fprintf(stderr, "%s: %s\n", name, rp.status == RAT_EPERM ? "only root and the group wheel may do this"
                                                                : "the power service refused");
        return 1;
    }
    return 0;
}
