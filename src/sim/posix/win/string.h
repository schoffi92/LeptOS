/* <string.h>: MinGW's, with the POSIX names NO_OLDNAMES leaves out, and
   strings.h's, as newlib's string.h has them. */
#ifndef LX_WIN_STRING_H
#define LX_WIN_STRING_H

#include_next <string.h>
#include <strings.h>

char *strdup(const char *s);
char *strndup(const char *s, size_t n);
char *strsep(char **s, const char *delim);
char *stpcpy(char *to, const char *from);
size_t strlcpy(char *to, const char *from, size_t size);
size_t strlcat(char *to, const char *from, size_t size);
char *strsignal(int sig);
void *memrchr(const void *s, int c, size_t n);
void *mempcpy(void *to, const void *from, size_t n);
char *strcasestr(const char *s, const char *find);

#endif
