/*
 * pads - the game pads and joysticks plugged in (inputd's pad service,
 * rat/pad.h).
 *
 *   pads                 list them
 *   pads watch [N]       show each change, until Ctrl-C (or N changes)
 *   pads state ID        a pad's state now
 *   pads rumble ID [MS]  make it rumble (1000 ms; both motors at half)
 *
 * Root, or the user at the screen. Exit status: 0, 1 (an error), 2 (usage).
 */

#include "rat.h"
#include "cmdout.h"
#include <rat/pad.h>

static int64_t input = -1;

static int64_t call(const void *req, size_t len, void *reply, size_t rlen)
{
    if (input < 0)
        input = sys_lookup("input");
    if (input < 0)
        return RAT_ENOENT;
    int64_t n = sys_call((uint64_t)input, req, len, reply, rlen);
    if (n < (int64_t)sizeof(int64_t))
        return n < 0 ? n : RAT_EIO;
    return *(int64_t *)reply;
}

static const char *type_name(int t)
{
    return t == PAD_TYPE_XBOX360 ? "Xbox 360" : t == PAD_TYPE_XBOXONE ? "Xbox One" : "HID";
}

static const char *error(int64_t e)
{
    if (e == RAT_EPERM)
        return "not allowed (root, or the user at the screen)";
    if (e == RAT_ENOENT)
        return "no such pad (or no input service)";
    if (e == RAT_EINVAL)
        return "it cannot do that";
    return "failed";
}

/* s at line[o], padded with spaces to w characters (rat_printf has no
   %-10s); the new end. */
static int col(char *line, int o, const char *s, int w)
{
    int n = 0;
    for (; s[n] && o < 150; n++)
        line[o++] = s[n];
    for (; n < w && o < 150; n++)
        line[o++] = ' ';
    line[o] = '\0';
    return o;
}

static void show_state(int id, const struct pad_raw *r)
{
    char line[160], num[16];
    int o = rat_snprintf(line, sizeof line, "pad %d: buttons %08x hat %x axes", id, r->buttons,
                         r->hat);
    for (int k = 0; k < r->naxes && k < PAD_RAW_AXES; k++) {
        int n = rat_snprintf(num, sizeof num, "%d", r->axis[k]);
        o = col(line, o, " ", 1 + (n < 6 ? 6 - n : 0));    /* right-aligned in 6 */
        o = col(line, o, num, 0);
    }
    rat_printf("%s\n", line);
}

static int list(void)
{
    static struct pad_list l;
    struct pad_request rq = { .op = PAD_LIST };
    int64_t st = call(&rq, sizeof rq, &l, sizeof l);
    if (st < 0) {
        rat_printf("pads: %s\n", error(st));
        return 1;
    }
    if (!l.n) {
        print("no pads\n");
        return 0;
    }
    print("ID  TYPE      USB ID     BUTTONS AXES  NAME\n");
    for (uint32_t i = 0; i < l.n; i++) {
        const struct pad_info *p = &l.pad[i];
        char line[160], f[32];
        rat_snprintf(f, sizeof f, "%u", p->id);
        int o = col(line, 0, f, 4);
        o = col(line, o, type_name(p->type), 10);
        rat_snprintf(f, sizeof f, "%04x:%04x", p->vendor, p->product);
        o = col(line, o, f, 11);
        rat_snprintf(f, sizeof f, "%7u %4u  ", p->nbuttons, p->naxes);
        o = col(line, o, f, 0);
        rat_printf("%s%s%s%s\n", line, p->name, p->flags & PAD_F_RUMBLE ? " (rumble)" : "",
                   p->flags & PAD_F_STANDARD ? "" : " (raw layout)");
    }
    return 0;
}

static int state(int id)
{
    struct pad_request rq = { .op = PAD_STATE, .id = (uint32_t)id };
    struct pad_state s;
    int64_t st = call(&rq, sizeof rq, &s, sizeof s);
    if (st < 0) {
        rat_printf("pads: %s\n", error(st));
        return 1;
    }
    show_state(id, &s.raw);
    return 0;
}

static int watch(long count)
{
    struct pad_request rq = { .op = PAD_WATCH };
    struct pad_reply r;
    int64_t st = call(&rq, sizeof rq, &r, sizeof r);
    if (st < 0) {
        rat_printf("pads: %s\n", error(st));
        return 1;
    }
    print("watching the pads (Ctrl-C to stop)\n");
    for (long n = 0; count <= 0 || n < count;) {
        struct rat_message msg;
        if (sys_receive(&msg) < 0 || msg.type != PAD_EVENT ||
            msg.sender != (uint64_t)input)
            continue;
        const struct pad_event *ev = (const struct pad_event *)msg.data;
        if (ev->what == PAD_EV_ATTACHED)
            rat_printf("pad %u: plugged in\n", ev->id);
        else if (ev->what == PAD_EV_DETACHED)
            rat_printf("pad %u: gone\n", ev->id);
        else
            show_state(ev->id, &ev->raw);
        n++;
    }
    rq.op = PAD_UNWATCH;
    call(&rq, sizeof rq, &r, sizeof r);
    return 0;
}

static int rumble(int id, long ms)
{
    struct pad_rumble rq = { .op = PAD_RUMBLE, .id = (uint32_t)id, .strong = 32768,
                             .weak = 32768, .ms = (uint32_t)ms };
    struct pad_reply r;
    int64_t st = call(&rq, sizeof rq, &r, sizeof r);
    if (st < 0) {
        rat_printf("pads: %s\n", error(st));
        return 1;
    }
    return 0;
}

static int number(const char *s, long *v)
{
    long n = 0;
    if (!*s)
        return -1;
    for (; *s; s++) {
        if (*s < '0' || *s > '9' || n > 100000000)
            return -1;
        n = n * 10 + (*s - '0');
    }
    *v = n;
    return 0;
}

static int usage(void)
{
    print("usage: pads [watch [N] | state ID | rumble ID [MS]]\n");
    return 2;
}

int main(int argc, char **argv)
{
    cmd_output(0);
    long a = 0, b = 1000;
    if (argc == 1)
        return list();
    if (!strcmp(argv[1], "watch") && argc <= 3) {
        if (argc == 3 && number(argv[2], &a) < 0)
            return usage();
        return watch(a);
    }
    if (!strcmp(argv[1], "state") && argc == 3 && number(argv[2], &a) == 0)
        return state((int)a);
    if (!strcmp(argv[1], "rumble") && (argc == 3 || argc == 4) && number(argv[2], &a) == 0 &&
        (argc == 3 || number(argv[3], &b) == 0))
        return rumble((int)a, b);
    return usage();
}
