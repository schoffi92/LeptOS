/*
 * simkernel: the LeptOS simulator's kernel.
 *
 *   simkernel [-v] program [args...]
 *
 * Starts `program` (a host build of a LeptOS program) as pid 1, root, the
 * way the LeptOS kernel starts init, and then does for it and for every
 * program it starts what the kernel does: messages and mailboxes, calls
 * and replies, the name registry, spawn/wait/watch/kill/detach, users and
 * groups, shared memory, the process list, the kernel log. It ends when
 * pid 1 does, with its exit code, and ends whatever is left.
 *
 * The rules are the LeptOS kernel's (src/kernel/process: ipc.c,
 * process.c, shm.c): the same limits (16 messages from others in a mailbox,
 * 64 children one has not waited for, 24 watchers, 8 grants), the same
 * names a user may register and the same errors, so a program behaves here
 * as it will there. Each simulated thread talks to
 * simkernel over a connection of its own (simproto.h); simkernel is one
 * host thread with a poll loop, and a thread "blocked" in receive, accept,
 * call or wait is a request that has not been answered yet.
 *
 * Programs are host executables. spawn gets the program's bytes, as on
 * LeptOS, and runs them: on Linux from an in-memory file (memfd + fexecve),
 * on Windows from a file written for it. What differs between the hosts is
 * simhost.h's (simhost_posix.c, simhost_win32.c).
 */
#define _GNU_SOURCE
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "simhost.h"
#include "simproto.h"
#include <rat/signal.h>

#ifndef _WIN32
extern char **environ;
#endif

/* As the LeptOS kernel's (ipc.h, ipc.c, process.h, shm.c). */
#define MAILBOX_SIZE     32
#define MAILBOX_USER_MAX 16             /* of them, other processes' messages */
#define NOTICES_MAX      26             /* and the kernel's (the rest: interrupts) */
#define MAX_CHILDREN     64
#define MAX_WATCHERS     24
#define MAX_GRANTS       8
#define MAX_NAMES        320
#define NAMES_PER_PROCESS  8
#define NAMES_ROOT_RESERVE 16           /* free slots only root may take */
#define KILLED_CODE      137            /* 128 + SIGKILL, as LeptOS reports it */
#define KLOG_SIZE        65536
#define PAGE             4096

static int verbose;
static char sock_path[260];
static uint64_t boot_ns;
static uint64_t next_id = 1;            /* pids and thread ids */
static uint64_t accept_count;
static int quitting = -1;               /* >= 0: end the simulation with this */

static void say(const char *fmt, ...) __attribute__((format(gnu_printf, 1, 2)));
static void say(const char *fmt, ...)
{
    if (!verbose)
        return;
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "simkernel: ");
    vfprintf(stderr, fmt, ap);
    va_end(ap);
}

static uint64_t now_ns(void)
{
    return host_now_ns();
}

static uint64_t now_ms(void)
{
    return now_ns() / 1000000;
}

/* ---------------------------------------------------------------------- */
/* Processes, threads (connections), shared memory objects                */
/* ---------------------------------------------------------------------- */

enum { P_SUSPENDED, P_RUNNING, P_ZOMBIE };
enum { B_NONE, B_RECEIVE, B_ACCEPT, B_CALL, B_WAIT };
enum { CALL_NONE, CALL_QUEUED, CALL_ACCEPTED };

struct proc;

struct conn {                           /* one thread of a simulated process */
    host_sock fd;
    int dead;                           /* closed: freed at the end of the loop */
    struct proc *p;                     /* NULL until hello */
    uint64_t tid;
    uint8_t *in;                        /* the request being read */
    size_t in_len, in_cap;
    int blocked;                        /* B_*: a request not answered yet */
    uint64_t deadline;                  /* ms, 0 = none */
    uint64_t arg[3];                    /* the blocked request's numbers */
    /* As a client in a call. */
    int call_state;
    struct proc *server;
    uint64_t call_seq;
    uint8_t *request;
    size_t request_len;
    uint64_t reply_room;
    struct conn *next_in_queue;
    struct conn *next;
};

struct late_exit {                      /* an exit notice the mailbox had no room for */
    uint64_t pid;
    struct late_exit *next;
};

struct proc {
    uint64_t pid;
    struct proc *parent;
    uint32_t uid, gid;
    char name[16];
    uint64_t host;                      /* the host process's pid (0: not started) */
    int state;
    int live;                           /* findable: not torn down */
    int detached;
    int child_of_kernel;                /* host child of simkernel: reaped here */
    int exit_reported, reaped;
    int killed;                         /* by kill(): its POSIX status is a signal */
    uint64_t exit_code;
    struct rat_message mailbox[MAILBOX_SIZE];
    int mb_head, mb_count;
    struct late_exit *late, *late_last;
    uint64_t watchers[MAX_WATCHERS];
    struct proc *children[MAX_CHILDREN];
    struct conn *queue_head, *queue_tail;   /* calls waiting for us to accept */
    struct conn *conn;                  /* the process's first connection */
    uint64_t *maps;                     /* shm ids it has mapped (with repeats) */
    size_t nmaps, maps_cap;
    /* Spawned suspended: what starts it. */
    host_image image;
    char **argv, **envp;
    uint64_t cpu_ticks;
    struct proc *next;
};

struct shm {
    uint64_t id, size;
    uint64_t owner;
    int refs;
    char name[64];                      /* the host object */
    intptr_t keep;                      /* what holds it on the host */
    struct { uint64_t pid; int read_only; } grants[MAX_GRANTS];
    struct shm *next;
};

static struct conn *conns;
static struct proc *procs;
static struct shm *objects;
static struct { char name[RAT_NAME_MAX]; uint64_t pid; } names[MAX_NAMES];

static struct proc *find_proc(uint64_t pid)
{
    for (struct proc *p = procs; p; p = p->next)
        if (p->pid == pid && p->live)
            return p;
    return NULL;
}

static struct shm *find_shm(uint64_t id)
{
    for (struct shm *s = objects; s; s = s->next)
        if (s->id == id)
            return s;
    return NULL;
}

/* ---------------------------------------------------------------------- */
/* Answering                                                              */
/* ---------------------------------------------------------------------- */

static int write_all(host_sock fd, const void *buf, size_t len)
{
    const uint8_t *p = buf;
    while (len) {
        long n = host_send(fd, p, len);
        if (n == HOST_AGAIN) {          /* the client's side is full: it reads */
            host_sleep_ms(1);
            continue;
        }
        if (n <= 0)
            return -1;
        p += n;
        len -= (size_t)n;
    }
    return 0;
}

