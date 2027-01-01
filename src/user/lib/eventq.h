#pragma once

/*
 * eventq - window events for programs that are slow to take them.
 *
 * A process's mailbox has room for 16 messages from others. The display
 * server sends each mouse movement as a message, so a program busy for a
 * moment has a full mailbox, and the click that came next used to be lost.
 * Events that find no room wait here, in their order, and movements that
 * wait are joined into one.
 */

#include <stdint.h>
#include <rat/abi.h>

#define EVENTQ_MAX  256     /* waiting, for all programs together */
#define EVENTQ_EACH 64      /* ... and for one: a program that hangs */

struct eventq {
    struct { uint64_t to; struct rat_message msg; } e[EVENTQ_MAX];
    int n;
    int64_t (*send)(uint64_t to, struct rat_message *msg);
};

/* Send msg to process `to`, now or as soon as there is room. */
void eventq_send(struct eventq *q, uint64_t to, const struct rat_message *msg);

/* Send what waits and fits. Returns how many still wait: then call again
   soon (EVENTQ_RETRY_MS). */
int eventq_flush(struct eventq *q);
#define EVENTQ_RETRY_MS 10

/* Process `to` has ended. */
void eventq_forget(struct eventq *q, uint64_t to);
