/*
 * pads.c - inputd's pad service (rat/pad.h): the table of pads plugged in,
 * fed by their drivers, read and watched by programs.
 *
 * Who may read the pads: root, and the user at the screen (the display
 * server says who: WIN_SESSION, asked at most once a second). A user who
 * is logged in over the network, or a program of another user, may not:
 * a pad is like the keyboard, it belongs to whoever sits there.
 *
 * Rumble: a program asks; inputd sends the pad's driver a PAD_MSG_RUMBLE
 * message (never a call: the driver calls inputd to feed it, and two
 * services calling each other could wait for each other forever), and
 * when the time asked for is up, another one with both motors at 0.
 *
 * Settings (PAD_CONFIG): the user's, for a model of pad. Each pad keeps
 * what its driver fed (raw) and what programs read (out): raw with each
 * calibrated axis stretched to its full range, through the mapping if
 * there is one, then the sticks' dead zones. A model's settings apply to
 * the pads plugged in at once, and to those plugged in later.
 */

#include "rat.h"
#include "session.h"
#include <rat/pad.h>
#include <rat/window.h>
#include "pads.h"
#include "padmap.h"

#define WATCHERS 8
#define RUMBLE_MAX_MS 10000

static struct pad {
    int used;
    struct pad_info info;
    struct pad_raw raw;         /* as the driver fed it */
    struct pad_raw out;         /* with the settings: what programs read */
    uint8_t base_flags, base_type;  /* the driver's, before any mapping */
    int conf;                   /* its settings in confs[], or -1 */
    uint64_t driver;            /* the driver's pid */
    uint32_t driver_slot;
    int64_t rumble_until;       /* sys_clock ns; 0: not rumbling */
} pads[PADS_MAX];

/* The settings, one per model (vendor and product). */
static struct conf {
    int used;
    struct pad_config c;
    struct padmap map;
    int has_map;
} confs[PADS_MAX];

static uint64_t watchers[WATCHERS];
static int nwatchers;
static uint32_t next_serial = 1;

/* ---- who may ---- */

static uint32_t session_uid_cached = WIN_NO_SESSION;
static int64_t session_asked;

static int may_read(uint32_t uid)
{
    if (uid == RAT_ROOT_UID)
        return 1;
    int64_t now = sys_clock();
    if (!session_asked || now - session_asked > 1000000000LL) {
        uint32_t gid;
        session_user(&session_uid_cached, &gid);
        session_asked = now;
    }
    return session_uid_cached != WIN_NO_SESSION && uid == session_uid_cached;
}

/* ---- settings ---- */

static int32_t isqrt(int64_t v)
{
    int64_t r = 0, bit = (int64_t)1 << 40;
    while (bit > v)
        bit >>= 2;
    while (bit) {
        if (v >= r + bit) {
            v -= r + bit;
            r = (r >> 1) + bit;
        } else {
            r >>= 1;
        }
        bit >>= 2;
    }
    return (int32_t)r;
}

static int16_t clamp16(int64_t v)
{
    return (int16_t)(v < -32768 ? -32768 : v > 32767 ? 32767 : v);
}

/* A raw axis value through its calibration. */
static int16_t calibrate(int v, const struct pad_cal *c)
{
    int lo = c->min, mid = c->center, hi = c->max;
    if (hi - lo < 1000 || mid < lo || mid > hi)
        return (int16_t)v;              /* not a usable calibration */
    if (mid - lo < (hi - lo) / 10)      /* rests at its low end: a trigger */
        return clamp16(-32768 + (int64_t)(v - lo) * 65535 / (hi - lo));
    if (hi - mid < (hi - lo) / 10)      /* ... or its high end */
        return clamp16(32767 - (int64_t)(hi - v) * 65535 / (hi - lo));
    if (v >= mid)
        return clamp16((int64_t)(v - mid) * 32767 / (hi - mid));
    return clamp16((int64_t)(v - mid) * 32768 / (mid - lo));
}

