/*
 * ptyd - the pseudo-terminal service (protocol: rat/pty.h).
 *
 * Each pseudo-terminal has two buffers and a line discipline:
 *
 *   in   keys from the master, after the line discipline, for the slave
 *   out  what the slave printed (and the echo), for the master
 *
 * In canonical mode (ICANON) keys are collected in `line` until Enter (or
 * Ctrl-D); then the line moves to `in` and its length is noted in a
 * "record", so a read returns one line at a time and Ctrl-D on an empty
 * line can be a record of length 0: end of file.
 *
 * Slave calls that cannot be answered yet (a read with nothing to read, a
 * write into a full buffer) are not answered: the caller stays blocked in
 * its call while we note it as a "waiter" and go on serving others. Every
 * change to a pseudo-terminal then retries its waiters. This is how a
 * server makes a client wait without itself waiting.
 *
 * A pipe (PTY_PIPE) is the same object with `pipe` set and no line
 * discipline: its bytes go through `in`, the "master" handles are its
 * write ends and the "slave" handles its read ends.
 *
 * Job control (rat/pty.h): a terminal may have a session and a foreground
 * process group. We ask the kernel for a caller's group and session
 * (SYS_PROCCTL) and signal groups as root (SYS_SIGSEND with -pgid).
 */

#include "rat.h"
#include <rat/pty.h>

#define MAX_PTYS            64      /* terminals and pipes */
#define MAX_HANDLES         512
#define HANDLES_PER_PROCESS 32
#define MAX_WAITERS         64
#define RING                4096
#define LINE_MAX            256
#define RECORDS             64

struct ring {
    uint8_t data[RING];
    uint32_t head, count;
};

struct pty {
    int used;
    int pipe;                       /* a pipe, not a terminal */
    struct pty_attr attr;
    struct ring in, out;
    uint8_t line[LINE_MAX];         /* the line being typed (canonical mode) */
    uint32_t line_len;
    uint32_t record[RECORDS];       /* lengths of the finished lines in `in` */
    uint32_t rec_head, rec_count;
    uint32_t recorded;              /* bytes of `in` that records cover */
    int masters, slaves;            /* open handles to each end */
    int notified;                   /* PTY_MSG_OUTPUT sent, not read yet */
    uint32_t winch;                 /* rows/cols changes so far (pty_reply.winch) */
    uint64_t sid;                   /* its session (0: none) */
    uint64_t fg;                    /* the session's foreground group */
};

struct handle {
    int used;
    uint64_t pid;
    uint32_t number;
    int pty;
    int master;
    int notify;                     /* wants PTY_MSG_OUTPUT */
};

/*
 * A waiter is answered later, while we serve another call (the write that
 * brings the bytes): a reply to the pid would answer that process's call
 * accepted last -- the write itself, or another thread's -- so a waiter is
 * answered by its own thread (RAT_REPLY_TO_THREAD | caller). Replies sent
 * at once go to the pid: that is the call accepted last.
 */
static uint64_t current_caller;     /* the thread of the call being served */

struct waiter {
    int used;
    uint64_t client;                /* its process (process_ended) */
    uint64_t caller;                /* its thread: the call to answer */
    int pty;
    int write;
    uint32_t length;                /* read: room; write: data */
    uint8_t data[PTY_DATA_MAX];
};

static struct pty ptys[MAX_PTYS];
static struct handle handles[MAX_HANDLES];
static struct waiter waiters[MAX_WAITERS];

/*
 * Named pipes (FIFOs, PTY_FIFO). The file only names one (volume and
 * inode); its bytes go through one of our pipes, made at its first open
 * and gone with its last close. An open waits for the other side: a
 * reader until a writer has opened, a writer until a reader has. It holds
 * its end meanwhile, so the other side sees it and need not wait.
 */
#define MAX_FIFOS 32

struct fifo {
    int used;
    uint64_t volume, inode;
    int pty;                        /* its pipe */
};

struct fifo_open {                  /* an open waiting for the other side */
    int used;
    uint64_t client, caller;        /* the call to answer */
    int pty;
    int write;
    uint32_t number;                /* the end it holds meanwhile */
};

static struct fifo fifos[MAX_FIFOS];
static struct fifo_open fifo_opens[MAX_WAITERS];

/* A pipe is gone: so is the FIFO that used it. */
static void fifo_forget(int index)
{
    for (int i = 0; i < MAX_FIFOS; i++)
        if (fifos[i].used && fifos[i].pty == index)
            fifos[i].used = 0;
}

static uint8_t reply_buf[sizeof(struct pty_reply) + PTY_DATA_MAX];

/* ------------------------------------------------------------------------ */
/* Ring buffers                                                             */
/* ------------------------------------------------------------------------ */

static uint32_t ring_room(const struct ring *r)
{
    return RING - r->count;
}

static void ring_put(struct ring *r, uint8_t c)
{
    r->data[(r->head + r->count) % RING] = c;
    r->count++;
}

