/*
 * theme: read a theme file (see theme.h and <rat/theme.h>).
 *
 * theme_open reads the header, the colour and metric tables and the icon
 * directory, checking every offset against the file's size, so a damaged or
 * hostile file can only fail to open -- never make a reader step outside
 * what it read. Icon pixels are read later, the first time each is asked
 * for, into the struct's own pool.
 */
#include "theme.h"
#include "fs.h"
#include <rat/abi.h>

/* ---- the built-in look ---------------------------------------------------- */
/* Light: the grey-and-blue look the system had before themes. */
static const uint32_t builtin_colors[THEME_C_COUNT] = {
    [THEME_C_WINDOW] = 0xEDEFF2,         [THEME_C_TEXT] = 0x202830,
    [THEME_C_TEXT_DIM] = 0x707880,       [THEME_C_STRIP] = 0xDDE2E8,
    [THEME_C_RULE] = 0xA8B0B8,           [THEME_C_FIELD] = 0xFFFFFF,
    [THEME_C_OUTLINE] = 0xA8B0B8,        [THEME_C_FOCUS] = 0x3A74C0,
    [THEME_C_CARET] = 0x3A74C0,          [THEME_C_SELECTION] = 0x3A74C0,
    [THEME_C_SELECTION_TEXT] = 0xFFFFFF, [THEME_C_SELECTION_DIM] = 0xB8C8DC,
    [THEME_C_BUTTON] = 0xC6CCD2,         [THEME_C_BUTTON_TEXT] = 0x202830,
    [THEME_C_DEFAULT_BUTTON] = 0x3A74C0, [THEME_C_DEFAULT_BUTTON_TEXT] = 0xFFFFFF,
    [THEME_C_SHADOW] = 0x000000,         [THEME_C_ACCENT] = 0x3A74C0,
    [THEME_C_ERROR] = 0xB03030,          [THEME_C_FOLDER] = 0xE0B040,
    [THEME_C_FILE] = 0xB8C0C8,           [THEME_C_FOLDER_TEXT] = 0x204A80,
    [THEME_C_SCROLL_TRACK] = 0xCED4DA,   [THEME_C_SCROLL_THUMB] = 0x8A96A4,
    [THEME_C_MENU] = 0xF4F6F8,           [THEME_C_MENU_HOVER] = 0x3A74C0,
    [THEME_C_MENU_TEXT] = 0x202830,      [THEME_C_DESKTOP] = 0x2B4F72,
    [THEME_C_DESKTOP_TEXT] = 0x1A2A3A,   [THEME_C_PANEL] = 0xD8DEE6,
    [THEME_C_PANEL_TEXT] = 0x33475B,     [THEME_C_BORDER] = 0x8A99A8,
    [THEME_C_TITLE] = 0x3A6EA5,          [THEME_C_TITLE_INACTIVE] = 0xC2CCD6,
    [THEME_C_TITLE_TEXT] = 0xFFFFFF,     [THEME_C_CLOSE] = 0xC0392B,
    [THEME_C_MAXIMISE] = 0x3A6EA5,       [THEME_C_MINIMISE] = 0x3A6EA5,
    [THEME_C_INFO] = 0x3A74C0,           [THEME_C_WARNING] = 0xE0A020,
    [THEME_C_DANGER] = 0xC03030,         [THEME_C_MARK_TEXT] = 0xFFFFFF,
    [THEME_C_GROUP] = 0xC2C8CE,          [THEME_C_HIGHLIGHT] = 0xD6E4F5,
    [THEME_C_TERM_BACKGROUND] = 0x101418, [THEME_C_TERM_TEXT] = 0xC8C8C8,
    [THEME_C_TERM_CURSOR] = 0xFFFFFF,
    [THEME_C_TERM_0] = 0x101418, [THEME_C_TERM_1] = 0xC0392B, [THEME_C_TERM_2] = 0x27AE60, [THEME_C_TERM_3] = 0xC9A227,
    [THEME_C_TERM_4] = 0x2E6DB4, [THEME_C_TERM_5] = 0x8E44AD, [THEME_C_TERM_6] = 0x16A0A0, [THEME_C_TERM_7] = 0xC8C8C8,
    [THEME_C_TERM_8] = 0x5A6270, [THEME_C_TERM_9] = 0xFF6B5B, [THEME_C_TERM_10] = 0x5BE38A, [THEME_C_TERM_11] = 0xFFD75F,
    [THEME_C_TERM_12] = 0x6FA8FF, [THEME_C_TERM_13] = 0xD08CFF, [THEME_C_TERM_14] = 0x5FE0E0, [THEME_C_TERM_15] = 0xFFFFFF,
    [THEME_C_LOG_BACKGROUND] = 0x101418, [THEME_C_LOG_TEXT] = 0xC8D0D8,
    [THEME_C_LOG_PROGRAM] = 0x7FC8A9,    [THEME_C_LOG_NOTICE] = 0xE0B050,
    [THEME_C_CLOCK_BACKGROUND] = 0x1E2A36, [THEME_C_CLOCK_TIME] = 0xF5F5F5,
    [THEME_C_CLOCK_DIM] = 0x8FA3B5,
};

