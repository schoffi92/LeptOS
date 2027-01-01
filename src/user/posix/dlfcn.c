/*
 * dlfcn.c - dlopen, dlsym, dlclose, dlerror (<dlfcn.h>).
 *
 * The dynamic loader stays mapped while a program runs and does the work
 * itself: it started the program with a pointer to its services
 * (lib/ldso_api.h), which crt0_dyn passed to posix_start_dyn and that to
 * posix_set_ldso. A static program has none, and every call fails.
 *
 * The loader's data is not made for two threads at once: posix_dl_lock keeps
 * them apart (dlopen and dlsym, and the thread-local storage it hands out
 * for new threads). dlerror's message is each thread's own, as POSIX asks.
 */
#include <dlfcn.h>
#include <limits.h>
#include <stddef.h>
#include <string.h>
#include <unistd.h>

#include "ldso_api.h"
#include "posix.h"

static const struct ldso_api *ldso;
struct posix_lock posix_dl_lock;
static RAT_PER_THREAD char error[200];
static RAT_PER_THREAD int has_error;

void posix_set_ldso(const void *api)
{
    const struct ldso_api *a = api;
    if (a && a->magic == LDSO_API_MAGIC && a->version >= LDSO_API_VERSION)
        ldso = a;
}

static void set_error(const char *msg)
{
    strncpy(error, msg, sizeof error - 1);
    error[sizeof error - 1] = 0;
    has_error = 1;
}

/* The loader's reason for the last failure, kept until dlerror reads it. */
static void take_loader_error(const char *fallback)
{
    const char *e = ldso->error();
    set_error(e ? e : fallback);
}

void *dlopen(const char *file, int flags)
{
    (void)flags;
    if (!ldso) {
        set_error("dlopen: not a dynamically linked program");
        return NULL;
    }
    /* "./plugin.so": the loader knows no current folder, libc does. */
    char full[PATH_MAX];
    if (file && file[0] != '/' && strchr(file, '/')) {
        size_t n, len = strlen(file);
        if (!getcwd(full, sizeof full) || (n = strlen(full)) + len + 2 > sizeof full) {
            set_error("dlopen: the path is too long");
            return NULL;
        }
        full[n] = '/';
        memcpy(full + n + 1, file, len + 1);
        file = full;
    }
    posix_lock(&posix_dl_lock);
    void *h = ldso->open(file);
    if (!h)
        take_loader_error("dlopen failed");
    posix_unlock(&posix_dl_lock);
    return h;
}

void *dlsym(void *handle, const char *name)
{
    if (!ldso) {
        set_error("dlsym: not a dynamically linked program");
        return NULL;
    }
    posix_lock(&posix_dl_lock);
    void *a = ldso->sym(handle, name);
    if (!a)
        take_loader_error("undefined symbol");
    posix_unlock(&posix_dl_lock);
    return a;
}

int dlclose(void *handle)
{
    (void)handle;               /* nothing is unloaded */
    return 0;
}

char *dlerror(void)
{
    if (!has_error)
        return NULL;
    has_error = 0;
    return error;
}

void *posix_tls_new(void)
{
    if (!ldso)
        return NULL;            /* a static program: no threads this way */
    posix_lock(&posix_dl_lock);
    void *tp = ldso->tls_new();
    posix_unlock(&posix_dl_lock);
    return tp;
}

void posix_tls_free(void *tp)
{
    posix_lock(&posix_dl_lock);
    ldso->tls_free(tp);
    posix_unlock(&posix_dl_lock);
}
