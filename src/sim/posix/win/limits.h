/* <limits.h>: MinGW's, with LeptOS's (newlib's) POSIX limits. */
#ifndef LX_WIN_LIMITS_H
#define LX_WIN_LIMITS_H

#include_next <limits.h>

#undef PATH_MAX
#define PATH_MAX       1024
#define NAME_MAX       255
#define ARG_MAX        65536
#define HOST_NAME_MAX  64
#define LOGIN_NAME_MAX 32
#define NGROUPS_MAX    16
#define _POSIX2_RE_DUP_MAX 255
#define RE_DUP_MAX     _POSIX2_RE_DUP_MAX
#ifndef SSIZE_MAX
#define SSIZE_MAX      LLONG_MAX
#endif

#endif
