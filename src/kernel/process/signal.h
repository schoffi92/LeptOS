#pragma once

#include <stdint.h>
#include <rat/signal.h>

/* Signals between processes (signal.c, docs/signals.md). */

struct process;
struct task;
struct interrupt_frame;

/* Send sig to process p (thread: to that thread of it, else whichever does
   not block it). from: the sender, or NULL for the kernel; info: what the
   handler is told (NULL: SI_USER from `from`). The default actions happen
   here: ending p (as SYS_KILL does, in the caller's context), stopping or
   continuing it; a caught signal waits until the thread returns to user
   mode, interrupting an interruptible wait. May not return if p is the
   caller's own process and the signal ends it. */
int64_t signal_send(struct process *from, struct process *p, int sig, struct task *thread,
                    const struct rat_siginfo *info);

/* A signal t should act on now: pending (for it or its process) and not
   blocked by it. Interrupts off. */
int signal_deliverable(struct task *t);

/* On every return to user mode (isr.c): stop while the process is
   stopped, take the signals not blocked, run the default action or set
   up the handler's frame. */
void signal_return_to_user(struct interrupt_frame *f);

/* A CPU fault in user mode: 1 if the program has a handler for its signal
   (now set up in f), 0 if it must be ended (signal_fault_sig says with
   which signal). */
int signal_fault(struct interrupt_frame *f, uint64_t vector, uint64_t addr);
int signal_fault_sig(uint64_t vector);

/* The new process gets the ignored signals of its parent and the blocked
   set of the thread that spawned it (fork + exec, as POSIX has it). */
void signal_inherit(struct process *child, struct process *parent);

/* exec: caught signals go back to their default actions, ignored ones
   stay ignored; the blocked set and pending signals stay (POSIX). t is
   the thread that goes on. */
void signal_exec(struct process *p, struct task *t);

/* Signals waiting for process p that thread `except` will not take (it
   is ending, or has just blocked them): wake another thread for them.
   Interrupts off. */
void signal_repost(struct process *p, struct task *except);

/* A child of p ended, stopped or continued: SIGCHLD (unless the parent
   said otherwise). status: as wait reports it. */
void signal_child_event(struct process *child, int stopped_or_continued);

/* The wait status of a process that ended (rat/abi.h, RAT_WAIT_STATUS). */
uint32_t signal_wait_status(const struct process *p);
/* Does it ignore SIGCHLD on purpose, or have SA_NOCLDWAIT? */
int signal_children_unwanted(const struct process *p);

/* System calls. */
int64_t signal_sys_action(struct process *self, uint64_t sig, uint64_t user_new, uint64_t user_old);
int64_t signal_sys_procmask(uint64_t how, uint64_t set);
int64_t signal_sys_pending(void);
int64_t signal_sys_suspend(uint64_t set);
int64_t signal_sys_return(struct interrupt_frame *f);
int64_t signal_sys_send(struct process *self, uint64_t pid, uint64_t sig);
int64_t signal_sys_itimer(struct process *self, uint64_t user_new, uint64_t user_old);
int64_t signal_sys_tkill(struct process *self, uint64_t tid, uint64_t sig);
int64_t signal_sys_wait(uint64_t set, uint64_t user_info, uint64_t timeout_ms);
/* sigaltstack: f is the caller's, to see whether it is on the stack now. */
int64_t signal_sys_altstack(const struct interrupt_frame *f, uint64_t user_new, uint64_t user_old);

/* From the timer interrupt: fire the interval timers that are due. */
void signal_tick(void);

/* The process ends: its timer slot is free again. */
void signal_process_exit(struct process *p);
