/*
 * install - copy files into place with a mode and an owner, as makefiles do.
 *
 *   install [-m MODE] [-o USER] [-g GROUP] file dest
 *   install [options] file... dir        each into dir
 *   install [options] -t dir file...     the same, dir first
 *   install -d [options] dir...          make directories, parents too
 *
 *   -m MODE  octal or symbolic (0755)     -D  make dest's directories first
 *   -o, -g   owner and group (names or numbers; root only)
 *   -v       name each thing done         -C  leave a file that is the same
 *   -T       dest is a file, never a directory to put things in
 *   -p       keep the files' modification times
 *   -s, -c are accepted: nothing here strips programs, and copying is what
 *   install does.
 *
 * A file is written beside the old one and renamed over it, so a running
 * program can be replaced and nobody sees half a file.
 */

#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "modestr.h"
#include "tool.h"

static int mode = 0755, verbose, make_dirs, compare, keep_time;
static uid_t uid = (uid_t)-1;
static gid_t gid = (gid_t)-1;

static int fail(const char *path)
{
    fprintf(stderr, "install: %s: %s\n", path, strerror(errno));
    return 1;
}

static void usage(void)
{
    fprintf(stderr, "usage: install [-DCTpv] [-m mode] [-o user] [-g group] file dest\n"
                    "       install [-DCpv] [-m mode] [-o user] [-g group] file... dir | -t dir file...\n"
                    "       install -d [-v] [-m mode] [-o user] [-g group] dir...\n");
    exit(1);
}

static int all_digits(const char *s)
{
    return *s && strspn(s, "0123456789") == strlen(s);
}

static void parse_mode(const char *s)
{
    if (*s && strspn(s, "01234567") == strlen(s) && strlen(s) <= 5) {
        mode = (int)strtol(s, NULL, 8) & 07777;
        return;
    }
    mode = mode_apply(s, 0, 0);
    if (mode < 0) {
        fprintf(stderr, "install: %s: not a mode\n", s);
        exit(1);
    }
}

static int is_dir(const char *p)
{
    struct stat st;
    return stat(p, &st) == 0 && S_ISDIR(st.st_mode);
}

static int own(const char *path)
{
    if (uid == (uid_t)-1 && gid == (gid_t)-1)
        return 0;
    return chown(path, uid, gid) == 0 ? 0 : fail(path);
}

/* Make path and the directories above it (0755); not path itself if !last. */
static int directories(const char *path, int last)
{
    char *p = strdup(path);
    if (!p) {
        errno = ENOMEM;
        return fail(path);
    }
    size_t n = strlen(p);
    while (n > 1 && p[n - 1] == '/')
        p[--n] = '\0';
    int rc = 0;
    for (char *s = p + 1; !rc; s++) {
        if (*s != '/' && *s)
            continue;
        char was = *s;
        if (!was && !last)
            break;
        *s = '\0';
        if (!is_dir(p)) {
            if (mkdir(p, 0755) != 0 && errno != EEXIST)
                rc = fail(p);
            else if (!is_dir(p)) {
                errno = ENOTDIR;
                rc = fail(p);
            } else if (verbose)
                printf("install: creating directory '%s'\n", p);
        }
        *s = was;
        if (!was)
            break;
    }
    free(p);
    return rc;
}

static int same(const char *a, const char *b)
{
    struct stat sa, sb;
    if (stat(a, &sa) != 0 || lstat(b, &sb) != 0 || !S_ISREG(sb.st_mode) || sa.st_size != sb.st_size ||
        (int)(sb.st_mode & 07777) != mode || (uid != (uid_t)-1 && uid != sb.st_uid) ||
        (gid != (gid_t)-1 && gid != sb.st_gid))
        return 0;
    FILE *fa = fopen(a, "r"), *fb = fopen(b, "r");
    int eq = fa && fb, ca = 0, cb = 0;
    while (eq && ca != EOF) {
        ca = getc(fa);
        cb = getc(fb);
        eq = ca == cb;
    }
    if (fa)
        fclose(fa);
    if (fb)
        fclose(fb);
    return eq;
}

