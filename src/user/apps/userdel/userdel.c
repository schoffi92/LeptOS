/*
 * userdel - remove an account (root).
 *
 *   userdel [-r] NAME
 *
 * NAME's lines go from /etc/passwd, /etc/group and /etc/shadow; with -r
 * their home /home/NAME too (never another place). Root and the system's
 * accounts (uid below 1000) stay, and so does the last administrator.
 * Their files elsewhere keep their uid. lib/users.h. Ends with
 * "userdel: done".
 *
 * Exit status: 0, 1 on an error, 2 on wrong usage.
 */

#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "users.h"

int main(int argc, char **argv)
{
    int home = argc == 3 && !strcmp(argv[1], "-r");
    if (argc != 2 + home || argv[argc - 1][0] == '-') {
        fprintf(stderr, "usage: userdel [-r] NAME\n");
        return 2;
    }
    const char *name = argv[argc - 1];
    if (geteuid() != 0) {
        fprintf(stderr, "userdel: only root may remove accounts (sudo userdel ...)\n");
        return 1;
    }
    int64_t r = users_remove(name, home);
    if (r < 0) {
        fprintf(stderr, "userdel: %s: %s\n", name, users_error(r));
        return 1;
    }
    printf("userdel: %s removed%s\nuserdel: done\n", name, home ? ", and their home" : "");
    return 0;
}