static void ring_get(struct ring *r, uint8_t *out, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) {
        out[i] = r->data[r->head];
        r->head = (r->head + 1) % RING;
    }
    r->count -= n;
}

/* ------------------------------------------------------------------------ */
/* Output: slave -> master                                                  */
/* ------------------------------------------------------------------------ */

static void notify_masters(int index)
{
    for (int i = 0; i < MAX_HANDLES; i++) {
        struct handle *h = &handles[i];
        if (h->used && h->pty == index && h->master && h->notify) {
            struct rat_message msg = { .type = PTY_MSG_OUTPUT };
            memcpy(msg.data, &h->number, sizeof(h->number));
            sys_send(h->pid, &msg);     /* a full mailbox: it reads anyway */
        }
    }
    ptys[index].notified = 1;
}

/* One byte of output, with OPOST/ONLCR; 0 if there is no room. */
static int out_byte(struct pty *p, uint8_t c)
{
    int crlf = c == '\n' && (p->attr.oflag & PTY_OPOST) && (p->attr.oflag & PTY_ONLCR);
    if (ring_room(&p->out) < (crlf ? 2u : 1u))
        return 0;
    if (crlf)
        ring_put(&p->out, '\r');
    ring_put(&p->out, c);
    return 1;
}

/* Echo of typed characters; control characters show as ^X. Dropped when
   the output buffer is full (as on real terminals). */
static void echo(struct pty *p, uint8_t c)
{
    if (c < 32 && c != '\n' && c != '\t' && c != '\b') {
        out_byte(p, '^');
        out_byte(p, (uint8_t)(c + '@'));
    } else {
        out_byte(p, c);
    }
}

static void echo_text(struct pty *p, const char *s)
{
    for (; *s; s++)
        out_byte(p, (uint8_t)*s);
}

/* ------------------------------------------------------------------------ */
/* Job control                                                              */
/* ------------------------------------------------------------------------ */

static void signal_group(uint64_t pgid, int sig)
{
    if (pgid)
        sys_sigsend((uint64_t)-(int64_t)pgid, (uint64_t)sig);
}

/* A process of the terminal's session outside its foreground group. */
static int background(const struct pty *p, uint64_t client)
{
    if (!p->sid || p->pipe)
        return 0;
    int64_t sid = sys_procctl(RAT_PROC_GETSID, client, 0);
    int64_t pgid = sys_procctl(RAT_PROC_GETPGID, client, 0);
    return sid == (int64_t)p->sid && pgid >= 0 && (uint64_t)pgid != p->fg;
}

static void forget_session(struct pty *p)
{
    p->sid = p->fg = 0;
}

/* ------------------------------------------------------------------------ */
/* Input: master -> line discipline -> slave                                */
/* ------------------------------------------------------------------------ */

static void add_record(struct pty *p, uint32_t length)
{
    if (p->rec_count == RECORDS)
        return;
    p->record[(p->rec_head + p->rec_count) % RECORDS] = length;
    p->rec_count++;
    p->recorded += length;
}

/* The typed line is finished: into `in`, with a record. An empty line
   ended by Ctrl-D becomes a record of length 0: end of file. */
static void finish_line(struct pty *p)
{
    if (p->rec_count == RECORDS) {
        p->line_len = 0;                /* too many lines waiting: dropped */
        return;
    }
    uint32_t n = p->line_len < ring_room(&p->in) ? p->line_len : ring_room(&p->in);
    for (uint32_t i = 0; i < n; i++)
        ring_put(&p->in, p->line[i]);
    if (n > 0 || p->line_len == 0)
        add_record(p, n);
    p->line_len = 0;
}

/* Ctrl-C, Ctrl-\ or Ctrl-Z with ISIG: the foreground group's signal,
   and what was typed and not read is thrown away (unless NOFLSH). With
   no session (nobody to signal) Ctrl-C still forgets the line. */
static int isig_key(struct pty *p, uint8_t c)
{
    const struct pty_attr *a = &p->attr;
    if (!(a->lflag & PTY_ISIG) || !c)
        return 0;
    int sig = c == a->cc[PTY_VINTR] ? RAT_SIGINT : c == a->cc[PTY_VQUIT] ? RAT_SIGQUIT
            : c == a->cc[PTY_VSUSP] ? RAT_SIGTSTP : 0;
    if (!sig)
        return 0;
    if (!(a->lflag & PTY_NOFLSH)) {
        p->line_len = 0;
        p->in.head = p->in.count = 0;
        p->rec_head = p->rec_count = p->recorded = 0;
    }
    if (a->lflag & PTY_ECHO) {
        echo(p, c);
        out_byte(p, '\n');
    }
    signal_group(p->fg, sig);
    return 1;
}

