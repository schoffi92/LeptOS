/* <sys/time.h>: MinGW's (struct timeval, gettimeofday), and the calls
   LeptOS's POSIX layer adds. */
#ifndef LX_WIN_SYS_TIME_H
#define LX_WIN_SYS_TIME_H

#include_next <sys/time.h>
#include <sys/types.h>

int utimes(const char *path, const struct timeval times[2]);
int futimes(int fd, const struct timeval times[2]);

#endif
