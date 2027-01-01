/*
 * lock.c - the locks newlib takes, and the POSIX layer's own.
 *
 * newlib is built with retargetable locking (tools/build-newlib.sh): where
 * it must not be interrupted by another thread -- malloc, a FILE, the
 * atexit list -- it calls __retarget_lock_acquire and friends on a
 * _LOCK_T, a pointer to a struct __lock it leaves for us to define. Some
 * locks are static objects with fixed names (__lock___malloc_recursive_mutex
 * ...), the rest are made at run time (__retarget_lock_init: one per FILE).
 *
 * A lock is a futex mutex (rat.h) plus, for the recursive kind, its owner
 * and how many times the owner took it. The owner is the thread pointer
 * (%fs:0, the TCB's self pointer, docs/threads.md): different in every
 * thread, and read without a system call.
 *
 * All of these, the static ones included, must be defined here: newlib's
 * libc.a has no-op versions of the lot in one member (misc/lock.o), which
 * tools/shlib-archives.sh drops from libc.so because we define some of
 * them -- so we define all of them.
 */
#include <stdint.h>
#include <stdlib.h>
#include <sys/lock.h>

#include "rat.h"
#include "posix.h"

static inline uintptr_t thread_self(void)
{
    uintptr_t tp;
    __asm__ volatile("mov %%fs:0, %0" : "=r"(tp));
    return tp;
}

void posix_lock(struct posix_lock *l)
{
    uintptr_t me = thread_self();
    if (__atomic_load_n(&l->owner, __ATOMIC_RELAXED) == me) {
        l->count++;                     /* ours already: only count it */
        return;
    }
    rat_mutex_lock(&l->mutex);
    __atomic_store_n(&l->owner, me, __ATOMIC_RELAXED);
    l->count = 1;
}

int posix_trylock(struct posix_lock *l)
{
    uintptr_t me = thread_self();
    if (__atomic_load_n(&l->owner, __ATOMIC_RELAXED) == me) {
        l->count++;
        return 1;
    }
    if (!rat_mutex_trylock(&l->mutex))
        return 0;
    __atomic_store_n(&l->owner, me, __ATOMIC_RELAXED);
    l->count = 1;
    return 1;
}

void posix_unlock(struct posix_lock *l)
{
    if (--l->count == 0) {
        __atomic_store_n(&l->owner, 0, __ATOMIC_RELAXED);
        rat_mutex_unlock(&l->mutex);
    }
}

/* ---- newlib's ---------------------------------------------------------- */

/* fork (posix.h). A FILE's own lock is not among them: a child must not use
   a stream another thread was busy with, as POSIX has it. */
static void one_lock(struct posix_lock *l, int take)
{
    if (take)
        posix_lock(l);
    else
        posix_unlock(l);
}

/* One kind serves both: a plain lock taken twice by one thread would hang
   it, and newlib never does that on purpose. */
struct __lock {
    struct posix_lock l;
};

struct __lock __lock___sfp_recursive_mutex;
struct __lock __lock___atexit_recursive_mutex;
struct __lock __lock___at_quick_exit_mutex;
struct __lock __lock___malloc_recursive_mutex;
struct __lock __lock___env_recursive_mutex;
struct __lock __lock___tz_mutex;
struct __lock __lock___dd_hash_mutex;
struct __lock __lock___arc4random_mutex;

void posix_fork_locks(int take)
{
    struct posix_lock *all[] = {
        &posix_dl_lock, &posix_maps_lock, &posix_streams_lock, &__lock___sfp_recursive_mutex.l,
        &__lock___tz_mutex.l, &__lock___dd_hash_mutex.l, &__lock___arc4random_mutex.l,
        &__lock___env_recursive_mutex.l,
    };
    int n = (int)(sizeof all / sizeof *all);
    for (int i = 0; i < n; i++)
        one_lock(all[take ? i : n - 1 - i], take);
}

void posix_fork_malloc_lock(int take)
{
    one_lock(&__lock___malloc_recursive_mutex.l, take);
}

void __retarget_lock_init(_LOCK_T *lock)
{
    *lock = calloc(1, sizeof(struct __lock));   /* NULL: works unlocked */
}

void __retarget_lock_init_recursive(_LOCK_T *lock)
{
    __retarget_lock_init(lock);
}

void __retarget_lock_close(_LOCK_T lock)
{
    free(lock);
}

void __retarget_lock_close_recursive(_LOCK_T lock)
{
    free(lock);
}

void __retarget_lock_acquire(_LOCK_T lock)
{
    if (lock)
        posix_lock(&lock->l);
}

void __retarget_lock_acquire_recursive(_LOCK_T lock)
{
    if (lock)
        posix_lock(&lock->l);
}

/* 1: taken (newlib's own no-op version says so too). */
int __retarget_lock_try_acquire(_LOCK_T lock)
{
    return lock ? posix_trylock(&lock->l) : 1;
}

int __retarget_lock_try_acquire_recursive(_LOCK_T lock)
{
    return lock ? posix_trylock(&lock->l) : 1;
}

void __retarget_lock_release(_LOCK_T lock)
{
    if (lock)
        posix_unlock(&lock->l);
}

void __retarget_lock_release_recursive(_LOCK_T lock)
{
    if (lock)
        posix_unlock(&lock->l);
}
