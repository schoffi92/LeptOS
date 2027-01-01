/*
 * uname - what system this is.
 *
 *   uname        the system's name (LeptOS)
 *   uname -a     all: name, host, release, version, machine
 *   -s -n -r -v -m -o   each part (-o: the operating system, also LeptOS)
 */

#include <stdio.h>
#include <string.h>
#include <sys/utsname.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    int s = 0, n = 0, r = 0, v = 0, m = 0, o = 0, c;
    while ((c = getopt(argc, argv, "asnrvmop")) != -1) {
        switch (c) {
        case 'a': s = n = r = v = m = o = 1; break;
        case 's': s = 1; break;
        case 'n': n = 1; break;
        case 'r': r = 1; break;
        case 'v': v = 1; break;
        case 'm': case 'p': m = 1; break;
        case 'o': o = 1; break;
        default:
            fprintf(stderr, "usage: uname [-asnrvmo]\n");
            return 1;
        }
    }
    if (!(s | n | r | v | m | o))
        s = 1;
    struct utsname u;
    if (uname(&u) != 0) {
        perror("uname");
        return 1;
    }
    const char *parts[6];
    int k = 0;
    if (s) parts[k++] = u.sysname;
    if (n) parts[k++] = u.nodename;
    if (r) parts[k++] = u.release;
    if (v) parts[k++] = u.version;
    if (m) parts[k++] = u.machine;
    if (o) parts[k++] = "LeptOS";
    for (int i = 0; i < k; i++)
        printf("%s%s", i ? " " : "", parts[i]);
    putchar('\n');
    return 0;
}
