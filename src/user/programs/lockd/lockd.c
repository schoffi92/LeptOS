/*
 * lockd - the record lock service: fcntl's F_GETLK, F_SETLK and F_SETLKW
 * for every program (rat/lock.h has the protocol and the rules).
 *
 * The kernel starts it at boot, like ptyd. It holds every lock in one
 * table: an owner (a pid), a file (volume and inode), a kind (read or
 * write) and a range [start, end). A process's locks on one file never
 * overlap each other: setting a lock over some of them takes their place
 * there (range logic below).
 *
 * F_SETLKW in the way of another's lock waits here: the call is accepted
 * and answered later, when an unlock, a release or a process's end has
 * made room. Before it waits, the chain of owners is followed -- the
 * owner of the lock in the way, the lock it waits for, its owner... --
 * and if it comes back to the caller, waiting would never end: EDEADLK.
 * A signal for a waiting caller (RAT_MSG_CANCEL from the kernel) answers
 * it RAT_EINTR. A process that ends (RAT_MSG_EXITED: lockd watches every
 * client) loses its locks and its waiting call.
 */

#include "rat.h"
#include <rat/lock.h>

#define MAX_LOCKS   1024
#define MAX_WAITERS 64
#define MAX_WATCHED 256

struct lock {
    int used;
    uint64_t pid;               /* the owner */
    uint64_t volume, inode;     /* the file */
    uint32_t type;              /* LOCK_READ or LOCK_WRITE */
    uint64_t start, end;        /* [start, end); end LOCK_TO_EOF: open-ended */
};

struct waiter {
    int used;
    uint64_t seq;               /* first come, first served */
    uint64_t pid, tid;          /* who waits (the reply goes to the thread) */
    struct lock_request rq;
};

static struct lock locks[MAX_LOCKS];
static struct waiter waiters[MAX_WAITERS];
static uint64_t next_seq;
static uint64_t watched[MAX_WATCHED];   /* pids we asked the kernel about */

/* ---- The range logic ---------------------------------------------------- */

/* A free entry of the table, or NULL if it is full. */
static struct lock *new_lock(void)
{
    for (int i = 0; i < MAX_LOCKS; i++)
        if (!locks[i].used)
            return &locks[i];
    return NULL;
}

/* Do [s1, e1) and [s2, e2) share a byte? Half-open: [0, 5) and [5, 9)
   do not. LOCK_TO_EOF is just a very big end. */
static int overlap(uint64_t s1, uint64_t e1, uint64_t s2, uint64_t e2)
{
    return s1 < e2 && s2 < e1;
}

static int same_file(const struct lock *l, uint64_t pid, uint64_t volume, uint64_t inode)
{
    return l->used && l->pid == pid && l->volume == volume && l->inode == inode;
}

/*
 * The conflict test: the first lock in the way of `pid` locking [start,
 * end) of the file with `type`, or NULL. In the way: on the same file,
 * another process's (our own never are: setting over them replaces
 * them), overlapping, and one of the two a write lock (read locks share).
 */
static struct lock *find_conflict(uint64_t pid, uint64_t volume, uint64_t inode,
                                  uint32_t type, uint64_t start, uint64_t end)
{
    for (int i = 0; i < MAX_LOCKS; i++) {
        struct lock *l = &locks[i];
        if (l->used && l->volume == volume && l->inode == inode && l->pid != pid &&
            overlap(l->start, l->end, start, end) &&
            (l->type == LOCK_WRITE || type == LOCK_WRITE))
            return l;
    }
    return NULL;
}

/*
 * Set (or, with LOCK_UNLOCK, clear) [start, end) among pid's locks on the
 * file; nobody else's is in the way (the caller checked). 0, or -1 with
 * nothing changed when the table has no room.
 *
 * First the range comes out of pid's locks: one inside it goes, one that
 * sticks out on one side is cut back, one it lies in the middle of becomes
 * two. Then the new lock goes in, and pid's locks of the same kind that
 * touch it are folded into it (none overlaps it any more). At most two
 * new entries: one for a split, one for the lock itself.
 */
