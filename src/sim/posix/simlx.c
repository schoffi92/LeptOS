/*
 * simlx.c: what LeptOS's POSIX layer needs around it on the host.
 *
 * The layer's own files (src/user/posix: syscalls.c, posix.c, dirent.c,
 * popen.c, pwd.c, utsname.c) are compiled against the host's headers,
 * then every name they define gets the prefix lx_ (objcopy; mk/sim.mk),
 * in them and in the programs built on them (sh, the coreutils). So a
 * program's open() is LeptOS's: descriptors, pipes and terminals as on
 * LeptOS, files on its file system. What this file adds:
 *
 *   - the start: LeptOS's crt0 and posix_start take RAT_FDS, RAT_CWD and
 *     RAT_UMASK out of the environment and set up the descriptor table,
 *     the working directory and the umask; here a constructor does it
 *   - mkstemp and mkostemp, on LeptOS's open (stdio on its descriptors is
 *     lxstdio.c, built and renamed with the layer)
 *   - glob, which the host's C library would answer from the host's
 *     folders: the host's glob, given LeptOS's opendir and stat (on
 *     Windows, which has none, newlib's is built with the layer)
 *   - what the layer takes from a file not built here: its lock (lock.c,
 *     on newlib's locks: a pthread mutex)
 */
#define _GNU_SOURCE
#include <errno.h>
#include <dirent.h>
#include <fcntl.h>
#ifndef _WIN32
#include <glob.h>
#endif
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include "rat.h"
#include "posix.h"

/* LeptOS's, with their new names. */
int lx_open(const char *path, int flags, ...);
void lx_posix_fds_inherit(const char *spec);
void lx_posix_set_cwd(const char *path);
void lx_posix_set_umask(const char *octal);
DIR *lx_opendir(const char *path);
struct dirent *lx_readdir(DIR *d);
int lx_closedir(DIR *d);
int lx_stat(const char *path, struct stat *st);
int lx_lstat(const char *path, struct stat *st);

/* ---- temporary files ---------------------------------------------- */

int lx_mkostemp(char *tmpl, int flags)
{
    size_t n = strlen(tmpl);
    if (n < 6 || strcmp(tmpl + n - 6, "XXXXXX")) {
        errno = EINVAL;
        return -1;
    }
    static const char abc[] = "abcdefghijklmnopqrstuvwxyz0123456789";
    for (int tries = 0; tries < 100; tries++) {
        for (int i = 0; i < 6; i++)
            tmpl[n - 6 + i] = abc[(unsigned)rand() % 36];
        int fd = lx_open(tmpl, O_RDWR | O_CREAT | O_EXCL | flags, 0600);
        if (fd >= 0 || errno != EEXIST)
            return fd;
    }
    return -1;
}

int lx_mkstemp(char *tmpl)
{
    return lx_mkostemp(tmpl, 0);
}

/* ---- glob ------------------------------------------------------------ */

#ifndef _WIN32

static void *g_opendir(const char *path) { return lx_opendir(path); }
static struct dirent *g_readdir(void *d) { return lx_readdir(d); }
static void g_closedir(void *d) { lx_closedir(d); }

int lx_glob(const char *pattern, int flags, int (*errfunc)(const char *, int), glob_t *g)
{
    g->gl_opendir = g_opendir;
    g->gl_readdir = g_readdir;
    g->gl_closedir = g_closedir;
    g->gl_stat = lx_stat;
    g->gl_lstat = lx_lstat;
    return glob(pattern, flags | GLOB_ALTDIRFUNC, errfunc, g);
}
#endif

/* ---- the start ------------------------------------------------------ */

extern char **environ;

static int take(const char *s, const char *var, const char **value)
{
    size_t n = strlen(var);
    if (strncmp(s, var, n))
        return 0;
    *value = s + n;
    return 1;
}

__attribute__((constructor)) static void lx_start(void)
{
    if (environ) {
        int out = 0;
        for (int in = 0; environ[in]; in++) {
            const char *v;
            if (take(environ[in], "RAT_FDS=", &v))
                lx_posix_fds_inherit(v);
            else if (take(environ[in], "RAT_CWD=", &v))
                lx_posix_set_cwd(v);
            else if (take(environ[in], "RAT_UMASK=", &v))
                lx_posix_set_umask(v);
            else
                environ[out++] = environ[in];
        }
        environ[out] = NULL;
    }
    srand((unsigned)(sys_getpid() * 2654435761u));
}

/* ---- what the layer takes from elsewhere ------------------------------ */

/* lock.c's recursive lock: one host mutex for all of them. */
static pthread_mutex_t big_lock;
static pthread_once_t big_once = PTHREAD_ONCE_INIT;

static void big_init(void)
{
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&big_lock, &a);
}

void posix_lock(struct posix_lock *l)
{
    (void)l;
    pthread_once(&big_once, big_init);
    pthread_mutex_lock(&big_lock);
}

int posix_trylock(struct posix_lock *l)
{
    (void)l;
    pthread_once(&big_once, big_init);
    return pthread_mutex_trylock(&big_lock) == 0;
}

void posix_unlock(struct posix_lock *l)
{
    (void)l;
    pthread_mutex_unlock(&big_lock);
}
