/*
 * lsoundtest - boot test of libsound (lsound.h, docs/sound.md).
 *
 *   lsoundtest            as root: a source, an effect and a recorder, each in
 *                         its own thread, the recorder's two copies compared
 *                         sample by sample; the program's own messages and
 *                         signals meanwhile; closing; what happens to the
 *                         sound when an effect goes; the effect's thread is
 *                         urgent, and in time beside busy ones, also with
 *                         its work in another process; what AUDIO_TOP
 *                         tells; audiod restarted
 *   lsoundtest stranger   as somebody outside the group audio: EPERM
 *   lsoundtest hold       (lsoundtest starts it) takes the sound, then waits
 *                         to be killed
 */
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "lsound.h"
#include "rat.h"

extern char **environ;
static int failures;

static void check(int ok, const char *what, long got)
{
    printf("lsoundtest: %s %s (got %ld)\n", ok ? "PASS" : "FAIL", what, got);
    fflush(stdout);
    failures += !ok;
}

static float tone(uint64_t frame)
{
    return (float)(1 + frame % 1000) / 4096;
}

static void source(const struct lsound_block *b, void *ud)
{
    (void)ud;
    for (uint32_t i = 0; i < b->frames; i++)
        b->out[0][i] = tone(b->frame + i);
}

static void half(const struct lsound_block *b, void *ud)
{
    (void)ud;
    for (uint32_t i = 0; i < b->frames; i++)
        b->out[0][i] = b->in[0][i] / 2;
}

struct seen {
    unsigned blocks, raw_right, raw_wrong, fx_right, fx_wrong, position;
};

static void recorder(const struct lsound_block *b, void *ud)
{
    struct seen *s = ud;
    int raw = 1, fx = 1, raw_quiet = 1, fx_quiet = 1;
    for (uint32_t i = 0; i < b->frames; i++) {
        raw &= b->frame >= AUDIO_BLOCK && b->in[0][i] == tone(b->frame - AUDIO_BLOCK + i);
        fx &= b->frame >= 2 * AUDIO_BLOCK && b->in[1][i] == tone(b->frame - 2 * AUDIO_BLOCK + i) / 2;
        raw_quiet &= b->in[0][i] == 0;
        fx_quiet &= b->in[1][i] == 0;
    }
    __atomic_add_fetch(&s->raw_right, raw, __ATOMIC_RELAXED);
    __atomic_add_fetch(&s->raw_wrong, !raw && !raw_quiet, __ATOMIC_RELAXED);
    __atomic_add_fetch(&s->fx_right, fx, __ATOMIC_RELAXED);
    __atomic_add_fetch(&s->fx_wrong, !fx && !fx_quiet, __ATOMIC_RELAXED);
    __atomic_store_n(&s->position, (unsigned)b->transport.position, __ATOMIC_RELAXED);
    __atomic_add_fetch(&s->blocks, 1, __ATOMIC_RELEASE);
}

/* Wait for n more blocks at the recorder, 10 s at most. */
static void blocks(struct seen *s, unsigned n)
{
    unsigned until = __atomic_load_n(&s->blocks, __ATOMIC_ACQUIRE) + n;
    for (int i = 0; i < 2000 && (int)(until - __atomic_load_n(&s->blocks, __ATOMIC_ACQUIRE)) > 0; i++)
        usleep(5000);
}

static struct audio_graph g;

/* Is the graph as after a start: Programs to the card, nothing else? */
static int plain(void)
{
    if (lsound_graph(&g) < 0 || g.links != 2)
        return 0;
    uint32_t p = lsound_find(&g, "Programs"), c = lsound_card(&g);
    for (int l = 0; l < 2; l++)
        if (g.link[l].from != p || g.link[l].to != c || g.link[l].out != g.link[l].in)
            return 0;
    return 1;
}