static void input_byte(struct pty *p, uint8_t c)
{
    const struct pty_attr *a = &p->attr;
    int echoing = (a->lflag & PTY_ECHO) != 0;
    if ((a->iflag & PTY_ICRNL) && c == '\r')
        c = '\n';

    if (isig_key(p, c))
        return;

    if (!(a->lflag & PTY_ICANON)) {     /* raw: straight through */
        if (ring_room(&p->in))
            ring_put(&p->in, c);
        if (echoing)
            echo(p, c);
        return;
    }

    if (c == a->cc[PTY_VERASE] || c == '\b') {
        if (p->line_len > 0) {
            do                          /* a whole UTF-8 character: its tail too */
                p->line_len--;
            while (p->line_len > 0 && (p->line[p->line_len] & 0xC0) == 0x80);
            if (echoing && (a->lflag & PTY_ECHOE))
                echo_text(p, "\b \b");  /* back, blank it out, back again */
            else if (echoing)
                echo(p, c);
        }
        return;
    }
    if (c == a->cc[PTY_VEOF]) {
        finish_line(p);                 /* Ctrl-D: no newline added */
        return;
    }
    if (c == '\n') {
        p->line[p->line_len++] = '\n';  /* there is always room for it */
        finish_line(p);
        if (echoing || (a->lflag & PTY_ECHONL))
            out_byte(p, '\n');
        return;
    }
    if (p->line_len < LINE_MAX - 1) {
        p->line[p->line_len++] = c;
        if (echoing)
            echo(p, c);
    }
}

/* ------------------------------------------------------------------------ */
/* The slave's reads and writes; -1 means "must wait"                       */
/* ------------------------------------------------------------------------ */

#define WAIT (-1)

/* Take n bytes from `in`, keeping the records in step. */
static void take_input(struct pty *p, uint8_t *out, uint32_t n)
{
    ring_get(&p->in, out, n);
    uint32_t left = n;
    while (p->rec_count && left) {
        uint32_t *r = &p->record[p->rec_head];
        uint32_t k = *r < left ? *r : left;
        *r -= k;
        p->recorded -= k;
        left -= k;
        if (*r == 0) {
            p->rec_head = (p->rec_head + 1) % RECORDS;
            p->rec_count--;
        }
    }
}

static int64_t slave_read(struct pty *p, uint8_t *out, uint32_t room)
{
    if (p->attr.lflag & PTY_ICANON) {
        if (p->rec_count) {
            uint32_t length = p->record[p->rec_head];
            if (length == 0) {                  /* Ctrl-D on an empty line */
                p->rec_head = (p->rec_head + 1) % RECORDS;
                p->rec_count--;
                return 0;
            }
            uint32_t n = length < room ? length : room;
            take_input(p, out, n);
            return n;
        }
    } else {
        while (p->rec_count && p->record[p->rec_head] == 0) {
            p->rec_head = (p->rec_head + 1) % RECORDS;     /* EOFs mean nothing raw */
            p->rec_count--;
        }
        if (p->in.count) {
            uint32_t n = p->in.count < room ? p->in.count : room;
            take_input(p, out, n);
            return n;
        }
        if (p->attr.cc[PTY_VMIN] == 0)
            return 0;
    }
    return p->masters ? WAIT : 0;               /* nobody to type: end of file */
}

/* A pipe's read and write ends ("slave" and "master" handles). */
static int64_t pipe_read(struct pty *p, uint8_t *out, uint32_t room)
{
    if (p->in.count) {
        uint32_t n = p->in.count < room ? p->in.count : room;
        ring_get(&p->in, out, n);
        return n;
    }
    return p->masters ? WAIT : 0;               /* no writer left: end of file */
}

static int64_t pipe_write(struct pty *p, const uint8_t *data, uint32_t length)
{
    if (!p->slaves)
        return RAT_EPIPE;                       /* nobody will ever read it */
    uint32_t room = ring_room(&p->in);
    if (length <= PTY_PIPE_ATOMIC && room < length)
        return length ? WAIT : 0;               /* small writes go in whole */
    uint32_t n = length < room ? length : room;
    for (uint32_t i = 0; i < n; i++)
        ring_put(&p->in, data[i]);
    return n || !length ? (int64_t)n : WAIT;
}

static int64_t slave_write(struct pty *p, const uint8_t *data, uint32_t length)
{
    if (!p->masters)
        return RAT_EIO;                         /* nobody to show it */
    uint32_t n = 0;
    while (n < length && out_byte(p, data[n]))
        n++;
    return n || !length ? (int64_t)n : WAIT;
}

/* ------------------------------------------------------------------------ */
/* Waiters                                                                  */
/* ------------------------------------------------------------------------ */

static void reply_status(uint64_t client, int64_t status)
{
    struct pty_reply rp = { .status = status };
    sys_reply(client, &rp, sizeof(rp));
}

