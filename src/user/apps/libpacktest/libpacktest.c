/*
 * libpacktest - boot checks of library packs and "needs" (LP7; pkg.c,
 * lib/needs.c). Root only (pkg install): in the tests pack's sbin. It
 * installs the loose packs the build put at the drive's root:
 *
 *   tlib.lapp      "type": "library": lib/libtlib.so.1.2.0 (soname
 *                  libtlib.so.1) and lib/lua/tlibmod.lua, into /lib
 *   tlibapp.lapp   needs libtlib.so.1 (1.2 or later) and lua/tlibmod.lua
 *   tlibnew.lapp   needs libtlib.so.1 2.0 or later
 *   tlibbad.lapp   a library pack with lib/libz.so.1: the system's
 *
 *   order     tlibapp before tlib: refused (7, a need not met)
 *   install   tlib: its files and the soname link in /lib, listed in
 *             /var/lib/pkg/tlib.files; then tlibapp installs, its program
 *             runs with libtlib from /lib, and Lua finds tlibmod
 *   min       tlibnew: refused (7, libtlib 1.2.0 is older than 2.0)
 *   conflict  tlibbad: refused (8), /lib/libz.so.1 untouched
 *   start     applaunch -n tlibapp with libtlib.so.1 taken away: refused
 *   remove    tlib while tlibapp needs it: refused (7); after tlibapp:
 *             removed, its files and list gone
 *
 * Prints PASS/FAIL lines.
 */
#include <spawn.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;
static int failures;

static void check(int ok, const char *what)
{
    printf("libpacktest: %s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) failures++;
}

static int run(const char *prog, char *const args[])
{
    pid_t pid;
    if (posix_spawn(&pid, prog, NULL, NULL, args, environ))
        return -1;
    int status;
    if (waitpid(pid, &status, 0) != pid || !WIFEXITED(status))
        return -1;
    return WEXITSTATUS(status);
}

#define PKG(...) run("/bin/pkg", (char *const[]){ "pkg", __VA_ARGS__, NULL })
#define APPLAUNCH(...) run("/bin/applaunch", (char *const[]){ "applaunch", __VA_ARGS__, NULL })

static int there(const char *path)
{
    struct stat st;
    return lstat(path, &st) == 0;
}

static int file_has(const char *path, const char *text)
{
    char buf[1024];
    FILE *f = fopen(path, "r");
    if (!f)
        return 0;
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = '\0';
    return strstr(buf, text) != NULL;
}

int main(void)
{
    struct stat z0, z1;
    int zs = stat("/lib/libz.so.1", &z0);

    int r = PKG("install", "/tlibapp.lapp");
    check(r == 7, "order: an app whose library pack is not installed is refused (exit 7)");

    check(PKG("install", "/tlib.lapp") == 0, "install: pkg install tlib.lapp (a library pack)");
    char link[64] = "";
    ssize_t ln = readlink("/lib/libtlib.so.1", link, sizeof link - 1);
    if (ln > 0) link[ln] = '\0';
    check(there("/lib/libtlib.so.1.2.0") && !strcmp(link, "libtlib.so.1.2.0") && there("/lib/lua/tlibmod.lua"),
          "install: /lib/libtlib.so.1.2.0, the link libtlib.so.1 -> it, /lib/lua/tlibmod.lua");
    check(file_has("/var/lib/pkg/tlib.files", "/lib/libtlib.so.1\n") &&
          file_has("/var/lib/pkg/tlib.files", "/lib/lua/tlibmod.lua\n"),
          "install: tlib owns them (/var/lib/pkg/tlib.files)");
    check(PKG("install", "/tlib.lapp") == 0, "install: again (an upgrade replaces only its own files)");
    check(PKG("install", "/tlibapp.lapp") == 0, "install: now tlibapp installs");
    check(run("/apps/tlibapp/bin/tlibapp", (char *const[]){ "tlibapp", NULL }) == 0,
          "install: its program runs, with libtlib.so.1 from /lib");
    FILE *f = fopen("/tmp/tlibmod_test.lua", "w");
    if (f) {
        fputs("local m = require 'tlibmod'\nos.exit(m.answer() == 42 and m._VERSION == '1.2' and 0 or 1)\n", f);
        fclose(f);
    }
    check(run("/bin/lua", (char *const[]){ "lua", "/tmp/tlibmod_test.lua", NULL }) == 0,
          "install: Lua finds the pack's module in /lib/lua (require 'tlibmod')");
    remove("/tmp/tlibmod_test.lua");

    check(PKG("install", "/tlibnew.lapp") == 7, "min: an app needing libtlib 2.0 is refused (exit 7)");
    check(!there("/apps/tlibnew"), "min: and not installed");

    check(PKG("install", "/tlibbad.lapp") == 8, "conflict: a library pack with /lib/libz.so.1 is refused (exit 8)");
    check(zs == 0 && stat("/lib/libz.so.1", &z1) == 0 && z1.st_size == z0.st_size && z1.st_ino == z0.st_ino,
          "conflict: the system's libz.so.1 is untouched");

    check(APPLAUNCH("-n", "tlibapp") == 0, "start: applaunch resolves tlibapp");
    rename("/lib/libtlib.so.1", "/lib/libtlib.so.1.away");
    check(APPLAUNCH("-n", "tlibapp") != 0, "start: not with libtlib.so.1 taken away");
    rename("/lib/libtlib.so.1.away", "/lib/libtlib.so.1");

    check(PKG("remove", "tlib") == 7, "remove: tlib while tlibapp needs it is refused (exit 7)");
    check(there("/lib/libtlib.so.1.2.0"), "remove: its files stay");
    check(PKG("remove", "tlibapp") == 0 && PKG("remove", "tlib") == 0, "remove: tlibapp, then tlib");
    check(!there("/lib/libtlib.so.1.2.0") && !there("/lib/libtlib.so.1") && !there("/lib/lua/tlibmod.lua") &&
          !there("/var/lib/pkg/tlib.files") && !there("/apps/tlib"),
          "remove: its files, link and list are gone");

    if (failures)
        printf("libpacktest: %d FAILED\n", failures);
    else
        printf("libpacktest: PASS all\n");
    return failures != 0;
}