static void answer2(struct conn *c, int64_t result, uint64_t o0, uint64_t o1, uint64_t o2,
                    const void *p1, size_t n1, const void *p2, size_t n2)
{
    struct sim_response r = { .result = result, .len = (uint32_t)(n1 + n2),
                              .out = { o0, o1, o2 } };
    c->blocked = B_NONE;
    if (c->dead)
        return;
    if (write_all(c->fd, &r, sizeof(r)) < 0 || (n1 && write_all(c->fd, p1, n1) < 0) ||
        (n2 && write_all(c->fd, p2, n2) < 0))
        say("a client stopped reading\n");
}

static void answer(struct conn *c, int64_t result)
{
    answer2(c, result, 0, 0, 0, NULL, 0, NULL, 0);
}

/* ---------------------------------------------------------------------- */
/* The kernel log                                                         */
/* ---------------------------------------------------------------------- */

static char klog[KLOG_SIZE];
static uint64_t klog_end;               /* bytes ever written */
static uint64_t klog_subscriber;
static int klog_notified;

static int mailbox_put(struct proc *to, const struct rat_message *m, int from_kernel);

static void klog_write(const char *s, size_t n)
{
    for (size_t i = 0; i < n; i++)
        klog[(klog_end + i) % KLOG_SIZE] = s[i];
    klog_end += n;
    fwrite(s, 1, n, stderr);
    struct proc *sub = klog_subscriber ? find_proc(klog_subscriber) : NULL;
    if (sub && !klog_notified) {
        struct rat_message m = { .sender = RAT_KERNEL_PID, .type = RAT_MSG_KLOG };
        if (mailbox_put(sub, &m, 1) == 0)
            klog_notified = 1;
    }
}

static int may_read_klog(struct proc *p)
{
    return p->uid == RAT_ROOT_UID || p->gid == RAT_LOG_GID;
}

/* ---------------------------------------------------------------------- */
/* Mailboxes                                                              */
/* ---------------------------------------------------------------------- */

/* Others may fill only part of it: the rest is for the kernel's notices. An
   exit notice that finds it full waits (ipc.c's late list): dropped, a
   server would keep what the dead program had open. */
static int mailbox_put(struct proc *to, const struct rat_message *m, int from_kernel)
{
    if (!from_kernel && to->mb_count >= MAILBOX_USER_MAX)
        return RAT_EFULL;
    if (from_kernel && m->type == RAT_MSG_EXITED && (to->late || to->mb_count >= NOTICES_MAX)) {
        struct late_exit *l = malloc(sizeof(*l));
        if (!l)
            return RAT_ENOSPC;
        memcpy(&l->pid, m->data, sizeof(l->pid));
        l->next = NULL;
        if (to->late)
            to->late_last->next = l;
        else
            to->late = l;
        to->late_last = l;
        return 0;
    }
    if (to->mb_count >= NOTICES_MAX)
        return RAT_EFULL;
    to->mailbox[(to->mb_head + to->mb_count) % MAILBOX_SIZE] = *m;
    to->mb_count++;
    return 0;
}

static void kernel_message(struct proc *to, uint64_t type, const void *data, size_t len)
{
    struct rat_message m = { .sender = RAT_KERNEL_PID, .type = type };
    memcpy(m.data, data, len < RAT_MESSAGE_DATA ? len : RAT_MESSAGE_DATA);
    mailbox_put(to, &m, 1);
}

/* ---------------------------------------------------------------------- */
/* Shared memory                                                          */
/* ---------------------------------------------------------------------- */

static void add_map(struct proc *p, uint64_t id)
{
    if (p->nmaps == p->maps_cap) {
        p->maps_cap = p->maps_cap ? p->maps_cap * 2 : 16;
        p->maps = realloc(p->maps, p->maps_cap * sizeof(uint64_t));
    }
    p->maps[p->nmaps++] = id;
}

static void release(struct shm *s)
{
    if (--s->refs > 0)
        return;
    host_shm_remove(s->name, s->keep);  /* the pages go with the last map */
    for (struct shm **l = &objects; *l; l = &(*l)->next)
        if (*l == s) {
            *l = s->next;
            break;
        }
    free(s);
}

static int drop_map(struct proc *p, uint64_t id)
{
    for (size_t i = 0; i < p->nmaps; i++)
        if (p->maps[i] == id) {
            p->maps[i] = p->maps[--p->nmaps];
            struct shm *s = find_shm(id);
            if (s)
                release(s);
            return 0;
        }
    return RAT_EINVAL;
}

static void op_shm_create(struct conn *c, uint64_t size)
{
    if (size == 0 || size > RAT_SHM_MAX) {
        answer(c, RAT_EINVAL);
        return;
    }
    static uint64_t next_shm = 1;
    struct shm *s = calloc(1, sizeof(*s));
    s->id = next_shm++;
    s->size = (size + PAGE - 1) / PAGE * PAGE;
    s->owner = c->p->pid;
    host_shm_name(s->name, sizeof(s->name), host_self_pid(), s->id);
    if (host_shm_create(s->name, s->size, &s->keep) < 0) {
        free(s);
        answer(c, RAT_ENOSPC);
        return;
    }
    s->refs = 1;                        /* the creator's mapping */
    s->next = objects;
    objects = s;
    add_map(c->p, s->id);
    answer2(c, (int64_t)s->id, s->size, 0, 0, s->name, strlen(s->name), NULL, 0);
}

static void op_shm_grant(struct conn *c, uint64_t id, uint64_t pid, uint64_t ro)
{
    struct shm *s = find_shm(id);
    if (!s) {
        answer(c, RAT_ENOENT);
        return;
    }
    if (s->owner != c->p->pid) {
        answer(c, RAT_EPERM);           /* only the creator hands out access */
        return;
    }
    for (int i = 0; i < MAX_GRANTS; i++)
        if (s->grants[i].pid == pid || !s->grants[i].pid) {
            s->grants[i].pid = pid;
            s->grants[i].read_only = ro != 0;
            answer(c, 0);
            return;
        }
    answer(c, RAT_EFULL);
}

