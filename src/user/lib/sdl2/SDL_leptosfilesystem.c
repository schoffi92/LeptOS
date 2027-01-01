/*
 * SDL_leptosfilesystem.c - SDL_GetBasePath and SDL_GetPrefPath for LeptOS
 * (docs/sdl2.md).
 *
 *   base path  the folder of the program's file, as the kernel keeps it
 *              (argv[0] is only what was typed: a name found along PATH, or
 *              a path from the current folder)
 *   pref path  $LOCALAPPDATA/<org>/<app>/, else ~/.config/<org>/<app>/ --
 *              where LeptOS programs keep their per-user settings
 *
 * Both end with '/'; the caller frees them with SDL_free.
 */
#include "SDL_internal.h"

#include "SDL_error.h"
#include "SDL_filesystem.h"

#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "rat.h"

extern char *program_invocation_name;           /* libc: argv[0] */

char *SDL_GetBasePath(void)
{
    char kept[RAT_PROC_PATH_MAX];
    const char *path = program_invocation_name;
    if (sys_procctl(RAT_PROC_GETPATH, 0, (uint64_t)kept) > 0)
        path = kept;
    char *full = realpath(path && *path ? path : ".", NULL);    /* one from the current folder */
    path = full;
    const char *slash = path ? SDL_strrchr(path, '/') : NULL;
    if (!slash) {
        free(full);
        SDL_SetError("LeptOS: the program's own path is not known");
        return NULL;
    }
    size_t n = (size_t)(slash - path) + 1;      /* with the '/' */
    char *base = SDL_malloc(n + 1);
    if (!base) {
        free(full);
        SDL_OutOfMemory();
        return NULL;
    }
    SDL_memcpy(base, path, n);
    base[n] = '\0';
    free(full);
    return base;
}

/* Make the folder unless it is there. */
static int make_dir(const char *path)
{
    if (mkdir(path, 0700) == 0 || errno == EEXIST)
        return 0;
    return SDL_SetError("LeptOS: cannot make %s: %s", path, strerror(errno));
}

char *SDL_GetPrefPath(const char *org, const char *app)
{
    if (!app || !*app) {
        SDL_InvalidParamError("app");
        return NULL;
    }
    if (!org)
        org = "";

    const char *root = getenv("LOCALAPPDATA");
    const char *home = getenv("HOME");
    const char *tail = "";
    if (!root || !*root) {
        root = home && *home ? home : "";
        tail = "/.config";
    }
    size_t n = SDL_strlen(root) + SDL_strlen(tail) + SDL_strlen(org) + SDL_strlen(app) + 4;
    char *path = SDL_malloc(n);
    if (!path) {
        SDL_OutOfMemory();
        return NULL;
    }

    /* Each folder on the way, then the whole. */
    SDL_snprintf(path, n, "%s%s", root, tail);
    if (*path && make_dir(path) < 0)
        goto fail;
    if (*org) {
        SDL_snprintf(path, n, "%s%s/%s", root, tail, org);
        if (make_dir(path) < 0)
            goto fail;
        SDL_snprintf(path, n, "%s%s/%s/%s", root, tail, org, app);
    } else {
        SDL_snprintf(path, n, "%s%s/%s", root, tail, app);
    }
    if (make_dir(path) < 0)
        goto fail;
    SDL_strlcat(path, "/", n);
    return path;

fail:
    SDL_free(path);
    return NULL;
}