/* A stick's dead zone, round: inside it the stick reads centred, and
   outside, the rest of the way is stretched so the edge still reads full. */
static void deadzone(int16_t *x, int16_t *y, int pct)
{
    if (pct <= 0)
        return;
    int64_t dz = (int64_t)pct * 32767 / 100;
    int64_t mag = isqrt((int64_t)*x * *x + (int64_t)*y * *y);
    if (mag <= dz) {
        *x = *y = 0;
        return;
    }
    int64_t want = (mag - dz) * 32767 / (32767 - dz);
    if (want > 32767)
        want = 32767;
    *x = clamp16(*x * want / mag);
    *y = clamp16(*y * want / mag);
}

/* What programs read, from what the driver fed and the pad's settings. */
static void process(struct pad *p)
{
    struct pad_raw r = p->raw;
    const struct conf *c = p->conf >= 0 ? &confs[p->conf] : NULL;
    if (c) {
        for (int a = 0; a < PAD_RAW_AXES; a++)
            if (c->c.calibrated & (1u << a))
                r.axis[a] = calibrate(r.axis[a], &c->c.cal[a]);
        if (c->has_map) {
            struct pad_raw m;
            padmap_apply(&c->map, &r, &m);
            r = m;
        }
        if (p->info.flags & PAD_F_STANDARD) {
            deadzone(&r.axis[PAD_AXIS_LX], &r.axis[PAD_AXIS_LY], c->c.deadzone[0]);
            deadzone(&r.axis[PAD_AXIS_RX], &r.axis[PAD_AXIS_RY], c->c.deadzone[1]);
        }
    }
    p->out = r;
}

/* Find pad p's settings, and what they make of it: a mapping makes it
   standard (a HID pad a "mapped" one). */
static void configure(struct pad *p)
{
    p->conf = -1;
    for (int i = 0; i < PADS_MAX; i++)
        if (confs[i].used && confs[i].c.vendor == p->info.vendor &&
            confs[i].c.product == p->info.product)
            p->conf = i;
    p->info.flags = p->base_flags;
    p->info.type = p->base_type;
    p->info.nbuttons = p->raw.nbuttons;
    p->info.naxes = p->raw.naxes;
    if (p->conf >= 0 && confs[p->conf].has_map) {
        p->info.flags |= PAD_F_STANDARD | PAD_F_HAT;
        p->info.nbuttons = PADMAP_BUTTONS;
        p->info.naxes = PADMAP_AXES;
        if (!(p->base_flags & PAD_F_STANDARD))
            p->info.type = PAD_TYPE_MAPPED;
    }
    process(p);
}

/* ---- watchers ---- */

static void tell(int id, int what)
{
    struct rat_message msg = { .type = PAD_EVENT };
    struct pad_event *ev = (struct pad_event *)msg.data;
    _Static_assert(sizeof(struct pad_event) <= RAT_MESSAGE_DATA, "pad_event must fit a message");
    ev->id = (uint8_t)id;
    ev->what = (uint8_t)what;
    ev->serial = pads[id].info.serial;
    ev->raw = pads[id].out;
    for (int i = 0; i < nwatchers; i++)
        if (sys_send(watchers[i], &msg) == RAT_ENOPROC) {
            watchers[i--] = watchers[--nwatchers];      /* it has ended */
        }
}

static int64_t watch(uint64_t pid, int on)
{
    for (int i = 0; i < nwatchers; i++)
        if (watchers[i] == pid) {
            if (!on)
                watchers[i] = watchers[--nwatchers];
            return 0;
        }
    if (!on)
        return 0;
    if (nwatchers == WATCHERS)
        return RAT_EFULL;
    watchers[nwatchers++] = pid;
    return 0;
}

/* ---- rumble ---- */

static void rumble_send(struct pad *p, uint16_t strong, uint16_t weak)
{
    struct rat_message msg = { .type = PAD_MSG_RUMBLE };
    struct pad_rumble_msg *r = (struct pad_rumble_msg *)msg.data;
    r->driver_slot = p->driver_slot;
    r->strong = strong;
    r->weak = weak;
    sys_send(p->driver, &msg);
}

