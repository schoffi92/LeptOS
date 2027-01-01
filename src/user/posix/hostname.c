/*
 * gethostname(): this computer's name, as uname gives it (/etc/hostname).
 * There is no sethostname: the name is a file only root writes, and the
 * hostname command does it. In a file of its own: programs from before
 * it (Dropbear's port) bring their own, beside our uname.
 */
#include <errno.h>
#include <string.h>
#include <sys/utsname.h>
#include <unistd.h>

int gethostname(char *name, size_t len)
{
    struct utsname u;
    if (uname(&u) < 0)
        return -1;
    size_t n = strlen(u.nodename) + 1;
    memcpy(name, u.nodename, n < len ? n : len);
    if (n > len) {                          /* cut, with no 0 at its end */
        errno = ENAMETOOLONG;
        return -1;
    }
    return 0;
}
