/*
 * simdl.c: dlopen for the simulator's Lua (Lua's loadlib.c calls it so;
 * mk/sim.mk).
 *
 * A pack's lib/lua/fast.so is a LeptOS program file, which this PC cannot
 * load. Its source is compiled a second time, for the PC (leptos-cc --sim),
 * and leptos-sim --cmodules DIR says where those copies are: siminit gives
 * it as LEPTOS_SIM_CMODULES. So /apps/x/lib/lua/a/b.so, which must be there
 * as on LeptOS, is DIR/a/b.so.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#include "simdl.h"

int lx_access(const char *path, int mode);      /* LeptOS's, on its files */

static char error[1400];

static void *find(const char *name)
{
    for (const struct simdl_export *e = simdl_exports; e->name; e++)
        if (!strcmp(e->name, name))
            return e->address;
    return NULL;
}

#ifdef _WIN32
static void *host_open(const char *file)
{
    char path[1100];
    snprintf(path, sizeof path, "%s", file);
    for (char *p = path; *p; p++)
        if (*p == '/')
            *p = '\\';
    DWORD was;
    SetThreadErrorMode(SEM_FAILCRITICALERRORS, &was);   /* no message box */
    HMODULE h = LoadLibraryExA(path, NULL, 0);
    DWORD e = GetLastError();
    SetThreadErrorMode(was, NULL);
    if (!h)
        snprintf(error, sizeof error, "%s: Windows cannot load it (error %lu)", file, (unsigned long)e);
    return (void *)h;
}
static void *host_sym(void *lib, const char *name)
{
    return (void *)(uintptr_t)GetProcAddress((HMODULE)lib, name);
}
static void host_close(void *lib) { FreeLibrary((HMODULE)lib); }
#else
static void *host_open(const char *file)
{
    void *h = dlopen(file, RTLD_NOW | RTLD_LOCAL);
    if (!h)
        snprintf(error, sizeof error, "%s", dlerror());
    return h;
}
static void *host_sym(void *lib, const char *name) { return dlsym(lib, name); }
static void host_close(void *lib) { dlclose(lib); }
#endif

void *simdl_open(const char *path, int mode)
{
    static const char folder[] = "/lib/lua/";
    (void)mode;
    if (lx_access(path, 4) != 0) {
        snprintf(error, sizeof error, "%s: cannot open it: no such file", path);
        return NULL;
    }
    const char *rest = NULL;
    for (const char *p = path; (p = strstr(p, folder)); p++)
        rest = p + sizeof folder - 1;
    if (!rest)
        rest = strrchr(path, '/') ? strrchr(path, '/') + 1 : path;
    const char *dir = getenv("LEPTOS_SIM_CMODULES");
    char file[1100] = "";
    FILE *f = NULL;
    if (dir && *dir && snprintf(file, sizeof file, "%s/%s", dir, rest) < (int)sizeof file)
        f = fopen(file, "rb");
    if (!f) {
        snprintf(error, sizeof error,
                 "no build of it for this PC (leptos-cc --sim, leptos-sim --cmodules DIR)\n"
                 "\t%s is for LeptOS; the simulator needs its source\n"
                 "\tbuilt a second time: leptos-cc --sim -shared -o DIR/%s ...%s%s%s",
                 path, rest, *file ? "\n\t(there is no " : "", file, *file ? ")" : "");
        return NULL;
    }
    fclose(f);

    void *lib = host_open(file);
    if (!lib)
        return NULL;
    const struct simdl_table *t = host_sym(lib, "leptos_sim_imports");
    if (!t || t->version != SIMDL_VERSION) {
        snprintf(error, sizeof error, "%s: not made by this devkit's leptos-cc --sim", file);
        host_close(lib);
        return NULL;
    }
    for (const struct simdl_import *i = t->imports; i->name; i++) {
        void *a = find(i->name);
        if (!a) {
            snprintf(error, sizeof error, "%s: the simulator has no %s", file, i->name);
            host_close(lib);
            return NULL;
        }
        *i->slot = i->data ? *(void **)a : a;
    }
    return lib;
}

void *simdl_sym(void *lib, const char *name)
{
    void *p = host_sym(lib, name);
    if (!p)
        snprintf(error, sizeof error, "undefined symbol: %s", name);
    return p;
}

char *simdl_error(void) { return error; }

int simdl_close(void *lib)
{
    host_close(lib);
    return 0;
}