/* An effect between Programs and the card, which hears nothing else. */
static lsound *between(lsound_process fn)
{
    lsound *l = lsound_open("lt between", 2, 2, 0, fn, NULL);
    if (!l || lsound_graph(&g) < 0)
        return l;
    uint32_t p = lsound_find(&g, "Programs"), c = lsound_card(&g);
    for (unsigned i = 0; i < 2; i++) {
        lsound_link(p, i, lsound_id(l), i);
        lsound_link(lsound_id(l), i, c, i);
        lsound_unlink(p, i, c, i);
    }
    return l;
}

static void through(const struct lsound_block *b, void *ud)
{
    (void)ud;
    for (unsigned c = 0; c < 2; c++)
        memcpy(b->out[c], b->in[c], b->frames * sizeof(float));
}

static pid_t start(char *const args[])
{
    pid_t pid;
    return posix_spawn(&pid, args[0], NULL, NULL, args, environ) ? -1 : pid;
}

static volatile sig_atomic_t alarms;
static pthread_t alarm_thread;
static void on_alarm(int sig)
{
    (void)sig;
    alarm_thread = pthread_self();
    alarms++;
}

static void nodes(void)
{
    static struct seen s;
    lsound *src = lsound_open("lt source", 0, 1, 0, source, NULL);
    lsound *fx = lsound_open("lt half", 1, 1, 0, half, NULL);
    lsound *rec = lsound_open("lt recorder", 2, 0, 0, recorder, &s);
    check(src && fx && rec, "three nodes, each with its thread", errno);
    if (!src || !fx || !rec)
        return;
    int r = lsound_link(lsound_id(src), 0, lsound_id(rec), 0) |
            lsound_link(lsound_id(src), 0, lsound_id(fx), 0) |
            lsound_link(lsound_id(fx), 0, lsound_id(rec), 1);
    check(r == 0, "the source to the recorder raw, and through the effect", r);
    blocks(&s, 5);
    unsigned raw0 = s.raw_right, fx0 = s.fx_right;

    /* The mailbox and the signals are the program's own. */
    struct rat_message m = { .type = 0x7777 };
    sys_send((uint64_t)getpid(), &m);
    signal(SIGALRM, on_alarm);
    alarm(1);
    blocks(&s, 240);
    for (int i = 0; i < 300 && !alarms; i++)        /* (blocks catch up quickly after a pause) */
        usleep(10000);
    int mine = 0, others = 0;
    while (sys_receive_poll(&m) >= 0)
        m.type == 0x7777 ? mine++ : others++;
    check(mine == 1 && others == 0, "the mailbox holds the program's own message only", others);
    check(alarms == 1 && pthread_equal(alarm_thread, pthread_self()), "a signal goes to the main thread", alarms);

    check(s.raw_right - raw0 >= 200 && !s.raw_wrong, "the raw copy is right, sample by sample", s.raw_right - raw0);
    check(s.fx_right - fx0 >= 200 && !s.fx_wrong, "the effect's too", s.fx_right - fx0);

    struct audio_transport t;
    lsound_transport(AUDIO_T_STOP, 0, NULL);
    r = lsound_transport(AUDIO_T_LOCATE, 4800, &t);
    blocks(&s, 3);
    check(r == 0 && t.position == 4800 && s.position == 4800, "the transport moves, and the function sees it", s.position);
    lsound_transport(AUDIO_T_LOCATE, 0, NULL);

    errno = 0;
    r = lsound_link(lsound_id(src), 0, lsound_id(rec), 0);
    check(r == -1 && errno == EEXIST, "errno: EEXIST", errno);
    r = lsound_link(lsound_id(fx), 0, lsound_id(fx), 0);
    check(r == -1 && errno == ELOOP, "errno: ELOOP", errno);
    check(!lsound_open("lt big", 33, 0, 0, half, NULL) && errno == EINVAL, "errno: EINVAL, 33 ports", errno);
    lsound *four = lsound_open("lt four", 1, 1, 0, half, NULL);
    check(four && !lsound_open("lt five", 1, 1, 0, half, NULL) && errno == ENOSPC, "errno: ENOSPC, a fifth node", errno);
    lsound_close(four);

    lsound_close(rec);
    unsigned at = s.blocks;
    usleep(100000);
    check(s.blocks == at, "closed: its function runs no more", s.blocks - at);
    lsound_close(fx);
    lsound_close(src);

    int bad = 0;                        /* at any moment of a block */
    for (int i = 0; i < 50; i++) {
        lsound *l = lsound_open("lt quick", 2, 2, 0, through, NULL);
        if (!l)
            bad++;
        usleep(i * 300);
        lsound_close(l);
    }
    check(!bad && plain(), "opened and closed 50 times", bad);
}

