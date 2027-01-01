#pragma once

/* Internal helpers of the POSIX layer. */

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#include "rat.h"

struct fs_stat;

/* RAT_E* code -> errno value. */
int posix_errno(int64_t rat_error);

/* posix/signal.c sets it: after RAT_EINTR from a server call, 1 if the
   handler that ran asked for SA_RESTART (lib/fs.c holds the pointer).
   rat_restartable(r): send the call again. The simulator has no signals. */
#ifndef RAT_SIM
extern __attribute__((visibility("hidden"))) int (*rat_restart_hook)(void);
#define rat_restartable(r) ((r) == RAT_EINTR && rat_restart_hook && rat_restart_hook())
/* How many signal handlers have run in this thread: poll() and select()
   end with EINTR when it changes while they wait. */
unsigned posix_handlers_run(void) __attribute__((visibility("hidden")));
#else
#define rat_restartable(r) 0
#define posix_handlers_run() 0u
#endif

/* Set errno from a RAT_E* code and return -1, the POSIX way of failing. */
int posix_fail(int64_t rat_error);

/* A POSIX path -> the absolute path the filesystem server takes: relative
   paths start at the working directory, and ".", ".." and repeated slashes
   are resolved by looking at the text alone (right, because RatFS has no
   symbolic links). out has room for FS_PATH_MAX bytes. Returns 0, or -1
   with errno set. */
int posix_path(const char *path, char *out);

/* May this process do `want` (R_OK, W_OK, X_OK bits) to the file `st`
   describes? The same rule as the filesystem server (one class of bits:
   owner, else group, else others), plus the one for running programs:
   root may read and write anything, but runs only what has an x bit. */
int posix_may(const struct fs_stat *st, int want);

/* The file creation mask (umask), passed on to children as RAT_UMASK. */
mode_t posix_umask(void);
void posix_set_umask(const char *octal);

/* The working directory, always absolute and resolved ("/" at the start). */
const char *posix_cwd(void);
void posix_set_cwd(const char *path);

/* Before the first thread starts (thread.c): the descriptions move into
   shared memory now, not at the first fork, under the threads' hands. */
void posix_share_table(void);

/* The descriptor table a child will get (posix_spawn): a copy of ours,
   changed by the file actions, then encoded for the child's environment.
   The functions return 0 or an errno value. */
struct posix_fd_plan;
struct posix_fd_plan *posix_fd_plan_new(int share);
void posix_fd_plan_free(struct posix_fd_plan *plan);
int posix_fd_plan_open(struct posix_fd_plan *plan, int fd, const char *path, int flags,
                       mode_t mode);
/* Give the (suspended) child `pid` the plan's open files: their handles
   under the same numbers. */
int posix_fd_plan_grant(const struct posix_fd_plan *plan, uint64_t pid);
const uint64_t *posix_fd_plan_keep(const struct posix_fd_plan *plan);
int posix_fd_plan_dup2(struct posix_fd_plan *plan, int oldfd, int newfd);
int posix_fd_plan_finish(struct posix_fd_plan *plan);
int posix_fd_plan_close(struct posix_fd_plan *plan, int fd);
int posix_fd_plan_encode(struct posix_fd_plan *plan, char *buf, size_t size);

/* In a child, at startup: rebuild the table from the parent's RAT_FDS. */
void posix_fds_inherit(const char *spec);

/* exec: our descriptors for the new program (RAT_FDS), what it must undo
   for the ones left out (RAT_DROP), and the shared tables the kernel must
   keep mapped. 0 or E2BIG. */
int posix_exec_fds(char *fds_out, size_t fds_size, char *drop_out, size_t drop_size,
                   uint64_t keep[RAT_EXEC_KEEP]);
/* At startup, after exec: undo RAT_DROP. */
void posix_exec_drop(const char *spec);
/* Was this program started set-ID (rat_ids.secure)? Then its environment
   is its caller's: startup believes no RAT_DROP, takes RAT_FDS's shared
   descriptions as copies, and ld.so ignores RAT_EXE. */
int posix_started_setid(void);

/* An app that defines `const size_t posix_stack_size = N;` runs main on a
   stack of N bytes instead of the kernel's 16 KiB (posix.c). These tell
   how much of it was ever used, and its size (0 if there is none). */