uint64_t pads_tick(void)
{
    int64_t now = sys_clock(), next = 0;
    for (int i = 0; i < PADS_MAX; i++) {
        struct pad *p = &pads[i];
        if (!p->used || !p->rumble_until)
            continue;
        if (now >= p->rumble_until) {
            p->rumble_until = 0;
            rumble_send(p, 0, 0);
        } else if (!next || p->rumble_until < next) {
            next = p->rumble_until;
        }
    }
    if (!next)
        return 0;
    int64_t ms = (next - now) / 1000000;
    return ms < 1 ? 1 : (uint64_t)ms;
}

/* Every pad looks again for its settings, and its watchers are told. */
static void reconfigure(void)
{
    for (int i = 0; i < PADS_MAX; i++)
        if (pads[i].used) {
            configure(&pads[i]);
            tell(i, PAD_EV_STATE);
        }
}

static int64_t set_config(const void *req, uint64_t len)
{
    const struct pad_config *c = req;
    if (len < sizeof *c || c->deadzone[0] > PAD_DEADZONE_MAX || c->deadzone[1] > PAD_DEADZONE_MAX)
        return RAT_EINVAL;
    size_t n = 0;
    while (n < sizeof c->map && c->map[n])
        n++;
    if (n == sizeof c->map)
        return RAT_EINVAL;              /* no end to the mapping */
    struct padmap map;
    memset(&map, 0, sizeof map);
    int has_map = c->map[0] != 0;
    if (has_map && padmap_parse(c->map, &map) < 0)
        return RAT_EINVAL;
    int at = -1, empty = -1;
    for (int i = 0; i < PADS_MAX; i++) {
        if (confs[i].used && confs[i].c.vendor == c->vendor && confs[i].c.product == c->product)
            at = i;
        else if (!confs[i].used && empty < 0)
            empty = i;
    }
    int nothing = !c->deadzone[0] && !c->deadzone[1] && !c->calibrated && !has_map;
    if (nothing) {                      /* the pad's own ways again */
        if (at >= 0)
            confs[at].used = 0;
    } else {
        if (at < 0)
            at = empty;
        if (at < 0)
            return RAT_EFULL;
        confs[at].used = 1;
        confs[at].c = *c;
        confs[at].map = map;
        confs[at].has_map = has_map;
    }
    reconfigure();
    return 0;
}

static int64_t clear_config(void)
{
    for (int i = 0; i < PADS_MAX; i++)
        confs[i].used = 0;
    reconfigure();
    return 0;
}

/* ---- the calls ---- */

static void reply_status(uint64_t client, int64_t status)
{
    struct pad_reply r = { .status = status };
    sys_reply(client, &r, sizeof r);
}

static int valid(uint32_t id)
{
    return id < PADS_MAX && pads[id].used;
}

