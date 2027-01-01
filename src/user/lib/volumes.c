/*
 * volumes.c - the user's saved volumes (see volumes.h).
 */

#include "volumes.h"
#include "audio.h"
#include "userdir.h"
#include "fs.h"
#include "rat.h"

#define FILE_NAME "volumemixer"

int volumes_path(char *path, size_t psz)
{
    char d[FS_PATH_MAX];
    const char *la = rat_getenv("LOCALAPPDATA");
    if (la && la[0]) {
        rat_snprintf(d, sizeof d, "%s", la);
    } else {
        char home[FS_PATH_MAX];
        if (!user_home(home, sizeof home))
            return 0;
        rat_snprintf(d, sizeof d, "%s/.config", home);
    }
    rat_snprintf(path, psz, "%s/" FILE_NAME, d);
    return 1;
}

void volumes_defaults(struct volumes *v)
{
    memset(v, 0, sizeof *v);
    v->master = AUDIO_VOLUME_UNITY;
}

uint32_t volumes_get_app(const struct volumes *v, const char *name)
{
    for (int i = 0; i < v->count; i++)
        if (!strcmp(v->app[i].name, name))
            return v->app[i].volume;
    return AUDIO_VOLUME_UNITY;
}

int volumes_set_app(struct volumes *v, const char *name, uint32_t volume)
{
    if (!name[0])
        return RAT_EINVAL;
    if (volume > AUDIO_VOLUME_UNITY)
        volume = AUDIO_VOLUME_UNITY;
    int i = 0;
    while (i < v->count && strcmp(v->app[i].name, name))
        i++;
    if (volume == AUDIO_VOLUME_UNITY) {             /* forget it */
        if (i < v->count)
            v->app[i] = v->app[--v->count];
        return 0;
    }
    if (i == v->count) {
        if (v->count == AUDIO_APPS_MAX)
            return RAT_EFULL;
        size_t n = 0;
        for (; name[n] && n < AUDIO_NAME_MAX - 1; n++)
            v->app[i].name[n] = name[n];
        v->app[i].name[n] = 0;
        v->count++;
    }
    v->app[i].volume = volume;
    return 0;
}

/* "123" -> 123, clamped to 0..256; -1 if it is not a number. */
static int parse_volume(const char *s, size_t n)
{
    if (n == 0)
        return -1;
    uint32_t x = 0;
    for (size_t i = 0; i < n; i++) {
        if (s[i] < '0' || s[i] > '9')
            return -1;
        x = x * 10 + (uint32_t)(s[i] - '0');
        if (x > AUDIO_VOLUME_UNITY)
            x = AUDIO_VOLUME_UNITY;
    }
    return (int)x;
}

static void apply_line(struct volumes *v, const char *key, size_t klen,
                       const char *val, size_t vlen)
{
    int vol = parse_volume(val, vlen);
    if (vol < 0)
        return;
    if (klen == 6 && !memcmp(key, "master", 6)) {
        v->master = (uint32_t)vol;
    } else if (klen > 4 && klen - 4 < AUDIO_NAME_MAX && !memcmp(key, "app.", 4)) {
        char name[AUDIO_NAME_MAX];
        memcpy(name, key + 4, klen - 4);
        name[klen - 4] = 0;
        volumes_set_app(v, name, (uint32_t)vol);
    }
}

int volumes_load(const char *path, struct volumes *v)
{
    volumes_defaults(v);
    struct fs_stat st;
    int64_t h = fs_open(path, FS_READ_ACCESS, 0, &st);
    if (h < 0)
        return (int)h;
    char buf[2048];
    uint64_t got = 0;
    while (got < sizeof buf) {
        int64_t n = fs_read((uint32_t)h, got, buf + got, sizeof buf - got);
        if (n < 0) { fs_close((uint32_t)h); return (int)n; }
        if (n == 0) break;
        got += (uint64_t)n;
    }
    fs_close((uint32_t)h);

    size_t i = 0;
    while (i < got) {
        size_t start = i;
        while (i < got && buf[i] != '\n')
            i++;
        size_t end = i;                             /* [start,end) is one line */
        if (i < got) i++;
        while (start < end && (buf[start] == ' ' || buf[start] == '\t'))
            start++;
        while (end > start && (buf[end - 1] == ' ' || buf[end - 1] == '\t' ||
                               buf[end - 1] == '\r'))
            end--;
        if (start == end || buf[start] == '#')
            continue;
        size_t eq = start;
        while (eq < end && buf[eq] != '=')
            eq++;
        if (eq == end)
            continue;
        size_t kend = eq, vstart = eq + 1;
        while (kend > start && (buf[kend - 1] == ' ' || buf[kend - 1] == '\t'))
            kend--;
        while (vstart < end && (buf[vstart] == ' ' || buf[vstart] == '\t'))
            vstart++;
        apply_line(v, buf + start, kend - start, buf + vstart, end - vstart);
    }
    return 0;
}

int volumes_save(const char *path, const struct volumes *v)
{
    char buf[2048];
    size_t p = 0;
    p += (size_t)rat_snprintf(buf + p, sizeof buf - p,
                              "# Volumes 0..256 (written by the tray and the volume mixer).\n"
                              "master=%u\n", v->master);
    for (int i = 0; i < v->count && p < sizeof buf; i++)
        p += (size_t)rat_snprintf(buf + p, sizeof buf - p, "app.%s=%u\n",
                                  v->app[i].name, v->app[i].volume);
    if (p > sizeof buf - 1)
        p = sizeof buf - 1;

    /* The directory: everything before the last '/'. */
    char dir[FS_PATH_MAX];
    rat_snprintf(dir, sizeof dir, "%s", path);
    for (size_t k = strlen(dir); k > 0; k--)
        if (dir[k - 1] == '/') { dir[k - 1] = 0; break; }
    if (dir[0])
        fs_mkdir(dir, 0755);                        /* ignore "already exists" */

    int64_t h = fs_open(path, FS_CREATE | FS_WRITE_ACCESS, 0644, NULL);
    if (h < 0)
        return (int)h;
    fs_truncate((uint32_t)h);
    int rc = 0;
    uint64_t off = 0;
    while (off < p) {
        int64_t n = fs_write((uint32_t)h, off, buf + off, p - off);
        if (n < 0) { rc = (int)n; break; }
        off += (uint64_t)n;
    }
    fs_close((uint32_t)h);
    return rc;
}

int volumes_apply(const struct volumes *v)
{
    int rc = audio_reset_volumes();
    if (rc < 0)
        return rc;
    if (v->master != AUDIO_VOLUME_UNITY)
        audio_set_master(v->master);
    for (int i = 0; i < v->count; i++)
        audio_set_app_volume(v->app[i].name, v->app[i].volume);
    return 0;
}

int volumes_save_master(uint32_t master)
{
    char path[FS_PATH_MAX];
    struct volumes v;
    if (!volumes_path(path, sizeof path))
        return RAT_ENOENT;
    volumes_load(path, &v);                         /* a missing file is fine */
    v.master = master > AUDIO_VOLUME_UNITY ? AUDIO_VOLUME_UNITY : master;
    return volumes_save(path, &v);
}

int volumes_save_app(const char *name, uint32_t volume)
{
    char path[FS_PATH_MAX];
    struct volumes v;
    if (!volumes_path(path, sizeof path))
        return RAT_ENOENT;
    volumes_load(path, &v);
    int rc = volumes_set_app(&v, name, volume);
    return rc < 0 ? rc : volumes_save(path, &v);
}