static int put_file(const char *src, const char *dst)
{
    struct stat a, b;
    int in = open(src, O_RDONLY);
    if (in < 0)
        return fail(src);
    if (fstat(in, &a) != 0 || S_ISDIR(a.st_mode)) {
        close(in);
        fprintf(stderr, "install: %s: is a directory (-d makes directories)\n", src);
        return 1;
    }
    if (stat(dst, &b) == 0 && a.st_dev == b.st_dev && a.st_ino == b.st_ino) {
        close(in);
        fprintf(stderr, "install: '%s' and '%s' are the same file\n", src, dst);
        return 1;
    }
    if (compare && same(src, dst)) {
        close(in);
        return 0;
    }
    char tmp[4096];
    if (snprintf(tmp, sizeof tmp, "%s.i%ld", dst, (long)getpid()) >= (int)sizeof tmp) {
        close(in);
        errno = ENAMETOOLONG;
        return fail(dst);
    }
    int out = open(tmp, O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (out < 0) {
        close(in);
        return fail(dst);
    }
    static char buf[65536];
    ssize_t r;
    int rc = 0;
    while (!rc && (r = read(in, buf, sizeof buf)) != 0) {
        if (r < 0) {
            if (errno != EINTR)
                rc = fail(src);
            continue;
        }
        for (ssize_t at = 0; at < r && !rc;) {
            ssize_t w = write(out, buf + at, (size_t)(r - at));
            if (w > 0)
                at += w;
            else if (errno != EINTR)
                rc = fail(dst);
        }
    }
    close(in);
    if (close(out) != 0 && !rc)
        rc = fail(dst);
    /* the owner first: a change of owner may take setuid off */
    if (!rc)
        rc = own(tmp);
    if (!rc && chmod(tmp, (mode_t)mode) != 0)
        rc = fail(dst);
    struct timespec ts[2] = { { .tv_sec = a.st_atime }, { .tv_sec = a.st_mtime } };
    if (!rc && keep_time && utimensat(AT_FDCWD, tmp, ts, 0) != 0)
        rc = fail(dst);
    if (!rc && rename(tmp, dst) != 0)
        rc = fail(dst);
    if (rc)
        unlink(tmp);
    else if (verbose)
        printf("'%s' -> '%s'\n", src, dst);
    return rc;
}

int main(int argc, char **argv)
{
    tool_name = "install";
    int dirs = 0, plain = 0, c;
    const char *target = NULL;
    while ((c = getopt(argc, argv, "cdDCTpsvm:o:g:t:")) != -1) {
        switch (c) {
        case 'c': case 's': break;
        case 'p': keep_time = 1; break;
        case 'd': dirs = 1; break;
        case 'D': make_dirs = 1; break;
        case 'C': compare = 1; break;
        case 'T': plain = 1; break;
        case 'v': verbose = 1; break;
        case 'm': parse_mode(optarg); break;
        case 't': target = optarg; break;
        case 'o': {
            struct passwd *pw = getpwnam(optarg);
            if (!pw && !all_digits(optarg)) {
                fprintf(stderr, "install: %s: no such user\n", optarg);
                return 1;
            }
            uid = pw ? pw->pw_uid : (uid_t)atol(optarg);
            break;
        }
        case 'g': {
            struct group *gr = getgrnam(optarg);
            if (!gr && !all_digits(optarg)) {
                fprintf(stderr, "install: %s: no such group\n", optarg);
                return 1;
            }
            gid = gr ? gr->gr_gid : (gid_t)atol(optarg);
            break;
        }
        default: usage();
        }
    }
    argc -= optind;
    argv += optind;
    int rc = 0;
    if (dirs) {
        if (!argc || target)
            usage();
        for (int i = 0; i < argc; i++) {
            if (directories(argv[i], 1) || own(argv[i]))
                rc = 1;
            else if (chmod(argv[i], (mode_t)mode) != 0)
                rc = fail(argv[i]);
        }
        return rc;
    }
    if (target ? argc < 1 || plain : argc < 2)
        usage();
    const char *dest = target ? target : argv[--argc];
    if (target && make_dirs && directories(target, 1))
        return 1;
    int into = target || (!plain && is_dir(dest));
    if (into && !is_dir(dest)) {
        errno = ENOTDIR;
        return fail(dest);
    }
    if (!into && argc > 1) {
        fprintf(stderr, "install: %s: is not a directory\n", dest);
        return 1;
    }
    if (!into && make_dirs && directories(dest, 0))
        return 1;
    for (int i = 0; i < argc; i++) {
        char path[4096];
        const char *base = strrchr(argv[i], '/');
        base = base ? base + 1 : argv[i];
        int n = into ? snprintf(path, sizeof path, "%s%s%s", dest, dest[strlen(dest) - 1] == '/' ? "" : "/", base)
                     : snprintf(path, sizeof path, "%s", dest);
        if (n >= (int)sizeof path) {
            errno = ENAMETOOLONG;
            rc = fail(dest);
        } else if (put_file(argv[i], path)) {
            rc = 1;
        }
    }
    return rc;
}
