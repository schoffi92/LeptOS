/*
 * ~/.config/display and /etc/display: the screen mode (displaycfg.h).
 * One "key=value" per line, '#' starts a comment, unknown keys are ignored.
 * No libc and no rat_*: see lib/appearance.c.
 */
#include "displaycfg.h"
#include "fs.h"
#include "gfx.h"

#include <rat/abi.h>

static int key_is(const char *k, size_t n, const char *name)
{
    size_t i = 0;
    for (; i < n && name[i]; i++)
        if (k[i] != name[i])
            return 0;
    return i == n && name[i] == '\0';
}

static int number(const char *v, size_t n)
{
    int x = 0;
    if (n == 0 || n > 5)
        return 0;
    for (size_t i = 0; i < n; i++) {
        if (v[i] < '0' || v[i] > '9')
            return 0;
        x = x * 10 + (v[i] - '0');
    }
    return x;
}

int display_settings_load(const char *path, struct display_settings *s)
{
    s->width = s->height = 0;
    s->lock_after = 0;
    struct fs_stat st;
    int64_t h = fs_open(path, FS_READ_ACCESS, 0, &st);
    if (h < 0)
        return (int)h;
    char buf[256];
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
        if (key_is(buf + a, kb - a, "width"))
            s->width = number(buf + va, b - va);
        else if (key_is(buf + a, kb - a, "height"))
            s->height = number(buf + va, b - va);
        else if (key_is(buf + a, kb - a, "lock_after"))
            s->lock_after = number(buf + va, b - va);
    }
    if (s->lock_after < 0 || s->lock_after > DISPLAY_LOCK_MAX)
        s->lock_after = 0;
    if (s->width <= 0 || s->height <= 0)
        s->width = s->height = 0;           /* half a mode is none */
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

int display_settings_save(const char *path, const struct display_settings *s)
{
    char buf[192];
    size_t p = 0, cap = sizeof buf;
    put(buf, &p, cap, "# The screen mode (written by the Display settings).\nwidth=");
    put_num(buf, &p, cap, s->width);
    put(buf, &p, cap, "\nheight=");
    put_num(buf, &p, cap, s->height);
    put(buf, &p, cap, "\n# Lock the screen after this many idle minutes (0: never).\nlock_after=");
    put_num(buf, &p, cap, s->lock_after);
    put(buf, &p, cap, "\n");

    int64_t h = fs_open(path, FS_CREATE | FS_WRITE_ACCESS, 0644, (struct fs_stat *)0);
    if (h < 0)
        return (int)h;
    fs_truncate((uint32_t)h);
    int64_t n = fs_write((uint32_t)h, 0, buf, p);
    fs_close((uint32_t)h);
    return n == (int64_t)p ? 0 : RAT_EIO;
}

int display_settings_apply(const struct display_settings *s)
{
    if (s->width <= 0 || s->height <= 0)
        return 0;
    return gfx_set_screen_mode(s->width, s->height);
}
