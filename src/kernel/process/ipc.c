#include "ipc.h"
#include "process.h"
#include "sched.h"
#include "signal.h"
#include "../kernel.h"
#include "../hardware/cpu.h"
#include "../hardware/timer.h"
#include "../memory/heap.h"
#include "../memory/vmm.h"
#include "../memory/pmm.h"

/*
 * Note: system calls arrive through an interrupt gate, so they currently
 * run with interrupts off from start to end. The irq_save sections below
 * are still written out: they mark what must stay atomic once system
 * calls become preemptible (and they cost almost nothing).
 */

/* What a thread blocked in accept waits for (its wait-queue key): calls
   only, or calls and mailbox messages (RAT_ACCEPT_MESSAGES). */
#define ACCEPT_WAIT_CALLS    1
#define ACCEPT_WAIT_MESSAGES 2

static uint64_t accept_count;   /* numbers accepted calls (ipc_call.accepted) */

/* Services: ~25 system ones, a filesystem per mounted volume, one packfs
   per pack (up to REG_MAX, 128): about 55 on a test boot. Root keeps NAMES_ROOT_RESERVE of the
   free ones; the rest is room for users' '@' names. */
#define MAX_NAMES 320
#define NAMES_PER_PROCESS 8     /* (ahcid holds 3, the most today) */
#define NAMES_ROOT_RESERVE 16   /* free slots only root may take */

struct name_entry {
    char name[RAT_NAME_MAX];
    uint64_t pid;               /* 0 = free slot */
};

static struct name_entry names[MAX_NAMES];

/* ------------------------------------------------------------------------ */
/* Messages                                                                 */
/* ------------------------------------------------------------------------ */

#define NOTICES_MAX (MAILBOX_SIZE - MAILBOX_IRQ_ONLY)

struct late_exit {
    uint64_t pid;
    struct late_exit *next;
};

static struct late_exit *late_take(struct mailbox *mb)
{
    struct late_exit *l = mb->late;
    if (l)
        mb->late = l->next;
    return l;
}

/* Append to a mailbox and wake its owner. Interrupts must be off. Never
   blocks, so it is safe in interrupt handlers too (task_wake only marks
   the task ready; the switch happens later). */
static int64_t mailbox_put(struct process *to, const struct rat_message *msg,
                           int from_kernel)
{
    struct mailbox *mb = &to->mailbox;
    /* Other processes may fill only part of the ring (MAILBOX_USER_MAX):
       the rest stays for the kernel's notices, so junk from anyone can
       never crowd out an IRQ or an exit notice. */
    if (from_kernel == 0 && mb->count >= MAILBOX_USER_MAX)
        return RAT_EFULL;
    if (from_kernel && msg->type == RAT_MSG_EXITED && (mb->late || mb->count >= NOTICES_MAX)) {
        /* Dropped, a server would keep what the dead program had open. */
        struct late_exit *l = kmalloc(sizeof(*l));
        if (!l)
            return RAT_ENOSPC;
        memcpy(&l->pid, msg->data, sizeof(l->pid));
        l->next = NULL;
        if (mb->late)
            mb->late_last->next = l;
        else
            mb->late = l;
        mb->late_last = l;
        return 0;                       /* (the full mailbox has woken its owner) */
    }
    if (mb->count >= (msg->type == RAT_MSG_IRQ ? MAILBOX_SIZE : NOTICES_MAX))
        return RAT_EFULL;
    mb->messages[(mb->head + mb->count) % MAILBOX_SIZE] = *msg;
    mb->count++;

    /* Wake the threads blocked in receive, and those in accept that watch
       the mailbox too. Each looks again: one of them gets the message. */
    waitq_wake(&mb->waiters, 0, NULL, -1);
    waitq_wake(&to->server.waiters, ACCEPT_WAIT_MESSAGES, NULL, -1);
    return 0;
}

int64_t ipc_send(struct process *from, uint64_t to_pid, uint64_t user_message)
{
    /* Copy the message into the kernel first: from here on the sender
       cannot change it while we work with it. */
    if (!vmm_user_range_ok(user_message, sizeof(struct rat_message), 0))
        return RAT_EFAULT;
    struct rat_message msg;
    memcpy(&msg, (const void *)user_message, sizeof(msg));
    msg.sender = from->pid;     /* whatever the sender wrote there is replaced */

    uint64_t flags = irq_save();
    struct process *to = process_find(to_pid);
    int64_t result = to ? mailbox_put(to, &msg, 0) : RAT_ENOPROC;
    irq_restore(flags);
    return result;
}