static void op_shm_map(struct conn *c, uint64_t id)
{
    int need_write = (id & RAT_SHM_WRITABLE) != 0;
    id &= ~RAT_SHM_WRITABLE;
    struct shm *s = find_shm(id);
    if (!s) {
        answer(c, RAT_ENOENT);
        return;
    }
    int allowed = s->owner == c->p->pid, ro = 0;
    for (int i = 0; i < MAX_GRANTS && !allowed; i++)
        if (s->grants[i].pid == c->p->pid) {
            allowed = 1;
            ro = s->grants[i].read_only;
        }
    if (!allowed || (need_write && ro)) {
        answer(c, RAT_EPERM);
        return;
    }
    s->refs++;
    add_map(c->p, s->id);
    answer2(c, (int64_t)s->id, s->size, (uint64_t)ro, 0, s->name, strlen(s->name), NULL, 0);
}

/* ---------------------------------------------------------------------- */
/* Starting programs                                                      */
/* ---------------------------------------------------------------------- */

/* The new program's environment: LeptOS's, and of the host's only what
   host_var_passes lets through (a LeptOS program sees LeptOS's). */
static char **make_env(char **leptos)
{
    size_t n = 0, cap = 8;
    for (char **e = leptos; e && *e; e++)
        cap++;
    for (char **e = environ; *e; e++)
        cap++;
    char **env = calloc(cap, sizeof(char *));
    for (char **e = leptos; e && *e; e++)
        env[n++] = *e;
    for (char **e = environ; *e; e++)
        if (host_var_passes(*e) && strncmp(*e, SIM_ENV_SOCKET "=", sizeof(SIM_ENV_SOCKET)) != 0)
            env[n++] = *e;
    static char sock_var[300];
    snprintf(sock_var, sizeof(sock_var), SIM_ENV_SOCKET "=%s", sock_path);
    env[n++] = sock_var;
    return env;
}

static void teardown(struct proc *p, uint64_t code);

static void start_proc(struct proc *p)
{
    char **env = make_env(p->envp);
    uint64_t h = host_start(p->image, p->argv, env);
    free(env);
    p->image = -1;
    p->host = h;
    p->child_of_kernel = 1;
    p->state = P_RUNNING;
    say("started %s: pid %llu (host %llu)\n", p->name, (unsigned long long)p->pid,
        (unsigned long long)h);
    if (!h) {                           /* could not start: it ended at once */
        p->reaped = 1;
        teardown(p, 127);
    }
}

static char **split_strings(const char *block, size_t size, uint64_t count, size_t *used)
{
    char **v = calloc(count + 1, sizeof(char *));
    size_t at = 0;
    for (uint64_t i = 0; i < count; i++) {
        size_t n = strnlen(block + at, size - at);
        if (at + n >= size) {           /* not 0-terminated in the block */
            for (uint64_t j = 0; j < i; j++)
                free(v[j]);
            free(v);
            return NULL;
        }
        v[i] = strdup(block + at);
        at += n + 1;
    }
    if (used)
        *used = at;
    return v;
}

static struct proc *new_proc(const char *name, struct proc *parent, uint32_t uid, uint32_t gid)
{
    struct proc *p = calloc(1, sizeof(*p));
    p->pid = next_id++;
    p->parent = parent;
    p->uid = uid;
    p->gid = gid;
    snprintf(p->name, sizeof(p->name), "%s", name);
    p->live = 1;
    p->image = -1;
    p->next = procs;
    procs = p;
    return p;
}

static void op_spawn(struct conn *c, const uint64_t a[4], const uint8_t *payload, size_t len)
{
    struct proc *self = c->p;
    uint64_t flags = a[0], args_size = a[2];
    uint64_t argc = (uint32_t)a[3], envc = a[3] >> 32;
    if ((flags & RAT_SPAWN_AS) && self->uid != RAT_ROOT_UID) {
        answer(c, RAT_EPERM);
        return;
    }
    if (len < 16 + args_size || len == 16 + args_size || !payload[0] || payload[15]) {
        answer(c, RAT_EINVAL);
        return;
    }
    int slot = -1;
    for (int i = 0; i < MAX_CHILDREN && slot < 0; i++)
        if (!self->children[i])
            slot = i;
    if (slot < 0) {
        answer(c, RAT_EFULL);
        return;
    }
    const char *name = (const char *)payload;
    const char *block = (const char *)payload + 16;
    char **argv = NULL, **envp = NULL;
    if (args_size) {
        size_t used = 0;
        argv = split_strings(block, args_size, argc, &used);
        if (argv && envc)
            envp = split_strings(block + used, args_size - used, envc, NULL);
        if (!argv || (envc && !envp)) {
            answer(c, RAT_EINVAL);
            return;
        }
    } else {                            /* no command line: argv[0] = the name */
        argv = calloc(2, sizeof(char *));
        argv[0] = strdup(name);
    }
    const uint8_t *image = payload + 16 + args_size;
    size_t image_len = len - 16 - args_size;
    host_image img = host_is_program(image, image_len) ?
                     host_image_make(name, next_id, image, image_len) : -1;
    if (img < 0) {
        for (char **v = argv; *v; v++)
            free(*v);
        free(argv);
        if (envp) {
            for (char **v = envp; *v; v++)
                free(*v);
            free(envp);
        }
        answer(c, RAT_EINVAL);          /* not a valid program */
        return;
    }
    struct proc *child = new_proc(name, self, self->uid, self->gid);
    if (flags & RAT_SPAWN_AS) {
        child->uid = (uint32_t)a[1];
        child->gid = (uint32_t)(a[1] >> 32);
    }
    child->image = img;
    child->argv = argv;
    child->envp = envp;
    child->state = P_SUSPENDED;
    self->children[slot] = child;
    if (!(flags & RAT_SPAWN_SUSPENDED))
        start_proc(child);
    answer(c, (int64_t)child->pid);
}

/* ---------------------------------------------------------------------- */
/* A process ends                                                         */
/* ---------------------------------------------------------------------- */

static void free_strings(char **v)
{
    for (char **s = v; s && *s; s++)
        free(*s);
    free(v);
}

static void free_proc(struct proc *p)
{
    for (struct proc **l = &procs; *l; l = &(*l)->next)
        if (*l == p) {
            *l = p->next;
            break;
        }
    free_strings(p->argv);
    free_strings(p->envp);
    if (p->image >= 0)
        host_image_free(p->image);
    free(p->maps);
    while (p->late) {
        struct late_exit *l = p->late;
        p->late = l->next;
        free(l);
    }
    free(p);
}

static void finish_call(struct conn *client, int64_t result)
{
    client->call_state = CALL_NONE;
    client->server = NULL;
    free(client->request);
    client->request = NULL;
    answer(client, result);
}