static const int32_t builtin_metrics[THEME_M_COUNT] = {
    [THEME_M_OUTLINE] = 1, [THEME_M_BORDER] = 1, [THEME_M_SHADOW] = 0,
    [THEME_M_UPPERCASE] = 0, [THEME_M_TITLE_BUTTONS] = 0, [THEME_M_TITLE_RULE] = 0,
};

/* Where a missing icon falls back to; -1: nowhere. */
static const signed char icon_fallback[THEME_I_COUNT] = {
    [THEME_I_FOLDER] = -1,              [THEME_I_FOLDER_OPEN] = THEME_I_FOLDER,
    [THEME_I_FILE] = -1,                [THEME_I_EXECUTABLE] = THEME_I_FILE,
    [THEME_I_PDF] = THEME_I_FILE,       [THEME_I_IMAGE] = THEME_I_FILE,
    [THEME_I_ARCHIVE] = THEME_I_FILE,   [THEME_I_TRASH] = -1,
    [THEME_I_TRASH_FULL] = THEME_I_TRASH,
};

#define THEME_KEY_I(id, key) #key,
static const char *const icon_keys[THEME_I_COUNT] = { THEME_ICONS(THEME_KEY_I) };
#undef THEME_KEY_I

/* ---- small helpers (no C library) ---------------------------------------- */
static void copy_str(char *dst, const char *src, size_t n)
{
    size_t i = 0;
    for (; i + 1 < n && src[i]; i++) dst[i] = src[i];
    dst[i] = '\0';
}

static int same(const char *a, const char *b)
{
    while (*a && *a == *b) a++, b++;
    return *a == *b;
}

/* Read exactly n bytes at off, or fail. fs_read moves at most FS_DATA_MAX
   bytes a call, so a larger read is a loop. */
static int read_at(uint32_t h, uint64_t off, void *buf, size_t n)
{
    unsigned char *p = buf;
    while (n > 0) {
        size_t want = n < FS_DATA_MAX ? n : FS_DATA_MAX;
        int64_t r = fs_read(h, off, p, want);
        if (r < 0) return (int)r;
        if (r == 0) return RAT_EIO;         /* the file ended early */
        p += r, off += (uint64_t)r, n -= (size_t)r;
    }
    return 0;
}

/* ---- opening -------------------------------------------------------------- */
void theme_builtin(struct theme *t)
{
    copy_str(t->codename, "light", sizeof t->codename);
    copy_str(t->name, "Light", sizeof t->name);
    copy_str(t->version, "built-in", sizeof t->version);
    t->path[0] = '\0';
    for (int i = 0; i < THEME_C_COUNT; i++) t->colors[i] = builtin_colors[i];
    for (int i = 0; i < THEME_M_COUNT; i++) t->metrics[i] = builtin_metrics[i];
    t->nicons = 0;
    t->pool_used = 0;
}