int64_t ipc_send_from_kernel(struct process *to, uint64_t type,
                             const void *data, uint64_t len)
{
    struct rat_message msg = { .sender = RAT_KERNEL_PID, .type = type };
    if (len > RAT_MESSAGE_DATA)
        len = RAT_MESSAGE_DATA;
    if (len)
        memcpy(msg.data, data, len);

    uint64_t flags = irq_save();
    int64_t result = mailbox_put(to, &msg, 1);
    irq_restore(flags);
    return result;
}

int64_t ipc_receive(struct process *self, uint64_t user_message, uint64_t timeout_ms)
{
    if (!vmm_user_range_ok(user_message, sizeof(struct rat_message), 1))
        return RAT_EFAULT;

    /*
     * "Is the mailbox empty?" and "go to sleep" must be one step. If a
     * message could arrive in between, its wake-up would find us still
     * running (nothing to wake) and we would then block anyway, sleeping
     * on a message that is already there: a lost wakeup. With interrupts
     * off nothing can run in between; task_block switches away and we come
     * back here, interrupts still off, once ipc_send has woken us.
     */
    int poll = timeout_ms == RAT_RECEIVE_POLL;
    uint64_t deadline = timeout_ms && !poll ? timer_ticks() + task_ticks_from_ms(timeout_ms) : 0;
    uint64_t flags = irq_save();
    struct mailbox *mb = &self->mailbox;
    while (mb->count == 0) {
        if (poll || (deadline && timer_ticks() >= deadline)) {
            irq_restore(flags);
            return RAT_ETIMEOUT;
        }
        if (signal_deliverable(task_current())) {
            irq_restore(flags);
            return RAT_EINTR;           /* its handler runs on the way out */
        }
        waitq_add(&mb->waiters, 0);
        task_block_interruptible(deadline);
        waitq_remove(task_current());
    }
    /* While we slept, another thread of ours may have unmapped the buffer:
       look again (the message stays for someone else). */
    if (!vmm_user_range_ok(user_message, sizeof(struct rat_message), 1)) {
        irq_restore(flags);
        return RAT_EFAULT;
    }
    struct rat_message msg = mb->messages[mb->head];
    mb->head = (mb->head + 1) % MAILBOX_SIZE;
    mb->count--;
    if (mb->count < NOTICES_MAX) {      /* room for an exit that waited */
        struct late_exit *l = late_take(mb);
        if (l) {
            struct rat_message *m = &mb->messages[(mb->head + mb->count++) % MAILBOX_SIZE];
            *m = (struct rat_message){ .sender = RAT_KERNEL_PID, .type = RAT_MSG_EXITED };
            memcpy(m->data, &l->pid, sizeof(l->pid));
            kfree(l);
        }
    }

    /* We run in our own address space again, so the user pointer is ours.
       Still with interrupts off: no other thread runs before it is copied. */
    memcpy((void *)user_message, &msg, sizeof(msg));
    irq_restore(flags);
    return (int64_t)msg.sender;
}

/* ------------------------------------------------------------------------ */
/* Calls: request / reply                                                   */
/* ------------------------------------------------------------------------ */

/*
 * Copy between the current address space and another process's. We cannot
 * dereference the other process's addresses (its lower half is not loaded),
 * so each page is looked up in its page tables and reached through the
 * direct map instead. The other process's range was checked with
 * vmm_user_range_ok when it made the call, in its own address space; but
 * since then another of its threads may have unmapped it, or made it
 * read-only (mprotect). Then: -1.
 */

/*
 * The physical address of `addr` in `other`'s address space, if `other`
 * may read it (write: may write it) and we can reach it through the
 * direct map; VMM_NOT_MAPPED if not.
 *
 * Checking when the call was made is not enough: the call may wait a long
 * time for its reply, and meanwhile another thread of the client can make
 * the page read-only (mprotect) or put a read-only shared-memory page
 * there. So the page is checked again here, as the copy happens.
 */
