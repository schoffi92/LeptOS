#pragma once

#include <stdint.h>

/* Shared memory objects (shm.c). */

struct process;
struct shm;

#define PROCESS_MAX_SHM_MAPS 64  /* the display: a window each, and more while resizing */

/* One shared object mapped into a process. */
struct shm_mapping {
    struct shm *object;     /* NULL = free slot */
    uint64_t address;
    int read_only;
};

/* System calls; user pointers are checked here. */
int64_t shm_create(struct process *p, uint64_t size, uint64_t user_result);
int64_t shm_grant(struct process *p, uint64_t user_grant);
int64_t shm_map(struct process *p, uint64_t id, uint64_t user_result);
int64_t shm_unmap(struct process *p, uint64_t address);

/* Does [addr, addr + len) overlap a shared mapping of p, or its guest's
   memory (hvm.c)? munmap and mprotect refuse. */
int shm_overlaps(struct process *p, uint64_t addr, uint64_t len);

/* fork: child's address space maps the same objects as parent's (at the
   same addresses): it gets parent's list, each object one mapping more. */
void shm_fork(struct process *parent, struct process *child);

/* exec: map p's mapping at `address` into the new program's space `to`
   (not yet p's), at the same address and with the same access. 0, or a
   negative RAT_E* (RAT_EINVAL: p has no mapping there). Undone, with the
   rest of `to`, by shm_process_exit(to). */
int64_t shm_exec_keep(struct process *p, struct process *to, uint64_t address);

/* A set-ID grant's hold on object `id`, which p made: it stays while
   held, even with no mapping. NULL: no such object of p's. */
struct shm *shm_hold(struct process *p, uint64_t id);
void shm_drop(struct shm *s);

/* Is [addr, addr + len) a read-only mapping of s in p, from its start? */
int shm_read_only_view(struct process *p, struct shm *s, uint64_t addr, uint64_t len);

/* p is gone: give back its mappings (its address space goes anyway). */
void shm_process_exit(struct process *p);
