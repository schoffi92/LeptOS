/*
 * umount - remove a mount, so its path routes to whatever is underneath it
 * again (usually the root filesystem). Root only; "/" cannot be unmounted.
 *
 *   umount <dir>
 */

#include <stdio.h>
#include <fs.h>
#include <rat/abi.h>

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: umount <dir>\n");
        return 2;
    }
    int64_t r = fs_umount(argv[1]);
    if (r < 0) {
        fprintf(stderr, "umount: %s\n",
                r == RAT_EPERM  ? "only root may unmount" :
                r == RAT_EINVAL ? "that cannot be unmounted" :
                r == RAT_ENOENT ? "nothing is mounted there" :
                                  "the unmount failed");
        return 1;
    }
    return 0;
}
