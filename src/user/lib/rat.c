#include "rat.h"
#include <stdarg.h>

size_t strlen(const char *s)
{
    size_t n = 0;
    while (s[n])
        n++;
    return n;
}

/* The compiler may emit calls to these even when the program doesn't. */
void *memset(void *dst, int c, size_t n)
{
    uint8_t *d = dst;
    while (n--)
        *d++ = (uint8_t)c;
    return dst;
}

void *memcpy(void *dst, const void *src, size_t n)
{
    uint8_t *d = dst;
    const uint8_t *s = src;
    while (n--)
        *d++ = *s++;
    return dst;
}

int strcmp(const char *a, const char *b)
{
    while (*a && *a == *b)
        a++, b++;
    return (unsigned char)*a - (unsigned char)*b;
}

int memcmp(const void *a, const void *b, size_t n)
{
    const uint8_t *x = a, *y = b;
    for (; n; n--, x++, y++)
        if (*x != *y)
            return *x - *y;
    return 0;
}

/* Where print and rat_printf write: the system log, or a command's standard
   output (cmdout.c). */
void (*rat_print_to)(const char *s, size_t len);

static void put(const char *s, size_t len)
{
    if (rat_print_to)
        rat_print_to(s, len);
    else
        sys_write(s, len);
}

void print(const char *s)
{
    put(s, strlen(s));
}

/* Output into a caller's buffer. Characters beyond the end are counted but
   dropped, and the result is always 0-terminated (if size > 0). */
struct out {
    char *buf;
    size_t size;
    size_t len;
};

static void out_char(struct out *o, char c)
{
    if (o->len + 1 < o->size)
        o->buf[o->len] = c;
    o->len++;
}

/* At least `width` characters: padded with `pad` ('0' or ' ') in front. */
static void out_uint(struct out *o, uint64_t v, unsigned base, int width, char pad)
{
    char digits[24];
    int i = 0;
    do {
        unsigned d = (unsigned)(v % base);
        digits[i++] = (char)(d < 10 ? '0' + d : 'a' + d - 10);
        v /= base;
    } while (v);
    for (int n = i; n < width; n++)
        out_char(o, pad);
    while (i--)
        out_char(o, digits[i]);
}

int rat_vsnprintf(char *buf, size_t size, const char *fmt, va_list ap)
{
    struct out o = { .buf = buf, .size = size, .len = 0 };

    for (; *fmt; fmt++) {
        if (*fmt != '%') {
            out_char(&o, *fmt);
            continue;
        }
        fmt++;
        char pad = ' ';
        int width = 0, left = 0;
        if (*fmt == '-') {              /* (strings only) left-aligned in the width */
            left = 1;
            fmt++;
        }
        if (*fmt == '0') {
            pad = '0';
            fmt++;
        }
        while (*fmt >= '0' && *fmt <= '9')
            width = width * 10 + (*fmt++ - '0');
        int is_long = 0;
        while (*fmt == 'l') {
            is_long = 1;
            fmt++;
        }
        switch (*fmt) {
        case 's': {
            const char *s = va_arg(ap, const char *);
            s = s ? s : "(null)";
            int n = 0;
            while (s[n])
                n++;
            for (int k = n; !left && k < width; k++)
                out_char(&o, ' ');
            for (; *s; s++)
                out_char(&o, *s);
            for (int k = n; left && k < width; k++)
                out_char(&o, ' ');
            break;
        }
        case 'c':
            out_char(&o, (char)va_arg(ap, int));
            break;
        case 'd': {
            int64_t v = is_long ? va_arg(ap, int64_t) : va_arg(ap, int);
            if (v < 0) {
                out_char(&o, '-');
                v = -v;
                width--;
            }
            out_uint(&o, (uint64_t)v, 10, width, pad);
            break;
        }
        case 'u':
            out_uint(&o, is_long ? va_arg(ap, uint64_t) : va_arg(ap, unsigned), 10, width, pad);
            break;
        case 'x':
            out_uint(&o, is_long ? va_arg(ap, uint64_t) : va_arg(ap, unsigned), 16, width, pad);
            break;
        case 'o':                       /* octal: file modes */
            out_uint(&o, is_long ? va_arg(ap, uint64_t) : va_arg(ap, unsigned), 8, width, pad);
            break;
        case 'p':
            out_char(&o, '0');
            out_char(&o, 'x');
            out_uint(&o, (uint64_t)va_arg(ap, void *), 16, 0, ' ');
            break;
        case '%':
            out_char(&o, '%');
            break;
        case '\0':
            fmt--;
            break;
        }
    }

    if (size > 0)
        buf[o.len < size ? o.len : size - 1] = '\0';
    return (int)o.len;
}

int rat_snprintf(char *buf, size_t size, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = rat_vsnprintf(buf, size, fmt, ap);
    va_end(ap);
    return n;
}

/* The argument vector, kept by crt0. The environment (NAME=value strings)
   follows argv's NULL, as the kernel lays it out: envp = argv + argc + 1. */
extern uint64_t __rat_argc;
extern char **__rat_argv;

char **rat_environ(void)
{
    if (!__rat_argv)                    /* started without an argument vector */
        return 0;
    return __rat_argv + __rat_argc + 1;
}

const char *rat_getenv(const char *name)
{
    char **envp = rat_environ();
    if (!envp)
        return 0;
    size_t n = strlen(name);
    for (int i = 0; envp[i]; i++)
        if (!memcmp(envp[i], name, n) && envp[i][n] == '=')
            return envp[i] + n + 1;
    return 0;
}

/* The whole line goes out in one system call, so output from other
   processes cannot cut into it. */
void rat_printf(const char *fmt, ...)
{
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    int n = rat_vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    put(buf, (size_t)n < sizeof(buf) ? (size_t)n : sizeof(buf) - 1);
}