static void routes(char *self)
{
    lsound *l = between(through);
    lsound_graph(&g);
    check(l && g.links == 4, "an effect between Programs and the card", g.links);
    lsound_close(l);
    check(plain(), "closed: Programs is heard directly again", g.links);

    pid_t pid = start((char *[]){ self, "hold", NULL });
    int there = 0;
    for (int i = 0; i < 300 && !there; i++) {
        usleep(10000);
        there = lsound_graph(&g) == 0 && lsound_find(&g, "lt between") && g.links == 4;
    }
    check(there, "another program's effect in between", g.links);
    kill(pid, SIGKILL);
    waitpid(pid, NULL, 0);
    int back = 0;
    for (int i = 0; i < 100 && !back; i++) {
        usleep(10000);
        back = plain();
    }
    check(back, "killed: Programs is heard directly again", g.links);

    /* Gone halfway through its changes: one channel is its, one is not yet. */
    l = lsound_open("lt halfway", 2, 2, 0, through, NULL);
    if (l && lsound_graph(&g) == 0) {
        uint32_t p = lsound_find(&g, "Programs"), c = lsound_card(&g);
        lsound_link(lsound_id(l), 0, c, 0);
        lsound_unlink(p, 0, c, 0);
    }
    lsound_close(l);
    check(l && plain(), "gone with one channel: that one hears Programs again", g.links);
}

/* ---- Urgent, and measured ------------------------------------------------------ */

static volatile int level = -1, trip, busy_stop;
static volatile unsigned worked;        /* blocks */
static volatile int64_t work_ns;

static void worker(const struct lsound_block *b, void *ud)
{
    level = (int)sys_procctl(RAT_PROC_GETRT, 0, 0);
    worked++;
    int64_t until = sys_clock() + work_ns;
    while (sys_clock() < until)
        ;
    if (trip) {                         /* once: much too long */
        trip = 0;
        usleep(150000);
    }
    through(b, ud);
}

static void *busy(void *arg)
{
    volatile unsigned long n = 0;
    while (!busy_stop)
        n++;
    return arg;
}

static const struct audio_top_node *top_of(uint32_t id, struct audio_top *t)
{
    if (lsound_top(t) == 0)
        for (uint32_t i = 0; i < t->nodes; i++)
            if (t->node[i].id == id)
                return &t->node[i];
    return NULL;
}

