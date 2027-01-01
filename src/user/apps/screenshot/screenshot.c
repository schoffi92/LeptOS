/*
 * screenshot - save what is on the screen as a PNG file.
 *
 *   screenshot [-w] [-a | -c] [-d SECONDS] [-q] [FILE]
 *
 *   -w           the active window with its frame, not the whole screen
 *   -a           ask where to save it (the Save dialog)
 *   -c           onto the clipboard, not into a file
 *   -d SECONDS   wait this long first (to open a menu, say)
 *   -q           quietly: no sound and no note in the strip
 *   FILE         where to save it; without it (and -a),
 *                ~/Pictures/Screenshot-YYYY-MM-DD-HHMMSS.png
 *
 * It prints the file's name. The keys run it: the display server passes
 * PrtSc (the screen), Alt+PrtSc (the active window) and Shift+PrtSc (ask
 * where) to the desktop, which starts this; with Ctrl, for the clipboard.
 *
 * How: gfx_screenshot (libgfx) asks the display server for the pixels
 * (WIN_SHOT, rat/window.h), and image_save_png (libimage) writes them. The
 * server allows only the session's user and root, and never while the
 * password prompt is up.
 *
 *   screenshot --test    the boot's checks: the PNG writer, the WIN_SHOT
 *                        request and its refusals
 */
#include <errno.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <pwd.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <libintl.h>

#include "clip.h"
#include "gfx.h"
#include "image.h"
#include "rat.h"
#include <rat/window.h>

#define _(s) gettext(s)

#define SOUND   "/usr/share/sounds/screenshot.wav"
#define PLAYER  "/apps/play/bin/play"
#define NOTE_SECONDS 3

extern char **environ;

/* The picture as RGBA bytes (malloc'd), or NULL with the reason printed. */
static uint8_t *take(int what, int *width, int *height)
{
    /* The size can change between asking and copying (a new screen mode,
       the window resized): then ask again. */
    for (int tries = 0; tries < 3; tries++) {
        int w, h;
        int r = gfx_screenshot_size(what, &w, &h);
        if (r < 0) {
            fprintf(stderr, "screenshot: %s\n",
                    r == RAT_EPERM ? _("only the desktop's user may take screenshots")
                    : r == RAT_EBUSY ? _("not while the password prompt is up")
                    : _("no display"));
            return NULL;
        }
        size_t n = (size_t)w * (size_t)h;
        uint32_t *px = malloc(n * 4);
        if (!px) {
            fprintf(stderr, "screenshot: %s\n", _("out of memory"));
            return NULL;
        }
        r = gfx_screenshot(what, px, n, width, height);
        if (r == RAT_EINVAL) {
            free(px);
            continue;
        }
        if (r < 0) {
            fprintf(stderr, "screenshot: %s (%d)\n", _("the display refused"), r);
            free(px);
            return NULL;
        }
        /* XRGB words to R, G, B, A bytes, in place (same size). */
        uint8_t *b = (uint8_t *)px;
        for (size_t i = 0; i < (size_t)*width * (size_t)*height; i++) {
            uint32_t v = px[i];
            b[i * 4 + 0] = (uint8_t)(v >> 16);
            b[i * 4 + 1] = (uint8_t)(v >> 8);
            b[i * 4 + 2] = (uint8_t)v;
            b[i * 4 + 3] = 255;
        }
        return b;
    }
    fprintf(stderr, "screenshot: %s\n", _("the screen kept changing size"));
    return NULL;
}

static const char *home_dir(void)
{
    struct passwd *pw = getpwuid(getuid());
    return pw && pw->pw_dir ? pw->pw_dir : NULL;
}

/* ~/Pictures (made if missing), or NULL. */
static int pictures_dir(char *out, size_t sz)
{
    const char *home = home_dir();
    if (!home || snprintf(out, sz, "%s/Pictures", home) >= (int)sz)
        return -1;
    if (mkdir(out, 0755) != 0 && errno != EEXIST)
        return -1;
    return 0;
}

