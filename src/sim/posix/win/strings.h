/* <strings.h>: the case-blind compares (MinGW's C library has them). */
#ifndef LX_WIN_STRINGS_H
#define LX_WIN_STRINGS_H

#include <stddef.h>

int strcasecmp(const char *a, const char *b);
int strncasecmp(const char *a, const char *b, size_t n);
int ffs(int i);

#endif
