/* <dlfcn.h> for Lua's loadlib.c, whose dlopen is the simulator's
   (src/sim/lua/simdl.c; mk/sim.mk names them so). */
#ifndef LX_WIN_DLFCN_H
#define LX_WIN_DLFCN_H

#define RTLD_LAZY   1
#define RTLD_NOW    2
#define RTLD_GLOBAL 0x100
#define RTLD_LOCAL  0

void *dlopen(const char *path, int mode);
void *dlsym(void *lib, const char *name);
char *dlerror(void);
int dlclose(void *lib);

#endif