static int default_name(char *out, size_t sz)
{
    char dir[256];
    if (pictures_dir(dir, sizeof dir) != 0)
        return -1;
    time_t t = time(NULL);
    struct tm *tm = localtime(&t);
    char stamp[32];
    strftime(stamp, sizeof stamp, "%Y-%m-%d-%H%M%S", tm);
    /* Two in one second: -2, -3, ... */
    for (int k = 1; k < 100; k++) {
        if (k == 1)
            snprintf(out, sz, "%s/Screenshot-%s.png", dir, stamp);
        else
            snprintf(out, sz, "%s/Screenshot-%s-%d.png", dir, stamp, k);
        if (access(out, F_OK) != 0)
            return 0;
    }
    return -1;
}

/* A click from the speaker and a note in the strip for a few seconds. No
   sound service or no session: silently nothing. */
static void tell(const char *what)
{
    char *argv[] = { "play", SOUND, NULL };
    pid_t pid;
    if (access(SOUND, R_OK) == 0 && posix_spawn(&pid, PLAYER, NULL, NULL, argv, environ) == 0)
        sys_detach((uint64_t)pid);

    int64_t display = sys_lookup("display");
    if (display < 0)
        return;
    struct win_tray_request rq = { .op = WIN_TRAY };
    snprintf(rq.text, sizeof rq.text, "%s", what);
    struct win_tray_reply rp = { .status = RAT_EINVAL };
    /* The leftmost free slot (the tray's clock and volume are on the right). */
    for (int slot = WIN_TRAY_SLOTS - 1; slot >= 0; slot--) {
        rq.slot = (uint32_t)slot;
        if (sys_call((uint64_t)display, &rq, sizeof rq, &rp, sizeof rp) >= 0 && rp.status == 0)
            break;
        if (rp.status == RAT_EPERM)
            return;                     /* no session of ours */
    }
    if (rp.status != 0)
        return;
    sleep(NOTE_SECONDS);
    rq.text[0] = 0;                     /* take it away (our ending would too) */
    sys_call((uint64_t)display, &rq, sizeof rq, &rp, sizeof rp);
}

static int has_png_ending(const char *s)
{
    size_t n = strlen(s);
    return n >= 4 && (strcmp(s + n - 4, ".png") == 0 || strcmp(s + n - 4, ".PNG") == 0);
}

/* ------------------------------------------------------------------------ */
/* The boot's checks                                                         */
/* ------------------------------------------------------------------------ */

static int failures;

