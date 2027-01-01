/*
 * modestr.h - symbolic modes (u+rw,go-w), as chmod and install read them.
 * Header only, like tool.h.
 */

#ifndef MODESTR_H
#define MODESTR_H

#include <string.h>
#include <sys/stat.h>

/* The new mode for a file whose mode is old (and is a directory or not);
   -1 if s is not a mode. */
static inline int mode_apply(const char *s, int old, int is_dir)
{
    mode_t mask = umask(0);
    umask(mask);
    int mode = old & 07777;
    while (*s) {
        int who = 0;
        for (; strchr("ugoa", *s) && *s; s++)
            who |= *s == 'u' ? 04700 : *s == 'g' ? 02070 : *s == 'o' ? 01007 : 07777;
        int masked = !who;              /* no who: all, less the umask */
        if (!who)
            who = 07777;
        if (!*s || !strchr("+-=", *s))
            return -1;
        while (*s && strchr("+-=", *s)) {
            char op = *s++;
            int bits = 0;
            if (*s && strchr("ugo", *s)) {      /* copy one class's bits */
                int from = *s == 'u' ? (mode >> 6) & 7 : *s == 'g' ? (mode >> 3) & 7 : mode & 7;
                bits = from << 6 | from << 3 | from;
                s++;
            } else {
                for (; *s && strchr("rwxXst", *s); s++) {
                    switch (*s) {
                    case 'r': bits |= 0444; break;
                    case 'w': bits |= 0222; break;
                    case 'x': bits |= 0111; break;
                    case 'X': if (is_dir || (old & 0111)) bits |= 0111; break;
                    case 's': bits |= 06000; break;
                    case 't': bits |= 01000; break;
                    }
                }
            }
            bits &= who;
            if (masked)
                bits &= ~(int)mask;
            if (op == '+')
                mode |= bits;
            else if (op == '-')
                mode &= ~bits;
            else
                mode = (mode & ~(who & (is_dir ? ~06000 : ~0))) | bits; /* = clears the class first */
        }
        if (*s == ',')
            s++;
        else if (*s)
            return -1;
    }
    return mode;
}

#endif
