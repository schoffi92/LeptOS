#pragma once

/* FatFs (ff.c) includes <string.h>; native programs have no C library,
   so this gives it what it uses from lib/rat.h, and strchr. */

#include "rat.h"

static inline char *strchr(const char *s, int c)
{
    for (;; s++) {
        if (*s == (char)c)
            return (char *)s;
        if (!*s)
            return 0;
    }
}
