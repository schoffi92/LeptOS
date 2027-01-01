/*
 * mkfifo - make named pipes (FIFOs).
 *
 *   mkfifo a b       make each, mode 0666 as adjusted by the umask
 *   mkfifo -m 600 p  with this mode (octal), the umask not applied
 *
 * A FIFO lives on a RatFS or ext2 volume; what goes through it does not:
 * the pty service carries it from the writer to the reader, each of whom
 * waits for the other to open it.
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

int main(int argc, char **argv)
{
    long mode = -1;
    int i = 1;
    if (i < argc && strncmp(argv[i], "-m", 2) == 0) {
        const char *m = argv[i][2] ? argv[i] + 2 : (++i < argc ? argv[i] : NULL);
        char *end;
        mode = m ? strtol(m, &end, 8) : -1;
        if (!m || *m == '\0' || *end != '\0' || mode < 0 || mode > 0777) {
            fprintf(stderr, "mkfifo: bad mode\n");
            return 1;
        }
        i++;
    }
    if (i >= argc) {
        fprintf(stderr, "usage: mkfifo [-m mode] name ...\n");
        return 1;
    }
    if (mode >= 0)
        umask(0);                       /* -m: exactly this mode */
    int rc = 0;
    for (; i < argc; i++) {
        if (mkfifo(argv[i], mode >= 0 ? (mode_t)mode : 0666) < 0) {
            fprintf(stderr, "mkfifo: %s: %s\n", argv[i], strerror(errno));
            rc = 1;
        }
    }
    return rc;
}
