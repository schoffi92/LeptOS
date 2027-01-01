/*
 * crashsave - keeps the kernel's crash record (docs/install.md, "Trying a
 * real PC").
 *
 *   crashsave            at boot (/kernel/launch.list): a record from the
 *                        last boot is written to /var/log/crash-<date>.txt
 *                        (0640, group log), the user at the screen is told,
 *                        and the kernel forgets it
 *   crashsave --show     print the record (if there is one), keep it
 *   crashsave --panic    a test: the kernel panics now
 *   crashsave --fault    a test: a page fault in the kernel (an exception)
 *
 * Root only, all three (SYS_CRASH). A panic writes the record into RAM
 * (the kernel's crash.c), where a restart without switching off usually
 * finds it again.
 */

#include <errno.h>
#include <grp.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "rat.h"
#include <rat/notify.h>

#define LOG_DIR "/var/log"

static char record[RAT_CRASH_MAX + 1];

/* The record's "message: " line, for the notification. */
static void message_of(const char *rec, char *out, size_t size)
{
    const char *m = strstr(rec, "\nmessage: ");
    out[0] = '\0';
    if (!m)
        return;
    m += 10;
    size_t n = strcspn(m, "\n");
    if (n >= size)
        n = size - 1;
    memcpy(out, m, n);
    out[n] = '\0';
}

/* Tell the user at the screen, through the session's notifyd, once it is
   there (the session may still be starting). */
static void tell(const char *path, const char *msg)
{
    int64_t notifyd = -1;
    for (int i = 0; i < 60 && (notifyd = sys_lookup(NOTIFY_NAME)) < 0; i++)
        sleep(1);
    if (notifyd < 0)
        return;
    static struct notify_request rq;
    struct notify_reply rp;
    memset(&rq, 0, sizeof rq);
    rq.op = NOTIFY_SHOW;
    rq.ms = 15000;
    snprintf(rq.app, sizeof rq.app, "LeptOS");
    snprintf(rq.title, sizeof rq.title, "The last session ended in a kernel panic");
    snprintf(rq.body, sizeof rq.body, "%s\nThe crash record is in %s", msg, path);
    sys_call((uint64_t)notifyd, &rq, sizeof rq, &rp, sizeof rp);
}

static int save(void)
{
    int64_t n = sys_crash(RAT_CRASH_READ, record, RAT_CRASH_MAX);
    if (n < 0) {
        fprintf(stderr, "crashsave: the kernel refused (root only)\n");
        return 1;
    }
    if (n == 0)
        return 0;                       /* the last boot ended well */
    if (n > RAT_CRASH_MAX)
        n = RAT_CRASH_MAX;
    record[n] = '\0';

    mkdir(LOG_DIR, 0755);
    char path[64];
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    strftime(path, sizeof path, LOG_DIR "/crash-%Y%m%d-%H%M%S.txt", &tm);
    FILE *f = fopen(path, "w");
    if (!f) {
        fprintf(stderr, "crashsave: %s: %s\n", path, strerror(errno));
        return 1;
    }
    size_t written = fwrite(record, 1, (size_t)n, f);
    if (fclose(f) != 0 || written != (size_t)n) {
        fprintf(stderr, "crashsave: %s: not written whole\n", path);
        return 1;
    }
    /* The kernel log's readers may read it: group log. */
    struct group *g = getgrnam("log");
    chown(path, 0, g ? g->gr_gid : 0);
    chmod(path, 0640);
    sys_crash(RAT_CRASH_FORGET, NULL, 0);

    char msg[160];
    message_of(record, msg, sizeof msg);
    printf("crashsave: the last boot ended in a kernel panic (%s): %s\n", msg, path);
    fflush(stdout);
    tell(path, msg);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 1)
        return save();
    if (argc == 2 && !strcmp(argv[1], "--show")) {
        int64_t n = sys_crash(RAT_CRASH_READ, record, RAT_CRASH_MAX);
        if (n < 0) {
            fprintf(stderr, "crashsave: the kernel refused (root only)\n");
            return 1;
        }
        if (n == 0) {
            printf("crashsave: no crash record from the last boot\n");
            return 0;
        }
        fwrite(record, 1, n > RAT_CRASH_MAX ? RAT_CRASH_MAX : (size_t)n, stdout);
        return 0;
    }
    if (argc == 2 && (!strcmp(argv[1], "--panic") || !strcmp(argv[1], "--fault"))) {
        sys_crash(argv[1][2] == 'p' ? RAT_CRASH_PANIC : RAT_CRASH_FAULT, NULL, 0);
        fprintf(stderr, "crashsave: the kernel refused (root only)\n");
        return 1;
    }
    fprintf(stderr, "usage: crashsave [--show | --panic | --fault]\n");
    return 2;
}