static void unqueue(struct conn *c)
{
    if (c->call_state != CALL_QUEUED || !c->server)
        return;
    struct proc *s = c->server;
    struct conn *prev = NULL;
    for (struct conn *q = s->queue_head; q; q = q->next_in_queue) {
        if (q == c) {
            if (prev)
                prev->next_in_queue = c->next_in_queue;
            else
                s->queue_head = c->next_in_queue;
            if (s->queue_tail == c)
                s->queue_tail = prev;
            break;
        }
        prev = q;
    }
    c->next_in_queue = NULL;
    c->call_state = CALL_NONE;
}

static void close_conn(struct conn *c);

/* The kernel's process_teardown: it can no longer be found, sent to or
   called; its children are on their own; its watchers hear of it. It stays
   (a zombie) only for a parent that will wait. */
static void teardown(struct proc *p, uint64_t code)
{
    if (!p->live)
        return;
    p->live = 0;
    p->exit_code = code;
    say("%s (pid %llu) ended: %llu\n", p->name, (unsigned long long)p->pid,
         (unsigned long long)code);

    for (int i = 0; i < MAX_CHILDREN; i++) {
        struct proc *ch = p->children[i];
        if (!ch)
            continue;
        p->children[i] = NULL;
        ch->parent = NULL;
        ch->detached = 1;               /* (one that has ended: collect frees it) */
        if (ch->state == P_SUSPENDED) { /* half set up: it never runs */
            ch->reaped = 1;
            teardown(ch, KILLED_CODE);
        }
    }
    for (int i = 0; i < MAX_WATCHERS; i++) {
        struct proc *w = p->watchers[i] ? find_proc(p->watchers[i]) : NULL;
        if (w)
            kernel_message(w, RAT_MSG_EXITED, &p->pid, sizeof(p->pid));
    }
    for (int i = 0; i < MAX_NAMES; i++)
        if (names[i].pid == p->pid)
            names[i].pid = 0;
    if (klog_subscriber == p->pid)
        klog_subscriber = 0;
    /* Calls to it fail; calls of its own are gone. */
    for (struct conn *c = conns; c; c = c->next) {
        if (!c->dead && c->server == p && c->call_state != CALL_NONE)
            finish_call(c, RAT_ENOPROC);
    }
    p->queue_head = p->queue_tail = NULL;
    while (p->nmaps)
        drop_map(p, p->maps[p->nmaps - 1]);
    /* Ended before its connections close: a thread waiting for an answer
       must not see them close first ("simkernel went away"). */
    if (p->host && !p->reaped && p->child_of_kernel)
        host_kill(p->host);             /* killed, or its connection broke */
    for (struct conn *c = conns; c; c = c->next)
        if (c->p == p)
            close_conn(c);
    p->conn = NULL;

    p->state = P_ZOMBIE;
    if (!p->parent || p->detached)
        p->detached = 1;                /* freed once reaped (below) */
    if (p->pid == 1 && quitting < 0)
        quitting = (int)(code & 0xFF);  /* init is over: so is the simulation */
}

/* Free a detached zombie once its host process is gone too. */
static void collect(void)
{
    for (struct proc *p = procs, *next; p; p = next) {
        next = p->next;
        if (p->state == P_ZOMBIE && p->detached && (p->reaped || !p->child_of_kernel))
            free_proc(p);
    }
}

/* ---------------------------------------------------------------------- */
/* Connections                                                            */
/* ---------------------------------------------------------------------- */

/* Closed now, freed by sweep() at the end of the loop: a request being
   handled may close its own connection (a process killing itself). */
static void close_conn(struct conn *c)
{
    if (c->dead)
        return;
    c->dead = 1;
    c->blocked = B_NONE;
    unqueue(c);
    if (c->call_state == CALL_ACCEPTED)
        c->call_state = CALL_NONE;      /* the server's reply finds nobody */
    struct proc *p = c->p;
    host_sock_close(c->fd);
    c->fd = -1;
    /* Its first connection gone: the process has ended (it exited, or
       crashed). A host child of ours is ended for good when reaped. */
    if (p && p->conn == c && p->live) {
        p->conn = NULL;
        if (!p->child_of_kernel || p->reaped || p->exit_reported)
            teardown(p, p->exit_code);
    }
}

static void sweep(void)
{
    for (struct conn **l = &conns; *l;) {
        struct conn *c = *l;
        if (!c->dead) {
            l = &c->next;
            continue;
        }
        *l = c->next;
        free(c->in);
        free(c->request);
        free(c);
    }
}

/* ---------------------------------------------------------------------- */
/* The blocking requests: answered when they can be                       */
/* ---------------------------------------------------------------------- */

static void kernel_message_now(struct proc *p, uint64_t ended)
{
    struct rat_message *m = &p->mailbox[(p->mb_head + p->mb_count++) % MAILBOX_SIZE];
    *m = (struct rat_message){ .sender = RAT_KERNEL_PID, .type = RAT_MSG_EXITED };
    memcpy(m->data, &ended, sizeof(ended));
}

static int try_receive(struct conn *c)
{
    struct proc *p = c->p;
    if (!p->mb_count)
        return 0;
    struct rat_message m = p->mailbox[p->mb_head];
    p->mb_head = (p->mb_head + 1) % MAILBOX_SIZE;
    p->mb_count--;
    if (p->late && p->mb_count < NOTICES_MAX) {     /* room for an exit that waited */
        struct late_exit *l = p->late;
        p->late = l->next;
        kernel_message_now(p, l->pid);
        free(l);
    }
    answer2(c, (int64_t)m.sender, 0, 0, 0, &m, sizeof(m), NULL, 0);
    return 1;
}

/* Is there word in the mailbox that a process has ended? */
static int exit_waits(const struct proc *p)
{
    for (int i = 0; i < (int)p->mb_count; i++) {
        const struct rat_message *m = &p->mailbox[((int)p->mb_head + i) % MAILBOX_SIZE];
        if (m->sender == RAT_KERNEL_PID && m->type == RAT_MSG_EXITED)
            return 1;
    }
    return 0;
}