static void check(int ok, const char *what)
{
    printf("screenshot: %s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) failures++;
}

/* Write w x h pixels from fill(), load the file back, compare. */
static void round_trip(const char *what, int w, int h, int alpha, unsigned seed)
{
    uint8_t *px = malloc((size_t)w * h * 4);
    if (!px) { check(0, what); return; }
    unsigned s = seed;
    for (int i = 0; i < w * h; i++) {
        s = s * 1103515245u + 12345u;
        int x = i % w, y = i / w;
        /* a gradient with noise in it: every filter gets used */
        px[i * 4 + 0] = (uint8_t)(x * 3 + (seed ? (s >> 16) : 0));
        px[i * 4 + 1] = (uint8_t)(y * 5);
        px[i * 4 + 2] = (uint8_t)((x ^ y) + (seed ? (s >> 24) : 0));
        px[i * 4 + 3] = alpha ? (uint8_t)(x + y) : 255;
    }
    const char *path = "/tmp/shottest.png";
    int r = image_save_png(path, w, h, px, 0);
    int err;
    struct image *im = r == 0 ? image_load(path, &err) : NULL;
    int same = im && im->width == w && im->height == h && strcmp(im->format, "PNG") == 0 &&
               memcmp(im->pixels, px, (size_t)w * h * 4) == 0;
    struct stat st;
    char line[160];
    snprintf(line, sizeof line, "%s: %dx%d written and read back the same (%ld bytes)", what, w, h,
             stat(path, &st) == 0 ? (long)st.st_size : -1L);
    check(same, line);
    image_free(im);
    free(px);
    remove(path);
}

static void self_test(void)
{
    printf("screenshot: %s\n", image_version());
    round_trip("PNG, RGB", 37, 23, 0, 0);
    round_trip("PNG, RGBA", 64, 48, 1, 0);
    round_trip("PNG, noisy, many IDAT chunks", 400, 300, 0, 7);
    uint8_t one[4] = { 1, 2, 3, 255 };
    check(image_save_png("/tmp/shottest.png", 0, 5, one, 0) == IMAGE_EINVAL, "PNG: a 0-wide image is refused");
    check(image_save_png("/no/such/dir/x.png", 1, 1, one, 0) == IMAGE_EWRITE, "PNG: an unwritable path is an error");

    struct win_modes_reply modes;
    int sw = 0, sh = 0, w = 0, h = 0;
    if (gfx_screen_modes(&modes) == 0) {
        sw = modes.width;
        sh = modes.height;
    }
    check(gfx_screenshot_size(WIN_SHOT_SCREEN, &w, &h) == 0 && w == sw && h == sh, "WIN_SHOT: the screen's size");

    size_t n = (size_t)sw * sh;
    uint32_t *px = malloc(n * 4 + 4);
    if (px) {
        for (size_t i = 0; i < n; i++)
            px[i] = 0xDEADBEEF;
        int r = gfx_screenshot(WIN_SHOT_SCREEN, px, n, &w, &h);
        size_t untouched = 0;
        for (size_t i = 0; i < n; i++)
            if (px[i] >> 24)
                untouched++;
        char line[96];
        snprintf(line, sizeof line, "WIN_SHOT: the whole screen copied, %dx%d (%d)", w, h, r);
        check(r == 0 && w == sw && h == sh && untouched == 0, line);
        check(gfx_screenshot(WIN_SHOT_SCREEN, px, n - 1, &w, &h) == RAT_EINVAL, "WIN_SHOT: too small a buffer is refused");
        r = gfx_screenshot(WIN_SHOT_ACTIVE, px, n, &w, &h);
        check(r == 0 && w > 0 && h > 0 && w <= sw && h <= sh, "WIN_SHOT: the active window (or the screen)");
        free(px);
    } else {
        check(0, "WIN_SHOT: memory for the screen");
    }
    check(gfx_screenshot_size(7, &w, &h) == RAT_EINVAL, "WIN_SHOT: an unknown kind is refused");

    /* A buffer granted read-only: the server must refuse it (it would fault
       writing into it), and still be there afterwards. */
    int64_t display = sys_lookup("display");
    struct rat_shm shm;
    int64_t status = 1;
    if (display >= 0 && sys_shm_create((uint64_t)sw * sh * 4, &shm) >= 0) {
        sys_shm_grant(shm.id, (uint64_t)display, 1);
        struct win_shot_request q = { .op = WIN_SHOT, .what = WIN_SHOT_SCREEN, .shm_id = shm.id };
        struct win_shot_reply rp = { .status = 1 };
        if (sys_call((uint64_t)display, &q, sizeof q, &rp, sizeof rp) >= 0)
            status = rp.status;
        sys_shm_unmap(shm.address);
    }
    check(status == RAT_EPERM, "WIN_SHOT: a read-only buffer is refused (RAT_SHM_WRITABLE)");
    check(gfx_screenshot_size(WIN_SHOT_SCREEN, &w, &h) == 0, "WIN_SHOT: the display is still there");

    /* The whole program, quietly, into a file. */
    char *argv[] = { "screenshot", "-q", "/tmp/shot.png", NULL };
    pid_t pid;
    int st = -1, err = 0;
    if (posix_spawn(&pid, "/bin/screenshot", NULL, NULL, argv, environ) == 0)
        waitpid(pid, &st, 0);
    struct image *im = image_load("/tmp/shot.png", &err);
    check(st == 0 && im && im->width == sw && im->height == sh, "screenshot -q FILE: a PNG of the screen");
    image_free(im);
    remove("/tmp/shot.png");

    printf(failures ? "screenshot: FAILED\n" : "screenshot: all checks passed\n");
    exit(failures ? 1 : 0);
}

/* ------------------------------------------------------------------------ */

static void usage(void)
{
    fprintf(stderr, "%s", _("usage: screenshot [-w] [-a | -c] [-d SECONDS] [-q] [FILE]\n"
                            "  -w  the active window, not the whole screen\n"
                            "  -a  ask where to save it\n"
                            "  -c  copy it to the clipboard instead of saving it\n"
                            "  -d  wait SECONDS first\n"
                            "  -q  no sound and no note in the strip\n"
                            "  FILE  default: ~/Pictures/Screenshot-<date>-<time>.png\n"));
    exit(2);
}

int main(int argc, char **argv)
{
    textdomain("screenshot");
    if (argc == 2 && strcmp(argv[1], "--test") == 0)
        self_test();

    int what = WIN_SHOT_SCREEN, ask = 0, copy = 0, quiet = 0, delay = 0, c;
    while ((c = getopt(argc, argv, "wacd:qh")) != -1) {
        switch (c) {
        case 'w': what = WIN_SHOT_ACTIVE; break;
        case 'a': ask = 1; break;
        case 'c': copy = 1; break;
        case 'q': quiet = 1; break;
        case 'd': delay = atoi(optarg); if (delay < 0 || delay > 3600) usage(); break;
        default: usage();
        }
    }
    if (argc - optind > 1 || (copy && (ask || optind < argc)))
        usage();
    if (delay)
        sleep((unsigned)delay);

    int w, h;
    uint8_t *rgba = take(what, &w, &h);     /* first: the dialog must not be in it */
    if (!rgba)
        return 1;

    if (copy) {
        int64_t r = clip_set_image(rgba, (uint32_t)w, (uint32_t)h, 0);
        free(rgba);
        if (r < 0) {
            const char *why = r == RAT_ENOSPC ? _("The screenshot is too big for the clipboard.")
                                              : _("The screenshot could not be put on the clipboard.");
            fprintf(stderr, "screenshot: %s\n", why);
            if (!isatty(2))
                gfx_error(why);
            return 1;
        }
        if (!quiet)
            tell(_("Screenshot copied"));
        return 0;
    }

    char path[512];
    if (optind < argc) {
        snprintf(path, sizeof path, "%s", argv[optind]);
    } else if (ask) {
        char offer[512];
        int r = gfx_save_file(".png", default_name(offer, sizeof offer) == 0 ? offer : NULL, path, sizeof path - 4);
        if (r != 0) {
            free(rgba);
            return r == 1 ? 0 : 1;          /* cancelled: nothing to do */
        }
        if (!has_png_ending(path))
            strcat(path, ".png");
    } else if (default_name(path, sizeof path) != 0) {
        fprintf(stderr, "screenshot: %s\n", _("no folder to save it in (~/Pictures)"));
        free(rgba);
        return 1;
    }

    int r = image_save_png(path, w, h, rgba, 0);
    free(rgba);
    if (r != 0) {
        char msg[640];
        snprintf(msg, sizeof msg, _("Cannot save the screenshot as %s: %s"), path, image_strerror(r));
        fprintf(stderr, "screenshot: %s\n", msg);
        if (!isatty(2))
            gfx_error(msg);                 /* started by the keys: say it on screen */
        return 1;
    }
    printf("%s\n", path);
    fflush(stdout);
    if (!quiet)
        tell(_("Screenshot saved"));
    return 0;
}
