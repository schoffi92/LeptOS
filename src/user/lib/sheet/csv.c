/*
 * csv.c - CSV files: values with commas (or semicolons, tabs, bars) between
 * them. What the separator and the character set are is found out, for no
 * file says.
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "keepfile.h"
#include "sheet_in.h"

static int utf8_right(const unsigned char *s, size_t n)
{
    for (size_t i = 0; i < n;) {
        int more = s[i] < 0x80 ? 0 : s[i] >= 0xC2 && s[i] < 0xE0 ? 1 : s[i] >= 0xE0 && s[i] < 0xF0 ? 2 : s[i] >= 0xF0 && s[i] < 0xF5 ? 3 : -1;
        if (more < 0)
            return 0;
        for (i++; more-- && i < n; i++)
            if ((s[i] & 0xC0) != 0x80)
                return 0;
    }
    return 1;
}

/* Windows-1250 (Central Europe) and 1252 (the west), from 0x80. */
static const uint16_t cp1250[128] = {
    0x20AC, 0x81, 0x201A, 0x83, 0x201E, 0x2026, 0x2020, 0x2021, 0x88, 0x2030, 0x160, 0x2039, 0x15A, 0x164, 0x17D, 0x179,
    0x90, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x98, 0x2122, 0x161, 0x203A, 0x15B, 0x165, 0x17E, 0x17A,
    0xA0, 0x2C7, 0x2D8, 0x141, 0xA4, 0x104, 0xA6, 0xA7, 0xA8, 0xA9, 0x15E, 0xAB, 0xAC, 0xAD, 0xAE, 0x17B,
    0xB0, 0xB1, 0x2DB, 0x142, 0xB4, 0xB5, 0xB6, 0xB7, 0xB8, 0x105, 0x15F, 0xBB, 0x13D, 0x2DD, 0x13E, 0x17C,
    0x154, 0xC1, 0xC2, 0x102, 0xC4, 0x139, 0x106, 0xC7, 0x10C, 0xC9, 0x118, 0xCB, 0x11A, 0xCD, 0xCE, 0x10E,
    0x110, 0x143, 0x147, 0xD3, 0xD4, 0x150, 0xD6, 0xD7, 0x158, 0x16E, 0xDA, 0x170, 0xDC, 0xDD, 0x162, 0xDF,
    0x155, 0xE1, 0xE2, 0x103, 0xE4, 0x13A, 0x107, 0xE7, 0x10D, 0xE9, 0x119, 0xEB, 0x11B, 0xED, 0xEE, 0x10F,
    0x111, 0x144, 0x148, 0xF3, 0xF4, 0x151, 0xF6, 0xF7, 0x159, 0x16F, 0xFA, 0x171, 0xFC, 0xFD, 0x163, 0x2D9,
};
static const uint16_t cp1252[32] = {
    0x20AC, 0x81, 0x201A, 0x192, 0x201E, 0x2026, 0x2020, 0x2021, 0x2C6, 0x2030, 0x160, 0x2039, 0x152, 0x8D, 0x17D, 0x8F,
    0x90, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x2DC, 0x2122, 0x161, 0x203A, 0x153, 0x9D, 0x17E, 0x178,
};

/* The file as UTF-8, whatever it was; s is taken. */
static char *as_utf8(unsigned char *s, size_t n, const char *lang)
{
    if (n >= 3 && !memcmp(s, "\xEF\xBB\xBF", 3)) {
        memmove(s, s + 3, n - 3);
        s[n - 3] = '\0';
        return (char *)s;
    }
    int big = n >= 2 && s[0] == 0xFE && s[1] == 0xFF, wide = big || (n >= 2 && s[0] == 0xFF && s[1] == 0xFE);
    if (!wide && utf8_right(s, n))
        return (char *)s;
    char *o = malloc(n * 3 + 5), *p = o;
    if (!o) {
        free(s);
        return NULL;
    }
    if (wide) {
        for (size_t i = 2; i + 1 < n; i += 2) {
            uint32_t c = big ? (uint32_t)s[i] << 8 | s[i + 1] : (uint32_t)s[i + 1] << 8 | s[i];
            if (c >= 0xD800 && c < 0xDC00 && i + 3 < n) {
                uint32_t d = big ? (uint32_t)s[i + 2] << 8 | s[i + 3] : (uint32_t)s[i + 3] << 8 | s[i + 2];
                if (d >= 0xDC00 && d < 0xE000) {
                    c = 0x10000 + ((c - 0xD800) << 10) + (d - 0xDC00);
                    i += 2;
                }
            }
            if (c)
                p += utf8_put(p, c);
        }
    } else {
        static const char *const east[] = { "hu", "pl", "cs", "sk", "ro", "hr", "sl", "sr", "bs" };
        int central = 0;
        for (size_t i = 0; i < sizeof east / sizeof *east; i++)
            central |= lang && !strncmp(lang, east[i], 2);
        for (size_t i = 0; i < n; i++)
            p += utf8_put(p, s[i] < 0x80 ? s[i] : central ? cp1250[s[i] - 0x80] : s[i] < 0xA0 ? cp1252[s[i] - 0x80] : s[i]);
    }
    *p = '\0';
    free(s);
    return o;
}

