/*
 * padtest - checks inputd's pad service (rat/pad.h) with a fake pad: padtest
 * is its driver (attach, feed, detach; it receives the rumble messages) and
 * its reader (list, state, watch) at once. Runs at boot as root; the last
 * checks are made as another user, who may not read the pads.
 *
 * And that inputd gives the keyboard to the display server alone.
 *
 * The user's settings (PAD_CONFIG): a dead zone, a calibration and a
 * mapping on the fake pad's model, read back through PAD_STATE and the
 * events, with PAD_RAWSTATE still giving what was fed.
 *
 * A real pad that can rumble (a VM with a pad handed to it) is made to
 * rumble for half a second: the way to its driver is checked too.
 */

#include "rat.h"
#include <rat/input.h>
#include <rat/pad.h>

static int failures, checks;
static int64_t input = -1;

static void check(int ok, const char *what)
{
    rat_printf("padtest: %s %s\n", ok ? "PASS" : "FAIL", what);
    checks++;
    if (!ok)
        failures++;
}

static int64_t call(const void *req, size_t len, void *reply, size_t rlen)
{
    int64_t n = sys_call((uint64_t)input, req, len, reply, rlen);
    if (n < (int64_t)sizeof(int64_t))
        return n < 0 ? n : RAT_EIO;
    return *(int64_t *)reply;
}

static int64_t simple(uint32_t op, uint32_t id)
{
    struct pad_request rq = { .op = op, .id = id };
    struct pad_reply r;
    return call(&rq, sizeof rq, &r, sizeof r);
}

/* The next message from inputd of this type, within ms; 0, or -1. */
static int wait_msg(uint64_t type, struct rat_message *msg, uint64_t ms)
{
    int64_t until = sys_clock() + (int64_t)ms * 1000000;
    for (;;) {
        int64_t left = (until - sys_clock()) / 1000000;
        if (left <= 0)
            return -1;
        if (sys_receive_timeout(msg, (uint64_t)left) < 0)
            return -1;
        if (msg->sender == (uint64_t)input && msg->type == type)
            return 0;
    }
}

static int attach(const char *name);

/* Let the events of a change go by: until none comes for 150 ms. */
static void settle(void)
{
    struct rat_message m;
    while (wait_msg(PAD_EVENT, &m, 150) == 0)
        ;
}

static int64_t configure(const struct pad_config *c)
{
    struct pad_reply r;
    int64_t st = call(c, sizeof *c, &r, sizeof r);
    settle();
    return st;
}

/* Feed a state, then read what programs get (STATE) and what was fed (RAWSTATE). */
static void feed_read(int id, const struct pad_raw *raw, struct pad_raw *out, struct pad_raw *fed)
{
    struct pad_feed f = { .op = PAD_FEED, .id = (uint32_t)id, .raw = *raw };
    struct pad_reply r;
    call(&f, sizeof f, &r, sizeof r);
    settle();
    struct pad_state s;
    struct pad_request q = { .op = PAD_STATE, .id = (uint32_t)id };
    memset(out, 0x55, sizeof *out);
    if (call(&q, sizeof q, &s, sizeof s) == 0)
        *out = s.raw;
    if (fed) {
        q.op = PAD_RAWSTATE;
        memset(fed, 0x55, sizeof *fed);
        if (call(&q, sizeof q, &s, sizeof s) == 0)
            *fed = s.raw;
    }
}

