/*
 * mount - show the mount table, or mount a filesystem server at a path.
 *
 *   mount                 list what is mounted where
 *   mount <server> <dir>  route <dir>, and everything under it, to <server>
 *                         (root only; replaces any mount already at <dir>)
 *
 * The table lives in mountd; the change becomes visible to running programs
 * at their next path lookup.
 */

#include <stdio.h>
#include <fs.h>
#include <rat/abi.h>

int main(int argc, char **argv)
{
    if (argc == 1) {
        static struct mount_entry t[MOUNT_MAX];     /* 5 KiB: not on the stack */
        int64_t n = fs_mount_list(t, MOUNT_MAX);
        if (n < 0) {
            fprintf(stderr, "mount: cannot read the mount table (%ld)\n", (long)n);
            return 1;
        }
        int shown = (int)(n < MOUNT_MAX ? n : MOUNT_MAX);
        for (int i = 0; i < shown; i++)
            printf("%s on %s\n", t[i].server, t[i].at);
        return 0;
    }
    if (argc != 3) {
        fprintf(stderr, "usage: mount                 (list the mount table)\n"
                        "       mount <server> <dir>  (mount a server at dir; root only)\n");
        return 2;
    }
    int64_t r = fs_mount(argv[2], argv[1]);
    if (r < 0) {
        fprintf(stderr, "mount: %s\n",
                r == RAT_EPERM  ? "only root may mount" :
                r == RAT_ENOENT ? "no mount service" :
                r == RAT_ENOSPC ? "the mount table is full" :
                                  "the mount failed");
        return 1;
    }
    return 0;
}
