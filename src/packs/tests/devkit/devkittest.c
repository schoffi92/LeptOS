/*
 * devkittest - boot checks of the devkit (docs/devkit.md): this program
 * is not built by the system build but by the devkit's own leptos-cc, as
 * a developer's would be (mk/devkit.mk), so that it runs at all shows the
 * headers, start code and libraries fit the system.
 *
 * Then it uses the C library, a stack bigger than the default, zlib,
 * libimage and cJSON; and installs two packs made from the devkit's
 * templates (dkcounter: lua-window; dkwindow: c-window, its program built
 * by leptos-cc; dkcmod: a Lua C module; dklib: a program with a library
 * of its pack's own; dksound: a sound card), checks they are mounted and resolve, and removes them.
 * Root only (pkg install): it is in the tests pack's sbin. pkg and
 * applaunch write to the system log, so they are judged by exit codes.
 */
#include <fcntl.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <zlib.h>
#include <image.h>
#include <cJSON.h>

extern char **environ;

/* More than the 16 KiB the kernel gives main: deep() below needs it. */
const size_t posix_stack_size = 128 * 1024;

static int failures;

static void check(int ok, const char *what)
{
    printf("devkittest: %s %s\n", ok ? "PASS" : "FAIL", what);
    failures += !ok;
}

/* About 40 KiB of stack in all. */
static int deep(int n)
{
    volatile char pad[4096];
    pad[0] = (char)n;
    pad[sizeof pad - 1] = (char)n;
    return n == 0 ? pad[0] : deep(n - 1) + pad[sizeof pad - 1] - (char)n + 1;
}

static int run(const char *prog, char *const args[])
{
    pid_t pid;
    int st = -1;
    if (posix_spawn(&pid, prog, NULL, NULL, args, environ) != 0 || waitpid(pid, &st, 0) < 0)
        return -1;
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

#define PKG(...) run("/bin/pkg", (char *const[]){ "pkg", __VA_ARGS__, NULL })
#define APPLAUNCH(...) run("/bin/applaunch", (char *const[]){ "applaunch", __VA_ARGS__, NULL })

int main(int argc, char **argv)
{
    (void)argc;
#ifdef __LeptOS__
    check(1, "built by leptos-cc (__LeptOS__ is defined)");
#else
    check(0, "built by leptos-cc (__LeptOS__ is defined)");
#endif
    check(argv[0] && strstr(argv[0], "devkittest") != NULL, "argv[0] is the program");

    /* The C library: the heap, formatting, a file. */
    char *big = malloc(1 << 20);
    if (big)
        memset(big, 'x', 1 << 20);
    check(big && big[(1 << 20) - 1] == 'x', "malloc of 1 MiB");
    free(big);
    char text[64];
    snprintf(text, sizeof text, "%d %.2f %s", 42, 3.14159, "ok");
    check(!strcmp(text, "42 3.14 ok"), "snprintf with an int, a double and a string");
    char path[64];
    snprintf(path, sizeof path, "/tmp/devkittest-%d", (int)getpid());
    FILE *f = fopen(path, "w");
    if (f) {
        fputs("written by a devkit program\n", f);
        fclose(f);
    }
    char line[64] = "";
    f = fopen(path, "r");
    if (f) {
        if (!fgets(line, sizeof line, f))
            line[0] = 0;
        fclose(f);
    }
    unlink(path);
    check(!strcmp(line, "written by a devkit program\n"), "a file in /tmp, written and read back");

    check(deep(9) == 9, "posix_stack_size: 40 KiB of stack");

    /* Three of /lib's libraries. */
    const char *msg = "LeptOS LeptOS LeptOS LeptOS LeptOS LeptOS LeptOS LeptOS";
    unsigned char packed[128], unpacked[128];
    uLongf plen = sizeof packed, ulen = sizeof unpacked;
    int zok = compress(packed, &plen, (const unsigned char *)msg, strlen(msg) + 1) == Z_OK &&
              uncompress(unpacked, &ulen, packed, plen) == Z_OK && !strcmp((char *)unpacked, msg);
    check(zok && plen < strlen(msg), "libz: compress and uncompress");

    /* A 2x1 BMP, 24-bit: red, then green. */
    static const unsigned char bmp[] = {
        'B', 'M', 62, 0, 0, 0, 0, 0, 0, 0, 54, 0, 0, 0,
        40, 0, 0, 0, 2, 0, 0, 0, 1, 0, 0, 0, 1, 0, 24, 0, 0, 0, 0, 0, 8, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 255, 0, 255, 0, 0, 0,
    };
    int err;
    struct image *im = image_load_memory(bmp, sizeof bmp, &err);
    check(im && im->width == 2 && im->height == 1 && im->pixels[0] == 255 && im->pixels[5] == 255,
          "libimage: a BMP from memory");
    if (im)
        image_free(im);

    cJSON *j = cJSON_Parse("{\"name\": \"devkit\", \"apps\": [1, 2, 3]}");
    check(j && cJSON_GetArraySize(cJSON_GetObjectItem(j, "apps")) == 3 &&
              !strcmp(cJSON_GetObjectItem(j, "name")->valuestring, "devkit"),
          "libcjson: parse an object");
    cJSON_Delete(j);

    /* Packs made with the devkit's templates. */
    struct stat st;
    check(PKG("install", "/dkcounter.lapp") == 0, "pkg install dkcounter.lapp (lua-window template)");
    check(stat("/apps/dkcounter/share/dkcounter/main.lua", &st) == 0, "its script is mounted");
    check(APPLAUNCH("-n", "dkcounter") == 0, "applaunch resolves it");
    check(PKG("install", "/dkwindow.lapp") == 0, "pkg install dkwindow.lapp (c-window template)");
    check(stat("/apps/dkwindow/bin/dkwindow", &st) == 0 && (st.st_mode & 0111), "its program is mounted, executable");
    check(APPLAUNCH("-n", "dkwindow") == 0, "applaunch resolves it");
    check(PKG("install", "/dkcmod.lapp") == 0, "pkg install dkcmod.lapp (lua-cmodule template)");
    check(stat("/apps/dkcmod/lib/lua/fast.so", &st) == 0, "its C module is mounted");
    check(run("/bin/lua", (char *const[]){ "lua", "--test", "/apps/dkcmod", NULL }) == 0,
          "lua --test /apps/dkcmod: its tests pass, with the module leptos-cc -shared built");
    check(PKG("remove", "dkcmod") == 0, "pkg remove dkcmod");
    check(PKG("install", "/dklib.lapp") == 0, "pkg install dklib.lapp (c-libapp template)");
    check(run("/apps/dklib/bin/dklib", (char *const[]){ "dklib", NULL }) == 0,
          "/apps/dklib/bin/dklib runs, with the pack's own lib/libdklib.so");
    check(PKG("remove", "dklib") == 0, "pkg remove dklib");
    check(PKG("install", "/dksound.lapp") == 0, "pkg install dksound.lapp (c-soundcard template)");
    check(run("/apps/dksound/bin/dksound", (char *const[]){ "dksound", "--listen", "--seconds", "2", NULL }) == 0,
          "its sound card between Programs and the card for two seconds");
    check(PKG("remove", "dksound") == 0, "pkg remove dksound");
    check(PKG("remove", "dkcounter") == 0 && PKG("remove", "dkwindow") == 0, "pkg remove both");
    check(stat("/apps/dkcounter", &st) != 0 && stat("/apps/dkwindow", &st) != 0, "both are gone");

    printf("devkittest: %s\n", failures ? "FAILED" : "all passed");
    return failures ? 1 : 0;
}
