/*
 * lxhost.h: forced into LeptOS's POSIX layer when it is built for the host
 * (src/sim/posix, mk/sim.mk). The layer is written against newlib and
 * LeptOS's own headers; these are the few names it takes from them that
 * the host's (glibc's) headers do not have.
 */
#ifndef SIM_LXHOST_H
#define SIM_LXHOST_H

#include <signal.h>
#include <sys/types.h>

#ifdef _WIN32
#include <stdlib.h>                     /* environ: the C runtime's (win/stdlib.h) */
#else
extern char **environ;                  /* glibc: only with _GNU_SOURCE */
#endif

typedef void (*_sig_func_ptr)(int);     /* newlib's handler type */
#define _READ_WRITE_RETURN_TYPE ssize_t /* newlib's read and write return */

#define RAT_DIRENT_NAME_MAX 256         /* LeptOS's sys/dirent.h */

/* LeptOS's termios.h has these and struct winsize (POSIX 2024); glibc
   2.31 has the structure in sys/ioctl.h, and not the functions. */
#include <sys/ioctl.h>
int tcgetwinsize(int fd, struct winsize *w);
int tcsetwinsize(int fd, const struct winsize *w);

/* newlib's struct passwd has pw_comment beside pw_gecos; glibc's not. */
#define pw_comment pw_gecos

#endif
