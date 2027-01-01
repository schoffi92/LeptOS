/*
 * printd - a session's print queue (/etc/session; docs/printing.md): sends
 * the jobs in ~/.local/share/print to their printers, one at a time to
 * each, and says when one is done or cannot go on.
 *
 * A job is ID.job (what, where to) and ID.dat (the pages), put there by
 * libprint; printd writes ID.state, and ID.sent once the printer has it.
 * ID.cancel stops it. What is over is forgotten after a week.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "gfx.h"
#include "libintl.h"
#include "print_in.h"

#undef _
#define _(s) dgettext("libprint", s)
#define JOBS 6                          /* printers at work at a time */
#define AGAIN 30                        /* seconds, to one that does not answer */
#define WEEK (7 * 86400)

static char dir[300];
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct work { struct jobfile f; int runs; int told; char said[200]; } work[JOBS];
static struct { char id[32]; time_t next; } later[50];         /* waiting for a printer */

static void path_of(char out[400], const char *id, const char *end) { snprintf(out, 400, "%s/%.31s.%s", dir, id, end); }

static void set_state(const char *id, int state, const char *what)
{
    char p[400], t[320];
    path_of(p, id, "state");
    snprintf(t, sizeof t, "state=%d\nwhat=%.250s\n", state, what);
    prt_write_text(p, t);
}

static void say(const char *title, const char *text)
{
    gfx_notify_full(_("Printing"), title, text, "/usr/share/icons/printers.bmp", 0);
}

static void told(void *data, int state, const char *what)
{
    struct work *w = data;
    set_state(w->f.id, state, what);
    if (*what && state < PRINT_DONE && strcmp(w->said, what)) {         /* out of paper: somebody has to do something */
        char t[400];
        snprintf(t, sizeof t, "%.120s\n%.200s", w->f.printer, what);
        int before = 0;                 /* one that is off: once, not every half minute */
        pthread_mutex_lock(&lock);
        for (int i = 0; i < 50; i++) before |= state == PRINT_WAITING && !strcmp(later[i].id, w->f.id);
        pthread_mutex_unlock(&lock);
        if (!before) say(w->f.title, t);
    }
    snprintf(w->said, sizeof w->said, "%s", what);
    w->told = state;
}

static void *run(void *data)
{
    struct work *w = data;
    char p[400], t[400];
    int r = prt_job_send(dir, &w->f, told, w);
    pthread_mutex_lock(&lock);
    int at = -1;
    for (int i = 0; i < 50; i++)
        if (!strcmp(later[i].id, w->f.id)) at = i;
    if (r == -2) {
        for (int i = 0; i < 50 && at < 0; i++)
            if (!*later[i].id) at = i;
        if (at >= 0) {
            snprintf(later[at].id, sizeof later[at].id, "%s", w->f.id);
            later[at].next = time(NULL) + AGAIN;
        }
    } else if (at >= 0) *later[at].id = 0;
    pthread_mutex_unlock(&lock);
    if (r != -2) {
        if (r == 0) {
            if (w->told != PRINT_DONE) set_state(w->f.id, PRINT_DONE, "");
            snprintf(t, sizeof t, _("Printed on %s"), w->f.printer);
            say(w->f.title, t);
        } else if (r == -3) set_state(w->f.id, PRINT_CANCELLED, "");
        else {
            snprintf(t, sizeof t, _("Not printed on %.120s:\n%.200s"), w->f.printer, w->said);
            say(w->f.title, t);
        }
        static const char *const ends[] = { "dat", "sent", "cancel" };
        for (int i = 0; i < 3; i++) {
            path_of(p, w->f.id, ends[i]);
            unlink(p);
        }
    }
    pthread_mutex_lock(&lock);
    w->runs = 0;
    pthread_mutex_unlock(&lock);
    return NULL;
}

static void start(const struct jobfile *f)
{
    int at = -1, busy = 0;
    time_t now = time(NULL);
    char p[400];
    path_of(p, f->id, "cancel");
    int cancel = access(p, F_OK) == 0;
    pthread_mutex_lock(&lock);
    for (int i = 0; i < JOBS; i++) {
        if (!work[i].runs) at = i;
        else busy |= !strcmp(work[i].f.uri, f->uri) || !strcmp(work[i].f.id, f->id);
    }
    for (int i = 0; i < 50; i++) busy |= !cancel && !strcmp(later[i].id, f->id) && later[i].next > now && later[i].next <= now + AGAIN;
    if (!busy && at >= 0) work[at].runs = 1;
    pthread_mutex_unlock(&lock);
    if (busy || at < 0)
        return;
    struct work *w = &work[at];
    w->f = *f;
    w->told = 0;
    *w->said = 0;
    pthread_t id;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 1u << 20);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&id, &attr, run, w) != 0) w->runs = 0;
    pthread_attr_destroy(&attr);
}

int main(void)
{
    char p[400];
    if (prt_spool_dir(dir, sizeof dir) != 0) {
        fprintf(stderr, "printd: %s: %s\n", dir, strerror(errno));
        return 1;
    }
    /* One queue, however often its user has logged in. */
    snprintf(p, sizeof p, "%s/lock", dir);
    int fd = open(p, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    struct flock l = { .l_type = F_WRLCK, .l_whence = SEEK_SET };
    if (fd < 0 || fcntl(fd, F_SETLK, &l) != 0)
        return 0;
    signal(SIGPIPE, SIG_IGN);
    for (;;) {
        PrintStatus *q;
        int n = print_queue(&q);
        for (int i = n - 1; i >= 0; i--) {              /* the oldest first */
            struct jobfile f;
            if (q[i].state >= PRINT_DONE) {
                if (q[i].time + WEEK < time(NULL)) print_queue_cancel(q[i].id);
                continue;
            }
            path_of(p, q[i].id, "job");
            if (prt_job_read(p, &f) == 0) start(&f);
        }
        free(q);
        sleep(2);
    }
}
