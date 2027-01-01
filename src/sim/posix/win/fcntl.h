/*
 * <fcntl.h>: open and fcntl of LeptOS's POSIX layer, with newlib's
 * values (what LeptOS's programs are built with), not MinGW's.
 */
#ifndef LX_WIN_FCNTL_H
#define LX_WIN_FCNTL_H

#include <sys/types.h>

#define O_RDONLY    0
#define O_WRONLY    1
#define O_RDWR      2
#define O_ACCMODE   3
#define O_APPEND    0x0008
#define O_CREAT     0x0200
#define O_TRUNC     0x0400
#define O_EXCL      0x0800
#define O_SYNC      0x2000
#define O_NONBLOCK  0x4000
#define O_NOCTTY    0x8000
#define O_CLOEXEC   0x40000
#define O_NOFOLLOW  0x100000
#define O_DIRECTORY 0x200000
#define O_DSYNC     O_SYNC
#define O_NDELAY    O_NONBLOCK
#define O_BINARY    0
#define O_TEXT      0

#define F_DUPFD     0
#define F_GETFD     1
#define F_SETFD     2
#define F_GETFL     3
#define F_SETFL     4
#define F_GETLK     7
#define F_SETLK     8
#define F_SETLKW    9
#define F_DUPFD_CLOEXEC 14
#define FD_CLOEXEC  1

#define F_RDLCK 1
#define F_UNLCK 2
#define F_WRLCK 3

struct flock {
    short l_type;
    short l_whence;
    off_t l_start;
    off_t l_len;
    pid_t l_pid;
};

#define AT_FDCWD -2
#define AT_SYMLINK_NOFOLLOW 2

int open(const char *path, int flags, ...);
int creat(const char *path, mode_t mode);
int fcntl(int fd, int cmd, ...);

#endif