static void urgent(void)
{
    static struct audio_top t;
    work_ns = 1000000;
    lsound *l = between(worker);
    check(l != NULL, "an effect that works 1 ms on a block", errno);
    if (!l)
        return;
    usleep(300000);
    check(level == AUDIO_RT_NODE, "its thread is urgent", level);
    check(sys_procctl(RAT_PROC_GETRT, 0, 0) == 0, "... the program's others are not", 0);

    pthread_t b[8];
    int n = (int)sysconf(_SC_NPROCESSORS_ONLN) * 2;
    if (n > 8)
        n = 8;
    const struct audio_top_node *d = top_of(lsound_id(l), &t);
    uint32_t late = d ? d->late : 0;
    unsigned before = worked;
    int64_t t0 = sys_clock();
    for (int i = 0; i < n; i++)
        pthread_create(&b[i], NULL, busy, NULL);
    sleep(3);
    d = top_of(lsound_id(l), &t);
    unsigned blocks_done = worked - before;
    long ms = (long)((sys_clock() - t0) / 1000000);
    long due = d ? ms * (long)t.rate / t.block / 1000 : 0;
    busy_stop = 1;
    printf("lsoundtest: %u blocks in %ld ms, %ld due; %u us on average, %u at most; %u dropouts\n",
           blocks_done, ms, due, d ? d->average : 0, d ? d->most : 0, t.dropouts);
    for (int i = 0; i < n; i++)
        pthread_join(b[i], NULL);
    /* Not all: a driver may first have to learn that interrupts come late. */
    check(due > 0 && blocks_done >= due * 3 / 4, "beside busy threads: every block comes", blocks_done);
    /* 560 blocks; an emulator itself may stop for a moment. */
    check(d && d->late - late <= 6, "beside busy threads: in time", d ? (long)(d->late - late) : -1);
    check(d && d->average >= 1000 && d->average < 4000 && d->most >= d->average,
          "AUDIO_TOP knows how long it works (us)", d ? (long)d->average : -1);

    /* Looked for at once: an emulated card's dropouts soon fill the list. */
    int told = 0;
    trip = 1;
    for (int i = 0; i < 30 && !told; i++) {
        usleep(20000);
        d = top_of(lsound_id(l), &t);
        for (uint32_t k = 0; d && k < t.events; k++)
            told |= t.event[k].id == lsound_id(l) && t.now - t.event[k].time < 700000000;
    }
    check(d && told && t.now - d->last_late < 700000000, "... and when it was late", t.events);
    lsound_close(l);
}

/* ---- A helper: the work is done in another process ------------------------------ */

/* It is asked by a call. (A pipe between processes goes through a service,
   which waits its turn like any other.) */
static volatile pid_t helper_pid;
static volatile unsigned slow;          /* answers that took more than 3 ms */

static void ask_helper(const struct lsound_block *b, void *ud)
{
    char c = 1;
    int64_t t0 = sys_clock();
    if (sys_call((uint64_t)helper_pid, &c, 1, &c, 1) == 1)
        worked++;
    slow += sys_clock() - t0 > 3000000;
    through(b, ud);
}

static void help(void)
{
    for (;;) {
        char c;
        uint64_t len;
        int64_t who = sys_accept(&c, 1, &len);
        if (who < 0)
            continue;
        int64_t until = sys_clock() + 500000;
        while (sys_clock() < until)
            ;
        sys_reply((uint64_t)who, &c, 1);
    }
}

/* 3 s beside busy threads: how many answers were slow, or -1. (Not how many
   blocks were late: an emulator that stands still makes those late as well.) */
static long beside_busy(uint32_t id, const char *how)
{
    static struct audio_top t;
    pthread_t b[8];
    int n = (int)sysconf(_SC_NPROCESSORS_ONLN) * 2;
    if (n > 8)
        n = 8;
    const struct audio_top_node *d = top_of(id, &t);
    uint32_t late = d ? d->late : 0;
    unsigned before = worked;
    slow = 0;
    int64_t t0 = sys_clock();
    busy_stop = 0;
    for (int i = 0; i < n; i++)
        pthread_create(&b[i], NULL, busy, NULL);
    sleep(3);
    d = top_of(id, &t);
    unsigned done = worked - before, were_slow = slow;
    long due = d ? (long)((sys_clock() - t0) / 1000000) * (long)t.rate / t.block / 1000 : 0;
    busy_stop = 1;
    printf("lsoundtest: %s: %u blocks, %ld due, %u answers slow, %u late; %u us on average, %u at most\n", how,
           done, due, were_slow, d ? d->late - late : 0, d ? d->average : 0, d ? d->most : 0);
    for (int i = 0; i < n; i++)
        pthread_join(b[i], NULL);
    return d && due > 0 && done >= due * 3 / 4 ? (long)were_slow : -1;
}

static int level_of(pid_t pid)
{
    return (int)sys_procctl(RAT_PROC_GETRT, (uint64_t)pid, 0);
}

