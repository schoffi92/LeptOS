#include "klog.h"
#include "hardware/cpu.h"
#include "process/ipc.h"
#include <rat/abi.h>

static char ring[KLOG_SIZE];
static uint64_t total;          /* bytes written since boot = next offset */

static struct process *subscriber;
static int notified;            /* a RAT_MSG_KLOG is waiting to be acted on */
static int notify_off;

/* Called by kprintf with interrupts off. */
void klog_putc(char c)
{
    ring[total % KLOG_SIZE] = c;
    total++;
}

uint64_t klog_total(void)
{
    return total;
}

uint64_t klog_read(uint64_t offset, char *out, uint64_t len,
                   uint64_t *next, uint64_t *lost)
{
    uint64_t flags = irq_save();

    uint64_t oldest = total > KLOG_SIZE ? total - KLOG_SIZE : 0;
    *lost = 0;
    if (offset < oldest) {
        *lost = oldest - offset;        /* overwritten before anyone read them */
        offset = oldest;
    }
    if (offset > total)
        offset = total;

    uint64_t n = total - offset;
    if (n > len)
        n = len;
    for (uint64_t i = 0; i < n; i++)
        out[i] = ring[(offset + i) % KLOG_SIZE];
    *next = offset + n;

    irq_restore(flags);
    return n;
}

int klog_subscribe(struct process *p)
{
    uint64_t flags = irq_save();
    if (subscriber) {
        irq_restore(flags);
        return RAT_EEXIST;
    }
    subscriber = p;
    notified = 0;
    irq_restore(flags);
    return 0;
}

/*
 * The subscriber is about to read: the next new text deserves a new notice.
 * Clearing the flag *before* the read means text that arrives during the
 * read triggers another notice: at worst the subscriber wakes once more and
 * finds nothing new, but it can never miss text.
 */
void klog_reader_caught_up(struct process *reader)
{
    if (reader == subscriber)
        notified = 0;
}

/* Runs at the end of every kprintf, possibly inside an interrupt handler:
   ipc_send_from_kernel never blocks and never switches tasks. */
void klog_notify(void)
{
    if (!subscriber || notified || notify_off)
        return;
    notified = 1;
    if (ipc_send_from_kernel(subscriber, RAT_MSG_KLOG, 0, 0) < 0)
        notified = 0;                   /* mailbox full: try again next time */
}

void klog_stop_notify(void)
{
    notify_off = 1;
}

void klog_process_exit(struct process *p)
{
    uint64_t flags = irq_save();
    if (subscriber == p)
        subscriber = 0;
    irq_restore(flags);
}