static int try_accept(struct conn *c)
{
    struct proc *p = c->p;
    if ((c->arg[1] & RAT_ACCEPT_MESSAGES) && exit_waits(p)) {
        answer(c, RAT_EMSG);            /* the ends before the calls, as in ipc_accept */
        return 1;
    }
    struct conn *ct = p->queue_head;
    if (!ct) {
        if ((c->arg[1] & RAT_ACCEPT_MESSAGES) && p->mb_count) {
            answer(c, RAT_EMSG);        /* the caller should receive() now */
            return 1;
        }
        return 0;
    }
    p->queue_head = ct->next_in_queue;
    if (!p->queue_head)
        p->queue_tail = NULL;
    ct->next_in_queue = NULL;
    ct->call_state = CALL_ACCEPTED;
    ct->call_seq = ++accept_count;
    size_t n = ct->request_len < c->arg[0] ? ct->request_len : c->arg[0];
    struct proc *client = ct->p;
    answer2(c, (int64_t)client->pid, ct->request_len,
            client->uid | (uint64_t)client->gid << 32, ct->tid, ct->request, n, NULL, 0);
    return 1;
}

static int try_wait(struct conn *c)
{
    struct proc *self = c->p;
    uint64_t pid = c->arg[0], flags = c->arg[1];
    int found = 0;
    for (int i = 0; i < MAX_CHILDREN; i++) {
        struct proc *ch = self->children[i];
        if (!ch || (pid && ch->pid != pid))
            continue;
        found = 1;
        if (ch->state == P_SUSPENDED && pid && !(flags & RAT_WAIT_NOHANG)) {
            answer(c, RAT_EINVAL);      /* it would never end */
            return 1;
        }
        if (ch->state == P_ZOMBIE) {
            self->children[i] = NULL;
            uint64_t code = ch->exit_code & 0xFF, cpid = ch->pid;
            ch->detached = 1;           /* collected: freed once reaped */
            uint64_t status = ch->killed ? RAT_SIGKILL : code << 8;
            if (flags & RAT_WAIT_STATUS)    /* POSIX's */
                answer(c, (int64_t)(pid ? status : cpid << 16 | status));
            else
                answer(c, pid ? (int64_t)code : (int64_t)(cpid << 8 | code));
            return 1;
        }
    }
    if (!found) {
        answer(c, RAT_ENOPROC);
        return 1;
    }
    if (flags & RAT_WAIT_NOHANG) {
        answer(c, RAT_EAGAIN);
        return 1;
    }
    return 0;
}

/* Look at every blocked request: what can be answered now is. */
static void wake_blocked(void)
{
    uint64_t now = now_ms();
    for (int again = 1; again;) {
        again = 0;
        for (struct conn *c = conns; c; c = c->next) {
            int done = 0;
            if (c->dead)
                continue;
            switch (c->blocked) {
            case B_RECEIVE:
                done = try_receive(c);
                break;
            case B_ACCEPT:
                done = try_accept(c);
                break;
            case B_WAIT:
                done = try_wait(c);
                break;
            default:
                continue;
            }
            if (!done && c->deadline && now >= c->deadline) {
                answer(c, RAT_ETIMEOUT);
                done = 1;
            }
            again |= done;
        }
    }
}

/* ---------------------------------------------------------------------- */
/* The requests                                                           */
/* ---------------------------------------------------------------------- */

static void op_hello(struct conn *c, int thread, uint64_t pid, uint64_t claimed,
                     const uint8_t *name, size_t len)
{
    uint64_t host = host_peer_pid(c->fd, claimed);
    if (!host) {
        answer(c, RAT_EPERM);
        return;
    }
    struct proc *p = NULL;
    if (thread) {
        p = find_proc(pid);
        if (!p || (p->host && p->host != host)) {
            answer(c, RAT_EPERM);
            return;
        }
        c->tid = next_id++;
    } else {
        for (struct proc *q = procs; q && !p; q = q->next)
            if (q->live && q->host == host && !q->conn)
                p = q;
        if (!p) {                       /* started by someone else: root */
            char n[16];
            snprintf(n, sizeof(n), "%.*s", (int)(len < 15 ? len : 15), (const char *)name);
            p = new_proc(n, NULL, RAT_ROOT_UID, 0);
            p->host = host;
            p->state = P_RUNNING;
        }
        p->conn = c;
        c->tid = p->pid;
    }
    c->p = p;
    answer2(c, (int64_t)p->pid, c->tid, p->uid | (uint64_t)p->gid << 32, boot_ns,
            NULL, 0, NULL, 0);
}

static void op_call(struct conn *c, uint64_t server_pid, uint64_t room,
                    const uint8_t *req, size_t len)
{
    struct proc *server = find_proc(server_pid);
    if (!server || server == c->p) {
        answer(c, server ? RAT_EINVAL : RAT_ENOPROC);
        return;
    }
    c->request = malloc(len ? len : 1);
    memcpy(c->request, req, len);
    c->request_len = len;
    c->reply_room = room;
    c->server = server;
    c->call_state = CALL_QUEUED;
    c->blocked = B_CALL;
    c->deadline = 0;                    /* (an earlier receive's) */
    if (server->queue_tail)
        server->queue_tail->next_in_queue = c;
    else
        server->queue_head = c;
    server->queue_tail = c;
}

/* reply(id): the call of process `id` this server accepted last; or, with
   RAT_REPLY_TO_THREAD, the call of thread `id` (ipc.c's accepted_call). */
static void op_reply(struct conn *c, uint64_t id, const uint8_t *buf, size_t len)
{
    struct conn *best = NULL;
    int to_thread = (id & RAT_REPLY_TO_THREAD) != 0;
    id &= ~RAT_REPLY_TO_THREAD;
    for (struct conn *t = conns; t && !to_thread; t = t->next)
        if (!t->dead && t->p && t->p->pid == id && t->call_state == CALL_ACCEPTED && t->server == c->p &&
            (!best || t->call_seq > best->call_seq))
            best = t;
    for (struct conn *t = conns; t && !best; t = t->next)       /* (also a plain thread id) */
        if (!t->dead && t->tid == id && t->call_state == CALL_ACCEPTED && t->server == c->p)
            best = t;
    if (!best) {
        answer(c, RAT_EPERM);
        return;
    }
    size_t n = len < best->reply_room ? len : best->reply_room;
    best->call_state = CALL_NONE;
    best->server = NULL;
    free(best->request);
    best->request = NULL;
    answer2(best, (int64_t)n, 0, 0, 0, buf, n, NULL, 0);
    answer(c, 0);
}

/* ipc.c's may_register: system names are root's; a user's program registers
   names that start with '@', a few, and never the last free slots. */
