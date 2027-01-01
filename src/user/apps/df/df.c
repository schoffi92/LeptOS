/*
 * df - how full the filesystems are.
 *
 *   df          each mounted filesystem that has a size: its server, size,
 *               used, free (in KiB), how full, and where it is mounted
 *   df -h       sizes as 1.5G, 300M, ...
 *   df path...  the filesystems those paths are on
 *
 * The mounts come from mountd (as for "mount"), the numbers from each
 * server (statvfs). Synthetic ones (/dev, /proc) have no size and are
 * left out unless named.
 */

#include <stdio.h>
#include <string.h>
#include <sys/statvfs.h>
#include <unistd.h>

#include <fs.h>

static int human;

static void size(char *buf, size_t n, unsigned long long kib)
{
    if (!human) {
        snprintf(buf, n, "%llu", kib);
        return;
    }
    const char *u = "KMGTP";
    double d = (double)kib;
    int i = 0;
    while (d >= 1024 && i < 4) {
        d /= 1024;
        i++;
    }
    snprintf(buf, n, d < 10 && i ? "%.1f%c" : "%.0f%c", d, u[i]);
}

static int row(const char *server, const char *at, int named)
{
    struct statvfs v;
    if (statvfs(at, &v) != 0) {
        if (named)
            fprintf(stderr, "df: %s: cannot read its size\n", at);
        return named;
    }
    unsigned long long frag = v.f_frsize ? v.f_frsize : v.f_bsize;
    unsigned long long total = v.f_blocks * frag / 1024, avail = v.f_bavail * frag / 1024;
    unsigned long long freek = v.f_bfree * frag / 1024;
    if (!total && !named)
        return 0;
    unsigned long long used = total - freek;
    char t[24], u[24], a[24];
    size(t, sizeof t, total);
    size(u, sizeof u, used);
    size(a, sizeof a, avail);
    int pct = used + avail ? (int)((used * 100 + used + avail - 1) / (used + avail)) : 0;
    printf("%-16s %10s %10s %10s %4d%% %s\n", server, t, u, a, pct, at);
    return 0;
}

int main(int argc, char **argv)
{
    int c;
    while ((c = getopt(argc, argv, "hkP")) != -1) {
        if (c == 'h') {
            human = 1;
        } else if (c != 'k' && c != 'P') {
            fprintf(stderr, "usage: df [-h] [path...]\n");
            return 1;
        }
    }
    static struct mount_entry t[MOUNT_MAX];
    int64_t n = fs_mount_list(t, MOUNT_MAX);
    if (n < 0) {
        fprintf(stderr, "df: cannot read the mount table\n");
        return 1;
    }
    int count = (int)(n < MOUNT_MAX ? n : MOUNT_MAX), status = 0;
    printf("%-16s %10s %10s %10s %5s %s\n", "Filesystem", human ? "Size" : "1K-blocks", "Used",
           "Available", "Use%", "Mounted on");
    if (optind == argc) {
        for (int i = 0; i < count; i++)
            row(t[i].server, t[i].at, 0);
        return 0;
    }
    /* a path: the longest mount point that is a prefix of it */
    for (int k = optind; k < argc; k++) {
        char abs[1024];
        if (argv[k][0] == '/') {
            snprintf(abs, sizeof abs, "%s", argv[k]);
        } else {
            char cwd[512];
            if (!getcwd(cwd, sizeof cwd))
                strcpy(cwd, "/");
            snprintf(abs, sizeof abs, "%s/%s", strcmp(cwd, "/") ? cwd : "", argv[k]);
        }
        int best = -1;
        size_t best_len = 0;
        for (int i = 0; i < count; i++) {
            size_t l = strlen(t[i].at);
            int under = !strcmp(t[i].at, "/") || (!strncmp(abs, t[i].at, l) && (abs[l] == '/' || !abs[l]));
            if (under && (best < 0 || l > best_len)) {
                best = i;
                best_len = l;
            }
        }
        if (best < 0) {
            fprintf(stderr, "df: %s: not on a mounted filesystem\n", argv[k]);
            status = 1;
            continue;
        }
        status |= row(t[best].server, t[best].at, 1);
    }
    return status;
}
