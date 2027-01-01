#pragma once

/*
 * Where a volume appears: /mnt/<name>, chosen by the filesystem server that
 * serves it, which mounts itself there (ext2fs, and fs on a partition).
 * The name is, in this order:
 *
 *   the volume's label        made safe for a path ('/', control
 *                              characters and a leading '.' become '_')
 *   its UUID                  xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx
 *   the block device's name   part1, disk2: for a volume with neither
 *
 * If something is already mounted there, -2, -3, ... is added. The
 * directory is made on the root filesystem if it is missing, so ls /mnt
 * shows it. Needs root (mounting does).
 */

#include <stddef.h>
#include <stdint.h>

/* Mount the server registered as `server` under /mnt; label may be NULL or
   "", uuid NULL or all zeros. The mount point is written to at (n bytes).
   Returns 0, or a negative RAT_E* code. */
int64_t automount(const char *server, const char *label, size_t label_len,
                  const uint8_t uuid[16], const char *device, char *at, size_t n);