static void test_settings(int id)
{
    struct pad_config c = { .op = PAD_CONFIG, .vendor = 0x1234, .product = 0x5678 };
    struct pad_raw in = { .nbuttons = 11, .naxes = 6 }, out, fed;
    in.axis[PAD_AXIS_LT] = in.axis[PAD_AXIS_RT] = -32768;

    /* a dead zone of 20% on the left stick */
    c.deadzone[0] = 20;
    check(configure(&c) == 0, "settings: a dead zone of 20% on the left stick");
    in.axis[PAD_AXIS_LX] = 3000;
    feed_read(id, &in, &out, &fed);
    check(out.axis[PAD_AXIS_LX] == 0 && fed.axis[PAD_AXIS_LX] == 3000,
          "a stick a little off centre reads centred; RAWSTATE gives what was fed");
    in.axis[PAD_AXIS_LX] = 16384;
    feed_read(id, &in, &out, NULL);
    check(out.axis[PAD_AXIS_LX] > 12000 && out.axis[PAD_AXIS_LX] < 12600,
          "half way reads past the dead zone, stretched (about 12288)");
    in.axis[PAD_AXIS_LX] = 32767;
    in.axis[PAD_AXIS_RX] = 3000;
    feed_read(id, &in, &out, NULL);
    check(out.axis[PAD_AXIS_LX] == 32767 && out.axis[PAD_AXIS_RX] == 3000,
          "the edge still reads full; the right stick has none");

    /* a calibration of the left stick's X */
    c.deadzone[0] = 0;
    c.calibrated = 1u << PAD_AXIS_LX;
    c.cal[PAD_AXIS_LX] = (struct pad_cal){ .min = -20000, .center = 1000, .max = 20000 };
    check(configure(&c) == 0, "a calibration: X from -20000 to 20000, resting at 1000");
    int16_t want[3][2] = { { 20000, 32767 }, { 1000, 0 }, { -20000, -32768 } };
    int ok = 1;
    for (int i = 0; i < 3; i++) {
        in.axis[PAD_AXIS_LX] = want[i][0];
        feed_read(id, &in, &out, NULL);
        ok = ok && out.axis[PAD_AXIS_LX] == want[i][1];
    }
    check(ok, "its ends read full and its rest centred");

    /* a mapping: A and B swapped */
    c.calibrated = 0;
    rat_snprintf(c.map, sizeof c.map, "a:b1,b:b0,x:b2,y:b3,leftx:a0,lefty:a1,rightx:a2,"
                 "righty:a3,lefttrigger:a4,righttrigger:a5");
    check(configure(&c) == 0, "a mapping: A and B swapped");
    in.axis[PAD_AXIS_LX] = 0;
    in.buttons = PAD_A;
    feed_read(id, &in, &out, &fed);
    check(out.buttons == PAD_B && fed.buttons == PAD_A, "A pressed reads as B; RAWSTATE A");
    struct pad_feed f = { .op = PAD_FEED, .id = (uint32_t)id, .raw = in };
    struct pad_reply r;
    struct rat_message msg;
    const struct pad_event *ev = (const struct pad_event *)msg.data;
    f.raw.buttons = PAD_B;
    call(&f, sizeof f, &r, sizeof r);
    check(wait_msg(PAD_EVENT, &msg, 1000) == 0 && ev->raw.buttons == PAD_A,
          "a watcher gets the mapped state too");
    settle();

    /* a pad of that model plugged in later has them */
    int id3 = attach("padtest pad 3");
    settle();
    if (id3 >= 0) {
        feed_read(id3, &in, &out, NULL);
        check(out.buttons == PAD_B, "a pad of the same model plugged in later is mapped too");
        simple(PAD_DETACH, (uint32_t)id3);
        settle();
    } else {
        check(0, "attach a second pad");
    }

    /* what is refused, and back to the pad's own ways */
    struct pad_config bad = c;
    rat_snprintf(bad.map, sizeof bad.map, "a:q7");
    check(configure(&bad) == RAT_EINVAL, "a broken mapping is refused");
    bad = c;
    bad.deadzone[1] = 60;
    check(configure(&bad) == RAT_EINVAL, "a dead zone over 50% is refused");
    check(simple(PAD_CONFIG_CLEAR, 0) == 0, "all settings dropped");
    settle();
    feed_read(id, &in, &out, NULL);
    check(out.buttons == PAD_A, "A is A again");
}

/* The pad with this id in the list, or NULL. */
static const struct pad_info *listed(struct pad_list *l, int id)
{
    struct pad_request rq = { .op = PAD_LIST };
    if (call(&rq, sizeof rq, l, sizeof *l) < 0)
        return NULL;
    for (uint32_t i = 0; i < l->n && i < PADS_MAX; i++)
        if (l->pad[i].id == id)
            return &l->pad[i];
    return NULL;
}

static int attach(const char *name)
{
    struct pad_attach a = { .op = PAD_ATTACH, .driver_slot = 0x77,
                            .info = { .type = PAD_TYPE_HID,
                                      .flags = PAD_F_STANDARD | PAD_F_RUMBLE | PAD_F_HAT,
                                      .nbuttons = 11, .naxes = 6,
                                      .vendor = 0x1234, .product = 0x5678 } };
    rat_snprintf(a.info.name, sizeof a.info.name, "%s", name);
    struct pad_reply r;
    return (int)call(&a, sizeof a, &r, sizeof r);
}

