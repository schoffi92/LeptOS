/* tz-host.c - what lib/tz.c asks of LeptOS' files, on this machine: the zones
   are those of the sources, the system's is Budapest's. */
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

#include "fs.h"
#include "tz.h"

int64_t fs_open(const char *path, uint32_t access, uint32_t flags, struct fs_stat *st)
{
    (void)access;
    (void)flags;
    (void)st;
    if (!strcmp(path, TZ_ZONES_FILE)) return open(ZONES, O_RDONLY);
    int p[2];
    if (strcmp(path, TZ_SYSTEM_FILE) || pipe(p) != 0) return -1;
    if (write(p[1], "Europe/Budapest\n", 16) != 16) return -1;
    close(p[1]);
    return p[0];
}

int64_t fs_read(uint32_t h, uint64_t off, void *buf, size_t n)
{
    ssize_t r = pread((int)h, buf, n, (off_t)off);
    return r >= 0 ? r : read((int)h, buf, n);           /* (the pipe) */
}

int64_t fs_close(uint32_t h) { return close((int)h); }
