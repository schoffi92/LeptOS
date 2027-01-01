/*
 * mktheme - build a theme file (see src/include/rat/theme.h) from a source
 * folder:
 *
 *   mktheme <srcdir> <out.theme>
 *
 * <srcdir>/theme.ini names the theme and sets its colours and numbers:
 *
 *   [theme]
 *   codename = retro          ; the file's name; [a-z0-9_-]
 *   name = Retro
 *   version = 2027.1
 *   [colors]
 *   window = FFFAEA           ; RRGGBB (a leading # or 0x is fine)
 *   [metrics]
 *   outline = 2
 *
 * Keys are the second column of THEME_COLORS / THEME_METRICS; an unknown key
 * is an error, so a typo cannot pass unseen. Anything not set is stored as
 * unset, and readers use the built-in value.
 *
 * Icons are <srcdir>/icons/<icon>-<size>.bmp, for each THEME_ICONS name (with
 * '-' for '_') and any of the sizes below: 32-bit BMPs with alpha, top-down
 * or bottom-up.
 */

#include <ctype.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <rat/theme.h>

static const int sizes[] = { 16, 24, 32, 48, 64, 96, 128 };

#define KEY_C(id, key) #key,
#define KEY_M(id, key) #key,
#define KEY_I(id, key) #key,
static const char *color_keys[THEME_C_COUNT]  = { THEME_COLORS(KEY_C) };
static const char *metric_keys[THEME_M_COUNT] = { THEME_METRICS(KEY_M) };
static const char *icon_keys[THEME_I_COUNT]   = { THEME_ICONS(KEY_I) };

static struct theme_file_header hd;
static uint32_t colors[THEME_C_COUNT];
static int32_t metrics[THEME_M_COUNT];

struct icon { struct theme_icon_entry e; uint8_t *rgba; };
static struct icon icons[THEME_I_COUNT * (sizeof sizes / sizeof sizes[0])];
static int nicons;

static const char *ini_path;
static int line_no;

static void die(const char *fmt, const char *arg)
{
    fprintf(stderr, "mktheme: ");
    if (line_no) fprintf(stderr, "%s:%d: ", ini_path, line_no);
    fprintf(stderr, fmt, arg);
    fputc('\n', stderr);
    exit(1);
}

static char *trim(char *s)
{
    while (isspace((unsigned char)*s)) s++;
    char *e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1])) *--e = '\0';
    return s;
}

static int find(const char *const *keys, int n, const char *k)
{
    for (int i = 0; i < n; i++)
        if (!strcmp(keys[i], k)) return i;
    return -1;
}

static void set_str(char *dst, size_t n, const char *v, const char *what)
{
    if (strlen(v) >= n) die("%s is too long", what);
    memset(dst, 0, n);
    memcpy(dst, v, strlen(v));
}

static void read_ini(const char *dir)
{
    static char path[4096];
    snprintf(path, sizeof path, "%s/theme.ini", dir);
    ini_path = path;
    FILE *f = fopen(path, "r");
    if (!f) die("cannot open %s", path);
    char line[512], section[32] = "";
    while (fgets(line, sizeof line, f)) {
        line_no++;
        char *c = strchr(line, ';');
        if (c && (c == line || isspace((unsigned char)c[-1]))) *c = '\0';   /* comments */
        char *s = trim(line);
        if (!*s) continue;
        if (*s == '[') {
            char *e = strchr(s, ']');
            if (!e) die("a [section] is not closed%s", "");
            *e = '\0';
            snprintf(section, sizeof section, "%s", trim(s + 1));
            continue;
        }
        char *eq = strchr(s, '=');
        if (!eq) die("expected key = value%s", "");
        *eq = '\0';
        char *k = trim(s), *v = trim(eq + 1);
        if (!strcmp(section, "theme")) {
            if (!strcmp(k, "codename")) set_str(hd.codename, sizeof hd.codename, v, "codename");
            else if (!strcmp(k, "name")) set_str(hd.name, sizeof hd.name, v, "name");
            else if (!strcmp(k, "version")) set_str(hd.version, sizeof hd.version, v, "version");
            else die("unknown [theme] key '%s'", k);
        } else if (!strcmp(section, "colors")) {
            int i = find(color_keys, THEME_C_COUNT, k);
            if (i < 0) die("unknown colour '%s'", k);
            if (*v == '#') v++;
            else if (v[0] == '0' && (v[1] == 'x' || v[1] == 'X')) v += 2;
            char *end;
            unsigned long x = strtoul(v, &end, 16);
            if (strlen(v) != 6 || *end) die("a colour is RRGGBB, not '%s'", v);
            colors[i] = (uint32_t)x;
        } else if (!strcmp(section, "metrics")) {
            int i = find(metric_keys, THEME_M_COUNT, k);
            if (i < 0) die("unknown metric '%s'", k);
            char *end;
            long x = strtol(v, &end, 10);
            if (!*v || *end || x < -10000 || x > 10000) die("a metric is a number, not '%s'", v);
            metrics[i] = (int32_t)x;
        } else {
            die("a key outside [theme], [colors] or [metrics]%s", "");
        }
    }
    fclose(f);
    line_no = 0;
    /* The codename names the file and is all a reader checks a path with. */
    const char *c = hd.codename;
    if (!*c) die("%s has no codename", path);
    for (; *c; c++)
        if (!(islower((unsigned char)*c) || isdigit((unsigned char)*c) || *c == '_' || *c == '-'))
            die("codename '%s' may hold only a-z, 0-9, _ and -", hd.codename);
}

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* A 32-bit BMP (BI_RGB or BI_BITFIELDS in BGRA order) as RGBA, top-down. */
static uint8_t *read_bmp(const char *path, int *w, int *h)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    uint8_t hdr[54];
    if (fread(hdr, 1, 54, f) != 54 || hdr[0] != 'B' || hdr[1] != 'M') die("%s is not a BMP", path);
    uint32_t off = le32(hdr + 10), comp = le32(hdr + 30);
    int32_t bw = (int32_t)le32(hdr + 18), bh = (int32_t)le32(hdr + 22);
    int bpp = hdr[28] | hdr[29] << 8, top_down = bh < 0;
    if (top_down) bh = -bh;
    if (bpp != 32 || (comp != 0 && comp != 3) || bw <= 0 || bh <= 0 || bw > 256 || bh > 256)
        die("%s: an icon is a 32-bit BMP of at most 256x256", path);
    size_t n = (size_t)bw * bh * 4;
    uint8_t *raw = malloc(n), *out = malloc(n);
    if (!raw || !out || fseek(f, (long)off, SEEK_SET) != 0 || fread(raw, 1, n, f) != n)
        die("%s: cannot read its pixels", path);
    fclose(f);
    for (int y = 0; y < bh; y++) {
        const uint8_t *s = raw + (size_t)(top_down ? y : bh - 1 - y) * bw * 4;
        uint8_t *d = out + (size_t)y * bw * 4;
        for (int x = 0; x < bw; x++, s += 4, d += 4) {
            d[0] = s[2]; d[1] = s[1]; d[2] = s[0]; d[3] = s[3];
        }
    }
    free(raw);
    *w = bw;
    *h = bh;
    return out;
}