/* INPUT_LISTEN: every key typed, passwords too, is the display server's. */
static int64_t listen(void)
{
    struct input_feed l = { .kind = INPUT_LISTEN };
    int64_t status;
    return call(&l, sizeof l, &status, sizeof status);
}

static void feed_shift(int pressed)
{
    struct input_feed k = { .kind = INPUT_FEED_KEY, .scancode = 0x2A, .pressed = (uint8_t)pressed };
    int64_t status;
    call(&k, sizeof k, &status, sizeof status);
}

static void test_listen(void)
{
    struct rat_message msg = { .type = 1 };     /* how it was once asked for */
    check(listen() == RAT_EBUSY, "the display server has the keyboard: not even root listens as well");
    sys_send((uint64_t)input, &msg);
    feed_shift(1);
    feed_shift(0);
    check(wait_msg(INPUT_KEY, &msg, 300) < 0, "a message does not get the keys either");
}

int main(void)
{
    input = sys_lookup("input");
    if (input < 0) {
        print("padtest: no input service\n");
        return 1;
    }
    static struct pad_list l;
    struct rat_message msg;
    const struct pad_event *ev = (const struct pad_event *)msg.data;

    test_listen();
    struct pad_request rq = { .op = PAD_LIST };
    check(call(&rq, sizeof rq, &l, sizeof l) == 0, "root may list the pads");
    check(simple(PAD_WATCH, 0) == 0, "watch them");

    /* a pad comes */
    int id = attach("padtest pad");
    check(id >= 0 && id < PADS_MAX, "a fake pad is attached");
    if (id < 0)
        goto out;
    check(wait_msg(PAD_EVENT, &msg, 1000) == 0 && ev->id == id && ev->what == PAD_EV_ATTACHED,
          "a watcher is told it came");
    {
        struct pad_request sq = { .op = PAD_STATE, .id = (uint32_t)id };
        struct pad_state st;
        check(call(&sq, sizeof sq, &st, sizeof st) == 0 && st.raw.axis[PAD_AXIS_LT] == -32768 &&
                  st.raw.axis[PAD_AXIS_RT] == -32768 && st.raw.axis[PAD_AXIS_LX] == 0,
              "before its first report it is at rest: triggers released, sticks centred");
    }
    const struct pad_info *p = listed(&l, id);
    check(p && !strcmp(p->name, "padtest pad") && p->vendor == 0x1234 && p->product == 0x5678 &&
              p->nbuttons == 11 && p->naxes == 6 && p->type == PAD_TYPE_HID,
          "it is listed: name, USB id, buttons, axes, type");
    uint32_t serial = p ? p->serial : 0;
    check(serial != 0, "it has a serial");

    /* its state */
    struct pad_feed f = { .op = PAD_FEED, .id = (uint32_t)id };
    f.raw.buttons = PAD_A | PAD_START;
    f.raw.axis[PAD_AXIS_LX] = -32768;
    f.raw.axis[PAD_AXIS_RT] = 32767;
    f.raw.hat = PAD_HAT_UP | PAD_HAT_LEFT;
    f.raw.nbuttons = 11;
    f.raw.naxes = 6;
    struct pad_reply r;
    check(call(&f, sizeof f, &r, sizeof r) == 0, "the driver feeds a state");
    check(wait_msg(PAD_EVENT, &msg, 1000) == 0 && ev->id == id && ev->what == PAD_EV_STATE &&
              ev->serial == serial && !memcmp(&ev->raw, &f.raw, sizeof f.raw),
          "the watcher gets the state");
    struct pad_state s;
    struct pad_request sq = { .op = PAD_STATE, .id = (uint32_t)id };
    check(call(&sq, sizeof sq, &s, sizeof s) == 0 && !memcmp(&s.raw, &f.raw, sizeof f.raw) &&
              s.serial == serial,
          "PAD_STATE gives the same state");
    f.id = (uint32_t)(id + 1) % PADS_MAX;
    check(call(&f, sizeof f, &r, sizeof r) == RAT_ENOENT, "a feed for a pad not attached: ENOENT");
    f.id = (uint32_t)id;

    /* rumble: to the driver (us), and stopped by inputd after the time */
    struct pad_rumble rr = { .op = PAD_RUMBLE, .id = (uint32_t)id, .strong = 40000, .weak = 20000,
                             .ms = 200 };
    int64_t t0 = sys_clock();
    check(call(&rr, sizeof rr, &r, sizeof r) == 0, "rumble is asked for");
    const struct pad_rumble_msg *rm = (const struct pad_rumble_msg *)msg.data;
    check(wait_msg(PAD_MSG_RUMBLE, &msg, 1000) == 0 && rm->driver_slot == 0x77 &&
              rm->strong == 40000 && rm->weak == 20000,
          "the driver is told: its slot, both motors");
    int stopped = wait_msg(PAD_MSG_RUMBLE, &msg, 2000) == 0 && rm->strong == 0 && rm->weak == 0;
    int64_t took = (sys_clock() - t0) / 1000000;
    check(stopped && took >= 150 && took < 1500, "and told to stop when the time is up");
    rr.id = (uint32_t)(id + 1) % PADS_MAX;
    check(call(&rr, sizeof rr, &r, sizeof r) == RAT_ENOENT, "rumble on no pad: ENOENT");

    test_settings(id);

    /* it goes */
    check(simple(PAD_DETACH, (uint32_t)id) == 0, "the driver detaches it");
    check(wait_msg(PAD_EVENT, &msg, 1000) == 0 && ev->id == id && ev->what == PAD_EV_DETACHED &&
              ev->raw.buttons == 0,
          "the watcher is told it went, all released");
    check(call(&sq, sizeof sq, &s, sizeof s) == RAT_ENOENT, "its state is gone");
    check(!listed(&l, id), "it is no longer listed");

    /* again: a new serial; and no events after unwatch */
    int id2 = attach("padtest pad 2");
    p = id2 >= 0 ? listed(&l, id2) : NULL;
    check(p && p->serial != serial, "plugged in again: a new serial");
    wait_msg(PAD_EVENT, &msg, 500);                     /* its ATTACHED */
    check(simple(PAD_UNWATCH, 0) == 0, "unwatch");
    f.id = (uint32_t)id2;
    f.raw.buttons = PAD_B;
    call(&f, sizeof f, &r, sizeof r);
    check(wait_msg(PAD_EVENT, &msg, 300) < 0, "no events after unwatch");
    check(simple(PAD_DETACH, (uint32_t)id2) == 0, "detach it");

    /* a real pad, if there is one that can rumble */
    struct pad_request lq = { .op = PAD_LIST };
    if (call(&lq, sizeof lq, &l, sizeof l) == 0)
        for (uint32_t i = 0; i < l.n && i < PADS_MAX; i++)
            if (l.pad[i].flags & PAD_F_RUMBLE) {
                struct pad_rumble real = { .op = PAD_RUMBLE, .id = l.pad[i].id, .strong = 30000,
                                           .weak = 30000, .ms = 500 };
                rat_printf("padtest: a real pad: '%s' (%04x:%04x), rumbling it for 0.5 s\n",
                           l.pad[i].name, l.pad[i].vendor, l.pad[i].product);
                check(call(&real, sizeof real, &r, sizeof r) == 0, "a real pad rumbles");
                sys_sleep(700);
                break;
            }

    /* another user: not at the screen, not root */
    if (sys_setcred(4242, 4242) == 0) {
        check(call(&rq, sizeof rq, &l, sizeof l) == RAT_EPERM, "another user may not list them");
        check(simple(PAD_WATCH, 0) == RAT_EPERM, "nor watch them");
        check(listen() == RAT_EPERM, "nor listen to the keyboard");
        check(attach("intruder") == RAT_EPERM, "nor attach a pad");
        check(simple(PAD_DETACH, 0) == RAT_EPERM, "nor detach one");
        check(simple(PAD_CONFIG_CLEAR, 0) == RAT_EPERM, "nor change the settings");
    } else {
        check(0, "become user 4242");
    }

out:
    rat_printf("padtest: %s (%d checks, %d failures)\n", failures ? "FAILED" : "all passed",
               checks, failures);
    return failures ? 1 : 0;
}
