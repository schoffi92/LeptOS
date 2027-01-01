/* <pthread_time.h>, which MinGW's <time.h> includes: its clocks' types and
   constants, but LeptOS's functions (src/user/posix/posix.c).

   Since MinGW-w64 14 these are inline functions in its header: posix.c
   could not define them, and a program's call would go to Windows, past the
   layer. So they get other names here, and nobody calls them. */
#ifndef LX_WIN_PTHREAD_TIME_H
#define LX_WIN_PTHREAD_TIME_H

#define nanosleep       lx_mingw_nanosleep
#define clock_nanosleep lx_mingw_clock_nanosleep
#define clock_getres    lx_mingw_clock_getres
#define clock_gettime   lx_mingw_clock_gettime
#define clock_settime   lx_mingw_clock_settime
#include_next <pthread_time.h>
#undef nanosleep
#undef clock_nanosleep
#undef clock_getres
#undef clock_gettime
#undef clock_settime

int nanosleep(const struct timespec *request, struct timespec *remain);
int clock_nanosleep(clockid_t clock_id, int flags, const struct timespec *request,
                    struct timespec *remain);
int clock_getres(clockid_t clock_id, struct timespec *res);
int clock_gettime(clockid_t clock_id, struct timespec *tp);
int clock_settime(clockid_t clock_id, const struct timespec *tp);

#endif
