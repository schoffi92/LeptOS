#ifndef CALLBUFS_H
#define CALLBUFS_H

/*
 * The request and reply buffers of a client library (lib/fs.c,
 * lib/pty_client.c, posix/socket.c).
 *
 * A signal handler may read() and write() (POSIX says so, and programs do:
 * a SIGCHLD handler that writes a byte into a pipe). It can come at any
 * moment of a call to a server, also between the server's reply and its
 * use. So a handler does not use the buffers of the call it interrupts:
 * posix/signal.c counts rat_sig_level up around each handler, and each
 * level has buffers of its own. Those of the levels above 0 are mapped when
 * first used, so only programs whose handlers make calls have them.
 *
 * CALL_BUFFERS(name, type) defines name(), the calling thread's `type` for
 * where it is now.
 */

#include "rat.h"

#define RAT_SIG_LEVELS 2        /* a handler, and one that interrupts it */

#ifdef RAT_SHARED_LIB
__attribute__((weak, visibility("hidden"))) RAT_PER_THREAD int rat_sig_level;

#define CALL_BUFFERS(name, type)                                              \
    static type *name(void)                                                   \
    {                                                                         \
        static RAT_PER_THREAD type first;                                     \
        static RAT_PER_THREAD type *more[RAT_SIG_LEVELS];                     \
        int level = rat_sig_level;                                            \
        if (!level)                                                           \
            return &first;                                                    \
        if (!more[level - 1]) {                                               \
            int64_t at = sys_mmap(0, (sizeof(type) + 4095) & ~4095ull);       \
            if (at <= 0)                                                      \
                return &first;          /* no memory: share, as it must */    \
            more[level - 1] = (type *)(uintptr_t)at;                          \
        }                                                                     \
        return more[level - 1];                                               \
    }
#else                                   /* no signal handlers there */
#define CALL_BUFFERS(name, type)                                              \
    static type *name(void)                                                   \
    {                                                                         \
        static type first;                                                    \
        return &first;                                                        \
    }
#endif

#endif
