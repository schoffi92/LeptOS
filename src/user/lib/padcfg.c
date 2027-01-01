/*
 * padcfg.c - ~/.config/gamepads (padcfg.h): read, written, handed to
 * inputd.
 */

#include "padcfg.h"
#include "fs.h"
#include "rat.h"
#include <rat/abi.h>

void padcfg_defaults(struct pad_config *c, uint16_t vendor, uint16_t product)
{
    memset(c, 0, sizeof *c);
    c->op = PAD_CONFIG;
    c->vendor = vendor;
    c->product = product;
}

int padcfg_empty(const struct pad_config *c)
{
    return !c->deadzone[0] && !c->deadzone[1] && !c->calibrated && !c->map[0];
}

struct pad_config *padcfg_find(struct padcfg_set *s, uint16_t vendor, uint16_t product,
                               int create)
{
    for (int i = 0; i < s->n; i++)
        if (s->pad[i].vendor == vendor && s->pad[i].product == product)
            return &s->pad[i];
    if (!create || s->n == PADCFG_MAX)
        return 0;
    struct pad_config *c = &s->pad[s->n++];
    padcfg_defaults(c, vendor, product);
    return c;
}

/* ---- reading ---- */

static int key_is(const char *k, size_t kn, const char *name)
{
    size_t n = strlen(name);
    return kn == n && !memcmp(k, name, n);
}

static int hexval(const char *s, size_t n, uint16_t *out)
{
    uint32_t v = 0;
    if (!n || n > 4)
        return 0;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10
              : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0)
            return 0;
        v = v * 16 + (uint32_t)d;
    }
    *out = (uint16_t)v;
    return 1;
}

/* Up to max comma-separated whole numbers; how many. */
static int numbers(const char *s, size_t n, int32_t *out, int max)
{
    int got = 0;
    size_t i = 0;
    while (i < n && got < max) {
        int neg = 0;
        int32_t v = 0;
        if (s[i] == '-') {
            neg = 1;
            i++;
        }
        size_t start = i;
        while (i < n && s[i] >= '0' && s[i] <= '9' && v < 1000000)
            v = v * 10 + (s[i++] - '0');
        if (i == start)
            return got;
        out[got++] = neg ? -v : v;
        while (i < n && (s[i] == ' ' || s[i] == ','))
            i++;
    }
    return got;
}

static int16_t clamp16(int32_t v)
{
    return (int16_t)(v < -32768 ? -32768 : v > 32767 ? 32767 : v);
}

static void apply(struct padcfg_set *s, struct pad_config **cur, const char *k, size_t kn,
                  const char *v, size_t vn)
{
    if (key_is(k, kn, "pad")) {         /* pad=vvvv:pppp starts a block */
        size_t colon = 0;
        while (colon < vn && v[colon] != ':')
            colon++;
        uint16_t ven, pro;
        *cur = colon < vn && hexval(v, colon, &ven) && hexval(v + colon + 1, vn - colon - 1, &pro)
             ? padcfg_find(s, ven, pro, 1) : 0;
        return;
    }
    struct pad_config *c = *cur;
    if (!c)
        return;                         /* before any pad= line */
    int32_t x[4];
    if (key_is(k, kn, "deadzone")) {
        int n = numbers(v, vn, x, 2);
        for (int i = 0; i < n; i++)
            c->deadzone[i] = (uint8_t)(x[i] < 0 ? 0 : x[i] > PAD_DEADZONE_MAX ? PAD_DEADZONE_MAX : x[i]);
        if (n == 1)
            c->deadzone[1] = c->deadzone[0];
    } else if (key_is(k, kn, "cal")) {
        if (numbers(v, vn, x, 4) == 4 && x[0] >= 0 && x[0] < PAD_RAW_AXES) {
            struct pad_cal *cal = &c->cal[x[0]];
            cal->min = clamp16(x[1]);
            cal->center = clamp16(x[2]);
            cal->max = clamp16(x[3]);
            c->calibrated |= (uint8_t)(1u << x[0]);
        }
    } else if (key_is(k, kn, "map")) {
        size_t n = vn < sizeof c->map - 1 ? vn : sizeof c->map - 1;
        memcpy(c->map, v, n);
        c->map[n] = 0;
    }
}