static void reply_read(uint64_t client, struct pty *p, uint32_t room, int64_t *result)
{
    struct pty_reply *rp = (struct pty_reply *)reply_buf;
    memset(rp, 0, sizeof(*rp));
    int64_t n = p->pipe ? pipe_read(p, reply_buf + sizeof(*rp), room)
                        : slave_read(p, reply_buf + sizeof(*rp), room);
    *result = n;
    if (n == WAIT)
        return;
    rp->status = n;
    rp->winch = p->winch;
    sys_reply(client, reply_buf, sizeof(*rp) + (n > 0 ? (uint64_t)n : 0));
}

/* Something changed on pseudo-terminal `index`: answer whoever can be. */
static void serve_waiters(int index)
{
    struct pty *p = &ptys[index];
    int output_before = p->out.count > 0;
    int progress;
    do {                                /* a pipe: a writer served may feed a reader passed */
        progress = 0;
        for (int i = 0; i < MAX_WAITERS; i++) {
            struct waiter *w = &waiters[i];
            if (!w->used || w->pty != index)
                continue;
            int64_t r;
            if (w->write) {
                r = p->pipe ? pipe_write(p, w->data, w->length) : slave_write(p, w->data, w->length);
                if (r != WAIT)
                    reply_status(RAT_REPLY_TO_THREAD | w->caller, r);
            } else if (background(p, w->client)) {
                r = RAT_EBACKGROUND;    /* its job went to the background */
                reply_status(RAT_REPLY_TO_THREAD | w->caller, r);
            } else {
                reply_read(RAT_REPLY_TO_THREAD | w->caller, p, w->length, &r);
            }
            if (r != WAIT) {
                w->used = 0;
                progress = 1;
            }
        }
    } while (p->pipe && progress);
    if (!p->pipe && !output_before && p->out.count > 0 && !p->notified)
        notify_masters(index);
}

static int add_waiter(uint64_t client, int index, int write, const void *data, uint32_t length)
{
    for (int i = 0; i < MAX_WAITERS; i++)
        if (!waiters[i].used) {
            waiters[i] = (struct waiter){ .used = 1, .client = client, .caller = current_caller,
                                          .pty = index, .write = write, .length = length };
            if (write)
                memcpy(waiters[i].data, data, length);
            return 1;
        }
    return 0;
}

/* ------------------------------------------------------------------------ */
/* Handles                                                                  */
/* ------------------------------------------------------------------------ */

static struct handle *find(uint64_t pid, uint32_t number)
{
    for (int i = 0; i < MAX_HANDLES; i++)
        if (handles[i].used && handles[i].pid == pid && handles[i].number == number)
            return &handles[i];
    return NULL;
}

static int count_of(uint64_t pid)
{
    int n = 0;
    for (int i = 0; i < MAX_HANDLES; i++)
        n += handles[i].used && handles[i].pid == pid;
    return n;
}

/* A new handle; number 0 means "the lowest free one". */
static struct handle *new_handle(uint64_t pid, uint32_t number, int index, int master)
{
    int count = count_of(pid);
    if (count >= HANDLES_PER_PROCESS)
        return NULL;
    if (number == 0)
        for (number = 1; find(pid, number); number++)
            ;
    else if (find(pid, number))
        return NULL;
    for (int i = 0; i < MAX_HANDLES; i++)
        if (!handles[i].used) {
            if (count == 0)
                sys_watch(pid);         /* to drop its handles when it ends */
            handles[i] = (struct handle){ .used = 1, .pid = pid, .number = number,
                                          .pty = index, .master = master };
            if (master)
                ptys[index].masters++;
            else
                ptys[index].slaves++;
            return &handles[i];
        }
    return NULL;
}

/* Process `pid` has closed an end of `index`: calls of its other threads that
   wait on that end get RAT_EBADF, unless it holds the end under another
   number too. Left waiting, they would be served by whoever gets this pty
   next. */
static void drop_waiters(uint64_t pid, int index, int master)
{
    for (int i = 0; i < MAX_HANDLES; i++)
        if (handles[i].used && handles[i].pid == pid && handles[i].pty == index &&
            handles[i].master == master)
            return;
    for (int i = 0; i < MAX_WAITERS; i++) {
        struct waiter *w = &waiters[i];
        if (w->used && w->client == pid && w->pty == index &&
            (ptys[index].pipe ? w->write : 0) == master) {
            w->used = 0;
            reply_status(RAT_REPLY_TO_THREAD | w->caller, RAT_EBADF);
        }
        struct fifo_open *o = &fifo_opens[i];
        if (o->used && o->client == pid && o->pty == index && o->write == master) {
            o->used = 0;
            reply_status(RAT_REPLY_TO_THREAD | o->caller, RAT_EBADF);
        }
    }
}

