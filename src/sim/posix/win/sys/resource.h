/* <sys/resource.h>: getrusage of LeptOS's POSIX layer. */
#ifndef LX_WIN_SYS_RESOURCE_H
#define LX_WIN_SYS_RESOURCE_H

#include <sys/time.h>

#define RUSAGE_SELF     0
#define RUSAGE_CHILDREN -1
#define RUSAGE_THREAD   1

struct rusage {
    struct timeval ru_utime;
    struct timeval ru_stime;
    long ru_maxrss;
};

int getrusage(int who, struct rusage *usage);

#endif
