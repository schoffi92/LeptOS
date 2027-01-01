/* fonts.c - fonts by family name (textlayout.h). */
#define _GNU_SOURCE                     /* strcasestr */
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include "tl_internal.h"

#define SYSTEM_FONTS "/usr/share/font"

struct TlFonts { L2dFont **v; int n, cap; };

/* What stands in for the common families of other systems, by what the name
   begins with: first a font whose letters are as wide (documents then break
   their lines and pages where they should), then one that is always there. */
#define MONO "Liberation Mono", "DejaVu Sans Mono"
#define SANS "Liberation Sans", "DejaVu Sans"
#define SERIF "Liberation Serif", "DejaVu Serif"
static const struct { const char *name, *use, *or; } like[] = {
    { "arial", SANS }, { "helvetica", SANS }, { "albany", SANS }, { "arimo", SANS }, { "liberation sans", SANS },
    { "calibri", "Carlito", "DejaVu Sans" }, { "carlito", "Carlito", "DejaVu Sans" }, { "aptos", "Carlito", "DejaVu Sans" },
    { "segoe ui", "Carlito", "DejaVu Sans" },
    { "cambria", "Caladea", "DejaVu Serif" }, { "caladea", "Caladea", "DejaVu Serif" },
    { "courier", MONO }, { "cousine", MONO }, { "cumberland", MONO }, { "liberation mono", MONO },
    { "consolas", MONO }, { "monaco", MONO }, { "menlo", MONO }, { "lucida console", MONO }, { "monospace", MONO },
    { "noto sans mono", MONO }, { "noto mono", MONO }, { "source code", MONO }, { "roboto mono", MONO },
    { "times", SERIF }, { "tinos", SERIF }, { "thorndale", SERIF }, { "liberation serif", SERIF }, { "georgia", SERIF },
    { "garamond", SERIF }, { "eb garamond", SERIF }, { "book", SERIF }, { "palatino", SERIF }, { "century", SERIF },
    { "noto serif", SERIF }, { "source serif", SERIF }, { "constantia", SERIF }, { "serif", SERIF },
    { "baskerville", SERIF }, { "minion", SERIF }, { "libertin", SERIF }, { "linux libertin", SERIF },
};
#define DEFAULT "DejaVu Sans"

TlFonts *tl_fonts_new(void) { return calloc(1, sizeof(TlFonts)); }

static int add_file(TlFonts *f, const char *path)
{
    int n = 0;
    L2dFont *font;
    while (n < 64 && (font = l2d_font_open(path, n)) != NULL) {     /* (a collection has several) */
        if (f->n == f->cap) {
            int cap = f->cap ? f->cap * 2 : 16;
            L2dFont **v = realloc(f->v, (size_t)cap * sizeof(L2dFont *));
            if (!v) {
                l2d_font_free(font);
                break;
            }
            f->v = v;
            f->cap = cap;
        }
        f->v[f->n++] = font;
        n++;
        size_t len = strlen(path);
        if (len < 4 || strcasecmp(path + len - 4, ".ttc") != 0)
            break;
    }
    return n;
}