/* Is the comma at p a number's ("12,5"), not one between values? */
static int decimal_comma(const char *start, const char *p)
{
    const char *a = p, *z = p + 1;
    while (a > start && a[-1] >= '0' && a[-1] <= '9')
        a--;
    while (*z >= '0' && *z <= '9')
        z++;
    return a < p && z > p + 1 && *z != ',' && (a == start || a[-1] != ',');
}

/* The one that is in most lines equally often; of two, the one that is no
   decimal sign. comma: numbers have one in this language. */
static int guess(const char *s, int comma)
{
    static const char kinds[] = ";\t,|";
    int best = comma ? ';' : ',', points = 0;
    if (!strncasecmp(s, "sep=", 4) && s[4] && strchr("\r\n", s[5]))
        return s[4];
    for (const char *k = kinds; *k; k++) {
        int first = -1, same = 0, lines = 0, n = 0, quoted = 0;
        for (const char *p = s; lines < 50; p++) {
            if (*p == '"')
                quoted = !quoted;
            else if (*p == *k && !quoted)
                n += !(comma && *k == ',' && decimal_comma(s, p));
            if (!*p || (*p == '\n' && !quoted)) {
                if (n && first < 0)
                    first = n;
                same += n && n == first;
                lines++;
                n = 0;
                if (!*p)
                    break;
            }
        }
        int got = first > 0 ? same : 0;
        if (got > points) {
            points = got;
            best = *k;
        }
    }
    return best;
}