static int64_t may_register(const struct proc *self, const char *name)
{
    int root = self->uid == RAT_ROOT_UID, owned = 0, unused = 0;
    if (!root && name[0] != '@')
        return RAT_EPERM;
    for (int i = 0; i < MAX_NAMES; i++) {
        unused += names[i].pid == 0;
        owned += names[i].pid == self->pid;
    }
    return owned >= NAMES_PER_PROCESS || (!root && unused <= NAMES_ROOT_RESERVE) ? RAT_EFULL : 0;
}

static void op_register(struct conn *c, const uint8_t *name, size_t len)
{
    char n[RAT_NAME_MAX] = "";
    if (len == 0 || len >= RAT_NAME_MAX || memchr(name, 0, len)) {
        answer(c, RAT_EINVAL);
        return;
    }
    memcpy(n, name, len);
    int64_t allowed = may_register(c->p, n);
    if (allowed < 0) {
        answer(c, allowed);
        return;
    }
    int free_slot = -1;
    for (int i = 0; i < MAX_NAMES; i++) {
        if (names[i].pid && strcmp(names[i].name, n) == 0) {
            answer(c, RAT_EEXIST);
            return;
        }
        if (!names[i].pid && free_slot < 0)
            free_slot = i;
    }
    if (free_slot < 0) {
        answer(c, RAT_EFULL);
        return;
    }
    memcpy(names[free_slot].name, n, RAT_NAME_MAX);
    names[free_slot].pid = c->p->pid;
    answer(c, 0);
}

static void op_lookup(struct conn *c, const uint8_t *name, size_t len)
{
    char n[RAT_NAME_MAX] = "";
    if (len >= RAT_NAME_MAX) {
        answer(c, RAT_EINVAL);
        return;
    }
    memcpy(n, name, len);
    for (int i = 0; i < MAX_NAMES; i++)
        if (names[i].pid && strcmp(names[i].name, n) == 0) {
            answer(c, (int64_t)names[i].pid);
            return;
        }
    answer(c, RAT_ENOENT);
}

static void op_kill(struct conn *c, uint64_t pid)
{
    struct proc *self = c->p, *t = find_proc(pid);
    if (!t) {
        answer(c, RAT_ENOPROC);
        return;
    }
    if (self->uid != RAT_ROOT_UID && self->uid != t->uid) {
        answer(c, RAT_EPERM);
        return;
    }
    /* It stays its parent's child: a wait gets the killed code. */
    t->killed = 1;
    if (t == self) {
        teardown(t, KILLED_CODE);       /* its connection is closed: no answer */
        return;
    }
    if (t->state == P_SUSPENDED)
        t->reaped = 1;                  /* never started: nothing to reap */
    teardown(t, KILLED_CODE);
    answer(c, 0);
}

static void op_resume(struct conn *c, uint64_t pid)
{
    for (int i = 0; i < MAX_CHILDREN; i++) {
        struct proc *ch = c->p->children[i];
        if (ch && ch->pid == pid) {
            if (ch->state != P_SUSPENDED) {
                answer(c, RAT_EINVAL);  /* ours, but already running */
                return;
            }
            start_proc(ch);
            answer(c, 0);
            return;
        }
    }
    answer(c, RAT_ENOPROC);
}

static void op_detach(struct conn *c, uint64_t pid)
{
    for (int i = 0; i < MAX_CHILDREN; i++) {
        struct proc *ch = c->p->children[i];
        if (ch && ch->pid == pid) {
            if (ch->state == P_SUSPENDED) {
                answer(c, RAT_EINVAL);  /* nobody could start it any more */
                return;
            }
            c->p->children[i] = NULL;
            ch->parent = NULL;
            ch->detached = 1;
            answer(c, 0);
            return;
        }
    }
    answer(c, RAT_ENOPROC);
}

static void op_watch(struct conn *c, uint64_t pid)
{
    struct proc *t = find_proc(pid);
    if (!t) {
        answer(c, RAT_ENOPROC);
        return;
    }
    /* As process.c: once per watcher; a free slot, or one whose watcher ended. */
    for (int i = 0; i < MAX_WATCHERS; i++)
        if (t->watchers[i] == c->p->pid) {
            answer(c, 0);
            return;
        }
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < MAX_WATCHERS; i++)
            if (pass == 0 ? !t->watchers[i] : !find_proc(t->watchers[i])) {
                t->watchers[i] = c->p->pid;
                answer(c, 0);
                return;
            }
    answer(c, RAT_EFULL);
}

static void op_procstat(struct conn *c, uint64_t max)
{
    size_t total = 0;
    for (struct proc *p = procs; p; p = p->next)
        total++;
    struct rat_procinfo *recs = calloc(total ? total : 1, sizeof(*recs));
    size_t count = 0;
    uint64_t busy = 0;
    for (struct proc *p = procs; p; p = p->next) {
        if (p->host && p->state == P_RUNNING)
            p->cpu_ticks = host_cpu_ticks(p->host);
        busy += p->cpu_ticks;
        if (count < max) {
            struct rat_procinfo *r = &recs[count++];
            r->pid = p->pid;
            r->ppid = p->parent ? p->parent->pid : 0;
            r->uid = p->uid;
            r->gid = p->gid;
            r->state = p->state == P_ZOMBIE ? 2 : 0;
            r->flags = p->state == P_SUSPENDED ? RAT_PROC_SUSPENDED : 0;
            memcpy(r->name, p->name, sizeof(r->name));
            r->cpu_ticks = p->cpu_ticks;
        }
    }
    struct sim_procstat_totals t = { .uptime_ns = now_ns() - boot_ns, .tick_hz = 100 };
    host_mem_info(&t.mem_total_kib, &t.mem_free_kib);
    t.ticks = t.uptime_ns / 10000000;
    t.idle_ticks = t.ticks > busy ? t.ticks - busy : 0;
    answer2(c, (int64_t)count, total, 0, 0, recs, count * sizeof(*recs), &t, sizeof(t));
    free(recs);
}

static void op_klog_read(struct conn *c, uint64_t offset, uint64_t len)
{
    if (!may_read_klog(c->p)) {
        answer(c, RAT_EPERM);
        return;
    }
    uint64_t start = klog_end > KLOG_SIZE ? klog_end - KLOG_SIZE : 0, lost = 0;
    if (offset < start) {
        lost = start - offset;
        offset = start;
    }
    if (offset > klog_end)
        offset = klog_end;
    uint64_t n = klog_end - offset < len ? klog_end - offset : len;
    char *buf = malloc(n ? n : 1);
    for (uint64_t i = 0; i < n; i++)
        buf[i] = klog[(offset + i) % KLOG_SIZE];
    if (c->p->pid == klog_subscriber)
        klog_notified = 0;              /* the next notice after this read */
    answer2(c, (int64_t)n, offset + n, lost, 0, buf, n, NULL, 0);
    free(buf);
}

