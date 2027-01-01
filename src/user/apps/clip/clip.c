/*
 * clip - the clipboard from a shell (docs/clipboard.md).
 *
 *   clip [TEXT...]           copy the words, or else standard input, as text
 *   clip --files [--cut] PATH...    files and folders, to paste in Files
 *   clip --image FILE        a picture (any format image.h reads)
 *   clip --sound FILE        a WAV file
 *   clip -o [FILE]           what is there, to standard output or a file:
 *                            text as it is, files one path a line, a
 *                            picture as PNG, a sound as WAV
 *   clip -i                  what is there, in a line; status 1 when empty
 *   clip --clear             empty it
 */
#include <errno.h>
#include <fcntl.h>
#include <libintl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "clip.h"
#include "image.h"
#include "rat.h"

#define _(s) gettext(s)

static int fail(const char *what, const char *why)
{
    if (what)
        fprintf(stderr, "clip: %s: %s\n", what, why);
    else
        fprintf(stderr, "clip: %s\n", why);
    return 1;
}

/* 0, or 1 with the reason a clipboard call failed printed. */
static int result(int64_t r)
{
    if (r >= 0)
        return 0;
    return fail(NULL, r == RAT_ENOENT ? _("there is no clipboard: nobody is logged in to the desktop")
                    : r == RAT_EPERM  ? _("the clipboard is another user's")
                    : r == RAT_ENOSPC ? _("too much for the clipboard")
                    : r == RAT_EINVAL ? _("the clipboard cannot hold that")
                                      : _("the clipboard does not answer"));
}

/* At most max + 1 bytes from fd (so that a caller sees "too long"). */
static char *read_all(int fd, size_t max, size_t *len)
{
    size_t cap = 0, n = 0;
    char *buf = NULL;
    for (;;) {
        if (n == cap) {
            cap = cap ? cap * 2 : 8192;
            char *b = realloc(buf, cap);
            if (!b) { free(buf); errno = ENOMEM; return NULL; }
            buf = b;
        }
        size_t want = cap - n < max + 1 - n ? cap - n : max + 1 - n;
        int r = want ? (int)read(fd, buf + n, want) : 0;
        if (r < 0) {
            if (errno == EINTR) continue;
            free(buf);
            return NULL;
        }
        if (r == 0) break;
        n += (size_t)r;
    }
    *len = n;
    return buf;
}

static int put_text(int argc, char **argv)
{
    static char text[CLIP_TEXT_MAX + 2];
    size_t n = 0;
    if (argc == 0) {
        char *in = read_all(0, CLIP_TEXT_MAX, &n);
        if (!in)
            return fail(_("standard input"), strerror(errno));
        int r = result(clip_set_text(in, n));
        free(in);
        return r;
    }
    for (int i = 0; i < argc; i++) {
        size_t l = strlen(argv[i]);
        if (n + l + 1 > CLIP_TEXT_MAX + 1)
            return result(RAT_ENOSPC);
        if (i) text[n++] = ' ';
        memcpy(text + n, argv[i], l);
        n += l;
    }
    return result(clip_set_text(text, n));
}

static int put_files(uint32_t kind, int argc, char **argv)
{
    static char list[CLIP_LIST_MAX];
    size_t n = 0;
    if (argc == 0)
        return fail("--files", _("which files?"));
    for (int i = 0; i < argc; i++) {
        char full[PATH_MAX];
        struct stat st;
        if (lstat(argv[i], &st) < 0 || !realpath(argv[i], full))
            return fail(argv[i], strerror(errno));
        size_t l = strlen(full) + 1;
        if (n + l > sizeof list)
            return result(RAT_ENOSPC);
        memcpy(list + n, full, l);
        n += l;
    }
    return result(clip_set_files(kind, list, n));
}

static int put_image(const char *path)
{
    int err;
    struct image *img = image_load(path, &err);
    if (!img)
        return fail(path, image_strerror(err));
    int r = result(clip_set_image(img->pixels, (uint32_t)img->width, (uint32_t)img->height, 0));
    image_free(img);
    return r;
}

static int put_sound(const char *path)
{
    int fd = open(path, O_RDONLY);
    size_t n;
    char *wav = fd < 0 ? NULL : read_all(fd, CLIP_DATA_MAX, &n);
    if (!wav)
        return fail(path, strerror(errno));
    close(fd);
    int r = n >= 12 && !memcmp(wav, "RIFF", 4) && !memcmp(wav + 8, "WAVE", 4)
          ? result(clip_set_sound(wav, n)) : fail(path, _("not a WAV file"));
    free(wav);
    return r;
}

static int write_all(int fd, const char *p, size_t n)
{
    while (n) {
        int w = (int)write(fd, p, n);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) return -1;
        p += w;
        n -= (size_t)w;
    }
    return 0;
}