static void read_icons(const char *dir)
{
    for (int i = 0; i < THEME_I_COUNT; i++) {
        char name[64];
        snprintf(name, sizeof name, "%s", icon_keys[i]);
        for (char *p = name; *p; p++) if (*p == '_') *p = '-';
        for (size_t s = 0; s < sizeof sizes / sizeof sizes[0]; s++) {
            char path[4096];
            snprintf(path, sizeof path, "%s/icons/%s-%d.bmp", dir, name, sizes[s]);
            int w, h;
            uint8_t *px = read_bmp(path, &w, &h);
            if (!px) continue;
            struct icon *ic = &icons[nicons++];
            ic->e.id = (uint16_t)i;
            ic->e.size = (uint16_t)sizes[s];
            ic->e.width = (uint16_t)w;
            ic->e.height = (uint16_t)h;
            ic->rgba = px;
        }
    }
}

static void put(FILE *f, const void *p, size_t n, const char *out)
{
    if (fwrite(p, 1, n, f) != n) die("cannot write %s", out);
}

int main(int argc, char **argv)
{
    if (argc != 3) {
        fprintf(stderr, "usage: mktheme <srcdir> <out.theme>\n");
        return 2;
    }
    for (int i = 0; i < THEME_C_COUNT; i++) colors[i] = THEME_UNSET_COLOR;
    for (int i = 0; i < THEME_M_COUNT; i++) metrics[i] = THEME_UNSET_METRIC;
    read_ini(argv[1]);
    read_icons(argv[1]);

    /* Layout: header, colours, metrics, icon directory, pixels. */
    memcpy(hd.magic, "LTHM", 4);
    hd.format = THEME_FORMAT;
    hd.header_size = sizeof hd;
    hd.ncolors = THEME_C_COUNT;
    hd.colors_off = sizeof hd;
    hd.nmetrics = THEME_M_COUNT;
    hd.metrics_off = hd.colors_off + 4 * THEME_C_COUNT;
    hd.nicons = (uint32_t)nicons;
    hd.icons_off = hd.metrics_off + 4 * THEME_M_COUNT;
    uint32_t at = hd.icons_off + (uint32_t)(nicons * sizeof(struct theme_icon_entry));
    for (int i = 0; i < nicons; i++) {
        icons[i].e.offset = at;
        at += (uint32_t)icons[i].e.width * icons[i].e.height * 4;
    }
    hd.file_size = at;

    FILE *f = fopen(argv[2], "wb");
    if (!f) die("cannot create %s", argv[2]);
    put(f, &hd, sizeof hd, argv[2]);            /* the host is little-endian, as the file */
    put(f, colors, sizeof colors, argv[2]);
    put(f, metrics, sizeof metrics, argv[2]);
    for (int i = 0; i < nicons; i++) put(f, &icons[i].e, sizeof icons[i].e, argv[2]);
    for (int i = 0; i < nicons; i++)
        put(f, icons[i].rgba, (size_t)icons[i].e.width * icons[i].e.height * 4, argv[2]);
    if (fclose(f) != 0) die("cannot write %s", argv[2]);
    printf("mktheme: %s: %s %s, %d icons, %u bytes\n", argv[2], hd.name, hd.version,
           nicons, (unsigned)hd.file_size);
    return 0;
}