void pads_call(uint64_t client, uint32_t uid, const void *req, uint64_t len)
{
    uint32_t op = *(const uint32_t *)req;
    const struct pad_request *rq = req;

    if (op == PAD_ATTACH || op == PAD_FEED || op == PAD_DETACH) {
        if (uid != RAT_ROOT_UID) {
            reply_status(client, RAT_EPERM);
            return;
        }
        if (op == PAD_ATTACH) {
            const struct pad_attach *a = req;
            if (len < sizeof *a) {
                reply_status(client, RAT_EINVAL);
                return;
            }
            int id = -1;
            for (int i = 0; i < PADS_MAX && id < 0; i++)
                if (!pads[i].used)
                    id = i;
            if (id < 0) {
                reply_status(client, RAT_EFULL);
                return;
            }
            struct pad *p = &pads[id];
            memset(p, 0, sizeof *p);
            p->used = 1;
            p->info = a->info;
            p->info.id = (uint8_t)id;
            p->info.serial = next_serial++;
            p->info.name[PAD_NAME_MAX - 1] = '\0';
            p->raw.nbuttons = p->info.nbuttons;
            p->raw.naxes = p->info.naxes;
            /* Until the pad's first report: at rest. A standard pad's
               triggers rest at -32768, not in the middle of their range. */
            if ((p->info.flags & PAD_F_STANDARD) && p->info.naxes > PAD_AXIS_RT)
                p->raw.axis[PAD_AXIS_LT] = p->raw.axis[PAD_AXIS_RT] = -32768;
            p->base_flags = p->info.flags;
            p->base_type = p->info.type;
            configure(p);
            p->driver = client;
            p->driver_slot = a->driver_slot;
            rat_printf("inputd: pad %d: '%s' (%04x:%04x)\n", id, p->info.name,
                       p->info.vendor, p->info.product);
            reply_status(client, id);
            tell(id, PAD_EV_ATTACHED);
            return;
        }
        if (len < sizeof *rq || !valid(rq->id) || pads[rq->id].driver != client) {
            reply_status(client, len < sizeof *rq ? RAT_EINVAL : RAT_ENOENT);
            return;
        }
        struct pad *p = &pads[rq->id];
        if (op == PAD_FEED) {
            const struct pad_feed *f = req;
            if (len < sizeof *f) {
                reply_status(client, RAT_EINVAL);
                return;
            }
            p->raw = f->raw;
            process(p);
            reply_status(client, 0);
            tell((int)rq->id, PAD_EV_STATE);
            return;
        }
        rat_printf("inputd: pad %u gone\n", rq->id);   /* PAD_DETACH */
        memset(&p->raw, 0, sizeof p->raw);
        memset(&p->out, 0, sizeof p->out);
        reply_status(client, 0);
        tell((int)rq->id, PAD_EV_DETACHED);
        p->used = 0;
        return;
    }

    if (len < sizeof *rq) {
        reply_status(client, RAT_EINVAL);
        return;
    }
    if (!may_read(uid)) {
        reply_status(client, RAT_EPERM);
        return;
    }
    switch (op) {
    case PAD_LIST: {
        static struct pad_list l;
        memset(&l, 0, sizeof l);
        for (int i = 0; i < PADS_MAX; i++)
            if (pads[i].used)
                l.pad[l.n++] = pads[i].info;
        sys_reply(client, &l, sizeof l);
        return;
    }
    case PAD_STATE:
    case PAD_RAWSTATE: {
        struct pad_state s = { .status = RAT_ENOENT };
        if (valid(rq->id)) {
            s.status = 0;
            s.serial = pads[rq->id].info.serial;
            s.raw = op == PAD_RAWSTATE ? pads[rq->id].raw : pads[rq->id].out;
        }
        sys_reply(client, &s, sizeof s);
        return;
    }
    case PAD_WATCH:
    case PAD_UNWATCH:
        reply_status(client, watch(client, op == PAD_WATCH));
        return;
    case PAD_RUMBLE: {
        const struct pad_rumble *r = req;
        if (len < sizeof *r) {
            reply_status(client, RAT_EINVAL);
            return;
        }
        if (!valid(r->id)) {
            reply_status(client, RAT_ENOENT);
            return;
        }
        struct pad *p = &pads[r->id];
        if (!(p->info.flags & PAD_F_RUMBLE)) {
            reply_status(client, RAT_EINVAL);
            return;
        }
        uint32_t ms = r->ms > RUMBLE_MAX_MS ? RUMBLE_MAX_MS : r->ms;
        int on = ms && (r->strong || r->weak);
        rumble_send(p, on ? r->strong : 0, on ? r->weak : 0);
        p->rumble_until = on ? sys_clock() + (int64_t)ms * 1000000 : 0;
        reply_status(client, 0);
        return;
    }
    case PAD_CONFIG:
    case PAD_CONFIG_CLEAR:
        reply_status(client, op == PAD_CONFIG ? set_config(req, len) : clear_config());
        return;
    }
    reply_status(client, RAT_EINVAL);
}
