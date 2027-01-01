/*
 * cliptest - boot test of the clipboard: clipd, clip.c and /bin/clip.
 *
 * Needs root and no session: it runs a clipd of its own for user 1000 and
 * ends it again. Checks every kind there and back, the limits and what is
 * refused (the item that was there stays), the serial number, that user
 * 1001 gets nothing, and the calls of programs built before the clipboard
 * held more than 255 bytes.
 */
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "clip.h"
#include "image.h"
#include "rat.h"

extern char **environ;
static int failures;

static void check(int ok, const char *what)
{
    printf("cliptest: %s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) failures++;
}

static pid_t start(const char *path, char **argv, uid_t uid)
{
    posix_spawnattr_t at;
    pid_t pid = -1;
    posix_spawnattr_init(&at);
    posix_spawnattr_setuser_np(&at, uid, 100);
    if (posix_spawn(&pid, path, NULL, &at, argv, environ) != 0) pid = -1;
    posix_spawnattr_destroy(&at);
    return pid;
}

static int status_of(pid_t pid)
{
    int st;
    return pid > 0 && waitpid(pid, &st, 0) == pid && WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static int sh(const char *cmd)
{
    int st = system(cmd);
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

/* As user 1001: status 0 when everything was refused. */
static int stranger(void)
{
    struct clip_info in;
    struct clip_data d;
    struct clip_request q = { .op = CLIP_GET };
    struct clip_reply rep = { .kind = 0 };
    int bad = 0;
    if (clip_get_info(&in) != RAT_EPERM) bad |= 1;
    if (clip_open(&d, CLIP_KIND_ANY) != RAT_EPERM) bad |= 2;
    if (clip_set_text("mine", 4) != RAT_EPERM) bad |= 4;
    if (clip_clear(0) != RAT_EPERM) bad |= 8;
    int64_t srv = sys_lookup("clip");
    sys_call((uint64_t)srv, &q, sizeof q, &rep, sizeof rep);
    if (rep.kind != RAT_EPERM || rep.path[0]) bad |= 16;
    return bad;
}

static int64_t old_get(struct clip_reply *rep)
{
    struct clip_request q = { .op = CLIP_GET };
    memset(rep, 0x55, sizeof *rep);
    int64_t n = sys_call((uint64_t)sys_lookup("clip"), &q, sizeof q, rep, sizeof *rep);
    return n == (int64_t)sizeof *rep ? rep->kind : -1000;
}

static int64_t old_set(uint32_t kind, const char *s)
{
    struct clip_request q = { .op = CLIP_SET, .kind = kind };
    int64_t status = -1000;
    snprintf(q.path, sizeof q.path, "%s", s);
    sys_call((uint64_t)sys_lookup("clip"), &q, sizeof q, &status, sizeof status);
    return status;
}

static void text(void)
{
    static char big[CLIP_TEXT_MAX + 1], out[CLIP_TEXT_MAX + 1];
    struct clip_info a, b;
    check(clip_get_text(out, sizeof out) == -1, "empty at the start");
    check(clip_set_text("h\xC3\xA9llo", 6) == 0 && clip_get_text(out, sizeof out) == 6 &&
          !strcmp(out, "h\xC3\xA9llo"), "text there and back");
    check(clip_get_text(out, 3) == 1 && !strcmp(out, "h"), "a small buffer gets whole characters");
    for (size_t i = 0; i < sizeof big; i++) big[i] = (char)('a' + i % 26);
    check(clip_set_text(big, CLIP_TEXT_MAX) == 0 && clip_get_text(out, sizeof out) == CLIP_TEXT_MAX &&
          !memcmp(out, big, CLIP_TEXT_MAX) && !out[CLIP_TEXT_MAX], "4096 bytes of text");
    clip_get_info(&a);
    check(clip_set_text(big, CLIP_TEXT_MAX + 1) == RAT_ENOSPC, "4097 bytes are refused");
    check(clip_set_text("a\0b", 3) == RAT_EINVAL, "text with a NUL is refused");
    clip_get_info(&b);
    check(b.kind == CLIP_KIND_TEXT && b.size == CLIP_TEXT_MAX && a.serial == b.serial,
          "... and what was there stays");
    clip_set_text("new", 3);
    clip_get_info(&b);
    check(b.serial != a.serial, "a change gives a new serial number");
    check(clip_clear(a.serial) == RAT_EAGAIN && clip_get_text(out, sizeof out) == 3,
          "clearing an older item leaves the newer one");
    check(clip_clear(b.serial) == 0 && clip_get_text(out, sizeof out) == -1, "clearing this one empties it");
}

static void files(void)
{
    static const char three[] = "/etc/passwd\0/tmp/a b\0/bin";
    struct clip_data d;
    check(clip_set_files(CLIP_KIND_CUT, three, sizeof three) == 0, "three paths");
    int ok = clip_open(&d, CLIP_KIND_FILES) == CLIP_KIND_CUT && d.info.count == 3;
    const char *p = ok ? clip_next_path(&d, NULL) : NULL;
    ok = ok && p && !strcmp(p, "/etc/passwd");
    ok = ok && (p = clip_next_path(&d, p)) && !strcmp(p, "/tmp/a b");
    ok = ok && (p = clip_next_path(&d, p)) && !strcmp(p, "/bin") && !clip_next_path(&d, p);
    check(ok, "... and back, in order, marked cut");
    clip_close(&d);
    check(clip_open(&d, CLIP_KIND_TEXT) == 0, "files are not text");
    check(clip_set_files(CLIP_KIND_COPY, "etc", 4) == RAT_EINVAL, "a relative path is refused");
    check(clip_set_files(CLIP_KIND_COPY, "/etc", 4) == RAT_EINVAL, "a path without its NUL is refused");
    static char many[(CLIP_FILES_MAX + 1) * 3];
    for (int i = 0; i <= CLIP_FILES_MAX; i++) memcpy(many + i * 3, "/a", 3);
    check(clip_set_files(CLIP_KIND_COPY, many, CLIP_FILES_MAX * 3) == 0, "256 paths");
    check(clip_set_files(CLIP_KIND_COPY, many, sizeof many) == RAT_ENOSPC, "257 are refused");
}

static void image(void)
{
    enum { W = 3840, H = 2160 };        /* the largest screen: 32 MB */
    uint32_t *px = malloc((size_t)W * H * 4);
    if (!px) { check(0, "memory for a picture"); return; }
    for (uint32_t i = 0; i < W * H; i++) px[i] = i * 2654435761u;
    struct clip_data d;
    check(clip_set_image((uint8_t *)px, W, H, 0) == 0, "a picture of 3840 x 2160");
    int64_t k = clip_open(&d, CLIP_KIND_IMAGE);
    check(k == CLIP_KIND_IMAGE && d.info.width == W && d.info.height == H &&
          !memcmp(d.pixels, px, (size_t)W * H * 4), "... and back");
    if (k > 0) clip_close(&d);
    check(clip_set_image((uint8_t *)px, 2, 2, W * 4) == 0 && clip_open(&d, CLIP_KIND_ANY) == CLIP_KIND_IMAGE &&
          !memcmp(d.pixels, px, 8) && !memcmp(d.pixels + 8, px + W, 8), "a part of one (stride)");
    clip_close(&d);
    check(clip_set_image((uint8_t *)px, 0, 2, 0) == RAT_EINVAL &&
          clip_set_image((uint8_t *)px, CLIP_SIDE_MAX, CLIP_SIDE_MAX, 0) == RAT_ENOSPC,
          "no size, and too big, are refused");
    free(px);
}

/* Calls clip.c would not make. */
static void bad_calls(void)
{
    struct rat_shm shm;
    struct clip_info rep;
    uint64_t srv = (uint64_t)sys_lookup("clip");
    clip_set_text("stays", 5);
    sys_shm_create(4096, &shm);
    memset((void *)shm.address, 'x', 4096);
    struct clip_call c = { CLIP_PUT, CLIP_KIND_TEXT, 10, shm.id, 0 };
    sys_call(srv, &c, sizeof c, &rep, sizeof rep);
    check(rep.status == RAT_EPERM, "memory that was not granted is refused");
    sys_shm_grant(shm.id, srv, 1);
    c.kind = CLIP_KIND_SOUND;
    c.size = 1 << 20;
    sys_call(srv, &c, sizeof c, &rep, sizeof rep);
    check(rep.status == RAT_EINVAL, "less memory than the size says is refused");
    c.size = 4096;
    sys_call(srv, &c, sizeof c, &rep, sizeof rep);
    check(rep.status == RAT_EINVAL, "a sound that is no WAV is refused");
    c = (struct clip_call){ CLIP_FETCH, 0, rep.size, shm.id, rep.serial };
    sys_call(srv, &c, sizeof c, &rep, sizeof rep);
    check(rep.status == RAT_EPERM, "fetching into read-only memory is refused");
    uint32_t shorter[2] = { CLIP_PUT, CLIP_KIND_TEXT };
    int64_t r = 0;
    sys_call(srv, shorter, sizeof shorter, &r, sizeof r);
    check(r == RAT_EINVAL, "a short call is refused");
    sys_shm_unmap(shm.address);
    char out[16];
    check(clip_get_text(out, sizeof out) == 5 && !strcmp(out, "stays"), "clipd still runs and kept its item");
}

static void old_programs(void)
{
    struct clip_reply rep;
    static char t[300];
    check(old_set(CLIP_KIND_TEXT, "from before") == 0 && clip_get_text(t, sizeof t) == 11 &&
          !strcmp(t, "from before"), "an old program's text");
    check(old_get(&rep) == CLIP_KIND_TEXT && !strcmp(rep.path, "from before"), "... which it reads back");
    memset(t, 'y', sizeof t);
    clip_set_text(t, 255);
    check(old_get(&rep) == CLIP_KIND_TEXT && strlen(rep.path) == 255, "it reads 255 bytes");
    clip_set_text(t, 256);
    check(old_get(&rep) == CLIP_KIND_NONE && !rep.path[0], "a longer text is not there for it, rather than cut");
    clip_set_files(CLIP_KIND_COPY, "/a\0/b", 6);
    check(old_get(&rep) == CLIP_KIND_NONE, "nor are two files");
    check(old_set(CLIP_KIND_CUT, "/a") == 0 && old_get(&rep) == CLIP_KIND_CUT && !strcmp(rep.path, "/a"),
          "one file is");
    check(old_set(CLIP_KIND_NONE, "") == 0 && old_get(&rep) == CLIP_KIND_NONE, "it can empty the clipboard");
}

static void command(void)
{
    check(sh("clip -i") == 1, "clip -i: empty");
    check(sh("clip two words && test \"$(clip -o)\" = 'two words'") == 0, "clip and clip -o: text");
    check(sh("printf 'a\\nb\\n' | clip && clip -o | cmp - /dev/null >/dev/null; test $(clip -o | wc -c) = 4") == 0,
          "clip: standard input");
    check(sh("cd /etc && clip --files passwd ../bin && test \"$(clip -o)\" = \"$(printf '/etc/passwd\\n/bin')\"") == 0,
          "clip --files: full paths");
    check(sh("clip --files /no/such 2>/dev/null") == 1, "clip --files: a missing file");
    check(sh("clip --image /apps/tests/share/imgtest/pngtest.png && clip -o /tmp/clip1.png && "
             "clip --image /tmp/clip1.png && clip -o > /tmp/clip2.png && cmp /tmp/clip1.png /tmp/clip2.png") == 0,
          "clip --image, and out as PNG both ways");
    int e1, e2;
    struct image *a = image_load("/apps/tests/share/imgtest/pngtest.png", &e1), *b = image_load("/tmp/clip2.png", &e2);
    check(a && b && a->width == b->width && a->height == b->height &&
          !memcmp(a->pixels, b->pixels, (size_t)a->width * a->height * 4), "... with the same pixels");
    if (a) image_free(a);
    if (b) image_free(b);
    check(sh("clip --sound /usr/share/sounds/screenshot.wav && clip -o | cmp - /usr/share/sounds/screenshot.wav") == 0,
          "clip --sound, and out byte for byte");
    check(sh("clip --sound /etc/passwd 2>/dev/null") == 1, "clip --sound: not a WAV");
    check(sh("clip --clear && ! clip -i") == 0, "clip --clear");
    unlink("/tmp/clip1.png");
    unlink("/tmp/clip2.png");
}

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "stranger"))
        return stranger();
    if (sys_lookup("clip") >= 0) {
        printf("cliptest: SKIP a clipboard is running already\n");
        return 0;
    }
    char *av[] = { "clipd", "1000", "100", NULL };
    check(status_of(start("/bin/clipd", av, 1000)) == 1, "a user cannot take the clipboard's name");
    pid_t clipd = start("/bin/clipd", av, 0);
    for (int i = 0; i < 200 && sys_lookup("clip") < 0; i++) usleep(10000);
    check(clipd > 0 && sys_lookup("clip") == clipd, "clipd starts");
    char pid[16];
    snprintf(pid, sizeof pid, "%d", (int)clipd);
    char *kv[] = { "kill", "-0", pid, NULL };       /* allowed for one's own programs only */
    check(status_of(start("/bin/kill", kv, 1000)) == 0 && status_of(start("/bin/kill", kv, 1001)) != 0,
          "... and is that user, not root");
    text();
    files();
    image();
    bad_calls();
    char *sv[] = { argv[0], "stranger", NULL };
    int st = status_of(start("/apps/tests/sbin/cliptest", sv, 1001));
    if (st) printf("cliptest: the stranger ended with %d\n", st);
    check(st == 0, "another user can neither read nor change it");
    char out[16];
    check(clip_get_text(out, sizeof out) == 5, "... and it is as it was");
    old_programs();
    command();
    char *lv[] = { "lua", "/apps/tests/share/lua/cliptest.lua", NULL };
    check(status_of(start("/bin/lua", lv, 1000)) == 0, "cliptest.lua (its lines are above)");
    char *fv[] = { "filer", "--test", NULL };
    check(status_of(start("/bin/filer", fv, 1000)) == 0, "filer --test (its lines are above)");
    kill(clipd, SIGKILL);
    waitpid(clipd, &st, 0);
    check(sys_lookup("clip") < 0 && clip_set_text("x", 1) == RAT_ENOENT, "without clipd: no clipboard");
    printf(failures ? "cliptest: %d FAILED\n" : "cliptest: all passed\n", failures);
    return failures != 0;
}
