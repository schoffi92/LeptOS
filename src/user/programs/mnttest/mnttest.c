/*
 * mnttest - read a file from the filesystem mounted at /mnt/part1.
 *
 * init starts diskpart, which serves partition 1 of the in-memory disk
 * image as "part1", and a second fs on it as "fs2", which mounts itself at
 * /mnt/part1 (a RatFS has no label: the partition's name). This reads
 * /mnt/part1/label.txt, which lives in the partition's own RatFS -- proving
 * the whole path: MBR -> partition device -> a second filesystem -> mounted
 * and reachable by name.
 */

#include "rat.h"
#include "fs.h"

int main(uint64_t arg0, uint64_t arg1)
{
    (void)arg0;
    (void)arg1;

    struct fs_stat st;
    int64_t h = -1;
    for (int i = 0; i < 100 && h < 0; i++) {    /* fs2 mounts itself: give it time */
        h = fs_open("/mnt/part1/label.txt", FS_READ_ACCESS, 0, &st);
        if (h < 0)
            sys_sleep(20);
    }
    if (h < 0) {
        rat_printf("mnttest: cannot open /mnt/part1/label.txt (%ld)\n", h);
        return 1;
    }
    char buf[128] = { 0 };
    int64_t n = fs_read((uint32_t)h, 0, buf, sizeof(buf) - 1);
    fs_close((uint32_t)h);
    if (n <= 0) {
        rat_printf("mnttest: cannot read /mnt/part1/label.txt (%ld)\n", n);
        return 2;
    }
    for (char *p = buf; *p; p++)
        if (*p == '\n') {
            *p = '\0';
            break;
        }
    rat_printf("mnttest: /mnt/part1 (a RatFS on partition 1) says: \"%s\"\n", buf);
    return 0;
}