static int set_range(uint64_t pid, uint64_t volume, uint64_t inode, uint32_t type,
                     uint64_t start, uint64_t end)
{
    int need = type == LOCK_UNLOCK ? 0 : 1;
    for (int i = 0; i < MAX_LOCKS; i++)
        if (same_file(&locks[i], pid, volume, inode) && locks[i].start < start &&
            end < locks[i].end)
            need++;                     /* a split (only one lock can hold the range) */
    int free_entries = 0;
    for (int i = 0; i < MAX_LOCKS && free_entries < need; i++)
        free_entries += !locks[i].used;
    if (free_entries < need)
        return -1;

    for (int i = 0; i < MAX_LOCKS; i++) {
        struct lock *l = &locks[i];
        if (!same_file(l, pid, volume, inode) || !overlap(l->start, l->end, start, end))
            continue;
        if (start <= l->start && l->end <= end) {
            l->used = 0;                /* all of it inside */
        } else if (l->start < start && end < l->end) {
            struct lock *after = new_lock();    /* the range in its middle */
            *after = *l;
            after->start = end;
            l->end = start;
        } else if (l->start < start) {
            l->end = start;             /* sticks out before */
        } else {
            l->start = end;             /* sticks out after */
        }
    }
    if (type == LOCK_UNLOCK)
        return 0;

    struct lock *n = new_lock();
    *n = (struct lock){ .used = 1, .pid = pid, .volume = volume, .inode = inode,
                        .type = type, .start = start, .end = end };
    for (int i = 0; i < MAX_LOCKS; i++) {
        struct lock *l = &locks[i];
        if (l == n || !same_file(l, pid, volume, inode) || l->type != type)
            continue;
        if (l->end == n->start) {       /* touches it before */
            n->start = l->start;
            l->used = 0;
        } else if (l->start == n->end) {    /* touches it after */
            n->end = l->end;
            l->used = 0;
        }
    }
    return 0;
}

/* ---- Answering ---------------------------------------------------------- */

static void reply(uint64_t tid, int64_t status)
{
    struct lock_reply rp = { .status = status };
    sys_reply(RAT_REPLY_TO_THREAD | tid, &rp, sizeof(rp));
}

/* We hear when a client ends: its locks must go with it. */
static void watch(uint64_t pid)
{
    int free_slot = -1;
    for (int i = 0; i < MAX_WATCHED; i++) {
        if (watched[i] == pid)
            return;
        if (!watched[i] && free_slot < 0)
            free_slot = i;
    }
    if (free_slot >= 0 && sys_watch(pid) == 0)
        watched[free_slot] = pid;
}

static struct waiter *waiting_of(uint64_t pid)
{
    for (int i = 0; i < MAX_WAITERS; i++)
        if (waiters[i].used && waiters[i].pid == pid)
            return &waiters[i];
    return NULL;
}

/*
 * Would `pid` waiting for `blocker` wait forever? Follow who waits for
 * whom: blocker's own waiting request is in the way of some lock, whose
 * owner may wait in turn... Back at pid: a cycle. The chain is at most as
 * long as there are waiters, so this ends.
 */
static int deadlock(uint64_t pid, uint64_t blocker)
{
    for (int steps = 0; steps <= MAX_WAITERS; steps++) {
        if (blocker == pid)
            return 1;
        struct waiter *w = waiting_of(blocker);
        if (!w)
            return 0;                   /* it runs: it will unlock some day */
        struct lock *in_way = find_conflict(w->pid, w->rq.volume, w->rq.inode, w->rq.type,
                                            w->rq.start, w->rq.end);
        if (!in_way)
            return 0;                   /* about to be served */
        blocker = in_way->pid;
    }
    return 1;
}

/* Something was unlocked: serve the waiters that can be served now, the
   oldest first. Serving one may block another (a write lock), so each is
   tested against the table as it is by then. */
static void serve_waiters(void)
{
    for (;;) {
        struct waiter *best = NULL;
        for (int i = 0; i < MAX_WAITERS; i++) {
            struct waiter *w = &waiters[i];
            if (w->used && (!best || w->seq < best->seq) &&
                !find_conflict(w->pid, w->rq.volume, w->rq.inode, w->rq.type, w->rq.start,
                               w->rq.end))
                best = w;
        }
        if (!best)
            return;
        best->used = 0;
        int r = set_range(best->pid, best->rq.volume, best->rq.inode, best->rq.type,
                          best->rq.start, best->rq.end);
        reply(best->tid, r < 0 ? RAT_ENOSPC : 0);
    }
}