static uint64_t other_page(struct process *other, uint64_t addr, int write)
{
    /* The entry of the last level (0 if there is none). The levels above
       it are always PRESENT and WRITABLE, and USER for user pages: the
       last level alone decides what the program may do. */
    uint64_t e = vmm_entry_in(other->pml4, addr);
    /* A copy-on-write page (after fork): the other process gets its own
       copy first, as its own write would have given it. */
    if (write && (e & PTE_COW) && !(e & PTE_WRITABLE)) {
        uint64_t flags = irq_save();
        vmm_cow_fault(other->pml4, addr);
        irq_restore(flags);
        e = vmm_entry_in(other->pml4, addr);
    }
    uint64_t need = PTE_PRESENT | PTE_USER | (write ? PTE_WRITABLE : 0);
    if ((e & need) != need)
        return VMM_NOT_MAPPED;

    /* We reach the page through the direct map, which above 4 GiB holds
       RAM only: a device's memory there (granted to a driver) is out of
       reach. */
    uint64_t frame = e & PTE_ADDR_MASK;
    if (!vmm_in_direct_map(frame))
        return VMM_NOT_MAPPED;
    return frame | (addr & (PAGE_SIZE - 1));
}

static int copy_other(struct process *other, uint64_t other_addr,
                      void *here, uint64_t len, int into_other)
{
    uint8_t *local = here;
    while (len) {
        uint64_t in_page = PAGE_SIZE - (other_addr & (PAGE_SIZE - 1));
        uint64_t chunk = len < in_page ? len : in_page;
        uint64_t phys = other_page(other, other_addr, into_other);
        if (phys == VMM_NOT_MAPPED)
            return -1;
        uint8_t *there = phys_to_virt(phys);

        if (into_other)
            memcpy(there, local, chunk);
        else
            memcpy(local, there, chunk);

        other_addr += chunk;
        local += chunk;
        len -= chunk;
    }
    return 0;
}

/* End a client thread's call with `result`, and let it go on. */
static void finish_call(struct task *client, int64_t result)
{
    client->call.result = result;
    client->call.state = CALL_DONE;
    client->call.next_in_queue = NULL;
    task_wake(client);
}

static void unqueue_client(struct task *p);

int64_t ipc_call(struct process *self, uint64_t server_pid, uint64_t user_call)
{
    if (!vmm_user_range_ok(user_call, sizeof(struct rat_call), 0))
        return RAT_EFAULT;
    struct rat_call c;
    memcpy(&c, (const void *)user_call, sizeof(c));
    if (c.request_len > RAT_CALL_MAX || c.reply_len > RAT_CALL_MAX)
        return RAT_EINVAL;
    if (!vmm_user_range_ok(c.request, c.request_len, 0) ||
        !vmm_user_range_ok(c.reply, c.reply_len, 1))
        return RAT_EFAULT;

    uint64_t flags = irq_save();
    struct process *server = process_find(server_pid);
    if (!server || server == self) {
        irq_restore(flags);
        return server ? RAT_EINVAL : RAT_ENOPROC;
    }

    /* The call belongs to the calling thread: other threads of ours may be
       in calls of their own at the same time. */
    struct task *me = task_current();
    if (signal_deliverable(me)) {
        irq_restore(flags);
        return RAT_EINTR;
    }
    me->call = (struct ipc_call){
        .state = CALL_QUEUED, .server = server,
        .request = c.request, .request_len = c.request_len,
        .reply = c.reply, .reply_len = c.reply_len,
    };
    struct ipc_server *s = &server->server;
    if (s->queue_tail)
        s->queue_tail->call.next_in_queue = me;
    else
        s->queue_head = me;
    s->queue_tail = me;
    waitq_wake(&s->waiters, 0, NULL, -1);

    /* Wait for the reply (or for the server to die). A signal takes back a
       call still queued (the server never saw it); one the server has
       accepted runs to its reply: the server hears of the signal
       (RAT_MSG_CANCEL, signal.c) and may answer at once. */
    while (me->call.state != CALL_DONE) {
        if (me->call.state == CALL_QUEUED && signal_deliverable(me)) {
            unqueue_client(me);
            irq_restore(flags);
            return RAT_EINTR;
        }
        if (me->call.state == CALL_ACCEPTED && !me->call.cancel_sent && signal_deliverable(me)) {
            uint64_t data[2] = { me->tid, self->pid };
            if (ipc_send_from_kernel(server, RAT_MSG_CANCEL, data, sizeof(data)) >= 0)
                me->call.cancel_sent = 1;
        }
        if (me->call.cancel_sent)
            task_block();
        else if (me->call.state == CALL_ACCEPTED && signal_deliverable(me))
            task_block_until(timer_ticks() + task_ticks_from_ms(20) + 1);  /* its mailbox was full: again soon */
        else
            task_block_interruptible(0);
    }

    int64_t result = me->call.result;
    me->call.state = CALL_NONE;
    irq_restore(flags);
    return result;
}

