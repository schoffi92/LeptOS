/* <stdlib.h>: MinGW's, with the POSIX calls it has not (setenv, reallocf: lxwin.c;
   mkstemp, realpath: LeptOS's POSIX layer). */
#ifndef LX_WIN_STDLIB_H
#define LX_WIN_STDLIB_H

#include_next <stdlib.h>
#include <sys/types.h>

/* The environment: the C runtime's (unless syscalls.c's -Denviron). */
#ifndef environ
#define environ _environ
#endif

int setenv(const char *name, const char *value, int overwrite);
int unsetenv(const char *name);
void *reallocf(void *p, size_t size);
int mkstemp(char *tmpl);
int mkostemp(char *tmpl, int flags);
char *realpath(const char *path, char *resolved);

#endif
