/*
 * spawn.h for LeptOS's POSIX layer built for the host (src/sim/posix).
 *
 * posix.c is written against newlib's <spawn.h>, where the two types are
 * pointers to the layer's own structures; glibc's are structures. Only
 * the layer's own files see this header (it shadows glibc's); a program
 * built with glibc's passes the address of its larger structure, in whose
 * first bytes the layer keeps its pointer.
 */
#ifndef SIM_SPAWN_H
#define SIM_SPAWN_H

#include <sched.h>
#include <signal.h>
#include <sys/types.h>

typedef struct __posix_spawnattr *posix_spawnattr_t;
typedef struct __posix_spawn_file_actions *posix_spawn_file_actions_t;

int posix_spawn(pid_t *, const char *, const posix_spawn_file_actions_t *,
                const posix_spawnattr_t *, char *const[], char *const[]);
int posix_spawnp(pid_t *, const char *, const posix_spawn_file_actions_t *,
                 const posix_spawnattr_t *, char *const[], char *const[]);
int posix_spawn_file_actions_init(posix_spawn_file_actions_t *);
int posix_spawn_file_actions_destroy(posix_spawn_file_actions_t *);
int posix_spawn_file_actions_addopen(posix_spawn_file_actions_t *, int, const char *, int, mode_t);
int posix_spawn_file_actions_adddup2(posix_spawn_file_actions_t *, int, int);
int posix_spawn_file_actions_addclose(posix_spawn_file_actions_t *, int);
int posix_spawnattr_init(posix_spawnattr_t *);
int posix_spawnattr_destroy(posix_spawnattr_t *);

#endif