ShBook *sh_read_csv(const char *path, const char *lang, int separator, int numbers, char *why, size_t n)
{
    FILE *f = fopen(path, "rb");
    unsigned char *raw = NULL;
    size_t size = 0, cap = 0, got = 0;
    if (f) {
        do {
            size += got;
            if (size + 1 >= cap) {
                cap = cap ? cap * 2 : 65536;
                unsigned char *p = cap > 512u << 20 ? NULL : realloc(raw, cap);
                if (!p) {
                    fclose(f);
                    free(raw);
                    snprintf(why, n, "too big");
                    return NULL;
                }
                raw = p;
            }
        } while ((got = fread(raw + size, 1, cap - size - 1, f)) > 0);
    }
    if (!f || ferror(f)) {
        snprintf(why, n, "%s", strerror(errno));
        if (f)
            fclose(f);
        free(raw);
        return NULL;
    }
    fclose(f);
    raw[size] = '\0';
    int wide = size >= 2 && ((raw[0] == 0xFF && raw[1] == 0xFE) || (raw[0] == 0xFE && raw[1] == 0xFF));
    if (!wide && memchr(raw, 0, size)) {
        free(raw);
        snprintf(why, n, "not a text file");
        return NULL;
    }
    char *text = as_utf8(raw, size, lang);
    ShBook *b = text ? sh_new() : NULL;
    if (!b) {
        free(text);
        snprintf(why, n, "out of memory");
        return NULL;
    }
    sh_set_locale(b, lang ? lang : "en");
    ShSheet *s = sh_sheet(b, 0);
    const char *p = text;
    if (!separator)
        separator = guess(p, b->lang->decimal == ',');
    if (!strncasecmp(p, "sep=", 4))
        p += strcspn(p, "\n") + (strchr(p, '\n') != NULL);
    sh_hold(b, 1);
    sh_begin(b);
    struct out o = { 0 };
    const struct lang *l = b->lang;
    for (int r = 0, c = 0; *p;) {
        int quoted = *p == '"';
        o.n = 0;
        if (quoted) {
            for (p++; *p && (*p != '"' || p[1] == '"'); p++) {
                if (*p == '\r' && p[1] == '\n')
                    continue;
                p += *p == '"';
                out_char(&o, *p);
            }
            p += *p == '"';
        }
        for (; *p && *p != separator && *p != '\n' && !(*p == '\r' && (p[1] == '\n' || !p[1])); p++)
            out_char(&o, *p);
        out_char(&o, '\0');
        if (o.failed)
            break;
        if (*o.p && r < SH_ROWS && c < SH_COLS) {
            double v;
            char form[96] = "";
            /* 007 and +36 1 234 5678 are no numbers to calculate with. */
            const char *d = o.p + (*o.p == '-');
            int number = numbers && !quoted && !(d[0] == '0' && d[1] >= '0' && d[1] <= '9' && !strpbrk(d, "-./:")) && *d != '+' &&
                         (parse_number(l, b->epoch, o.p, &v, form) || parse_number(sh_lang("en"), b->epoch, o.p, &v, form));
            if (number) {
                put_content(s, r, c, (struct content){ .kind = SH_NUMBER, .number = v });
                if (*form) {
                    ShStyle st;
                    sh_style_init(&st);
                    snprintf(st.format, sizeof st.format, "%s", form);
                    put_style(s, r, c, style_id(b, &st));
                }
            } else if (numbers && !quoted && (!strcmp(o.p, "TRUE") || !strcmp(o.p, "FALSE"))) {
                put_content(s, r, c, (struct content){ .kind = SH_BOOL, .number = *o.p == 'T' });
            } else {
                char *t = strdup(o.p);
                if (t)
                    put_content(s, r, c, (struct content){ .kind = SH_TEXT, .text = t });
            }
        }
        if (*p == separator) {
            p++;
            c++;
        } else {
            p += *p == '\r';
            p += *p == '\n';
            r++;
            c = 0;
        }
    }
    free(o.p);
    free(text);
    sh_end(b);
    sh_hold(b, 0);
    sh_forget(b);
    return b;
}

int csv_write(const ShSheet *s, const char *path, int separator)
{
    int rows, cols, bad = 0;
    FILE *f = fopen(path, "wb");
    if (!f)
        return -1;
    if (!separator)
        separator = s->book->lang->decimal == ',' ? ';' : ',';
    sh_used(s, &rows, &cols);
    char room[SH_SHOWN];
    for (int r = 0; r < rows; r++) {
        int last = -1;
        for (int c = sh_next_col(s, r, -1); c >= 0; c = sh_next_col(s, r, c))
            last = c;
        for (int c = 0; c <= last; c++) {
            size_t n = sh_shown(s, r, c, room, sizeof room, NULL);
            char *t = room;
            if (n >= sizeof room) {
                t = malloc(n + 1);
                if (!t) {
                    bad = 1;
                    break;
                }
                sh_shown(s, r, c, t, n + 1, NULL);
            }
            if (c)
                fputc(separator, f);
            if (strchr(t, separator) || strpbrk(t, "\"\r\n")) {
                fputc('"', f);
                for (const char *p = t; *p; p++) {
                    if (*p == '"')
                        fputc('"', f);
                    fputc(*p, f);
                }
                fputc('"', f);
            } else {
                fputs(t, f);
            }
            if (t != room)
                free(t);
        }
        fputs("\r\n", f);
    }
    bad |= ferror(f);
    int err = errno;
    if (fclose(f) != 0 && !bad)
        return -1;
    errno = err;
    return bad ? -1 : 0;
}

int sh_write_csv(const ShSheet *s, const char *path, int separator)
{
    char real[PATH_MAX], part[PATH_MAX];
    if (keep_begin(path, real, part) != 0)
        return -1;
    if (csv_write(s, part, separator) != 0) {
        int err = errno;
        unlink(part);
        errno = err;
        return -1;
    }
    return keep_end(part, real);
}