static int by_name(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

int tl_fonts_add(TlFonts *f, const char *path)
{
    static const char *const kinds[] = { ".ttf", ".otf", ".ttc", ".pfb" };
    struct stat st;
    if (stat(path, &st) != 0)
        return 0;
    if (!S_ISDIR(st.st_mode))
        return add_file(f, path);
    DIR *d = opendir(path);
    char *names[256];
    int n = 0, added = 0;
    struct dirent *e;
    while (d && n < 256 && (e = readdir(d)) != NULL) {
        size_t len = strlen(e->d_name);
        for (size_t i = 0; i < sizeof kinds / sizeof *kinds; i++)
            if (len > 4 && !strcasecmp(e->d_name + len - 4, kinds[i]) && (names[n] = strdup(e->d_name)) != NULL) {
                n++;
                break;
            }
    }
    if (d)
        closedir(d);
    qsort(names, (size_t)n, sizeof *names, by_name);    /* the same order everywhere */
    for (int i = 0; i < n; i++) {
        char full[1024];
        if (snprintf(full, sizeof full, "%s/%s", path, names[i]) < (int)sizeof full)
            added += add_file(f, full);
        free(names[i]);
    }
    return added;
}

TlFonts *tl_fonts_system(void)
{
    TlFonts *f = tl_fonts_new();
    if (!f)
        return NULL;
    tl_fonts_add(f, SYSTEM_FONTS);
    /* Packs may bring fonts for all: the document viewer does. /apps shows
       no mounts; the registry has them: name, version, type, mount point. */
    FILE *r = fopen("/var/lib/pkg/registry", "r");
    char line[512], at[200], path[256];
    while (r && fgets(line, sizeof line, r)) {
        if (*line == '#' || sscanf(line, "%*s %*s %*s %199s", at) != 1)
            continue;
        snprintf(path, sizeof path, "%s/share/font", at);
        tl_fonts_add(f, path);
    }
    if (r)
        fclose(r);
    return f;
}

void tl_fonts_free(TlFonts *f)
{
    if (!f)
        return;
    for (int i = 0; i < f->n; i++)
        l2d_font_free(f->v[i]);
    free(f->v);
    free(f);
}

int tl_fonts_count(const TlFonts *f) { return f->n; }
const char *tl_fonts_family(const TlFonts *f, int i) { return i >= 0 && i < f->n ? l2d_font_family(f->v[i]) : NULL; }

/* The family's font nearest to bold and italic. */
static L2dFont *in_family(TlFonts *f, const char *family, int bold, int italic, int *fake)
{
    L2dFont *best = NULL;
    int least = 99;
    for (int i = 0; i < f->n; i++) {
        L2dFont *a = f->v[i];
        if (strcasecmp(l2d_font_family(a), family) != 0)
            continue;
        int b = l2d_font_bold(a), s = l2d_font_italic(a);
        /* Making up what is missing is better than having too much. */
        int off = (b != bold) * (b ? 8 : 2) + (s != italic) * (s ? 8 : 1);
        if (off < least) {
            least = off;
            best = a;
            *fake = (bold && !b ? TL_FAKE_BOLD : 0) | (italic && !s ? TL_FAKE_ITALIC : 0);
        }
    }
    return best;
}

L2dFont *tl_fonts_find(TlFonts *f, const char *family, int bold, int italic, int *fake)
{
    int unused;
    if (!fake)
        fake = &unused;
    *fake = 0;
    bold = !!bold;
    italic = !!italic;
    L2dFont *a = family ? in_family(f, family, bold, italic, fake) : NULL;
    for (size_t i = 0; !a && family && i < sizeof like / sizeof *like; i++)
        if (!strncasecmp(family, like[i].name, strlen(like[i].name)) &&
            ((a = in_family(f, like[i].use, bold, italic, fake)) != NULL ||
             (a = in_family(f, like[i].or, bold, italic, fake)) != NULL))
            break;
    if (!a && family) {                 /* a name nobody knows: by what it says of itself */
        const char *mono = strcasestr(family, "mono"), *sans = strcasestr(family, "sans"), *serif = strcasestr(family, "serif");
        a = in_family(f, mono ? "Liberation Mono" : serif && !sans ? "Liberation Serif" : "Liberation Sans", bold, italic, fake);
        if (!a && (mono || (serif && !sans)))
            a = in_family(f, mono ? "DejaVu Sans Mono" : "DejaVu Serif", bold, italic, fake);
    }
    if (!a)
        a = in_family(f, DEFAULT, bold, italic, fake);
    return a ? a : f->n ? f->v[0] : NULL;
}

L2dFont *tl_fonts_fallback(TlFonts *f, uint32_t ch, int bold, int italic, int *fake)
{
    static const char *const order[] = { DEFAULT, "DejaVu Serif", "DejaVu Sans Mono" };
    for (size_t i = 0; i < sizeof order / sizeof *order; i++) {
        L2dFont *a = in_family(f, order[i], !!bold, !!italic, fake);
        if (a && l2d_font_glyph(a, ch))
            return a;
    }
    *fake = 0;
    for (int i = 0; i < f->n; i++)
        if (l2d_font_glyph(f->v[i], ch))
            return f->v[i];
    return NULL;
}
