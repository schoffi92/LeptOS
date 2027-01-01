/*
 * stat - what the filesystem knows about files.
 *
 *   stat path...             all of it, a few lines each
 *   stat -c FORMAT path...   just what FORMAT asks, a line each:
 *       %n name   %s size   %F type   %a mode (octal)   %A mode (rwx)
 *       %u %U owner (number, name)    %g %G group      %i inode  %h links
 *       %b blocks %Y %y last change (seconds, date)    %X %x last read  %%
 *   stat -L ...              a link's target rather than the link
 *
 * A time of 0 is not known: a file from before RatFS kept times. RatFS
 * and FAT have one time, the last change, and give it for all three.
 */

#include <grp.h>
#include <pwd.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static const char *type_name(mode_t m)
{
    return S_ISREG(m) ? "regular file" : S_ISDIR(m) ? "directory" : S_ISLNK(m) ? "symbolic link"
         : S_ISCHR(m) ? "character device" : S_ISBLK(m) ? "block device" : S_ISFIFO(m) ? "fifo"
         : S_ISSOCK(m) ? "socket" : "unknown";
}

static void mode_rwx(mode_t m, char out[11])
{
    static const char bits[] = "rwxrwxrwx";
    out[0] = S_ISDIR(m) ? 'd' : S_ISLNK(m) ? 'l' : S_ISCHR(m) ? 'c' : S_ISBLK(m) ? 'b' : S_ISFIFO(m) ? 'p' : '-';
    for (int i = 0; i < 9; i++)
        out[1 + i] = (m & (0400 >> i)) ? bits[i] : '-';
    if (m & S_ISVTX)
        out[9] = out[9] == 'x' ? 't' : 'T';
    out[10] = '\0';
}

static void when(time_t t, char *buf, size_t n)
{
    if (!t) {
        snprintf(buf, n, "-");
        return;
    }
    struct tm *tm = localtime(&t);
    if (!tm || !strftime(buf, n, "%Y-%m-%d %H:%M:%S %z", tm))
        snprintf(buf, n, "%lld", (long long)t);
}

static void user(uid_t u, char *b, size_t n)
{
    struct passwd *pw = getpwuid(u);
    snprintf(b, n, "%s", pw ? pw->pw_name : "UNKNOWN");
}

static void group(gid_t g, char *b, size_t n)
{
    struct group *gr = getgrgid(g);
    snprintf(b, n, "%s", gr ? gr->gr_name : "UNKNOWN");
}

static void formatted(const char *fmt, const char *name, const struct stat *st)
{
    char b[128];
    for (const char *p = fmt; *p; p++) {
        if (*p == '\\' && p[1]) {
            p++;
            putchar(*p == 'n' ? '\n' : *p == 't' ? '\t' : *p);
            continue;
        }
        if (*p != '%' || !p[1]) {
            putchar(*p);
            continue;
        }
        switch (*++p) {
        case 'n': fputs(name, stdout); break;
        case 's': printf("%lld", (long long)st->st_size); break;
        case 'F': fputs(type_name(st->st_mode), stdout); break;
        case 'a': printf("%o", (unsigned)(st->st_mode & 07777)); break;
        case 'A': mode_rwx(st->st_mode, b); fputs(b, stdout); break;
        case 'u': printf("%u", (unsigned)st->st_uid); break;
        case 'U': user(st->st_uid, b, sizeof b); fputs(b, stdout); break;
        case 'g': printf("%u", (unsigned)st->st_gid); break;
        case 'G': group(st->st_gid, b, sizeof b); fputs(b, stdout); break;
        case 'i': printf("%llu", (unsigned long long)st->st_ino); break;
        case 'h': printf("%lu", (unsigned long)st->st_nlink); break;
        case 'b': printf("%lld", (long long)st->st_blocks); break;
        case 'Y': printf("%lld", (long long)st->st_mtime); break;
        case 'y': when(st->st_mtime, b, sizeof b); fputs(b, stdout); break;
        case 'X': printf("%lld", (long long)st->st_atime); break;
        case 'x': when(st->st_atime, b, sizeof b); fputs(b, stdout); break;
        case '%': putchar('%'); break;
        default: putchar('%'); putchar(*p); break;
        }
    }
    putchar('\n');
}

int main(int argc, char **argv)
{
    const char *fmt = NULL;
    int follow = 0, c, status = 0;
    while ((c = getopt(argc, argv, "c:L")) != -1) {
        if (c == 'c') {
            fmt = optarg;
        } else if (c == 'L') {
            follow = 1;
        } else {
            fprintf(stderr, "usage: stat [-L] [-c FORMAT] path...\n");
            return 1;
        }
    }
    if (optind >= argc) {
        fprintf(stderr, "usage: stat [-L] [-c FORMAT] path...\n");
        return 1;
    }
    for (int i = optind; i < argc; i++) {
        struct stat st;
        if ((follow ? stat(argv[i], &st) : lstat(argv[i], &st)) != 0) {
            fprintf(stderr, "stat: %s: ", argv[i]);
            perror(NULL);
            status = 1;
            continue;
        }
        if (fmt) {
            formatted(fmt, argv[i], &st);
            continue;
        }
        char rwx[11], u[64], g[64], m[64], a[64];
        mode_rwx(st.st_mode, rwx);
        user(st.st_uid, u, sizeof u);
        group(st.st_gid, g, sizeof g);
        when(st.st_mtime, m, sizeof m);
        when(st.st_atime, a, sizeof a);
        printf("  File: %s", argv[i]);
        if (S_ISLNK(st.st_mode)) {
            char target[1024];
            ssize_t n = readlink(argv[i], target, sizeof target - 1);
            if (n >= 0) {
                target[n] = '\0';
                printf(" -> %s", target);
            }
        }
        printf("\n  Size: %-12lld Blocks: %-10lld %s\n", (long long)st.st_size, (long long)st.st_blocks,
               type_name(st.st_mode));
        printf(" Inode: %-12llu Links: %lu\n", (unsigned long long)st.st_ino, (unsigned long)st.st_nlink);
        printf("Access: (%04o/%s)  Uid: (%5u/%8s)  Gid: (%5u/%8s)\n", (unsigned)(st.st_mode & 07777), rwx,
               (unsigned)st.st_uid, u, (unsigned)st.st_gid, g);
        printf("Modify: %s\nAccess: %s\n", m, a);
    }
    return status;
}
