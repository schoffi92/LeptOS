/*
 * hostname - show or change this computer's name.
 *
 *   hostname          the name
 *   hostname NAME     change it, now and for every start (root: sudo
 *                     hostname NAME): 1 to 63 letters, digits and hyphens
 *
 * The name is kept in /etc/hostname (lib/hostname.h). netd is asked to
 * tell the network's DHCP server the new one (NET_HOSTNAME); the address
 * stays. Shells show it at once; $HOSTNAME has it from the next login.
 *
 * Exit status: 0, 1 on an error, 2 on wrong usage.
 */

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <rat/net.h>
#include "hostname.h"
#include "rat.h"

/* A new file, then renamed over the old one, so a reader never sees half
   of it. */
static int save(const char *name)
{
    const char *tmp = HOSTNAME_PATH ".new";
    FILE *f = fopen(tmp, "w");
    if (!f) {
        fprintf(stderr, "hostname: %s: %s\n", tmp, strerror(errno));
        return -1;
    }
    int bad = fprintf(f, "%s\n", name) < 0;
    bad |= fclose(f) != 0;
    bad = bad || chmod(tmp, 0644) < 0;      /* whatever the umask: everyone reads it */
    if (bad || rename(tmp, HOSTNAME_PATH) < 0) {
        fprintf(stderr, "hostname: %s: %s\n", HOSTNAME_PATH, strerror(errno));
        unlink(tmp);
        return -1;
    }
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 1) {
        char name[HOSTNAME_LEN + 2];
        if (gethostname(name, sizeof name) < 0) {
            perror("hostname");
            return 1;
        }
        puts(name);
        return 0;
    }
    if (argc != 2 || !*argv[1]) {
        fprintf(stderr, "usage: hostname [NAME]\n");
        return 2;
    }
    if (!hostname_ok(argv[1])) {
        fprintf(stderr, "hostname: %s: not a name: 1 to 63 letters, digits and hyphens "
                        "(no hyphen at either end)\n", argv[1]);
        return 2;
    }
    if (geteuid() != 0) {
        fprintf(stderr, "hostname: only root may change the name (sudo hostname %s)\n", argv[1]);
        return 1;
    }
    if (save(argv[1]) < 0)
        return 1;
    int64_t net = sys_lookup(NET_NAME);     /* not running: it reads the file when it starts */
    struct net_request q = { .op = NET_HOSTNAME };
    struct net_reply a;
    if (net >= 0)
        sys_call((uint64_t)net, &q, sizeof q, &a, sizeof a);
    return 0;
}