size_t posix_stack_used(void);
size_t posix_stack_total(void);

/* The pty slave handle behind fd (sudo grants it to the program it runs as
   root), or -1 if fd is not the slave end of a pseudo-terminal. */
int posix_pty_handle(int fd);

/* The descriptor holding our controlling terminal (/dev/tty), or -1
   (errno ENXIO). */
int posix_controlling_fd(void);

/* The filesystem behind fd: 0 (filled), 1 (fd is no file), -1 (EBADF). */
struct fs_statfs;
int posix_fd_statfs(int fd, struct fs_statfs *s);

/* Threads (docs/threads.md) */

/* fork: run the pthread_atfork handlers: 0 prepare, 1 parent, 2 child. */
void posix_atfork_run(int when);

/* Does the process have more than one thread? (In the simulator the host's
   threads are used, which nobody counts: perhaps.) */
#ifndef RAT_SIM
int posix_other_threads(void) __attribute__((visibility("hidden")));
#else
#define posix_other_threads() 1
#endif

/* A recursive lock (lock.c): the thread holding it may take it again, and
   must give it back as often. Zero-initialised. newlib's locks are these. */
struct posix_lock {
    struct rat_mutex mutex;
    uintptr_t owner;            /* the holder's thread pointer, 0: none */
    uint32_t count;
};
void posix_lock(struct posix_lock *l);
int posix_trylock(struct posix_lock *l);    /* 1: taken */
void posix_unlock(struct posix_lock *l);

/* fork copies the locks as they are, but not the threads that hold them: so
   it takes them first, and parent and child both give them back. In this
   order, which no other place turns round: those of files, streams, threads
   and the environment, then the descriptors' (fork's own), then malloc's. */
extern struct posix_lock posix_dl_lock __attribute__((visibility("hidden")));
extern struct posix_lock posix_streams_lock __attribute__((visibility("hidden")));
void posix_fork_locks(int take) __attribute__((visibility("hidden")));
void posix_fork_malloc_lock(int take) __attribute__((visibility("hidden")));
/* thread.c's share: 1 before; 0 in the parent; -1 in the child, which has
   this thread only. */
void posix_fork_threads(int when) __attribute__((visibility("hidden")));

/* Thread-local storage for a new thread, from the dynamic loader (dlfcn.c):
   its thread pointer, or NULL. */
void *posix_tls_new(void);
void posix_tls_free(void *tp);

/* Sockets (socket.c) and the descriptor table (syscalls.c) */
/* mmap's list of shared regions (posix.c); held over fork. */
extern struct posix_lock posix_maps_lock;

struct posix_sock;
int posix_sock_datagrams(const struct posix_sock *s);   /* is it UDP? */
int posix_fd_new_socket(struct posix_sock *s);      /* a new fd, or -1 (EMFILE) */
struct posix_sock *posix_fd_sock(int fd);           /* NULL: errno EBADF / ENOTSOCK */
int posix_fd_valid(int fd);
/* poll() on a descriptor that is not a socket: the ready events now;
   *later = 1 if it may become readable while poll waits (a terminal). */
int posix_fd_local_ready(int fd, int events, int *later);
ssize_t posix_sock_read(struct posix_sock *s, void *buf, size_t len);
ssize_t posix_sock_write(struct posix_sock *s, const void *buf, size_t len);
void posix_sock_close(struct posix_sock *s);
int posix_sock_nonblock(struct posix_sock *s, int set);    /* set -1: only ask */

/* Run argv[] as root through the sudo service, on this terminal (fds 0-2
   must be a pseudo-terminal). Shows the trusted password prompt, starts
   the program sharing our terminal, waits for it, and returns an
   enum sudo_result (SUDO_STARTED on success). *pid gets the program's
   pid. Sets errno and returns -1 on a local error (e.g. ENOTTY). */
int posix_sudo_run(char *const argv[], long *pid);
/* The same as another user (user NULL: root). *status gets how the program
   ended, as waitpid gives it, or -1 if that is not known. */
int posix_sudo_run_as(const char *user, char *const argv[], long *pid, int *status);

/* The wall clock: nanoseconds since 1970-01-01 UTC (from the RTC driver). */
int64_t posix_wall_ns(void);