static void helper(void)
{
    pid_t pid = fork();
    if (pid == 0)
        help();
    helper_pid = pid;
    pid_t other = fork();
    if (other == 0) {
        if (setuid(1000) == 0)
            pause();
        _exit(1);
    }
    lsound *l = between(ask_helper), *l2 = lsound_open("lt second", 1, 1, 0, half, NULL);
    check(l && l2 && pid > 0 && other > 0, "an effect whose work another process does", errno);
    if (!l || !l2 || pid < 0 || other < 0)
        return;
    usleep(200000);
    check(level_of(pid) == 0, "... which is like any other at first", level_of(pid));
    beside_busy(lsound_id(l), "with a helper that is not urgent");
    errno = 0;
    check(lsound_helper(l, other) < 0 && errno == EPERM && level_of(other) == 0,
          "another user's process: EPERM", errno);
    check(lsound_helper(l, 99999999) < 0 && errno == ESRCH, "no such process: ESRCH", errno);
    check(lsound_helper(l, 0) < 0 && errno == EINVAL, "0: EINVAL", errno);
    check(lsound_helper(l, pid) == 0 && lsound_helper(l, pid) == 0 && lsound_helper(l2, pid) == 0 &&
          level_of(pid) == AUDIO_RT_NODE, "a helper is urgent", level_of(pid));

    long n = beside_busy(lsound_id(l), "with one that is");
    check(n >= 0 && n <= 3, "beside busy threads: the helper answers in time", n);

    lsound_close(l2);
    check(level_of(pid) == AUDIO_RT_NODE, "one of its two nodes goes: still urgent", level_of(pid));
    lsound_close(l);
    check(level_of(pid) == 0, "the other goes, too: like any other", level_of(pid));
    kill(pid, SIGKILL);
    kill(other, SIGKILL);
    waitpid(pid, NULL, 0);
    waitpid(other, NULL, 0);

    /* More than a node may have, one after another: an ended one takes no place. */
    l = lsound_open("lt many", 1, 1, 0, half, NULL);
    int good = 0;
    for (int i = 0; l && i < AUDIO_HELPERS_MAX + 4; i++) {
        pid = fork();
        if (pid == 0) {
            pause();
            _exit(0);
        }
        good += pid > 0 && lsound_helper(l, pid) == 0;
        kill(pid, SIGKILL);
        waitpid(pid, NULL, 0);
        usleep(10000);
    }
    check(good == AUDIO_HELPERS_MAX + 4, "helpers that ended take no place", good);
    lsound_close(l);
}

static void restart(void)
{
    lsound *l = lsound_open("lt orphan", 2, 2, 0, through, NULL);
    check(l && !lsound_lost(l), "a node before audiod restarts", errno);
    if (!l)
        return;
    pid_t pid = start((char *[]){ "/bin/daemon", "restart", "audiod", NULL });
    waitpid(pid, NULL, 0);
    for (int i = 0; i < 300 && !lsound_lost(l); i++)
        usleep(10000);
    check(lsound_lost(l), "it learns that it is lost", 0);
    lsound_close(l);
    int back = 0;
    for (int i = 0; i < 500 && !back; i++) {
        usleep(10000);
        back = plain();
    }
    l = back ? between(through) : NULL;
    check(back && l, "the new audiod takes new nodes", errno);
    lsound_close(l);
}

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "hold")) {
        if (!between(through))
            return 1;
        for (;;)
            pause();
    }
    if (argc > 1) {
        errno = 0;
        check(!lsound_open("lt stranger", 1, 1, 0, half, NULL) && errno == EPERM,
              "outside the group audio: EPERM", errno);
        check(lsound_graph(&g) == 0 && lsound_card(&g), "looking is allowed", g.nodes);
    } else {
        for (int i = 0; i < 300 && !(lsound_graph(&g) == 0 && lsound_card(&g)); i++)
            usleep(10000);
        check(plain(), "Programs and the card, linked", g.links);
        nodes();
        routes(argv[0]);
        urgent();
        helper();
        restart();
    }
    printf("lsoundtest: %s\n", failures ? "FAILED" : "all passed");
    return failures != 0;
}