static void close_handle(struct handle *h)
{
    int index = h->pty;
    struct pty *p = &ptys[index];
    h->used = 0;
    drop_waiters(h->pid, index, h->master);
    if (h->master)
        p->masters--;
    else
        p->slaves--;
    if (!p->masters && !p->slaves) {
        p->used = 0;                    /* nobody left: forget it */
        fifo_forget(index);
        return;
    }
    if (p->pipe) {
        serve_waiters(index);           /* readers see the end, writers EPIPE */
        return;
    }
    if (h->master && !p->masters) {
        if (p->sid) {                   /* the window is gone: hang up */
            signal_group(p->fg, RAT_SIGHUP);
            signal_group(p->fg, RAT_SIGCONT);
            if (p->sid != p->fg)
                sys_sigsend(p->sid, RAT_SIGHUP);
            forget_session(p);
        }
        serve_waiters(index);           /* reads end, writes fail */
    }
    if (!h->master && !p->slaves) {
        forget_session(p);              /* nobody of the session is left on it */
        notify_masters(index);          /* the master reads the end of file */
    }
}

/* The kernel: thread `tid` of `pid` must run a signal handler. Its read
   or write that waits here is answered RAT_EINTR, and so is an open of a
   FIFO (the end it held goes). */
static void cancel_call(uint64_t tid, uint64_t pid)
{
    for (int i = 0; i < MAX_WAITERS; i++) {
        struct fifo_open *w = &fifo_opens[i];
        if (w->used && w->client == pid && w->caller == tid) {
            w->used = 0;
            struct handle *h = find(pid, w->number);
            if (h)
                close_handle(h);
            reply_status(RAT_REPLY_TO_THREAD | tid, RAT_EINTR);
        }
    }
    for (int i = 0; i < MAX_WAITERS; i++)
        if (waiters[i].used && waiters[i].client == pid && waiters[i].caller == tid) {
            waiters[i].used = 0;
            reply_status(RAT_REPLY_TO_THREAD | tid, RAT_EINTR);
        }
}

static void process_ended(uint64_t pid)
{
    for (int i = 0; i < MAX_WAITERS; i++) {
        if (waiters[i].used && waiters[i].client == pid)
            waiters[i].used = 0;
        if (fifo_opens[i].used && fifo_opens[i].client == pid)
            fifo_opens[i].used = 0;     /* its end goes with its handles */
    }
    for (int i = 0; i < MAX_HANDLES; i++)
        if (handles[i].used && handles[i].pid == pid)
            close_handle(&handles[i]);
}

/* ------------------------------------------------------------------------ */
/* Requests                                                                 */
/* ------------------------------------------------------------------------ */

static const struct pty_attr default_attr = {
    .iflag = PTY_ICRNL,
    .oflag = PTY_OPOST | PTY_ONLCR,
    .cflag = PTY_B38400 | PTY_CS8 | PTY_CREAD,
    .lflag = PTY_ISIG | PTY_ICANON | PTY_ECHO | PTY_ECHOE,
    .cc = { [PTY_VINTR] = 3, [PTY_VQUIT] = 0x1C, [PTY_VERASE] = 0x7F, [PTY_VEOF] = 4,
            [PTY_VMIN] = 1, [PTY_VSUSP] = 0x1A },
    .rows = 25,
    .cols = 80,
};

/* PTY_CREATE (pipe 0) or PTY_PIPE (pipe 1): the two ends, for the caller.
   A terminal answers master, slave; a pipe its read end, write end. */
static void create(uint64_t client, int pipe)
{
    struct pty_reply rp = { .status = RAT_ENOSPC };
    int index = -1;
    for (int i = 0; i < MAX_PTYS && index < 0; i++)
        if (!ptys[i].used)
            index = i;
    if (index >= 0 && count_of(client) + 2 <= HANDLES_PER_PROCESS) {
        struct pty *p = &ptys[index];
        memset(p, 0, sizeof(*p));
        p->used = 1;
        p->pipe = pipe;
        p->attr = default_attr;
        struct handle *m = new_handle(client, 0, index, 1);
        struct handle *s = m ? new_handle(client, 0, index, 0) : NULL;
        if (s) {
            rp.status = 0;
            rp.handle = pipe ? s->number : m->number;
            rp.handle2 = pipe ? m->number : s->number;
        } else {
            if (m)
                close_handle(m);
            p->used = 0;
        }
    }
    sys_reply(client, &rp, sizeof(rp));
}

/* The other side of FIFO pipe `index` has opened: the opens of this side
   that wait (write: the writers) get their ends. */
static void fifo_wake(int index, int write)
{
    for (int i = 0; i < MAX_WAITERS; i++) {
        struct fifo_open *w = &fifo_opens[i];
        if (w->used && w->pty == index && w->write == write) {
            w->used = 0;
            struct pty_reply rp = { .status = 0, .handle = w->number };
            sys_reply(RAT_REPLY_TO_THREAD | w->caller, &rp, sizeof(rp));
        }
    }
}

