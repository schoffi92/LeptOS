/* <sys/times.h>: times of LeptOS's POSIX layer. */
#ifndef LX_WIN_SYS_TIMES_H
#define LX_WIN_SYS_TIMES_H

#include <time.h>

struct tms {
    clock_t tms_utime;
    clock_t tms_stime;
    clock_t tms_cutime;
    clock_t tms_cstime;
};

clock_t times(struct tms *t);

#endif