/* Is there word in the mailbox that a process has ended? Interrupts off. */
static int exit_waits(const struct mailbox *mb)
{
    for (uint32_t i = 0; i < mb->count; i++) {
        const struct rat_message *m = &mb->messages[(mb->head + i) % MAILBOX_SIZE];
        if (m->sender == RAT_KERNEL_PID && m->type == RAT_MSG_EXITED)
            return 1;
    }
    return 0;
}

int64_t ipc_accept(struct process *self, uint64_t user_accept)
{
    if (!vmm_user_range_ok(user_accept, sizeof(struct rat_accept), 1))
        return RAT_EFAULT;
    struct rat_accept a;
    memcpy(&a, (const void *)user_accept, sizeof(a));
    if (a.buffer_len > RAT_CALL_MAX)
        a.buffer_len = RAT_CALL_MAX;
    if (!vmm_user_range_ok(a.buffer, a.buffer_len, 1))
        return RAT_EFAULT;

    uint64_t deadline = a.timeout_ms ? timer_ticks() + task_ticks_from_ms(a.timeout_ms) : 0;
    uint64_t flags = irq_save();
    struct ipc_server *s = &self->server;
    int watch_mailbox = (a.flags & RAT_ACCEPT_MESSAGES) != 0;
    for (;;) {
        /* Who waited for a process to end and then calls must find a server
           that knows: a pipe whose reader has ended is EPIPE. So the ends
           come before the calls; other messages after them, or a process
           that sends without pause would keep everybody's calls out. Looked
           at again after each sleep: the end may have woken us, and a call
           come in before we ran. */
        if (watch_mailbox && exit_waits(&self->mailbox)) {
            irq_restore(flags);
            return RAT_EMSG;
        }
        if (!s->queue_head) {
            if (watch_mailbox && self->mailbox.count) {
                irq_restore(flags);
                return RAT_EMSG;        /* the caller should receive() now */
            }
            if (deadline && timer_ticks() >= deadline) {
                irq_restore(flags);
                return RAT_ETIMEOUT;
            }
            if (signal_deliverable(task_current())) {
                irq_restore(flags);
                return RAT_EINTR;
            }
            /* A call wakes us; a message too, if we watch the mailbox (its
               sender looks for that key). The loop looks at what arrived. */
            waitq_add(&s->waiters, watch_mailbox ? ACCEPT_WAIT_MESSAGES : ACCEPT_WAIT_CALLS);
            task_block_interruptible(deadline);    /* a call, a message, the time or a signal */
            waitq_remove(task_current());
            continue;
        }
        /* Our buffers again: another of our threads may have unmapped them
           while we slept. Then the call stays queued for someone else. */
        if (!vmm_user_range_ok(user_accept, sizeof(struct rat_accept), 1) ||
            !vmm_user_range_ok(a.buffer, a.buffer_len, 1)) {
            irq_restore(flags);
            return RAT_EFAULT;
        }
        struct task *ct = s->queue_head;
        s->queue_head = ct->call.next_in_queue;
        if (!s->queue_head)
            s->queue_tail = NULL;
        ct->call.next_in_queue = NULL;

        /* Client's request -> our buffer. The client stays blocked meanwhile. */
        struct process *client = ct->process;
        uint64_t n = ct->call.request_len < a.buffer_len ? ct->call.request_len : a.buffer_len;
        if (copy_other(client, ct->call.request, (void *)a.buffer, n, 0) < 0) {
            finish_call(ct, RAT_EFAULT);    /* its request is gone: next one */
            continue;
        }
        ct->call.state = CALL_ACCEPTED;
        ct->call.accepted = ++accept_count;
        a.request_len = ct->call.request_len;
        a.client_uid = client->uid;     /* from the kernel, not the request */
        a.client_gid = client->gid;
        if (a.flags & RAT_ACCEPT_TID)
            a.client_tid = ct->tid;
        memcpy((void *)user_accept, &a, sizeof(a));
        irq_restore(flags);
        return (int64_t)client->pid;
    }
}

/*
 * The call `self` accepted that reply(id) answers. id is a pid: the call of
 * that process accepted last (a server that replies before it accepts the
 * next call is always right, even with several threads of one client
 * calling it). Or RAT_REPLY_TO_THREAD | tid: exactly that thread's call
 * (accept reports client_tid with RAT_ACCEPT_TID), for a server that holds
 * calls and answers them later, in any order.
 */