static void handle(uint64_t pid, uint64_t tid, const struct lock_request *rq, uint64_t len)
{
    if (len < sizeof(*rq) || rq->start >= rq->end ||
        (rq->op != LOCK_RELEASE && rq->type > LOCK_WRITE)) {
        reply(tid, RAT_EINVAL);
        return;
    }
    watch(pid);

    if (rq->op == LOCK_GET) {
        struct lock_reply rp = { .status = 0, .type = LOCK_UNLOCK };
        struct lock *c = rq->type == LOCK_UNLOCK ? NULL
                       : find_conflict(pid, rq->volume, rq->inode, rq->type, rq->start, rq->end);
        if (c) {
            rp.type = c->type;
            rp.pid = c->pid;
            rp.start = c->start;
            rp.end = c->end;
        }
        sys_reply(RAT_REPLY_TO_THREAD | tid, &rp, sizeof(rp));
        return;
    }

    if (rq->op == LOCK_RELEASE || (rq->op != LOCK_GET && rq->type == LOCK_UNLOCK)) {
        uint64_t start = rq->op == LOCK_RELEASE ? 0 : rq->start;
        uint64_t end = rq->op == LOCK_RELEASE ? LOCK_TO_EOF : rq->end;
        int r = set_range(pid, rq->volume, rq->inode, LOCK_UNLOCK, start, end);
        reply(tid, r < 0 ? RAT_ENOSPC : 0);     /* (a split needs room too) */
        serve_waiters();
        return;
    }

    if (rq->op != LOCK_SET && rq->op != LOCK_SET_WAIT) {
        reply(tid, RAT_EINVAL);
        return;
    }
    struct lock *c = find_conflict(pid, rq->volume, rq->inode, rq->type, rq->start, rq->end);
    if (!c) {
        int r = set_range(pid, rq->volume, rq->inode, rq->type, rq->start, rq->end);
        reply(tid, r < 0 ? RAT_ENOSPC : 0);
        serve_waiters();                /* a write lock made a read lock: room */
        return;
    }
    if (rq->op == LOCK_SET) {
        reply(tid, RAT_EAGAIN);
        return;
    }
    if (deadlock(pid, c->pid)) {
        reply(tid, RAT_EDEADLK);
        return;
    }
    for (int i = 0; i < MAX_WAITERS; i++) {
        if (!waiters[i].used) {
            waiters[i] = (struct waiter){ .used = 1, .seq = next_seq++, .pid = pid, .tid = tid,
                                          .rq = *rq };
            return;                     /* answered later */
        }
    }
    reply(tid, RAT_ENOSPC);
}

/* The kernel: a signal came for thread tid of pid, whose call waits here. */
static void cancel(uint64_t tid, uint64_t pid)
{
    for (int i = 0; i < MAX_WAITERS; i++)
        if (waiters[i].used && waiters[i].pid == pid && waiters[i].tid == tid) {
            waiters[i].used = 0;
            reply(tid, RAT_EINTR);
        }
}

/* A process ended: its locks and its waiting call go (nobody to answer). */
static void ended(uint64_t pid)
{
    for (int i = 0; i < MAX_LOCKS; i++)
        if (locks[i].used && locks[i].pid == pid)
            locks[i].used = 0;
    for (int i = 0; i < MAX_WAITERS; i++)
        if (waiters[i].used && waiters[i].pid == pid)
            waiters[i].used = 0;
    for (int i = 0; i < MAX_WATCHED; i++)
        if (watched[i] == pid)
            watched[i] = 0;
    serve_waiters();
}

int main(void)
{
    if (sys_register(LOCK_SERVICE) < 0) {
        print("lockd: cannot register as '" LOCK_SERVICE "'\n");
        return 1;
    }
    print("record lock service ready\n");
    for (;;) {
        struct lock_request rq;
        uint64_t len, tid;
        int64_t client = sys_accept_tid(&rq, sizeof(rq), &len, &tid);
        if (client == RAT_EMSG) {
            struct rat_message msg;
            if (sys_receive(&msg) >= 0 && msg.sender == RAT_KERNEL_PID) {
                uint64_t d[2];
                memcpy(d, msg.data, sizeof(d));
                if (msg.type == RAT_MSG_EXITED)
                    ended(d[0]);
                else if (msg.type == RAT_MSG_CANCEL)
                    cancel(d[0], d[1]);
            }
            continue;
        }
        if (client >= 0)
            handle((uint64_t)client, tid, &rq, len);
    }
}
