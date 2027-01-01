/*
 * hidparse.c - HID report descriptors, and the pads in them (hidparse.h).
 *
 * The items (HID 1.11, 6.2.2): a prefix byte bbbbTTss -- tag bbbb, type TT
 * (0 Main, 1 Global, 2 Local), size ss (0, 1, 2 or 4 data bytes) -- then
 * the data, little-endian. 0xFE starts a long item (its size and tag in
 * the next two bytes); none is defined, so they are skipped.
 */

#include "hidparse.h"
#include <stddef.h>

void *memset(void *dst, int c, size_t n);      /* lib/rat.c; libc on the build machine */

#define USAGES_MAX 64           /* a Main item's usages kept (ranges apart) */
#define STACK_MAX 8             /* Push/Pop and collection depth */

struct globals {
    uint16_t page;
    int32_t min, max;
    uint32_t max_raw;           /* logical maximum as its bytes: unsigned if min >= 0 */
    int max_size;
    uint8_t size, id;
    uint16_t count;
};

/* A usage given as 4 bytes holds its page in the upper half. */
static uint32_t full_usage(uint32_t u, int bytes, uint16_t page)
{
    return bytes == 4 ? u : (uint32_t)page << 16 | (u & 0xFFFF);
}

static int32_t sign_extend(uint32_t u, int bytes)
{
    if (bytes == 1)
        return (int8_t)u;
    if (bytes == 2)
        return (int16_t)u;
    return (int32_t)u;
}

int hid_parse(const uint8_t *desc, int len, struct hid_desc *d)
{
    memset(d, 0, sizeof *d);
    struct globals g, stack[STACK_MAX];
    memset(&g, 0, sizeof g);
    int sp = 0;
    uint32_t app_stack[STACK_MAX], app = 0;
    int depth = 0;
    /* local state: usages listed one by one, and a range */
    uint32_t usages[USAGES_MAX];
    int nusages = 0;
    uint32_t umin = 0, umax = 0;
    int have_min = 0, have_max = 0;

    for (int i = 0; i < len;) {
        uint8_t b = desc[i++];
        if (b == 0xFE) {                        /* long item */
            if (i + 2 > len)
                return -1;
            int n = desc[i];
            i += 2 + n;
            if (i > len)
                return -1;
            continue;
        }
        int bytes = (b & 3) == 3 ? 4 : (b & 3);
        if (i + bytes > len)
            return -1;
        uint32_t u = 0;
        for (int k = 0; k < bytes; k++)
            u |= (uint32_t)desc[i + k] << (8 * k);
        i += bytes;
        int32_t s = sign_extend(u, bytes);
        int type = (b >> 2) & 3, tag = b >> 4;

        if (type == 1) {                        /* Global */
            switch (tag) {
            case 0x0: g.page = (uint16_t)u; break;
            case 0x1: g.min = s; break;
            case 0x2: g.max = s; g.max_raw = u; g.max_size = bytes; break;
            case 0x7: g.size = (uint8_t)u; break;
            case 0x8:
                g.id = (uint8_t)u;
                d->has_ids = 1;
                break;
            case 0x9: g.count = (uint16_t)u; break;
            case 0xA:
                if (sp == STACK_MAX)
                    return -1;
                stack[sp++] = g;
                break;
            case 0xB:
                if (!sp)
                    return -1;
                g = stack[--sp];
                break;
            default: break;                     /* physical range, units: not needed */
            }
            continue;
        }
        if (type == 2) {                        /* Local */
            if (tag == 0x0 && nusages < USAGES_MAX)
                usages[nusages++] = full_usage(u, bytes, g.page);
            else if (tag == 0x1) {
                umin = full_usage(u, bytes, g.page);
                have_min = 1;
            } else if (tag == 0x2) {
                umax = full_usage(u, bytes, g.page);
                have_max = 1;
            }
            continue;
        }
        if (type != 0)
            continue;                           /* reserved */

        /* Main */
        if (tag == 0xA) {                       /* Collection */
            if (depth == STACK_MAX)
                return -1;
            app_stack[depth++] = app;
            uint32_t what = nusages ? usages[0] : have_min ? umin : 0;
            if (u == 1)                         /* Application */
                app = what;
        } else if (tag == 0xC) {                /* End Collection */
            if (!depth)
                return -1;
            app = app_stack[--depth];
        } else if (tag == 0x8 || tag == 0x9 || tag == 0xB) {
            /* Input, Output, Feature: count fields of size bits */
            uint32_t bits = (uint32_t)g.size * g.count;
            uint16_t *total = tag == 0x8 ? &d->in_bits[g.id] : tag == 0x9 ? &d->out_bits[g.id] : NULL;
            if (total && *total + bits > 8192)
                return -1;                      /* over 1 KiB */
            if (tag == 0x8 && !(u & HID_F_CONSTANT) && g.size >= 1 && g.size <= 32) {
                /* the range: HID says the maximum is signed, but many
                   devices write 255 in one byte meaning 255 */
                int32_t max = g.min >= 0 && g.max_size && g.max_size < 4 ? (int32_t)g.max_raw : g.max;
                int variable = (u & HID_F_VARIABLE) != 0;
                uint32_t first = have_min ? umin : nusages ? usages[0] : 0;
                uint32_t last = have_max ? umax : nusages ? usages[nusages - 1] : first;
                for (int k = 0; k < g.count; k++) {
                    if (d->n == HID_FIELDS_MAX) {
                        d->truncated = 1;
                        break;
                    }
                    uint32_t usage;
                    if (!variable)
                        usage = first;
                    else if (nusages)
                        usage = usages[k < nusages ? k : nusages - 1];
                    else if (have_min)
                        usage = umin + (uint32_t)k <= umax || !have_max ? umin + (uint32_t)k : umax;
                    else
                        usage = 0;
                    struct hid_field *f = &d->f[d->n++];
                    f->report_id = g.id;
                    f->flags = (uint8_t)(u & 0xFF);
                    f->usage_page = (uint16_t)(usage >> 16);
                    f->usage = (uint16_t)usage;
                    f->usage_max = variable ? f->usage : (uint16_t)last;
                    f->array = !variable;
                    f->bit = (uint16_t)(*total + (uint32_t)k * g.size);
                    f->size = g.size;
                    f->min = g.min;
                    f->max = max;
                    f->app = app;
                }
            }
            if (total)
                *total = (uint16_t)(*total + bits);
        }
        /* any Main item ends the local state */
        nusages = 0;
        have_min = have_max = 0;
        umin = umax = 0;
    }
    return depth ? -1 : 0;
}