struct accepted_search {
    struct process *server;
    uint64_t tid;
    struct task *found;
};

static void search_threads(struct process *p, void *ctx)
{
    struct accepted_search *a = ctx;
    for (struct task *t = p->threads; t; t = t->next_in_process)
        if (t->tid == a->tid && t->call.state == CALL_ACCEPTED && t->call.server == a->server)
            a->found = t;
}

static struct task *accepted_call(struct process *self, uint64_t id)
{
    struct accepted_search a = { .server = self, .tid = id & ~RAT_REPLY_TO_THREAD };
    if (id & RAT_REPLY_TO_THREAD) {
        process_for_each(search_threads, &a);
        return a.found;
    }
    struct task *best = NULL;
    struct process *p = process_find(id);
    if (p)
        for (struct task *t = p->threads; t; t = t->next_in_process)
            if (t->call.state == CALL_ACCEPTED && t->call.server == self &&
                (!best || t->call.accepted > best->call.accepted))
                best = t;
    if (!best) {
        /* Not a process with a call of ours: a plain thread id, as before
           RAT_REPLY_TO_THREAD (threadtest). Exact only for threads other
           than a process's first, whose id is its process's. */
        process_for_each(search_threads, &a);
        best = a.found;
    }
    return best;
}

int64_t ipc_reply(struct process *self, uint64_t client_pid, uint64_t user_reply)
{
    if (!vmm_user_range_ok(user_reply, sizeof(struct rat_reply), 0))
        return RAT_EFAULT;
    struct rat_reply r;
    memcpy(&r, (const void *)user_reply, sizeof(r));
    if (r.len > RAT_CALL_MAX || !vmm_user_range_ok(r.buffer, r.len, 0))
        return RAT_EFAULT;

    uint64_t flags = irq_save();
    /* Only the server that accepted a call may answer it, and only once. */
    struct task *ct = accepted_call(self, client_pid);
    if (!ct) {
        irq_restore(flags);
        return RAT_EPERM;
    }

    /* Our reply -> the client's reply buffer. */
    uint64_t n = r.len < ct->call.reply_len ? r.len : ct->call.reply_len;
    int ok = copy_other(ct->process, ct->call.reply, (void *)r.buffer, n, 1) == 0;
    finish_call(ct, ok ? (int64_t)n : RAT_EFAULT);
    irq_restore(flags);
    return 0;
}

/* A server died: every client queued for it or waiting for its reply gets
   RAT_ENOPROC instead of waiting forever. */
static void fail_calls_to(struct process *client, void *dead_server)
{
    for (struct task *t = client->threads; t; t = t->next_in_process)
        if (t->call.server == dead_server &&
            (t->call.state == CALL_QUEUED || t->call.state == CALL_ACCEPTED))
            finish_call(t, RAT_ENOPROC);
}

/* ------------------------------------------------------------------------ */
/* Name registry                                                            */
/* ------------------------------------------------------------------------ */

/* Copy a 0-terminated name from user memory. Checked byte by byte: the
   string may end anywhere, and may run off the end of mapped memory. */
static int copy_name(uint64_t user_name, char out[RAT_NAME_MAX])
{
    for (int i = 0; i < RAT_NAME_MAX; i++) {
        if (!vmm_user_range_ok(user_name + i, 1, 0))
            return RAT_EFAULT;
        out[i] = *(const char *)(user_name + i);
        if (out[i] == '\0')
            return i > 0 ? 0 : RAT_EINVAL;
    }
    return RAT_EINVAL;                  /* too long */
}

static int name_equal(const char *a, const char *b)
{
    for (int i = 0; i < RAT_NAME_MAX; i++) {
        if (a[i] != b[i])
            return 0;
        if (a[i] == '\0')
            return 1;
    }
    return 1;
}

/*
 * May `self` register `name`? 0, or the error. Interrupts are off.
 * Names appear and go all the time (a filesystem per mounted disk, one per
 * pack, a service that crashed): a program that could take one first would
 * get the requests meant for the real service. So system names are root's;
 * a user's program may only register names that start with '@' (the
 * desktop is "@desktop"), at most NAMES_PER_PROCESS of them, and never the
 * last NAMES_ROOT_RESERVE free slots: users cannot fill the table.
 */
