/*
 * usermod - what an account may do (root): be an administrator, have
 * virtual machines, link sound nodes.
 *
 *   usermod -a NAME     into the group wheel: they may use sudo
 *   usermod -A NAME     out of it (not the last one: someone must be left)
 *   usermod -v NAME     into the group virt: they may have virtual machines
 *   usermod -V NAME     out of it
 *   usermod -s NAME     into the group audio: they may add sound nodes and
 *                       link them (docs/sound.md)
 *   usermod -S NAME     out of it
 *
 * lib/users.h. Ends with "usermod: done".
 *
 * Exit status: 0, 1 on an error, 2 on wrong usage.
 */

#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "users.h"

int main(int argc, char **argv)
{
    if (argc != 3 || argv[1][0] != '-' || !argv[1][1] || !strchr("aAvVsS", argv[1][1]) ||
        argv[1][2]) {
        fprintf(stderr, "usage: usermod -a|-A|-v|-V|-s|-S NAME\n");
        return 2;
    }
    int admin = argv[1][1] == 'a';
    int virt = argv[1][1] == 'v' || argv[1][1] == 'V', guests = argv[1][1] == 'v';
    int audio = argv[1][1] == 's' || argv[1][1] == 'S', sound = argv[1][1] == 's';
    if (geteuid() != 0) {
        fprintf(stderr, "usermod: only root may change the accounts (sudo usermod ...)\n");
        return 1;
    }
    int64_t r = virt ? users_set_virt(argv[2], guests)
              : audio ? users_set_audio(argv[2], sound) : users_set_admin(argv[2], admin);
    if (r < 0) {
        fprintf(stderr, "usermod: %s: %s\n", argv[2], users_error(r));
        return 1;
    }
    if (virt)
        printf("usermod: %s may %shave virtual machines\nusermod: done\n", argv[2],
               guests ? "" : "not ");
    else if (audio)
        printf("usermod: %s may %slink sound nodes\nusermod: done\n", argv[2], sound ? "" : "not ");
    else
        printf("usermod: %s is %san administrator\nusermod: done\n", argv[2], admin ? "" : "not ");
    return 0;
}
