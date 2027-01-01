/*
 * simport.h: the few POSIX calls the simulator's own host-side programs
 * (siminit, the test drivers) make that Windows's C library has not.
 * Nothing on Linux. (simfs, which works on the PC's files, has its own:
 * fs/simfs_win32.h.)
 */
#ifndef SIM_SIMPORT_H
#define SIM_SIMPORT_H

#ifdef _WIN32
#include <direct.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static inline char *sim_strsep(char **s, const char *delim)
{
    char *start = *s;
    if (!start)
        return NULL;
    char *end = start + strcspn(start, delim);
    if (*end) {
        *end = 0;
        *s = end + 1;
    } else {
        *s = NULL;
    }
    return start;
}

static inline char *sim_strndup(const char *s, size_t n)
{
    size_t len = strnlen(s, n);
    char *d = malloc(len + 1);
    if (d) {
        memcpy(d, s, len);
        d[len] = 0;
    }
    return d;
}

/* The full path of something that is there, with '/' (out: 4096 bytes). */
static inline char *sim_realpath(const char *path, char *out)
{
    struct _stat64 st;
    if (!_fullpath(out, path, 4096) || _stat64(out, &st) != 0)
        return NULL;
    for (char *p = out; *p; p++)
        if (*p == '\\')
            *p = '/';
    size_t n = strlen(out);
    while (n > 3 && out[n - 1] == '/')
        out[--n] = 0;
    return out;
}

#define strsep(s, d)    sim_strsep(s, d)
#define strndup(s, n)   sim_strndup(s, n)
#define realpath(p, o)  sim_realpath(p, o)
#define mkdir(p, mode)  _mkdir(p)
#endif

#endif
