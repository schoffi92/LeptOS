/*
 * privtest - boot checks of a pack's own native libraries (LP6; ldso.c):
 * a program in a pack loads libraries from the pack's lib/ through
 * $ORIGIN in its RUNPATH, and only from inside the pack.
 *
 *   pack      /apps/tests/bin/privlib: RUNPATH $ORIGIN/../lib finds
 *             libpriv.so in the pack's lib/, whose own RUNPATH ($ORIGIN)
 *             finds libpriv2.so beside it; dlopen("libpriv2.so") by its
 *             bare name works too (exit 0)
 *   escape    /apps/tests/bin/privescape: its RUNPATH climbs out of the
 *             pack, to /tmp/privlib, where the libraries are (copied
 *             there first): ld.so does not look, so it cannot start (127)
 *   outside   privlib and its libraries copied to /tmp/privx/{bin,lib}:
 *             the same layout, but no pack, so no $ORIGIN (127)
 *
 * Prints PASS/FAIL lines.
 */
#include <errno.h>
#include <spawn.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define PACK "/apps/tests"

extern char **environ;
static int failures;

static void check(int ok, const char *what)
{
    printf("privtest: %s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) failures++;
}

/* Copy a file; 0 on success. */
static int copy(const char *from, const char *to)
{
    FILE *in = fopen(from, "rb"), *out = in ? fopen(to, "wb") : NULL;
    int ok = in && out;
    char buf[4096];
    size_t n;
    while (ok && (n = fread(buf, 1, sizeof buf, in)) > 0)
        ok = fwrite(buf, 1, n, out) == n;
    if (in) fclose(in);
    if (out && fclose(out)) ok = 0;
    if (ok && chmod(to, 0755)) ok = 0;
    if (!ok) printf("privtest: cannot copy %s to %s\n", from, to);
    return ok ? 0 : -1;
}

/* Run a program with no arguments: its exit status, or -1. */
static int run(const char *path)
{
    char *argv[] = { (char *)path, NULL };
    pid_t pid;
    int err = posix_spawn(&pid, path, NULL, NULL, argv, environ);
    if (err) {
        printf("privtest: cannot start %s: %s\n", path, strerror(err));
        return -1;
    }
    int status;
    if (waitpid(pid, &status, 0) != pid || !WIFEXITED(status))
        return -1;
    return WEXITSTATUS(status);
}

int main(void)
{
    int st = run(PACK "/bin/privlib");
    printf("privtest: privlib exited with %d\n", st);
    check(st == 0, "pack: libraries from the pack's lib/ ($ORIGIN), one needing another, dlopen by name");

    mkdir("/tmp/privlib", 0755);
    int copied = !copy(PACK "/lib/libpriv.so", "/tmp/privlib/libpriv.so") &&
                 !copy(PACK "/lib/libpriv2.so", "/tmp/privlib/libpriv2.so");
    st = run(PACK "/bin/privescape");
    printf("privtest: privescape exited with %d\n", st);
    check(copied && st == 127, "escape: a RUNPATH out of the pack is not looked in");

    mkdir("/tmp/privx", 0755);
    mkdir("/tmp/privx/bin", 0755);
    mkdir("/tmp/privx/lib", 0755);
    copied = !copy(PACK "/bin/privlib", "/tmp/privx/bin/privlib") &&
             !copy(PACK "/lib/libpriv.so", "/tmp/privx/lib/libpriv.so") &&
             !copy(PACK "/lib/libpriv2.so", "/tmp/privx/lib/libpriv2.so");
    st = run("/tmp/privx/bin/privlib");
    printf("privtest: /tmp/privx/bin/privlib exited with %d\n", st);
    check(copied && st == 127, "outside: the same layout outside a pack gets no $ORIGIN");

    const char *gone[] = { "/tmp/privlib/libpriv.so", "/tmp/privlib/libpriv2.so", "/tmp/privx/bin/privlib",
                           "/tmp/privx/lib/libpriv.so", "/tmp/privx/lib/libpriv2.so" };
    for (unsigned i = 0; i < sizeof gone / sizeof gone[0]; i++)
        remove(gone[i]);
    rmdir("/tmp/privx/bin");
    rmdir("/tmp/privx/lib");
    rmdir("/tmp/privx");
    rmdir("/tmp/privlib");

    if (failures)
        printf("privtest: %d FAILED\n", failures);
    else
        printf("privtest: PASS all\n");
    return failures != 0;
}