static int64_t may_register(struct process *self, const char *name)
{
    const char is_root = (self->uid == RAT_ROOT_UID);
    if (!is_root && name[0] != '@')
        return RAT_EPERM;

    int owned_names = 0;
    int free_entry_count = 0;

    for (int i=0; i < MAX_NAMES; i++) {
        if (names[i].pid == 0)
            free_entry_count++;
        if (names[i].pid == self->pid) {
            owned_names++;

            if (owned_names >= NAMES_PER_PROCESS)
                return RAT_EFULL;
        }
    }
    
    if (!is_root && free_entry_count <= NAMES_ROOT_RESERVE)
        return RAT_EFULL;

    return 0;
}

int64_t ipc_register(struct process *self, uint64_t user_name)
{
    char name[RAT_NAME_MAX];
    int err = copy_name(user_name, name);
    if (err)
        return err;

    uint64_t flags = irq_save();
    int64_t allowed = may_register(self, name);
    if (allowed < 0) {
        irq_restore(flags);
        return allowed;
    }
    struct name_entry *free_slot = NULL;
    for (int i = 0; i < MAX_NAMES; i++) {
        if (names[i].pid && name_equal(names[i].name, name)) {
            irq_restore(flags);
            return RAT_EEXIST;
        }
        if (!names[i].pid && !free_slot)
            free_slot = &names[i];
    }
    if (!free_slot) {
        irq_restore(flags);
        return RAT_EFULL;
    }
    memcpy(free_slot->name, name, RAT_NAME_MAX);
    free_slot->pid = self->pid;
    irq_restore(flags);
    return 0;
}

int ipc_has_name(uint64_t pid)
{
    uint64_t flags = irq_save();
    int found = 0;
    for (int i = 0; i < MAX_NAMES && !found; i++)
        found = names[i].pid == pid;
    irq_restore(flags);
    return found;
}

int64_t ipc_lookup(uint64_t user_name)
{
    char name[RAT_NAME_MAX];
    int err = copy_name(user_name, name);
    if (err)
        return err;

    uint64_t flags = irq_save();
    for (int i = 0; i < MAX_NAMES; i++) {
        if (names[i].pid && name_equal(names[i].name, name)) {
            uint64_t pid = names[i].pid;
            irq_restore(flags);
            return (int64_t)pid;
        }
    }
    irq_restore(flags);
    return RAT_ENOENT;
}

/* If thread p is a client still queued on some server, unlink it from that
   queue. A thread that exits on its own is never left queued (it is blocked
   in the call), so only one ended with its process (killed, or another
   thread exited) reaches this -- but then the server's list would otherwise
   point at freed memory. */
static void unqueue_client(struct task *p)
{
    if (p->call.state != CALL_QUEUED || !p->call.server)
        return;
    struct ipc_server *s = &p->call.server->server;
    struct task *prev = NULL;
    for (struct task *c = s->queue_head; c; c = c->call.next_in_queue) {
        if (c == p) {
            if (prev)
                prev->call.next_in_queue = p->call.next_in_queue;
            else
                s->queue_head = p->call.next_in_queue;
            if (s->queue_tail == p)
                s->queue_tail = prev;
            break;
        }
        prev = c;
    }
    p->call.next_in_queue = NULL;
    p->call.state = CALL_NONE;
}

void ipc_process_exit(struct process *p)
{
    uint64_t flags = irq_save();
    for (struct task *t = p->threads; t; t = t->next_in_process)
        unqueue_client(t);
    for (int i = 0; i < MAX_NAMES; i++)
        if (names[i].pid == p->pid)
            names[i].pid = 0;
    process_for_each(fail_calls_to, p);
    p->server.queue_head = p->server.queue_tail = NULL;
    for (struct late_exit *l; (l = late_take(&p->mailbox)); )
        kfree(l);
    irq_restore(flags);
}

/* exec: the old program's threads but the caller end, and with them their
   calls. A call already accepted stays in the server's hands: it is
   marked over here, so its reply finds nobody (RAT_EPERM to the server)
   instead of being written into the new program's memory. As a server the
   old program is gone: its names go and its clients hear RAT_ENOPROC. */
void ipc_process_exec(struct process *p, struct task *caller)
{
    uint64_t flags = irq_save();
    for (struct task *t = p->threads; t; t = t->next_in_process) {
        if (t == caller)
            continue;
        unqueue_client(t);
        t->call.state = CALL_NONE;
        t->call.server = NULL;
    }
    for (int i = 0; i < MAX_NAMES; i++)
        if (names[i].pid == p->pid)
            names[i].pid = 0;
    process_for_each(fail_calls_to, p);
    p->server.queue_head = p->server.queue_tail = NULL;
    irq_restore(flags);
}