int32_t hid_value(const struct hid_field *f, const uint8_t *data, int bytes)
{
    uint32_t v = 0;
    for (int k = 0; k < f->size; k++) {
        int bit = f->bit + k;
        if ((bit >> 3) >= bytes)
            break;
        if (data[bit >> 3] >> (bit & 7) & 1)
            v |= 1u << k;
    }
    if (f->min < 0 && f->size < 32 && (v >> (f->size - 1) & 1))
        v |= ~0u << f->size;                    /* signed: extend */
    return (int32_t)v;
}

/* Generic Desktop 0x01, Simulation 0x02, Button 0x09 */
#define GD(u)  (0x00010000u | (u))
#define SIM(u) (0x00020000u | (u))

static int axis_rank(uint32_t usage)
{
    if (usage >= GD(0x30) && usage <= GD(0x38))
        return (int)(usage - GD(0x30));         /* X Y Z Rx Ry Rz Slider Dial Wheel */
    switch (usage) {
    case SIM(0xC8): return 9;                   /* steering */
    case SIM(0xC4): return 10;                  /* accelerator */
    case SIM(0xC5): return 11;                  /* brake */
    case SIM(0xBB): return 12;                  /* throttle */
    case SIM(0xBA): return 13;                  /* rudder */
    default: return -1;
    }
}

