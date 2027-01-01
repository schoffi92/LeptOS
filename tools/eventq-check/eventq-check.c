/*
 * eventq-check - events for slow programs (src/user/lib/eventq.c), on the
 * build machine: make eventq-check.
 */
#include <stdio.h>
#include "../../src/user/lib/eventq.c"

static int checks, failed;

static void is(const char *what, long got, long want)
{
    checks++;
    if (got != want) {
        failed++;
        printf("FAIL %s: got %ld, want %ld\n", what, got, want);
    }
}

/* Two programs' mailboxes, 16 places each. */
#define ROOM 16
static struct rat_message box[2][ROOM];
static int count[2];

static int64_t put(uint64_t to, struct rat_message *m)
{
    if (to > 1)
        return RAT_ENOPROC;
    if (count[to] == ROOM)
        return RAT_EFULL;
    box[to][count[to]++] = *m;
    return 0;
}

static struct eventq q = { .send = put };

static void mouse(uint64_t to, int kind, int x, int dx, int buttons)
{
    struct win_mouse_event e = { .window = 7, .x = (int16_t)x, .kind = (uint8_t)kind,
                                 .buttons = (uint8_t)buttons, .dx = (int16_t)dx };
    struct rat_message m = { .type = WIN_EVENT_MOUSE };
    memcpy(m.data, &e, sizeof e);
    eventq_send(&q, to, &m);
}

static struct win_mouse_event at(int to, int i)
{
    struct win_mouse_event e;
    memcpy(&e, box[to][i].data, sizeof e);
    return e;
}

int main(void)
{
    /* The fault this is for: a sweep over a busy program, then a click. */
    for (int i = 1; i <= 100; i++)
        mouse(0, WIN_MOUSE_MOVE, i, 1, 0);
    mouse(0, WIN_MOUSE_PRESS, 100, 0, 1);
    mouse(0, WIN_MOUSE_RELEASE, 100, 0, 0);
    is("the mailbox is full", count[0], ROOM);
    is("the other movements are one, then the click", q.n, 3);
    is("nothing fits yet", eventq_flush(&q), 3);

    mouse(1, WIN_MOUSE_PRESS, 5, 0, 1);
    is("another program gets its click at once", count[1], 1);

    count[0] = 0;                           /* it woke up */
    is("now everything goes", eventq_flush(&q), 0);
    is("three events", count[0], 3);
    is("the movement ends where the mouse is", at(0, 0).x, 100);
    is("and is as long as all of them", at(0, 0).dx, 100 - ROOM);
    is("the press", at(0, 1).kind, WIN_MOUSE_PRESS);
    is("the release after it", at(0, 2).kind, WIN_MOUSE_RELEASE);

    /* Order: with room again but events waiting, a new one goes behind. */
    count[0] = ROOM;
    mouse(0, WIN_MOUSE_PRESS, 1, 0, 1);
    count[0] = 0;
    mouse(0, WIN_MOUSE_RELEASE, 1, 0, 0);
    is("a later event does not overtake", count[0], 0);
    eventq_flush(&q);
    is("press first", at(0, 0).kind, WIN_MOUSE_PRESS);
    is("then release", at(0, 1).kind, WIN_MOUSE_RELEASE);

    /* Movements with a button down and without stay apart. */
    count[0] = ROOM;
    mouse(0, WIN_MOUSE_MOVE, 1, 1, 0);
    mouse(0, WIN_MOUSE_MOVE, 2, 1, 1);
    is("a drag is not joined to a plain movement", q.n, 2);
    eventq_forget(&q, 0);
    is("an ended program's events go", q.n, 0);

    /* A program that hangs: a bounded number, and the others unharmed. */
    for (int i = 0; i < 1000; i++)
        mouse(0, i % 2 ? WIN_MOUSE_RELEASE : WIN_MOUSE_PRESS, 1, 0, !(i % 2));
    is("at most EVENTQ_EACH wait for one", q.n, EVENTQ_EACH);
    count[1] = ROOM;
    mouse(1, WIN_MOUSE_PRESS, 1, 0, 1);
    is("room for another program's", q.n, EVENTQ_EACH + 1);
    count[1] = 0;
    is("which is sent past the one that hangs", eventq_flush(&q), EVENTQ_EACH);
    is("and arrives", count[1], 1);

    mouse(9, WIN_MOUSE_PRESS, 1, 0, 1);
    is("nobody there: nothing waits", q.n, EVENTQ_EACH);

    printf("eventq-check: %d checks, %d failed\n", checks, failed);
    return failed != 0;
}
