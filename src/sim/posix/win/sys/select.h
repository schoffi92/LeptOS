/* <sys/select.h>: select of LeptOS's POSIX layer (posix/socket.c, on
   its poll), with a POSIX fd_set, not Winsock's. */
#ifndef LX_WIN_SYS_SELECT_H
#define LX_WIN_SYS_SELECT_H

#include <sys/types.h>
#include <sys/time.h>

#define FD_SETSIZE 1024
typedef struct {
    unsigned long long fds_bits[FD_SETSIZE / 64];
} fd_set;

#define FD_ZERO(s)     __builtin_memset((s), 0, sizeof(fd_set))
#define FD_SET(fd, s)  ((s)->fds_bits[(fd) / 64] |= 1ULL << ((fd) % 64))
#define FD_CLR(fd, s)  ((s)->fds_bits[(fd) / 64] &= ~(1ULL << ((fd) % 64)))
#define FD_ISSET(fd, s) (((s)->fds_bits[(fd) / 64] >> ((fd) % 64)) & 1)

int select(int n, fd_set *rd, fd_set *wr, fd_set *ex, struct timeval *tv);

#endif