/* PTY_FIFO: an end of named pipe (volume, inode), for client. */
static void fifo_open(uint64_t client, const struct pty_request *rq)
{
    int write = (rq->flags & PTY_FIFO_WRITE) != 0;
    struct fifo *f = NULL;
    for (int i = 0; i < MAX_FIFOS && !f; i++)
        if (fifos[i].used && fifos[i].volume == rq->volume && fifos[i].inode == rq->inode)
            f = &fifos[i];
    if (!f) {                           /* its first open: a pipe for it */
        int index = -1, slot = -1;
        for (int i = 0; i < MAX_PTYS && index < 0; i++)
            if (!ptys[i].used)
                index = i;
        for (int i = 0; i < MAX_FIFOS && slot < 0; i++)
            if (!fifos[i].used)
                slot = i;
        if (index < 0 || slot < 0) {
            reply_status(client, RAT_ENOSPC);
            return;
        }
        struct pty *p = &ptys[index];
        memset(p, 0, sizeof(*p));
        p->used = 1;
        p->pipe = 1;
        p->attr = default_attr;
        f = &fifos[slot];
        *f = (struct fifo){ .used = 1, .volume = rq->volume, .inode = rq->inode, .pty = index };
    }
    struct pty *p = &ptys[f->pty];
    int other = write ? p->slaves : p->masters;     /* the other side's ends */
    if (write && !other && (rq->flags & PTY_NOWAIT)) {
        if (!p->masters && !p->slaves)
            p->used = 0, f->used = 0;   /* made for nothing */
        reply_status(client, RAT_ENXIO);
        return;
    }
    /* The pipe's write end is its "master", its read end the "slave". */
    struct handle *h = new_handle(client, 0, f->pty, write);
    if (!h) {
        if (!p->masters && !p->slaves)
            p->used = 0, f->used = 0;
        reply_status(client, RAT_ENOSPC);
        return;
    }
    fifo_wake(f->pty, !write);          /* the other side's waiting opens */
    if (other || (rq->flags & PTY_NOWAIT)) {
        struct pty_reply rp = { .status = 0, .handle = h->number };
        sys_reply(client, &rp, sizeof(rp));
        return;
    }
    for (int i = 0; i < MAX_WAITERS; i++) {
        if (!fifo_opens[i].used) {      /* answered when the other side opens */
            fifo_opens[i] = (struct fifo_open){ .used = 1, .client = client,
                                                .caller = current_caller, .pty = f->pty,
                                                .write = write, .number = h->number };
            return;
        }
    }
    close_handle(h);
    reply_status(client, RAT_ENOSPC);
}

/* A new mode: the line being typed, or the bytes typed raw, follow it. */
static void set_attr(struct pty *p, const struct pty_attr *a)
{
    int was_canonical = (p->attr.lflag & PTY_ICANON) != 0;
    int resized = a->rows != p->attr.rows || a->cols != p->attr.cols;
    if (resized)
        p->winch++;                 /* a resize: readers hear of it */
    p->attr = *a;
    if (resized)
        signal_group(p->fg, RAT_SIGWINCH);
    int canonical = (a->lflag & PTY_ICANON) != 0;
    if (was_canonical && !canonical) {
        for (uint32_t i = 0; i < p->line_len && ring_room(&p->in); i++)
            ring_put(&p->in, p->line[i]);
        p->line_len = 0;
    } else if (!was_canonical && canonical && p->in.count > p->recorded) {
        add_record(p, p->in.count - p->recorded);
    }
}

/* A request on a pipe's end. */
/* May client grant its handle to pid? To its own child; or to a program
   the sudo service started on client's terminal and holds suspended for
   client to resume (sudo: the program is the service's child). The kernel
   knows for whom; the service itself may be busy with a password prompt,
   and we must not wait for that. */
static int may_grant(uint64_t client, uint64_t pid)
{
    int64_t parent = sys_parent(pid);
    if (parent == (int64_t)client)
        return 1;
    int64_t sudo = sys_lookup("sudo");
    if (sudo < 0 || parent != sudo)
        return 0;
    return sys_procctl(RAT_PROC_JOINED, pid, 0) == (int64_t)client;
}

static void handle_pipe(uint64_t client, const struct pty_request *rq, struct handle *h, int index,
                        const uint8_t *data, uint32_t data_len)
{
    struct pty *p = &ptys[index];
    switch (rq->op) {
    case PTY_READ: {
        if (h->master) {
            reply_status(client, RAT_EBADF);    /* the write end */
            return;
        }
        uint32_t room = rq->length < PTY_DATA_MAX ? rq->length : PTY_DATA_MAX;
        int64_t r;
        reply_read(client, p, room, &r);
        if (r == WAIT && (rq->flags & PTY_NOWAIT))
            reply_status(client, RAT_EAGAIN);
        else if (r == WAIT && !add_waiter(client, index, 0, NULL, room))
            reply_status(client, RAT_EFULL);
        else if (r > 0)
            serve_waiters(index);               /* room for blocked writers */
        return;
    }
    case PTY_WRITE: {
        if (!h->master) {
            reply_status(client, RAT_EBADF);    /* the read end */
            return;
        }
        if (rq->length != data_len || data_len > PTY_DATA_MAX) {
            reply_status(client, RAT_EINVAL);
            return;
        }
        int64_t r = pipe_write(p, data, data_len);
        int nowait = (rq->flags & PTY_NOWAIT) != 0;
        if (nowait && !data_len && r == 0 && ring_room(&p->in) < PTY_PIPE_ATOMIC)
            r = WAIT;                           /* it only asks: full */
        if (r == WAIT && nowait) {
            reply_status(client, RAT_EAGAIN);
            return;
        }
        if (r == WAIT) {
            if (!add_waiter(client, index, 1, data, data_len))
                reply_status(client, RAT_EFULL);
            return;
        }
        reply_status(client, r);
        if (r > 0)
            serve_waiters(index);               /* data for blocked readers */
        return;
    }
    case PTY_GRANT:
        if (!may_grant(client, rq->pid)) {
            reply_status(client, RAT_EPERM);    /* only to the caller's own child */
            return;
        }
        reply_status(client, new_handle(rq->pid, h->number, index, h->master) ? 0 : RAT_EEXIST);
        return;
    case PTY_CLOSE:
        reply_status(client, 0);
        close_handle(h);
        return;
    default:
        reply_status(client, RAT_EINVAL);       /* not a terminal */
    }
}