int padcfg_load(const char *path, struct padcfg_set *s)
{
    memset(s, 0, sizeof *s);
    struct fs_stat st;
    int64_t h = fs_open(path, FS_READ_ACCESS, 0, &st);
    if (h < 0)
        return (int)h;
    static char buf[8192];
    uint64_t got = 0;
    while (got < sizeof buf) {
        int64_t n = fs_read((uint32_t)h, got, buf + got, sizeof buf - got);
        if (n <= 0)
            break;
        got += (uint64_t)n;
    }
    fs_close((uint32_t)h);

    struct pad_config *cur = 0;
    size_t i = 0;
    while (i < got) {
        size_t a = i;
        while (i < got && buf[i] != '\n')
            i++;
        size_t b = i;
        if (i < got)
            i++;
        while (a < b && (buf[a] == ' ' || buf[a] == '\t'))
            a++;
        while (b > a && (buf[b - 1] == ' ' || buf[b - 1] == '\t' || buf[b - 1] == '\r'))
            b--;
        if (a == b || buf[a] == '#')
            continue;
        size_t eq = a;
        while (eq < b && buf[eq] != '=')
            eq++;
        if (eq == b)
            continue;
        size_t kb = eq;
        while (kb > a && (buf[kb - 1] == ' ' || buf[kb - 1] == '\t'))
            kb--;
        size_t va = eq + 1;
        while (va < b && (buf[va] == ' ' || buf[va] == '\t'))
            va++;
        apply(s, &cur, buf + a, kb - a, buf + va, b - va);
    }
    return 0;
}

/* ---- writing ---- */

static void put(char *buf, size_t *p, size_t cap, const char *t)
{
    while (*t && *p < cap)
        buf[(*p)++] = *t++;
}

static void put_num(char *buf, size_t *p, size_t cap, int32_t x)
{
    char d[12];
    int n = 0;
    uint32_t u = x < 0 ? (uint32_t)-x : (uint32_t)x;
    if (x < 0)
        put(buf, p, cap, "-");
    do {
        d[n++] = (char)('0' + u % 10);
        u /= 10;
    } while (u && n < (int)sizeof d);
    while (n && *p < cap)
        buf[(*p)++] = d[--n];
}

static void put_hex4(char *buf, size_t *p, size_t cap, uint16_t v)
{
    static const char hex[] = "0123456789abcdef";
    for (int sh = 12; sh >= 0; sh -= 4)
        if (*p < cap)
            buf[(*p)++] = hex[(v >> sh) & 15];
}

int padcfg_save(const char *path, const struct padcfg_set *s)
{
    static char buf[8192];
    size_t p = 0, cap = sizeof buf;
    put(buf, &p, cap, "# Game controllers (written by the Game controllers settings).\n");
    for (int i = 0; i < s->n; i++) {
        const struct pad_config *c = &s->pad[i];
        if (padcfg_empty(c))
            continue;
        put(buf, &p, cap, "pad=");
        put_hex4(buf, &p, cap, c->vendor);
        put(buf, &p, cap, ":");
        put_hex4(buf, &p, cap, c->product);
        put(buf, &p, cap, "\ndeadzone=");
        put_num(buf, &p, cap, c->deadzone[0]);
        put(buf, &p, cap, ",");
        put_num(buf, &p, cap, c->deadzone[1]);
        put(buf, &p, cap, "\n");
        for (int a = 0; a < PAD_RAW_AXES; a++) {
            if (!(c->calibrated & (1u << a)))
                continue;
            put(buf, &p, cap, "cal=");
            put_num(buf, &p, cap, a);
            put(buf, &p, cap, ",");
            put_num(buf, &p, cap, c->cal[a].min);
            put(buf, &p, cap, ",");
            put_num(buf, &p, cap, c->cal[a].center);
            put(buf, &p, cap, ",");
            put_num(buf, &p, cap, c->cal[a].max);
            put(buf, &p, cap, "\n");
        }
        if (c->map[0]) {
            put(buf, &p, cap, "map=");
            put(buf, &p, cap, c->map);
            put(buf, &p, cap, "\n");
        }
    }
    if (p == cap)
        return RAT_EINVAL;              /* cannot be: 8 models fit */
    int64_t h = fs_open(path, FS_CREATE | FS_WRITE_ACCESS, 0644, 0);
    if (h < 0)
        return (int)h;
    fs_truncate((uint32_t)h);
    int64_t n = fs_write((uint32_t)h, 0, buf, p);
    fs_close((uint32_t)h);
    return n < 0 ? (int)n : 0;
}

/* ---- to inputd ---- */

static int64_t call(const void *req, size_t len)
{
    int64_t input = sys_lookup("input");
    if (input < 0)
        return RAT_ENOENT;
    struct pad_reply r = { .status = RAT_EIO };
    int64_t n = sys_call((uint64_t)input, req, len, &r, sizeof r);
    return n < 0 ? n : r.status;
}

int64_t padcfg_push_one(const struct pad_config *c)
{
    struct pad_config m = *c;
    m.op = PAD_CONFIG;
    return call(&m, sizeof m);
}

int64_t padcfg_push(const struct padcfg_set *s)
{
    struct pad_request rq = { .op = PAD_CONFIG_CLEAR };
    int64_t st = call(&rq, sizeof rq);
    if (st < 0)
        return st;
    for (int i = 0; i < s->n; i++)
        if (!padcfg_empty(&s->pad[i])) {
            int64_t r = padcfg_push_one(&s->pad[i]);
            if (r < 0)
                st = r;
        }
    return st;
}
