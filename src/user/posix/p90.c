/*
 * The smaller interfaces of POSIX.1-1990 (IEEE 1003.1) that LeptOS was
 * missing (docs/posix.md): creat, getgroups, ctermid, ttyname, pathconf
 * and fpathconf, and the line speeds of termios. sigsetjmp and siglongjmp
 * are in posix/sigjmp.asm; tcdrain, tcflow, tcflush and tcsendbreak with
 * the other terminal calls in posix/syscalls.c.
 *
 * LeptOS only: the simulator's programs take these from the host.
 */

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <setjmp.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/termios.h>
#include <unistd.h>

#include <rat/fs.h>
#include <rat/pty.h>
#include <rat/ratfs.h>

#include "fs.h"
#include "posix.h"

/* posix/sigjmp.asm keeps the mask in one word after the jmp_buf. */
_Static_assert(sizeof(sigset_t) == sizeof(long long), "sigjmp_buf's mask is one word");
_Static_assert(sizeof(jmp_buf) == __LEPT_SIGJMP_SAVED * sizeof(long long), "sigjmp_buf layout");

int creat(const char *path, mode_t mode)
{
    return open(path, O_WRONLY | O_CREAT | O_TRUNC, mode);
}

/* A process has no supplementary groups (yet): the list is empty. */
int getgroups(int size, gid_t list[])
{
    (void)list;
    if (size < 0) {
        errno = EINVAL;
        return -1;
    }
    return 0;
}

/* The controlling terminal's name: always /dev/tty, which open() turns
   into the terminal itself (posix/syscalls.c). */
char *ctermid(char *s)
{
    static char name[L_ctermid];
    if (!s)
        s = name;
    strcpy(s, "/dev/tty");
    return s;
}

/* Pseudo-terminals have no names in the file tree; the controlling one is
   /dev/tty. Any other terminal: NULL, which the standard allows when "the
   pathname cannot be determined". */
char *ttyname(int fd)
{
    if (!isatty(fd))
        return NULL;                    /* errno: EBADF or ENOTTY */
    int tty = posix_controlling_fd();
    if (tty >= 0 && posix_pty_handle(fd) >= 0 && posix_pty_handle(fd) == posix_pty_handle(tty))
        return "/dev/tty";
    errno = ENODEV;
    return NULL;
}

/* ---- pathconf ----------------------------------------------------------- */

/* The limits of a filesystem, by the kind its server reports (lib/fs.c:
   "ratfs", "ext2", "fat", "iso9660"; "" for /dev, /proc and packs). */
static long limit(const char *kind, int name)
{
    switch (name) {
    case _PC_LINK_MAX:
        return strcmp(kind, "ext2") == 0 ? 32000 : 1;  /* RatFS, FAT: no hard links */
    case _PC_NAME_MAX:
        return strcmp(kind, "ratfs") == 0 ? RATFS_NAME_MAX - 1 : FS_NAME_MAX - 1;
    case _PC_PATH_MAX:
        return FS_PATH_MAX;
    case _PC_PIPE_BUF:
        return PTY_PIPE_ATOMIC;
    case _PC_MAX_CANON:
        return PTY_MAX_CANON;
    case _PC_MAX_INPUT:
        return PTY_MAX_INPUT;
    case _PC_CHOWN_RESTRICTED:
        return _POSIX_CHOWN_RESTRICTED;
    case _PC_NO_TRUNC:
        return _POSIX_NO_TRUNC;
    case _PC_VDISABLE:
        return _POSIX_VDISABLE;
    default:
        errno = EINVAL;
        return -1;
    }
}

long pathconf(const char *path, int name)
{
    struct stat st;
    if (stat(path, &st) < 0)
        return -1;                      /* ENOENT and friends, as stat says */
    char full[FS_PATH_MAX];
    struct fs_statfs s = { 0 };
    if (posix_path(path, full) < 0)
        return -1;
    if (fs_statfs(full, &s) < 0)
        s.kind[0] = 0;
    return limit(s.kind, name);
}

long fpathconf(int fd, int name)
{
    struct fs_statfs s = { 0 };
    int r = posix_fd_statfs(fd, &s);
    if (r < 0)
        return -1;
    if (r > 0)
        s.kind[0] = 0;                  /* a pipe or terminal: the general limits */
    return limit(s.kind, name);
}

/* ---- line speeds -------------------------------------------------------- */

/* One speed for both directions, in c_cflag (CBAUD), as Linux keeps it. */
speed_t cfgetospeed(const struct termios *t)
{
    return t->c_cflag & CBAUD;
}

speed_t cfgetispeed(const struct termios *t)
{
    return t->c_cflag & CBAUD;
}

int cfsetospeed(struct termios *t, speed_t speed)
{
    if (speed & ~(speed_t)CBAUD) {
        errno = EINVAL;
        return -1;
    }
    t->c_cflag = (t->c_cflag & ~(tcflag_t)CBAUD) | speed;
    return 0;
}

/* 0 is "the same as the output speed" (POSIX.1-1990, 7.1.3). */
int cfsetispeed(struct termios *t, speed_t speed)
{
    return speed == 0 ? 0 : cfsetospeed(t, speed);
}