static void handle_request(uint64_t client, const struct pty_request *rq, uint64_t len)
{
    if (len < sizeof(*rq)) {
        reply_status(client, RAT_EINVAL);
        return;
    }
    if (rq->op == PTY_CREATE || rq->op == PTY_PIPE) {
        create(client, rq->op == PTY_PIPE);
        return;
    }
    if (rq->op == PTY_FIFO) {
        fifo_open(client, rq);
        return;
    }
    struct handle *h = find(client, rq->handle);
    if (!h) {
        reply_status(client, RAT_EBADF);
        return;
    }
    int index = h->pty;
    struct pty *p = &ptys[index];
    const uint8_t *data = (const uint8_t *)(rq + 1);
    uint32_t data_len = (uint32_t)(len - sizeof(*rq));

    if (p->pipe) {
        handle_pipe(client, rq, h, index, data, data_len);
        return;
    }

    switch (rq->op) {
    case PTY_READ: {
        uint32_t room = rq->length < PTY_DATA_MAX ? rq->length : PTY_DATA_MAX;
        if (h->master) {
            struct pty_reply *rp = (struct pty_reply *)reply_buf;
            memset(rp, 0, sizeof(*rp));
            uint32_t n = p->out.count < room ? p->out.count : room;
            ring_get(&p->out, reply_buf + sizeof(*rp), n);
            rp->status = n ? (int64_t)n : p->slaves ? RAT_EAGAIN : 0;
            rp->winch = p->winch;
            if (p->out.count == 0)
                p->notified = 0;        /* the next output is news again */
            sys_reply(client, reply_buf, sizeof(*rp) + n);
            if (n)
                serve_waiters(index);   /* room for blocked writers */
            return;
        }
        if (background(p, client)) {
            reply_status(client, RAT_EBACKGROUND);
            return;
        }
        int64_t r = WAIT;
        int raw_empty = !(p->attr.lflag & PTY_ICANON) && !p->in.count && p->masters;
        if (!(raw_empty && (rq->flags & PTY_POLL)))
            reply_read(client, p, room, &r);
        if (r == WAIT && (rq->flags & PTY_NOWAIT)) {   /* asked not to wait */
            struct pty_reply rp = { .status = RAT_EAGAIN, .winch = p->winch };
            sys_reply(client, &rp, sizeof(rp));
        }
        else if (r == WAIT && !add_waiter(client, index, 0, NULL, room))
            reply_status(client, RAT_EFULL);
        return;
    }
    case PTY_WRITE: {
        if (rq->length != data_len || data_len > PTY_DATA_MAX) {
            reply_status(client, RAT_EINVAL);
            return;
        }
        int was_empty = p->out.count == 0;
        if (h->master) {
            for (uint32_t i = 0; i < data_len; i++)
                input_byte(p, data[i]);
            reply_status(client, p->slaves || !data_len ? (int64_t)data_len : RAT_EIO);
            serve_waiters(index);
            if (was_empty && p->out.count && !p->notified)
                notify_masters(index);      /* the echo */
            return;
        }
        if ((p->attr.lflag & PTY_TOSTOP) && !(rq->flags & PTY_FORCE) && background(p, client)) {
            reply_status(client, RAT_EBACKGROUND);
            return;
        }
        int64_t r = slave_write(p, data, data_len);
        int nowait = (rq->flags & PTY_NOWAIT) != 0;
        if (nowait && !data_len && r == 0 && ring_room(&p->out) < PTY_PIPE_ATOMIC)
            r = WAIT;                   /* it only asks: full */
        if (r == WAIT && nowait) {
            reply_status(client, RAT_EAGAIN);
            return;
        }
        if (r == WAIT) {
            if (!add_waiter(client, index, 1, data, data_len))
                reply_status(client, RAT_EFULL);
            return;
        }
        reply_status(client, r);
        if (was_empty && p->out.count && !p->notified)
            notify_masters(index);
        return;
    }
    case PTY_GETATTR: {
        struct pty_reply rp = { .status = 0, .attr = p->attr, .winch = p->winch };
        sys_reply(client, &rp, sizeof(rp));
        return;
    }
    case PTY_SETATTR:
        if (!h->master && !(rq->flags & PTY_FORCE) && background(p, client)) {
            reply_status(client, RAT_EBACKGROUND);
            return;
        }
        set_attr(p, &rq->attr);
        reply_status(client, 0);
        serve_waiters(index);
        return;
    case PTY_GRANT:
        if (!may_grant(client, rq->pid)) {
            reply_status(client, RAT_EPERM);    /* only to the caller's own child */
            return;
        }
        reply_status(client, new_handle(rq->pid, h->number, index, h->master) ? 0 : RAT_EEXIST);
        return;
    case PTY_CLOSE:
        reply_status(client, 0);
        close_handle(h);
        return;
    case PTY_SESSION: {             /* the window: its program's session */
        int64_t pgid = sys_procctl(RAT_PROC_GETPGID, rq->pid, 0);
        if (!h->master || sys_parent(rq->pid) != (int64_t)client ||
            sys_procctl(RAT_PROC_GETSID, rq->pid, 0) != (int64_t)rq->pid || pgid < 0) {
            reply_status(client, RAT_EPERM);    /* not its child, or no session leader */
            return;
        }
        p->sid = rq->pid;
        p->fg = (uint64_t)pgid;
        reply_status(client, 0);
        return;
    }
    case PTY_SETCTTY: {
        int64_t sid = sys_procctl(RAT_PROC_GETSID, client, 0);
        int64_t pgid = sys_procctl(RAT_PROC_GETPGID, client, 0);
        if (h->master || sid != (int64_t)client || pgid < 0 || (p->sid && p->sid != client)) {
            reply_status(client, RAT_EPERM);
            return;
        }
        p->sid = client;
        p->fg = (uint64_t)pgid;
        reply_status(client, 0);
        return;
    }
    case PTY_NOTTY:
        if (p->sid && sys_procctl(RAT_PROC_GETSID, client, 0) == (int64_t)p->sid) {
            if (p->sid == client) {     /* the leader: the session loses it */
                signal_group(p->fg, RAT_SIGHUP);
                signal_group(p->fg, RAT_SIGCONT);
                forget_session(p);
            }
            reply_status(client, 0);
        } else {
            reply_status(client, RAT_ENOENT);   /* not our terminal */
        }
        return;
    case PTY_SETPGRP: {
        if (!p->sid || sys_procctl(RAT_PROC_GETSID, client, 0) != (int64_t)p->sid) {
            reply_status(client, RAT_ENOENT);   /* not the caller's terminal */
            return;
        }
        if (!(rq->flags & PTY_FORCE) && background(p, client)) {
            reply_status(client, RAT_EBACKGROUND);
            return;
        }
        /* a group of the session: one of its processes is in it */
        if (!rq->pid || sys_procctl(RAT_PROC_INSESSION, rq->pid, p->sid) < 0) {
            reply_status(client, RAT_EPERM);
            return;
        }
        p->fg = rq->pid;
        reply_status(client, 0);
        serve_waiters(index);           /* readers now in front, or behind */
        return;
    }
    case PTY_GETPGRP:
    case PTY_GETSID:
        if (!p->sid)
            reply_status(client, RAT_ENOENT);
        else
            reply_status(client, (int64_t)(rq->op == PTY_GETPGRP ? p->fg : p->sid));
        return;
    case PTY_NOTIFY:
        if (!h->master) {
            reply_status(client, RAT_EINVAL);
            return;
        }
        h->notify = 1;
        reply_status(client, 0);
        if (p->out.count && !p->notified)
            notify_masters(index);
        return;
    default:
        reply_status(client, RAT_EINVAL);
    }
}

int main(void)
{
    if (sys_register("pty") < 0) {
        print("cannot register as 'pty'\n");
        return 1;
    }
    print("pseudo-terminal and pipe service ready\n");
    static uint8_t request[sizeof(struct pty_request) + PTY_DATA_MAX];
    for (;;) {
        uint64_t len;
        int64_t client = sys_accept_tid(request, sizeof(request), &len, &current_caller);
        if (client == RAT_EMSG) {
            struct rat_message msg;
            if (sys_receive(&msg) >= 0 && msg.sender == RAT_KERNEL_PID) {
                uint64_t d[2];
                memcpy(d, msg.data, sizeof(d));
                if (msg.type == RAT_MSG_EXITED)
                    process_ended(d[0]);
                else if (msg.type == RAT_MSG_CANCEL)
                    cancel_call(d[0], d[1]);
            }
            continue;
        }
        if (client >= 0)
            handle_request((uint64_t)client, (const struct pty_request *)request, len);
    }
}