int theme_codename_ok(const char *c)
{
    int n = 0;
    for (; c[n]; n++) {
        char ch = c[n];
        if (!((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_' || ch == '-'))
            return 0;
        if (n >= THEME_CODENAME_MAX - 1)
            return 0;
    }
    return n > 0;
}

/* Is [off, off + len) inside a file of `size` bytes (no overflow)? */
static int inside(uint64_t off, uint64_t len, uint64_t size)
{
    return off <= size && len <= size - off;
}

static int load(struct theme *t, uint32_t h, uint64_t fsize, const char *codename)
{
    struct theme_file_header hd;
    int r = read_at(h, 0, &hd, sizeof hd);
    if (r < 0) return r;
    if (hd.magic[0] != 'L' || hd.magic[1] != 'T' || hd.magic[2] != 'H' || hd.magic[3] != 'M' ||
        hd.format != THEME_FORMAT || hd.header_size < sizeof hd || hd.file_size != fsize)
        return RAT_EINVAL;
    hd.codename[THEME_CODENAME_MAX - 1] = '\0';
    hd.name[THEME_NAME_MAX - 1] = '\0';
    hd.version[THEME_VERSION_MAX - 1] = '\0';
    if (!same(hd.codename, codename))   /* the file must be the theme it is named for */
        return RAT_EINVAL;
    if (!inside(hd.colors_off, (uint64_t)hd.ncolors * 4, fsize) ||
        !inside(hd.metrics_off, (uint64_t)hd.nmetrics * 4, fsize) ||
        !inside(hd.icons_off, (uint64_t)hd.nicons * sizeof(struct theme_icon_entry), fsize))
        return RAT_EINVAL;

    /* Only the entries this reader knows; a newer file's extra ones are skipped. */
    uint32_t nc = hd.ncolors < THEME_C_COUNT ? hd.ncolors : THEME_C_COUNT;
    uint32_t nm = hd.nmetrics < THEME_M_COUNT ? hd.nmetrics : THEME_M_COUNT;
    uint32_t colors[THEME_C_COUNT];
    int32_t metrics[THEME_M_COUNT];
    if ((nc && (r = read_at(h, hd.colors_off, colors, nc * 4)) < 0) ||
        (nm && (r = read_at(h, hd.metrics_off, metrics, nm * 4)) < 0))
        return r;
    for (uint32_t i = 0; i < nc; i++)
        if (colors[i] != THEME_UNSET_COLOR) t->colors[i] = colors[i] & 0xFFFFFF;
    for (uint32_t i = 0; i < nm; i++)
        if (metrics[i] != THEME_UNSET_METRIC) t->metrics[i] = metrics[i];

    /* The icon directory: keep the entries that make sense. */
    for (uint32_t i = 0; i < hd.nicons && t->nicons < THEME_MAX_ICONS; i++) {
        struct theme_icon_entry e;
        r = read_at(h, hd.icons_off + (uint64_t)i * sizeof e, &e, sizeof e);
        if (r < 0) return r;
        if (e.id >= THEME_I_COUNT || e.width == 0 || e.height == 0 ||
            e.width > THEME_ICON_MAX || e.height > THEME_ICON_MAX ||
            !inside(e.offset, (uint64_t)e.width * e.height * 4, fsize))
            continue;
        t->dir[t->nicons] = e;
        t->img[t->nicons].rgba = 0;
        t->failed[t->nicons] = 0;
        t->nicons++;
    }
    copy_str(t->codename, hd.codename, sizeof t->codename);
    copy_str(t->name, hd.name[0] ? hd.name : hd.codename, sizeof t->name);
    copy_str(t->version, hd.version, sizeof t->version);
    return 0;
}

static void theme_path(char *out, size_t n, const char *codename)
{
    char p[64];
    size_t k = 0;
    const char *parts[] = { THEME_DIR "/", codename, THEME_EXT };
    for (int i = 0; i < 3; i++)
        for (const char *s = parts[i]; *s && k + 1 < sizeof p; s++) p[k++] = *s;
    p[k] = '\0';
    copy_str(out, p, n);
}

int theme_open(struct theme *t, const char *codename)
{
    theme_builtin(t);
    if (!codename || !theme_codename_ok(codename))
        return RAT_EINVAL;
    char path[64];
    theme_path(path, sizeof path, codename);
    struct fs_stat st;
    int64_t h = fs_open(path, FS_READ_ACCESS, 0, &st);
    if (h < 0)                          /* "light" needs no file: it is built in */
        return same(codename, "light") ? 0 : (int)h;
    int r = st.type == FS_TYPE_FILE ? load(t, (uint32_t)h, st.size, codename) : RAT_EISDIR;
    fs_close((uint32_t)h);
    if (r < 0) {
        theme_builtin(t);               /* nothing half-read stays */
        return r;
    }
    copy_str(t->path, path, sizeof t->path);
    return 0;
}

int theme_list(void (*fn)(const char *codename, void *arg), void *arg)
{
    struct fs_stat st;
    int64_t d = fs_open(THEME_DIR, FS_READ_ACCESS, 0, &st);
    if (d < 0)
        return (int)d;
    int count = 0;
    char name[FS_NAME_MAX];
    for (int64_t i = 0; (i = fs_list((uint32_t)d, (uint64_t)i, name, &st)) >= 0; i++) {
        size_t n = 0, e = sizeof(THEME_EXT) - 1;
        while (name[n]) n++;
        if (st.type != FS_TYPE_FILE || n <= e || !same(name + n - e, THEME_EXT))
            continue;
        name[n - e] = '\0';
        if (!theme_codename_ok(name))
            continue;
        count++;
        if (fn) fn(name, arg);
    }
    fs_close((uint32_t)d);
    return count;
}

/* ---- reading -------------------------------------------------------------- */
uint32_t theme_color(const struct theme *t, int id)
{
    return id >= 0 && id < THEME_C_COUNT ? t->colors[id] : 0;
}

int theme_metric(const struct theme *t, int id)
{
    return id >= 0 && id < THEME_M_COUNT ? t->metrics[id] : 0;
}

/* The directory entry for `id` nearest to `size` (a larger one on a tie), or -1. */
static int nearest(const struct theme *t, int id, int size)
{
    int best = -1, bd = 0;
    for (int k = 0; k < t->nicons; k++) {
        if (t->dir[k].id != id || t->failed[k]) continue;
        int s = t->dir[k].size, d = s > size ? s - size : size - s;
        if (best < 0 || d < bd || (d == bd && s > t->dir[best].size))
            best = k, bd = d;
    }
    return best;
}

/* Read entry k's pixels into the pool. */
static int read_icon(struct theme *t, int k)
{
    const struct theme_icon_entry *e = &t->dir[k];
    size_t n = (size_t)e->width * e->height * 4;
    if (!t->path[0] || n > THEME_POOL - t->pool_used)
        return RAT_ENOSPC;
    int64_t h = fs_open(t->path, FS_READ_ACCESS, 0, 0);
    if (h < 0)
        return (int)h;
    int r = read_at((uint32_t)h, e->offset, t->pool + t->pool_used, n);
    fs_close((uint32_t)h);
    if (r < 0)
        return r;
    t->img[k].width = e->width;
    t->img[k].height = e->height;
    t->img[k].rgba = t->pool + t->pool_used;
    t->pool_used += (n + 15) & ~(size_t)15;
    if (t->pool_used > THEME_POOL) t->pool_used = THEME_POOL;
    return 0;
}

const struct theme_image *theme_icon(struct theme *t, int id, int size)
{
    for (int hops = 0; id >= 0 && id < THEME_I_COUNT && hops < THEME_I_COUNT; hops++) {
        int k;
        while ((k = nearest(t, id, size)) >= 0) {
            if (t->img[k].rgba || read_icon(t, k) == 0)
                return &t->img[k];
            t->failed[k] = 1;           /* unreadable: try another size */
        }
        id = id < THEME_I_FIRST_APP ? icon_fallback[id] : -1;   /* apps: none */
    }
    return 0;
}

int theme_icon_id(const char *name)
{
    for (int i = 0; i < THEME_I_COUNT; i++)
        if (same(name, icon_keys[i]))
            return i;
    return -1;
}

/* Does `name` end in one of the comma-separated `exts` (".png,.jpg"),
   ignoring case? */
static int has_ext(const char *name, const char *exts)
{
    size_t n = 0;
    while (name[n]) n++;
    while (*exts) {
        size_t m = 0;
        while (exts[m] && exts[m] != ',') m++;
        if (m < n) {
            size_t k = 0;
            for (; k < m; k++) {
                char c = name[n - m + k];
                if (c >= 'A' && c <= 'Z') c += 32;
                if (c != exts[k]) break;
            }
            if (k == m) return 1;
        }
        exts += m;
        if (*exts == ',') exts++;
    }
    return 0;
}

int theme_file_icon_id(const char *name, int dir, int exec)
{
    if (same(name, "..")) return THEME_I_FOLDER_OPEN;
    if (dir) return same(name, "trash") ? THEME_I_TRASH : THEME_I_FOLDER;
    if (has_ext(name, ".pdf")) return THEME_I_PDF;
    if (has_ext(name, ".bmp,.png,.jpg,.jpeg,.gif")) return THEME_I_IMAGE;
    if (has_ext(name, ".zip,.lapp,.tar,.gz,.tgz")) return THEME_I_ARCHIVE;
    return exec ? THEME_I_EXECUTABLE : THEME_I_FILE;
}