/* The picture as a PNG: libimage writes files only, so for standard output
   it goes through one in /tmp. */
static int save_image(const struct clip_data *d, const char *path)
{
    char tmp[] = "/tmp/clipXXXXXX";
    if (!path) {
        int fd = mkstemp(tmp);
        if (fd < 0)
            return fail(tmp, strerror(errno));
        close(fd);
    }
    int e = image_save_png(path ? path : tmp, (int)d->info.width, (int)d->info.height, d->pixels, 0);
    int r = e < 0 ? fail(path ? path : tmp, image_strerror(e)) : 0;
    if (!path) {
        int fd = r ? -1 : open(tmp, O_RDONLY);
        size_t n;
        char *png = fd < 0 ? NULL : read_all(fd, INT_MAX, &n);
        if (!r && (!png || write_all(1, png, n) < 0))
            r = fail(_("standard output"), strerror(errno));
        free(png);
        if (fd >= 0) close(fd);
        unlink(tmp);
    }
    return r;
}

static int put_out(const char *path)
{
    struct clip_data d;
    int64_t kind = clip_open(&d, CLIP_KIND_ANY);
    if (kind < 0)
        return result(kind);
    if (kind == 0)
        return fail(NULL, _("the clipboard is empty"));
    int r = 0;
    if (!path && (kind == CLIP_KIND_IMAGE || kind == CLIP_KIND_SOUND) && isatty(1)) {
        r = fail(NULL, _("it holds a picture or a sound: name a file for it"));
    } else if (kind == CLIP_KIND_IMAGE) {
        r = save_image(&d, path);
    } else {
        int fd = path ? open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644) : 1;
        if (fd < 0) {
            r = fail(path, strerror(errno));
        } else {
            if (kind == CLIP_KIND_COPY || kind == CLIP_KIND_CUT)
                for (char *c = d.data, *end = c + d.info.size; c < end; c++)
                    if (!*c) *c = '\n';
            int bad = write_all(fd, d.data, d.info.size) < 0;
            if (path && close(fd) < 0) bad = 1;
            if (bad)
                r = fail(path ? path : _("standard output"), strerror(errno));
        }
    }
    clip_close(&d);
    return r;
}

static int info(void)
{
    struct clip_info in;
    int64_t r = clip_get_info(&in);
    if (r < 0)
        return result(r);
    unsigned long size = (unsigned long)in.size;
    switch (in.kind) {
    case CLIP_KIND_TEXT:  printf(_("text, %lu bytes\n"), size); return 0;
    case CLIP_KIND_COPY:
        printf(ngettext("%u file to copy\n", "%u files to copy\n", in.count), in.count); return 0;
    case CLIP_KIND_CUT:
        printf(ngettext("%u file to move\n", "%u files to move\n", in.count), in.count); return 0;
    case CLIP_KIND_IMAGE: printf(_("a picture, %u x %u\n"), in.width, in.height); return 0;
    case CLIP_KIND_SOUND: printf(_("a sound, %lu bytes\n"), size); return 0;
    }
    printf("%s\n", _("empty"));
    return 1;
}

static int usage(void)
{
    fprintf(stderr, "%s",
            _("usage: clip [TEXT...]                copy text (or standard input)\n"
              "       clip --files [--cut] PATH...  copy (or cut) files and folders\n"
              "       clip --image FILE             copy a picture\n"
              "       clip --sound FILE             copy a WAV sound\n"
              "       clip -o [FILE]                write out what is on the clipboard\n"
              "       clip -i                       say what is on the clipboard\n"
              "       clip --clear                  empty the clipboard\n"));
    return 2;
}

int main(int argc, char **argv)
{
    textdomain("clip");
    const char *a = argc > 1 ? argv[1] : "";
    if (a[0] != '-')
        return put_text(argc - 1, argv + 1);
    if (!strcmp(a, "--"))
        return put_text(argc - 2, argv + 2);
    if (!strcmp(a, "--files")) {
        int cut = argc > 2 && !strcmp(argv[2], "--cut");
        return put_files(cut ? CLIP_KIND_CUT : CLIP_KIND_COPY, argc - 2 - cut, argv + 2 + cut);
    }
    if (!strcmp(a, "--image") && argc == 3) return put_image(argv[2]);
    if (!strcmp(a, "--sound") && argc == 3) return put_sound(argv[2]);
    if (!strcmp(a, "-o") && argc <= 3)      return put_out(argc == 3 ? argv[2] : NULL);
    if (!strcmp(a, "-i") && argc == 2)      return info();
    if (!strcmp(a, "--clear") && argc == 2) return result(clip_clear(0));
    return usage();
}
