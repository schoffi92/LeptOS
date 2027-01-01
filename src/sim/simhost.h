/*
 * simhost.h: what the simulator's kernel (simkernel.c) and libratsim
 * (ratsim.c) need from the host operating system, in one place.
 *
 * simhost_posix.c is Linux's (Unix sockets, POSIX shared memory, memfd +
 * fexecve, futexes); simhost_win32.c is Windows's (AF_UNIX sockets through
 * Winsock, named file mappings, a program written out and started with
 * CreateProcess, WaitOnAddress). Everything else in the simulator's kernel
 * and libratsim is the same code on both.
 */
#ifndef SIMHOST_H
#define SIMHOST_H

#include <stddef.h>
#include <stdint.h>

/* ---- the clock, sleeping ------------------------------------------------ */

uint64_t host_now_ns(void);             /* monotonic */
void host_sleep_ms(uint64_t ms);        /* 0: give up the processor */

/* ---- connections: a local stream socket named by a path ------------------ */

typedef intptr_t host_sock;             /* -1: none */

/* A listening socket at `path` (made fresh; only this user may connect),
   or -1 with *why set. Non-blocking. */
host_sock host_listen(const char *path, const char **why);
host_sock host_accept(host_sock listener);          /* -1: none waiting */
host_sock host_connect(const char *path);           /* blocking; -1: failed */
void host_sock_close(host_sock s);
void host_unlink(const char *path);
/* Send or receive what can be: bytes, 0 (receive: the peer closed),
   HOST_AGAIN (a non-blocking socket has no room or nothing), -1 failed. */
#define HOST_AGAIN (-2)
long host_send(host_sock s, const void *buf, size_t len);
long host_recv(host_sock s, void *buf, size_t len);
/* Wait until one of `s` can be read (or closed), at most timeout_ms (-1:
   no limit); ready[i] says which. The number ready, 0 on timeout, -1 on an
   error. */
int host_poll(const host_sock *s, int n, int *ready, int timeout_ms);
/* A directory for the socket and the kernel's temporary files. */
const char *host_runtime_dir(void);

/* ---- shared memory: named objects --------------------------------------- */

/* simkernel makes them (`keep`: what holds one alive, for host_shm_remove);
   programs map them by name. */
int host_shm_create(const char *name, uint64_t size, intptr_t *keep);
void host_shm_remove(const char *name, intptr_t keep);
void *host_shm_map(const char *name, uint64_t size, int read_only);
void host_shm_unmap(void *addr, uint64_t size);
/* The object's name for a simkernel (its host pid) and an id. */
void host_shm_name(char *out, size_t size, uint64_t kernel, uint64_t id);

/* ---- programs ----------------------------------------------------------- */

typedef intptr_t host_image;            /* -1: none */

int host_is_program(const uint8_t *image, size_t size);    /* for this host? */
/* The program's bytes made runnable (`tag`, unique, keeps their files apart). */
host_image host_image_make(const char *name, uint64_t tag, const uint8_t *image, size_t size);
void host_image_free(host_image img);   /* one that was not started */
/* Start it with argv and a NULL-terminated environment: its host pid, 0 if
   it could not be. The image is used up either way. */
uint64_t host_start(host_image img, char *const argv[], char *const env[]);
void host_kill(uint64_t pid);           /* one host_start started */
/* A socket that can be read when a started program has ended; then
   host_reap, until it returns 0, gives each: its pid and exit code (128 +
   the signal for a killed one; *crashed set for a crash). */
host_sock host_child_events(void);
uint64_t host_reap(uint64_t *code, int *crashed);
/* The host pid at the other end of a connection; `claimed` is what the
   program said it is, for a host that cannot tell. */
uint64_t host_peer_pid(host_sock s, uint64_t claimed);
uint64_t host_cpu_ticks(uint64_t pid);  /* its CPU time, 1/100 s */
/* The host variables a simulated program still needs (a window, sound,
   the system's own on Windows). */
int host_var_passes(const char *entry);
uint64_t host_self_pid(void);
int host_setenv(const char *name, const char *value);
/* At the end: stop what host_start started that is still running, remove
   its files. */
void host_cleanup(void);

/* ---- memory, random bytes, the machine ---------------------------------- */

void *host_mem_alloc(void *hint, uint64_t size);    /* zeroed; NULL: none */
int host_mem_free(void *addr, uint64_t size);       /* 0 or -1 */
int host_mem_protect(void *addr, uint64_t size, int write, int exec);
int host_random(void *buf, size_t len);             /* 0 or -1 */
void host_mem_info(uint64_t *total_kib, uint64_t *free_kib);

/* ---- futexes (one process's words) -------------------------------------- */

/* 0: woken (or a spurious wake), 1: *word was not expected, 2: timed out. */
int host_futex_wait(volatile uint32_t *word, uint32_t expected, uint64_t ms);
long host_futex_wake(volatile uint32_t *word, uint64_t count);

/* ---- this program ------------------------------------------------------- */

const char *host_program_name(void);    /* its file's name, without .exe */
/* Ask the kernel to end cleanly on Ctrl+C / a terminate request. */
void host_on_quit(void (*fn)(void));

#endif
