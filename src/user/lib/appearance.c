/*
 * ~/.config/appearance: read and write the per-user desktop look.
 *
 * The format is one "key=value" per line; '#' starts a comment; unknown keys
 * are ignored, so an older reader tolerates a newer file. Keys:
 *
 *      theme=<codename>              (light, dark, retro: /usr/share/theme)
 *      desktop_bg=0xRRGGBB
 *      titlebar=0xRRGGBB
 *      titlebar_text=0xRRGGBB
 *      font=/path/to/baked.rfn2      (empty or absent: the built-in font)
 *
 * This file deliberately uses no rat_* and no libc: rat.c is not linked into
 * POSIX apps, and newlib is not linked into native programs, but both the
 * desktop/terminal (native) and the Appearance app (POSIX) need this code.
 * The only outside calls are fs_*, which both builds have.
 */

#include "appearance.h"
#include "fs.h"

#include <rat/abi.h>

/* --- tiny helpers (no libc) --------------------------------------------- */

static void copy(void *dst, const void *src, size_t n)
{
    char *d = dst;
    const char *s = src;
    for (size_t i = 0; i < n; i++)
        d[i] = s[i];
}

static int hex_digit(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* Parse "0xRRGGBB" or "RRGGBB" into *out. Returns 1 on success. */
static int parse_color(const char *s, size_t n, uint32_t *out)
{
    if (n >= 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        s += 2;
        n -= 2;
    }
    if (n == 0 || n > 8)
        return 0;
    uint32_t v = 0;
    for (size_t i = 0; i < n; i++) {
        int d = hex_digit(s[i]);
        if (d < 0)
            return 0;
        v = (v << 4) | (uint32_t)d;
    }
    *out = v;
    return 1;
}

/* Does [key,key+klen) equal the NUL-terminated `name`? */
static int key_is(const char *key, size_t klen, const char *name)
{
    size_t i = 0;
    for (; i < klen && name[i]; i++)
        if (key[i] != name[i])
            return 0;
    return i == klen && name[i] == '\0';
}

/* Append 6 hex digits of `v` (lowercase) to buf[*pos]; caller ensures room. */
static void put_hex6(char *buf, size_t *pos, uint32_t v)
{
    static const char hex[] = "0123456789abcdef";
    for (int shift = 20; shift >= 0; shift -= 4)
        buf[(*pos)++] = hex[(v >> shift) & 0xF];
}

static void put_str(char *buf, size_t *pos, const char *s)
{
    while (*s)
        buf[(*pos)++] = *s++;
}

/* Apply one "key=value" (already trimmed) to `a`. */
static void apply_line(struct appearance *a, const char *key, size_t klen,
                       const char *val, size_t vlen)
{
    uint32_t color;

    if (key_is(key, klen, "theme")) {
        appearance_set_theme(a, val, vlen);
    } else if (key_is(key, klen, "desktop_bg")) {
        if (parse_color(val, vlen, &color)) a->desktop_bg = color;
    } else if (key_is(key, klen, "titlebar")) {
        if (parse_color(val, vlen, &color)) a->titlebar = color;
    } else if (key_is(key, klen, "titlebar_text")) {
        if (parse_color(val, vlen, &color)) a->titlebar_text = color;
    } else if (key_is(key, klen, "font")) {
        size_t take = vlen < APPEARANCE_FONT_MAX - 1 ? vlen : APPEARANCE_FONT_MAX - 1;
        copy(a->font, val, take);
        a->font[take] = '\0';
    }
}

/* --- public ------------------------------------------------------------- */

int appearance_set_theme(struct appearance *a, const char *codename, size_t len)
{
    if (len == 0 || len >= APPEARANCE_THEME_NAME_MAX)
        return 0;
    for (size_t i = 0; i < len; i++) {
        char c = codename[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-'))
            return 0;
    }
    copy(a->theme_name, codename, len);
    a->theme_name[len] = '\0';
    return 1;
}

void appearance_defaults(struct appearance *a)
{
    appearance_set_theme(a, "dark", 4);
    a->desktop_bg    = APPEARANCE_DEFAULT_DESKTOP_BG;
    a->titlebar      = APPEARANCE_DEFAULT_TITLEBAR;
    a->titlebar_text = APPEARANCE_DEFAULT_TITLEBAR_TEXT;
    a->font[0]       = '\0';
}

int appearance_load(const char *path, struct appearance *a)
{
    appearance_defaults(a);

    struct fs_stat st;
    int64_t h = fs_open(path, FS_READ_ACCESS, 0, &st);
    if (h < 0)
        return (int)h;

    char buf[1024];
    uint64_t got = 0;
    while (got < sizeof buf) {
        int64_t n = fs_read((uint32_t)h, got, buf + got, sizeof buf - got);
        if (n < 0) { fs_close((uint32_t)h); return (int)n; }
        if (n == 0) break;
        got += (uint64_t)n;
    }
    fs_close((uint32_t)h);

    /* Split into lines and hand each "key=value" to apply_line. */
    size_t i = 0;
    while (i < got) {
        size_t start = i;
        while (i < got && buf[i] != '\n')
            i++;
        size_t end = i;              /* [start,end) is one line */
        if (i < got) i++;            /* step over the '\n' */

        while (start < end && (buf[start] == ' ' || buf[start] == '\t'))
            start++;
        while (end > start &&
               (buf[end - 1] == ' ' || buf[end - 1] == '\t' || buf[end - 1] == '\r'))
            end--;
        if (start == end || buf[start] == '#')
            continue;

        size_t eq = start;
        while (eq < end && buf[eq] != '=')
            eq++;
        if (eq == end)
            continue;                /* no '=': skip */

        size_t klen = eq - start;
        size_t vstart = eq + 1, vend = end;
        while (vstart < vend && (buf[vstart] == ' ' || buf[vstart] == '\t'))
            vstart++;
        apply_line(a, buf + start, klen, buf + vstart, vend - vstart);
    }
    return 0;
}

int appearance_save(const char *path, const struct appearance *a)
{
    char buf[1024];
    size_t p = 0;

    put_str(buf, &p, "# Desktop appearance (written by the Appearance app).\n");
    put_str(buf, &p, "theme=");
    put_str(buf, &p, a->theme_name[0] ? a->theme_name : "dark");
    put_str(buf, &p, "\ndesktop_bg=0x");       put_hex6(buf, &p, a->desktop_bg & 0xFFFFFF);
    put_str(buf, &p, "\ntitlebar=0x");         put_hex6(buf, &p, a->titlebar & 0xFFFFFF);
    put_str(buf, &p, "\ntitlebar_text=0x");    put_hex6(buf, &p, a->titlebar_text & 0xFFFFFF);
    put_str(buf, &p, "\nfont=");
    /* font path is bounded by APPEARANCE_FONT_MAX, well within buf */
    put_str(buf, &p, a->font);
    buf[p++] = '\n';

    int64_t h = fs_open(path, FS_CREATE | FS_WRITE_ACCESS, 0644, NULL);
    if (h < 0)
        return (int)h;
    fs_truncate((uint32_t)h);

    int rc = 0;
    uint64_t off = 0;
    while (off < p) {
        int64_t n = fs_write((uint32_t)h, off, buf + off, p - off);
        if (n < 0) { rc = (int)n; break; }
        off += (uint64_t)n;
    }
    fs_close((uint32_t)h);
    return rc;
}