static void handle(struct conn *c, const struct sim_request *q, const uint8_t *pl)
{
    const uint64_t *a = q->a;
    if (!c->p && q->op != SIM_HELLO && q->op != SIM_HELLO_THREAD) {
        answer(c, RAT_EPERM);
        return;
    }
    switch (q->op) {
    case SIM_HELLO:
    case SIM_HELLO_THREAD:
        if (c->p)
            answer(c, RAT_EINVAL);
        else
            op_hello(c, q->op == SIM_HELLO_THREAD, a[0], a[1], pl, q->len);
        break;
    case SYS_EXIT:
        c->p->exit_code = a[0];
        c->p->exit_reported = 1;
        answer(c, 0);
        break;
    case SYS_WRITE:
        klog_write((const char *)pl, q->len);
        answer(c, q->len);
        break;
    case SYS_SEND: {
        struct proc *to = find_proc(a[0]);
        if (!to || q->len != sizeof(struct rat_message)) {
            answer(c, to ? RAT_EFAULT : RAT_ENOPROC);
            break;
        }
        struct rat_message m;
        memcpy(&m, pl, sizeof(m));
        m.sender = c->p->pid;           /* whatever it said, the kernel says who */
        answer(c, mailbox_put(to, &m, 0));
        break;
    }
    case SYS_RECEIVE:
        c->blocked = B_RECEIVE;
        c->deadline = 0;
        if (a[0] == RAT_RECEIVE_POLL)
            c->deadline = 1;            /* already past: now or never */
        else if (a[0])
            c->deadline = now_ms() + a[0];
        break;
    case SYS_REGISTER:
        op_register(c, pl, q->len);
        break;
    case SYS_LOOKUP:
        op_lookup(c, pl, q->len);
        break;
    case SYS_CALL:
        op_call(c, a[0], a[1], pl, q->len);
        break;
    case SYS_ACCEPT:
        c->blocked = B_ACCEPT;
        c->arg[0] = a[0];
        c->arg[1] = a[1];
        c->deadline = a[2] ? now_ms() + a[2] : 0;
        break;
    case SYS_REPLY:
        op_reply(c, a[0], pl, q->len);
        break;
    case SYS_SPAWN:
        op_spawn(c, a, pl, q->len);
        break;
    case SYS_WAIT:
        c->blocked = B_WAIT;
        c->arg[0] = a[0];
        c->arg[1] = a[1];
        c->deadline = 0;
        break;
    case SYS_SHM_CREATE:
        op_shm_create(c, a[0]);
        break;
    case SYS_SHM_GRANT:
        op_shm_grant(c, a[0], a[1], a[2]);
        break;
    case SYS_SHM_MAP:
        op_shm_map(c, a[0]);
        break;
    case SYS_SHM_UNMAP:
        answer(c, drop_map(c->p, a[0]));
        break;
    case SYS_WATCH:
        op_watch(c, a[0]);
        break;
    case SYS_GETCRED:
        answer(c, (int64_t)(c->p->uid | (uint64_t)c->p->gid << 32));
        break;
    case SYS_SETCRED:
        if (a[0] > 0xFFFFFFFFu || a[1] > 0xFFFFFFFFu)
            answer(c, RAT_EINVAL);
        else if (c->p->uid != RAT_ROOT_UID && (a[0] != c->p->uid || a[1] != c->p->gid))
            answer(c, RAT_EPERM);
        else {
            c->p->uid = (uint32_t)a[0];
            c->p->gid = (uint32_t)a[1];
            answer(c, 0);
        }
        break;
    case SYS_RESUME:
        op_resume(c, a[0]);
        break;
    case SYS_PROCSTAT:
        op_procstat(c, a[0]);
        break;
    case SYS_PARENT: {
        struct proc *p = find_proc(a[0]);
        answer(c, !p ? RAT_ENOPROC : p->parent ? (int64_t)p->parent->pid : 0);
        break;
    }
    case SYS_POWER:
        if (c->p->uid != RAT_ROOT_UID)
            answer(c, RAT_EPERM);
        else if (a[0] > RAT_POWER_HALT)
            answer(c, RAT_EINVAL);
        else {
            fprintf(stderr, "power: %s\n", a[0] == RAT_POWER_REBOOT ? "restarting" :
                    a[0] == RAT_POWER_OFF ? "powering off" : "halting");
            quitting = a[0] == RAT_POWER_REBOOT ? 3 : 0;   /* no answer: it is over */
        }
        break;
    case SYS_KILL:
        op_kill(c, a[0]);
        break;
    case SYS_DETACH:
        op_detach(c, a[0]);
        break;
    case SYS_KLOG_READ:
        op_klog_read(c, a[0], a[1]);
        break;
    case SYS_KLOG_SUBSCRIBE:
        if (!may_read_klog(c->p))
            answer(c, RAT_EPERM);
        else if (klog_subscriber && klog_subscriber != c->p->pid && find_proc(klog_subscriber))
            answer(c, RAT_EEXIST);
        else {
            klog_subscriber = c->p->pid;
            klog_notified = 0;
            answer(c, 0);
        }
        break;
    default:
        answer(c, RAT_EINVAL);
    }
}

/* Read what is there; handle each whole request. 0: the peer closed. */
static int read_conn(struct conn *c)
{
    for (;;) {
        if (c->in_len == c->in_cap) {
            c->in_cap = c->in_cap ? c->in_cap * 2 : 65536;
            c->in = realloc(c->in, c->in_cap);
        }
        long n = host_recv(c->fd, c->in + c->in_len, c->in_cap - c->in_len);
        if (n == HOST_AGAIN)
            break;
        if (n <= 0)
            return 0;
        c->in_len += (size_t)n;
    }
    while (c->in_len >= sizeof(struct sim_request) && c->blocked == B_NONE) {
        struct sim_request q;
        memcpy(&q, c->in, sizeof(q));
        if (q.len > SIM_PAYLOAD_MAX)
            return 0;                   /* not a simulated program */
        size_t whole = sizeof(q) + q.len;
        if (c->in_len < whole)
            break;
        handle(c, &q, c->in + sizeof(q));
        if (c->dead)
            return 1;                   /* it ended itself */
        memmove(c->in, c->in + whole, c->in_len - whole);
        c->in_len -= whole;
        if (c->in_cap > (1u << 20) && c->in_len < 65536) {
            c->in_cap = 65536;          /* a big spawn is over */
            c->in = realloc(c->in, c->in_cap);
        }
    }
    return 1;
}

