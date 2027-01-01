/*
 * basename() and dirname() (POSIX <libgen.h>): newlib declares them, and
 * its build for us leaves them out. Both may change the path they are
 * given, as POSIX allows. <libgen.h> gives basename its name in the
 * library by an asm label; GNU's other basename (<string.h>) is newlib's.
 *
 * Weak: a statically linked program may have functions of these names.
 */
#include <libgen.h>
#include <string.h>

/* Takes the slashes off the end, but not a "/" that is all there is. */
static size_t trim(char *s, size_t n)
{
    while (n > 1 && s[n - 1] == '/')
        n--;
    s[n] = 0;
    return n;
}

__attribute__((weak)) char *(basename)(char *path)
{
    if (!path || !*path)
        return (char *)".";
    trim(path, strlen(path));
    char *slash = strrchr(path, '/');
    return slash && slash[1] ? slash + 1 : path;
}

__attribute__((weak)) char *dirname(char *path)
{
    if (!path || !*path)
        return (char *)".";
    size_t n = trim(path, strlen(path));
    while (n && path[n - 1] != '/')
        n--;
    if (!n)
        return (char *)".";
    trim(path, n);
    return path;
}