int hid_pad(const struct hid_desc *d, struct hid_pad *p)
{
    memset(p, 0, sizeof *p);
    for (int k = 0; k < HID_PAD_BUTTONS; k++)
        p->button[k] = -1;
    for (int k = 0; k < HID_PAD_AXES; k++)
        p->axis[k] = -1;
    for (int k = 0; k < 4; k++)
        p->dpad[k] = p->button_array[k] = -1;
    p->hat = -1;
    int found = -1;
    for (int i = 0; i < d->n && found < 0; i++)
        if (d->f[i].app == GD(0x04) || d->f[i].app == GD(0x05) || d->f[i].app == GD(0x08))
            found = i;
    if (found < 0)
        return -1;
    p->app = d->f[found].app;
    p->report_id = d->f[found].report_id;

    /* the axes, by rank (X first), then in descriptor order */
    int ranks[HID_PAD_AXES];
    for (int i = 0; i < d->n; i++) {
        const struct hid_field *f = &d->f[i];
        if (f->app != p->app || f->report_id != p->report_id)
            continue;
        uint32_t usage = (uint32_t)f->usage_page << 16 | f->usage;
        if (f->usage_page == 9 && !f->array) {
            if (f->usage >= 1 && f->usage <= HID_PAD_BUTTONS && p->button[f->usage - 1] < 0) {
                p->button[f->usage - 1] = (int16_t)i;
                if (f->usage > p->nbuttons)
                    p->nbuttons = f->usage;
            }
        } else if (f->usage_page == 9 && f->array) {
            for (int k = 0; k < 4; k++)
                if (p->button_array[k] < 0) {
                    p->button_array[k] = (int16_t)i;
                    int top = f->usage_max > HID_PAD_BUTTONS ? HID_PAD_BUTTONS : f->usage_max;
                    if (top > p->nbuttons)
                        p->nbuttons = top;
                    break;
                }
        } else if (usage == GD(0x39) && p->hat < 0) {
            p->hat = (int16_t)i;
        } else if (usage >= GD(0x90) && usage <= GD(0x93)) {
            p->dpad[usage - GD(0x90)] = (int16_t)i;
        } else if (!(f->flags & HID_F_RELATIVE) && f->max > f->min) {
            int r = axis_rank(usage);
            if (r < 0)
                continue;
            /* insert in rank order; a full list keeps the lower ranks */
            int at = p->naxes;
            while (at > 0 && ranks[at - 1] > r)
                at--;
            if (at == HID_PAD_AXES)
                continue;
            int last = p->naxes < HID_PAD_AXES ? p->naxes : HID_PAD_AXES - 1;
            for (int k = last; k > at; k--) {
                p->axis[k] = p->axis[k - 1];
                p->axis_usage[k] = p->axis_usage[k - 1];
                ranks[k] = ranks[k - 1];
            }
            p->axis[at] = (int16_t)i;
            p->axis_usage[at] = usage;
            ranks[at] = r;
            if (p->naxes < HID_PAD_AXES)
                p->naxes++;
        }
    }
    return p->nbuttons || p->naxes || p->hat >= 0 ? 0 : -1;
}

static const uint8_t hat8[8] = {
    PAD_HAT_UP, PAD_HAT_UP | PAD_HAT_RIGHT, PAD_HAT_RIGHT, PAD_HAT_DOWN | PAD_HAT_RIGHT,
    PAD_HAT_DOWN, PAD_HAT_DOWN | PAD_HAT_LEFT, PAD_HAT_LEFT, PAD_HAT_UP | PAD_HAT_LEFT,
};

int hid_pad_decode(const struct hid_desc *d, const struct hid_pad *p, const uint8_t *report,
                   int len, struct pad_raw *out)
{
    if (len < 1)
        return -1;
    if (d->has_ids) {
        if (report[0] != p->report_id)
            return -1;
        report++;
        len--;
    }
    memset(out, 0, sizeof *out);
    out->nbuttons = (uint8_t)p->nbuttons;
    out->naxes = (uint8_t)p->naxes;
    for (int k = 0; k < HID_PAD_BUTTONS; k++)
        if (p->button[k] >= 0 && hid_value(&d->f[p->button[k]], report, len))
            out->buttons |= 1u << k;
    for (int a = 0; a < 4 && p->button_array[a] >= 0; a++) {
        const struct hid_field *f = &d->f[p->button_array[a]];
        int32_t v = hid_value(f, report, len);
        if (v < f->min || v > f->max)
            continue;
        int32_t usage = f->usage + (v - f->min);
        if (usage >= 1 && usage <= HID_PAD_BUTTONS)
            out->buttons |= 1u << (usage - 1);
    }
    for (int k = 0; k < p->naxes; k++) {
        const struct hid_field *f = &d->f[p->axis[k]];
        int64_t v = hid_value(f, report, len);
        if (v < f->min)
            v = f->min;
        if (v > f->max)
            v = f->max;
        int64_t scaled = (v - f->min) * 65535 / ((int64_t)f->max - f->min) - 32768;
        out->axis[k] = (int16_t)scaled;
    }
    if (p->hat >= 0) {
        const struct hid_field *f = &d->f[p->hat];
        int32_t v = hid_value(f, report, len);
        int32_t positions = f->max - f->min + 1;
        if (v >= f->min && v <= f->max) {
            int32_t at = v - f->min;
            if (positions == 8)
                out->hat = hat8[at];
            else if (positions == 4)
                out->hat = hat8[at * 2];
        }
    }
    static const uint8_t dirs[4] = { PAD_HAT_UP, PAD_HAT_DOWN, PAD_HAT_RIGHT, PAD_HAT_LEFT };
    for (int k = 0; k < 4; k++)
        if (p->dpad[k] >= 0 && hid_value(&d->f[p->dpad[k]], report, len))
            out->hat |= dirs[k];
    return 0;
}
