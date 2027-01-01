#pragma once

#include <stdint.h>

/*
 * A wait queue: the tasks blocked waiting for one thing (a mailbox to get a
 * message, a server to get a call, a futex word to change). Before threads,
 * one pointer was enough -- only a process's single task could wait there.
 * With threads any of a process's tasks may, so each place keeps a list.
 *
 * A task is on at most one queue at a time (struct task: wq, wq_next). The
 * functions are in sched.c; call them with interrupts off.
 */

struct task;

struct waitq {
    struct task *head;          /* oldest first */
};
