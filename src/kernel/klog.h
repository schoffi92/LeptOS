#pragma once

#include <stdint.h>

/*
 * Kernel log: everything the kernel prints with kprintf, kept in a ring
 * buffer so programs (the journal, the log service) can read it later.
 * When the buffer is full, the oldest bytes are overwritten.
 *
 * Positions are byte offsets counted from the start of the boot. They only
 * grow, so a reader can remember where it stopped, and can tell when the
 * bytes it wanted have already been overwritten.
 */

#define KLOG_SIZE (64 * 1024)

struct process;

void klog_putc(char c);

/* Copy up to `len` bytes starting at `offset`. Returns the number of bytes
   copied and sets *next to the offset after them. If the bytes at `offset`
   are gone, reading starts at the oldest byte still there and *lost says
   how many were skipped. */
uint64_t klog_read(uint64_t offset, char *out, uint64_t len,
                   uint64_t *next, uint64_t *lost);

/* The offset after the last byte written (for reading the tail). */
uint64_t klog_total(void);

/*
 * One process (the log service) can subscribe: after new log text, it gets
 * a RAT_MSG_KLOG message from the kernel. At most one is outstanding: the
 * next comes only after the subscriber has called klog_read again.
 */
int klog_subscribe(struct process *p);
void klog_reader_caught_up(struct process *reader);   /* from sys_klog_read */
void klog_notify(void);                                /* end of each kprintf */
void klog_stop_notify(void);                           /* panic: no more IPC */
void klog_process_exit(struct process *p);
