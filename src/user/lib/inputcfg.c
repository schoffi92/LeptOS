/*
 * ~/.config/input: read, write and apply the user's input settings
 * (inputcfg.h). One "key=value" per line, '#' starts a comment, unknown
 * keys are ignored. No libc and no rat_*: see lib/appearance.c.
 */
#include "inputcfg.h"
#include "fs.h"
#include "rat.h"

#include <rat/abi.h>

static int key_is(const char *k, size_t n, const char *name)
{
    size_t i = 0;
    for (; i < n && name[i]; i++)
        if (k[i] != name[i])
            return 0;
    return i == n && name[i] == '\0';
}

static int number(const char *v, size_t n, int fallback)
{
    int x = 0;
    if (n == 0 || n > 4)
        return fallback;
    for (size_t i = 0; i < n; i++) {
        if (v[i] < '0' || v[i] > '9')
            return fallback;
        x = x * 10 + (v[i] - '0');
    }
    return x;
}

void input_settings_defaults(struct input_settings *s)
{
    s->layout[0] = 'u';
    s->layout[1] = 's';
    s->layout[2] = '\0';
    s->mouse_speed = WIN_MOUSE_SPEED_DEFAULT;
    s->left_handed = 0;
}

static void apply(struct input_settings *s, const char *k, size_t kn, const char *v, size_t vn)
{
    if (key_is(k, kn, "layout")) {
        if (vn == 0 || vn >= sizeof s->layout)
            return;
        for (size_t i = 0; i < vn; i++)
            if (!(v[i] >= 'a' && v[i] <= 'z'))
                return;                 /* names are lowercase letters */
        for (size_t i = 0; i < vn; i++)
            s->layout[i] = v[i];
        s->layout[vn] = '\0';
    } else if (key_is(k, kn, "mouse_speed")) {
        int x = number(v, vn, s->mouse_speed);
        if (x >= WIN_MOUSE_SPEED_MIN && x <= WIN_MOUSE_SPEED_MAX)
            s->mouse_speed = x;
    } else if (key_is(k, kn, "left_handed")) {
        s->left_handed = number(v, vn, s->left_handed) != 0;
    }
}

int input_settings_load(const char *path, struct input_settings *s)
{
    input_settings_defaults(s);
    struct fs_stat st;
    int64_t h = fs_open(path, FS_READ_ACCESS, 0, &st);
    if (h < 0)
        return (int)h;
    char buf[512];
    uint64_t got = 0;
    while (got < sizeof buf) {
        int64_t n = fs_read((uint32_t)h, got, buf + got, sizeof buf - got);
        if (n <= 0)
            break;
        got += (uint64_t)n;
    }
    fs_close((uint32_t)h);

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
        apply(s, buf + a, kb - a, buf + va, b - va);
    }
    return 0;
}

static void put(char *buf, size_t *p, size_t cap, const char *t)
{
    while (*t && *p < cap)
        buf[(*p)++] = *t++;
}

static void put_num(char *buf, size_t *p, size_t cap, int x)
{
    char d[12];
    int n = 0;
    if (x < 0)
        x = 0;
    do {
        d[n++] = (char)('0' + x % 10);
        x /= 10;
    } while (x && n < (int)sizeof d);
    while (n && *p < cap)
        buf[(*p)++] = d[--n];
}

int input_settings_save(const char *path, const struct input_settings *s)
{
    char buf[256];
    size_t p = 0, cap = sizeof buf;
    put(buf, &p, cap, "# Keyboard and mouse (written by the Input settings).\nlayout=");
    put(buf, &p, cap, s->layout);
    put(buf, &p, cap, "\nmouse_speed=");
    put_num(buf, &p, cap, s->mouse_speed);
    put(buf, &p, cap, "\nleft_handed=");
    put_num(buf, &p, cap, s->left_handed ? 1 : 0);
    put(buf, &p, cap, "\n");

    int64_t h = fs_open(path, FS_CREATE | FS_WRITE_ACCESS, 0644, NULL);
    if (h < 0)
        return (int)h;
    fs_truncate((uint32_t)h);
    int rc = 0;
    uint64_t off = 0;
    while (off < p) {
        int64_t n = fs_write((uint32_t)h, off, buf + off, p - off);
        if (n <= 0) { rc = n < 0 ? (int)n : RAT_EIO; break; }
        off += (uint64_t)n;
    }
    fs_close((uint32_t)h);
    return rc;
}

int64_t input_settings_push(const struct input_settings *s)
{
    int64_t display = sys_lookup("display");
    if (display < 0)
        return RAT_ENOENT;
    struct win_input_request req = { .op = WIN_INPUT, .mouse_speed = s->mouse_speed,
                                     .left_handed = s->left_handed };
    for (size_t i = 0; i < sizeof req.layout - 1 && s->layout[i]; i++)
        req.layout[i] = s->layout[i];
    struct win_input_reply rep = { .status = RAT_EIO };
    int64_t n = sys_call((uint64_t)display, &req, sizeof req, &rep, sizeof rep);
    return n < 0 ? n : rep.status;
}
