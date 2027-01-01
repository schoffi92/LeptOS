/* <sys/cdefs.h>: MinGW's, with what newlib's posix sources (glob, regex)
   take from newlib's. */
#ifndef LX_WIN_SYS_CDEFS_H
#define LX_WIN_SYS_CDEFS_H

#include_next <sys/cdefs.h>

#ifndef __GNUC_PREREQ
#define __GNUC_PREREQ(ma, mi) (__GNUC__ > (ma) || (__GNUC__ == (ma) && __GNUC_MINOR__ >= (mi)))
#endif
#ifndef __FBSDID
#define __FBSDID(s)
#endif
#ifndef __unused
#define __unused __attribute__((unused))
#endif
#ifndef __dead2
#define __dead2 __attribute__((noreturn))
#endif

#endif
