/*
 * ps - the processes.
 *
 *   ps         every process: PID, parent, process group, session, owner,
 *              state, CPU time, name
 *   ps -u NAME only those of a user      ps -p PID  only that one
 *   ps -o pid= ... is not here: the columns are fixed
 *
 * The list comes from the kernel (sys_procstat), as for the system
 * monitor. State: R alive (the kernel does not tell running, ready and
 * waiting apart), T stopped (SIGSTOP, Ctrl+Z), X exiting, Z ended, not
 * yet waited for (a zombie), S spawned but not started. PGID and SID: its
 * process group (a shell's job) and session (its terminal or login). TIME is sampled: each timer tick is charged to
 * what was running, so a process that mostly waits shows 00:00:00.
 * Sorted by PID, as other systems' ps.
 */

#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "rat.h"                 /* sys_procstat, struct rat_procstat */

static struct rat_procinfo procs[RAT_PROCSTAT_MAX];

static int by_pid(const void *a, const void *b)
{
    uint64_t x = ((const struct rat_procinfo *)a)->pid, y = ((const struct rat_procinfo *)b)->pid;
    return x < y ? -1 : x > y;
}

int main(int argc, char **argv)
{
    long only_uid = -1, only_pid = -1;
    int c;
    while ((c = getopt(argc, argv, "efAau:p:")) != -1) {
        switch (c) {
        case 'e': case 'f': case 'A': case 'a': break;     /* every process is shown anyway */
        case 'u': {
            struct passwd *pw = getpwnam(optarg);
            if (pw) {
                only_uid = pw->pw_uid;
            } else {
                char *end;
                only_uid = strtol(optarg, &end, 10);
                if (*end || end == optarg) {
                    fprintf(stderr, "ps: %s: no such user\n", optarg);
                    return 1;
                }
            }
            break;
        }
        case 'p': only_pid = strtol(optarg, NULL, 10); break;
        default:
            fprintf(stderr, "usage: ps [-u user] [-p pid]\n");
            return 1;
        }
    }
    struct rat_procstat st = { .buffer = (uint64_t)(uintptr_t)procs, .max = RAT_PROCSTAT_MAX };
    if (sys_procstat(&st) < 0) {
        fprintf(stderr, "ps: cannot read the process list\n");
        return 1;
    }
    if (st.count)
        qsort(procs, st.count, sizeof procs[0], by_pid);
    uint64_t hz = st.tick_hz ? st.tick_hz : 100;
    printf("%5s %5s %5s %5s %-8s %s %8s %s\n", "PID", "PPID", "PGID", "SID", "USER", "S", "TIME",
           "NAME");
    int shown = 0;
    for (uint64_t i = 0; i < st.count; i++) {
        struct rat_procinfo *p = &procs[i];
        if (only_uid >= 0 && p->uid != (uint32_t)only_uid)
            continue;
        if (only_pid >= 0 && p->pid != (uint64_t)only_pid)
            continue;
        struct passwd *pw = getpwuid(p->uid);
        char user[16];
        snprintf(user, sizeof user, "%s", pw ? pw->pw_name : "");
        if (!pw)
            snprintf(user, sizeof user, "%u", p->uid);
        char state = p->flags & RAT_PROC_SUSPENDED ? 'S' : p->state == 1 ? 'X' : p->state == 2 ? 'Z'
                   : p->flags & RAT_PROC_STOPPED ? 'T' : 'R';
        pid_t pgid = getpgid((pid_t)p->pid), sid = getsid((pid_t)p->pid);
        uint64_t secs = p->cpu_ticks / hz;
        char name[sizeof p->name + 1];
        memcpy(name, p->name, sizeof p->name);
        name[sizeof p->name] = '\0';
        printf("%5llu %5llu %5d %5d %-8s %c %02llu:%02llu:%02llu %s\n", (unsigned long long)p->pid,
               (unsigned long long)p->ppid, pgid < 0 ? 0 : (int)pgid, sid < 0 ? 0 : (int)sid, user,
               state, (unsigned long long)(secs / 3600),
               (unsigned long long)(secs / 60 % 60), (unsigned long long)(secs % 60), name);
        shown++;
    }
    return only_pid >= 0 && !shown;
}
