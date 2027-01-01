#pragma once

#include <stdint.h>
#include <rat/abi.h>
#include "waitq.h"

/* Message passing between processes, and the service name registry. */

/* A mailbox holds MAILBOX_SIZE messages, but other processes may fill
   only MAILBOX_USER_MAX of them: the rest is kept for the kernel's own
   notices (RAT_MSG_IRQ, RAT_MSG_EXITED), which must never be dropped
   because somebody sent junk. The last places are for IRQ notices alone: a
   driver has at most one waiting per line. Any number of processes can end
   at once, though, so exit notices without a place wait in a list. */
#define MAILBOX_SIZE 32
#define MAILBOX_USER_MAX 16
#define MAILBOX_IRQ_ONLY 6

struct task;
struct process;

/* A ring buffer of messages waiting for one process. */
struct mailbox {
    struct rat_message messages[MAILBOX_SIZE];
    uint32_t head;              /* oldest message */
    uint32_t count;
    struct waitq waiters;       /* threads blocked in receive */
    struct late_exit *late, *late_last;     /* exit notices without a place, oldest first */
};

enum call_state {
    CALL_NONE,          /* not in a call */
    CALL_QUEUED,        /* waiting in the server's queue */
    CALL_ACCEPTED,      /* the server took the request, the reply is pending */
    CALL_DONE,          /* the result is in, the client may continue */
};

/* A thread as a client: the one call it is blocked in (struct task). The
   buffers are addresses in the client's address space, checked when it
   called -- but another thread of the client may unmap them meanwhile, so
   copies into and out of them can still fail (RAT_EFAULT to the client). */
struct ipc_call {
    enum call_state state;
    struct process *server;
    uint64_t request, request_len;
    uint64_t reply, reply_len;
    int64_t result;
    struct task *next_in_queue;     /* in the server's queue */
    uint64_t accepted;              /* CALL_ACCEPTED: when (a running count) */
    int cancel_sent;                /* a signal came: the server was told
                                       (RAT_MSG_CANCEL), once */
};

/* A process as a server: calling threads waiting to be accepted, oldest
   first, and its own threads blocked in accept. */
struct ipc_server {
    struct task *queue_head, *queue_tail;
    struct waitq waiters;           /* key ACCEPT_WAIT_CALLS or _MESSAGES */
};

/* System calls. User pointers are checked here. */
int64_t ipc_send(struct process *from, uint64_t to_pid, uint64_t user_message);
int64_t ipc_receive(struct process *self, uint64_t user_message, uint64_t timeout_ms);

/* A message from the kernel itself (sender RAT_KERNEL_PID). Safe to call
   from interrupt handlers; returns RAT_EFULL instead of waiting. */
int64_t ipc_send_from_kernel(struct process *to, uint64_t type,
                             const void *data, uint64_t len);
int64_t ipc_call(struct process *self, uint64_t server_pid, uint64_t user_call);
int64_t ipc_accept(struct process *self, uint64_t user_accept);
int64_t ipc_reply(struct process *self, uint64_t client_pid, uint64_t user_reply);
int64_t ipc_register(struct process *self, uint64_t user_name);
int64_t ipc_lookup(uint64_t user_name);
/* Has process pid registered a name? (The boot waits for the storage
   drivers: each registers its disk's name, or ends.) */
int ipc_has_name(uint64_t pid);

/* A process is going away: drop its names from the registry, and fail the
   calls of every client waiting for it as a server. */
void ipc_process_exit(struct process *p);

/* exec: the calls of p's threads other than `caller` are over (they end),
   and so is p as a server. */
struct task;
void ipc_process_exec(struct process *p, struct task *caller);
