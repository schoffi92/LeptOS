/*
 * ratcompat - rat_* helpers that POSIX apps need from shared lib code.
 *
 * lib/gfx.c is shared between native programs and POSIX apps. On the native
 * side it gets rat_snprintf from lib/rat.c, but that file also defines
 * strlen/memcpy/memset/... which collide with newlib, so it cannot be linked
 * into a POSIX app. Provide just the two symbols gfx.c needs, over newlib's
 * vsnprintf and environ. --gc-sections keeps them only when something
 * references them.
 */

#include <stdarg.h>
#include <stdio.h>
#include <stddef.h>

extern char **environ;

/* (as it is now: with what the program set itself) */
char **rat_environ(void)
{
    return environ;
}

int rat_snprintf(char *buf, size_t size, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, size, fmt, ap);
    va_end(ap);
    return n;
}