/* ---------------------------------------------------------------------- */
/* Host processes ending                                                  */
/* ---------------------------------------------------------------------- */

static void reap(void)
{
    uint64_t h, code;
    int crashed;
    while ((h = host_reap(&code, &crashed)) != 0)
        for (struct proc *p = procs; p; p = p->next)
            if (p->host == h && !p->reaped) {
                p->reaped = 1;
                if (crashed)
                    fprintf(stderr, "simkernel: %s (pid %llu) crashed: %s %llu\n",
                            p->name, (unsigned long long)p->pid,
                            code >= 128 && code < 192 ? "signal" : "code",
                            (unsigned long long)(code >= 128 && code < 192 ? code - 128 : code));
                teardown(p, p->exit_reported ? p->exit_code : code);
                break;
            }
}

/* ---------------------------------------------------------------------- */
/* main                                                                   */
/* ---------------------------------------------------------------------- */

static void cleanup(void)
{
    for (struct proc *p = procs; p; p = p->next) {
        if (p->host && !p->reaped && p->child_of_kernel)
            host_kill(p->host);
        if (p->image >= 0)
            host_image_free(p->image);
    }
    for (struct shm *s = objects; s; s = s->next)
        host_shm_remove(s->name, s->keep);
    host_unlink(sock_path);
    host_cleanup();
}

static void on_quit(void)
{
    quitting = 143;
}

static int start_init(const char *path, char **argv)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "simkernel: %s: %s\n", path, strerror(errno));
        return -1;
    }
    size_t n = 0, cap = 1 << 20;
    uint8_t *image = malloc(cap);
    for (size_t got; (got = fread(image + n, 1, cap - n, f)) > 0;) {
        n += got;
        if (n == cap)
            image = realloc(image, cap *= 2);
    }
    fclose(f);
    const char *base = path;
    for (const char *q = path; *q; q++)
        if (*q == '/' || *q == '\\')
            base = q + 1;
    /* Programs run from memory (memfd): tell init where it was, so it can
       find the programs next to it. */
    char dir[4096];
    snprintf(dir, sizeof dir, "%.*s", base > path ? (int)(base - path - 1) : 1,
             base > path ? path : ".");
    host_setenv("LEPTOS_SIM_BINDIR", dir);
    host_image img = host_is_program(image, n) ? host_image_make(base, 0, image, n) : -1;
    free(image);
    if (img < 0) {
        fprintf(stderr, "simkernel: %s: not a program for this machine\n", path);
        return -1;
    }
    /* Its name: the file's, without Windows's .exe. */
    char name[16];
    size_t len = strlen(base);
    if (len > 4 && strcmp(base + len - 4, ".exe") == 0)
        len -= 4;
    snprintf(name, sizeof(name), "%.*s", (int)len, base);
    struct proc *p = new_proc(name, NULL, RAT_ROOT_UID, 0);
    p->image = img;
    int argc = 0;
    while (argv[argc])
        argc++;
    p->argv = calloc((size_t)argc + 1, sizeof(char *));
    for (int i = 0; i < argc; i++)
        p->argv[i] = strdup(argv[i]);
    start_proc(p);
    return 0;
}

int main(int argc, char **argv)
{
    int i = 1;
    for (; i < argc && argv[i][0] == '-'; i++) {
        if (strcmp(argv[i], "-v") == 0)
            verbose = 1;
        else
            break;
    }
    if (i >= argc) {
        fprintf(stderr, "usage: simkernel [-v] program [args...]\n");
        return 2;
    }
    boot_ns = now_ns();
    setvbuf(stderr, NULL, _IONBF, 0);   /* the kernel log as it happens */

    /* A local socket in the runtime directory. */
    snprintf(sock_path, sizeof(sock_path), "%s/leptos-sim-%llu.sock", host_runtime_dir(),
             (unsigned long long)host_self_pid());
    const char *why = "";
    host_sock ls = host_listen(sock_path, &why);
    if (ls < 0) {
        fprintf(stderr, "simkernel: %s: %s\n", sock_path, why);
        return 1;
    }
    host_sock events = host_child_events();
    if (events < 0)
        return 1;
    host_on_quit(on_quit);

    if (start_init(argv[i], argv + i) < 0) {
        host_unlink(sock_path);
        host_cleanup();
        return 1;
    }

    host_sock *fds = NULL;
    int *ready = NULL;
    struct conn **who = NULL;
    size_t cap = 0;
    while (quitting < 0) {
        size_t n = 2;
        for (struct conn *c = conns; c; c = c->next)
            n++;
        if (n > cap) {
            cap = n * 2;
            fds = realloc(fds, cap * sizeof(*fds));
            ready = realloc(ready, cap * sizeof(*ready));
            who = realloc(who, cap * sizeof(*who));
        }
        fds[0] = ls;
        fds[1] = events;
        n = 2;
        uint64_t next_deadline = 0;
        for (struct conn *c = conns; c; c = c->next) {
            if (c->dead)
                continue;
            who[n] = c;
            fds[n++] = c->fd;
            if (c->blocked && c->deadline &&
                (!next_deadline || c->deadline < next_deadline))
                next_deadline = c->deadline;
        }
        int timeout = -1;
        if (next_deadline) {
            uint64_t now = now_ms();
            timeout = next_deadline > now ? (int)(next_deadline - now) : 0;
        }
        if (host_poll(fds, (int)n, ready, timeout) < 0)
            break;

        if (ready[1])
            reap();
        if (ready[0]) {
            host_sock fd;
            while ((fd = host_accept(ls)) >= 0) {
                struct conn *c = calloc(1, sizeof(*c));
                c->fd = fd;
                c->next = conns;
                conns = c;
            }
        }
        for (size_t k = 2; k < n; k++)  /* dead ones are freed only below */
            if (ready[k] && !who[k]->dead && !read_conn(who[k]))
                close_conn(who[k]);
        wake_blocked();
        sweep();
        collect();
    }
    cleanup();
    return quitting;
}
