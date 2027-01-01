/*
 * printf (POSIX): the shell's built-in (builtin.c) and /bin/printf
 * (apps/printf), from this one source.
 *
 *   printf FORMAT [ARG...]
 *
 * FORMAT is printed with its escapes (\n \t \\ \a \b \f \r \v \NNN octal,
 * \xHH) and conversions, each taking the next ARG:
 *
 *   %s  a string            %b  a string with the escapes above worked out
 *   %c  its first character %d %i %u %o %x %X  an integer ('c: c's code)
 *   %e %E %f %F %g %G       a number          %%  a percent sign
 *
 * with flags (- + space 0 #), a width and a precision, either of which
 * may be * (from an ARG). Missing ARGs are empty / 0. When ARGs are left
 * over, the FORMAT is used again for them. A number that is not one is
 * reported, and the status is 1.
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int status;
static char **args;
static int nargs, argi;

static const char *next_arg(void)
{
    return argi < nargs ? args[argi++] : NULL;
}

/* An escape at *p (just after the backslash); its byte, *p moved on.
   in_b: %b's rules (\0NNN, \c ends everything: -2). */
static int escape(const char **p, int in_b)
{
    const char *s = *p;
    int c;
    switch (*s) {
    case 'n': c = '\n'; break;
    case 't': c = '\t'; break;
    case '\\': c = '\\'; break;
    case 'a': c = '\a'; break;
    case 'b': c = '\b'; break;
    case 'f': c = '\f'; break;
    case 'r': c = '\r'; break;
    case 'v': c = '\v'; break;
    case 'e': c = 0x1B; break;
    case '"': c = '"'; break;
    case '\'': c = '\''; break;
    case 'c':
        if (in_b) {
            *p = s + 1;
            return -2;
        }
        *p = s;
        return '\\';
    case 'x': {
        int v = 0, k = 0;
        s++;
        for (; k < 2; k++, s++) {
            int d = *s >= '0' && *s <= '9' ? *s - '0' : *s >= 'a' && *s <= 'f' ? *s - 'a' + 10
                  : *s >= 'A' && *s <= 'F' ? *s - 'A' + 10 : -1;
            if (d < 0)
                break;
            v = v * 16 + d;
        }
        if (!k) {
            *p = s - 1;         /* "\x" alone: as it is */
            return '\\';
        }
        *p = s;
        return v;
    }
    default:
        if (*s >= '0' && *s <= '7') {
            int v = 0, max = in_b && *s == '0' ? 4 : 3;
            for (int k = 0; k < max && *s >= '0' && *s <= '7'; k++, s++)
                v = v * 8 + (*s - '0');
            *p = s;
            return v & 0xFF;
        }
        *p = s;                 /* not an escape: the backslash stays */
        return '\\';
    }
    *p = s + 1;
    return c;
}

/* %b's argument; 1 if \c said to stop. */
static int put_b(const char *s)
{
    while (*s) {
        if (*s == '\\' && s[1]) {
            s++;
            int c = escape(&s, 1);
            if (c == -2)
                return 1;
            putchar(c);
        } else {
            putchar(*s++);
        }
    }
    return 0;
}

/* An integer argument: decimal, 0x hex, 0 octal, or 'c / "c (the
   character's code). */
static long long int_arg(const char *s)
{
    if (!s)
        return 0;
    if (*s == '\'' || *s == '"')
        return (unsigned char)s[1];
    char *end;
    errno = 0;
    long long v = strtoll(s, &end, 0);
    if (end == s || *end || errno) {
        fprintf(stderr, "printf: %s: not a valid number\n", s);
        status = 1;
    }
    return v;
}

static double float_arg(const char *s)
{
    if (!s)
        return 0;
    if (*s == '\'' || *s == '"')
        return (unsigned char)s[1];
    char *end;
    double v = strtod(s, &end);
    if (end == s || *end) {
        fprintf(stderr, "printf: %s: not a valid number\n", s);
        status = 1;
    }
    return v;
}

/* The format once; 1 if %b's \c said to stop. */
static int run_format(const char *f)
{
    while (*f) {
        if (*f == '\\') {
            f++;
            if (!*f) {
                putchar('\\');
                break;
            }
            putchar(escape(&f, 0));
            continue;
        }
        if (*f != '%') {
            putchar(*f++);
            continue;
        }
        if (f[1] == '%') {
            putchar('%');
            f += 2;
            continue;
        }
        /* %[flags][width][.precision]conversion, rebuilt for libc's printf */
        char spec[64];
        size_t n = 0;
        spec[n++] = *f++;
        while (*f && strchr("-+ 0#", *f) && n < 20)
            spec[n++] = *f++;
        if (*f == '*') {
            f++;
            n += (size_t)snprintf(spec + n, sizeof spec - n, "%d", (int)int_arg(next_arg()));
        } else {
            while (*f >= '0' && *f <= '9' && n < 40)
                spec[n++] = *f++;
        }
        if (*f == '.') {
            spec[n++] = *f++;
            if (*f == '*') {
                f++;
                n += (size_t)snprintf(spec + n, sizeof spec - n, "%d", (int)int_arg(next_arg()));
            } else {
                while (*f >= '0' && *f <= '9' && n < 60)
                    spec[n++] = *f++;
            }
        }
        while (*f == 'l' || *f == 'h' || *f == 'L' || *f == 'j' || *f == 'z' || *f == 't')
            f++;                /* sizes mean nothing here */
        char conv = *f;
        if (!conv) {
            fprintf(stderr, "printf: %s: missing conversion\n", spec);
            status = 1;
            break;
        }
        f++;
        const char *a;
        switch (conv) {
        case 's':
        case 'c':
            a = next_arg();
            if (!a)
                a = "";
            spec[n++] = 's';
            spec[n] = '\0';
            if (conv == 'c') {
                char one[2] = { a[0], 0 };  /* its first character, padded as %s */
                printf(spec, one);
            } else {
                printf(spec, a);
            }
            break;
        case 'b': {
            a = next_arg();
            if (put_b(a ? a : ""))
                return 1;
            break;
        }
        case 'd': case 'i':
            spec[n++] = 'l';
            spec[n++] = 'l';
            spec[n++] = 'd';
            spec[n] = '\0';
            printf(spec, int_arg(next_arg()));
            break;
        case 'u': case 'o': case 'x': case 'X':
            spec[n++] = 'l';
            spec[n++] = 'l';
            spec[n++] = conv;
            spec[n] = '\0';
            printf(spec, (unsigned long long)int_arg(next_arg()));
            break;
        case 'e': case 'E': case 'f': case 'F': case 'g': case 'G': case 'a': case 'A':
            spec[n++] = conv;
            spec[n] = '\0';
            printf(spec, float_arg(next_arg()));
            break;
        default:
            fprintf(stderr, "printf: %%%c: invalid conversion\n", conv);
            status = 1;
            return 1;
        }
    }
    return 0;
}

static int b_printf(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: printf FORMAT [ARG...]\n");
        return 2;
    }
    if (!strcmp(argv[1], "--")) {
        argv++;
        argc--;
        if (argc < 2)
            return 0;
    }
    status = 0;
    args = argv + 2;
    nargs = argc - 2;
    argi = 0;
    /* the format again while arguments are left (and it takes some) */
    do {
        int before = argi;
        if (run_format(argv[1]) || argi == before)
            break;
    } while (argi < nargs);
    return fflush(stdout) == 0 ? status : 1;
}
