/*
 * fttest - boot checks of FreeType, /lib/libfreetype.so:
 *
 *   modules   every font driver, helper and renderer LeptOS builds
 *             (lib/freetype/leptos_ftmodule.h) is registered
 *   TrueType  DejaVu Sans Mono from /usr/share/font: its name, a glyph
 *             drawn anti-aliased, monochrome and as a signed distance
 *             field, and outlined with the stroker
 *   BDF       a one-glyph bitmap font, below, from memory: its property
 *             FONT_ASCENT and the glyph's 18 pixels
 *   gzip      the same font compressed (as .bdf.gz, .pcf.gz are), read
 *             through FT_Stream_OpenGzip: FreeType's gzip module on
 *             LeptOS's zlib (libz.so)
 *
 * Prints PASS/FAIL lines.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_MODULE_H
#include FT_GLYPH_H
#include FT_STROKER_H
#include FT_BDF_H
#include FT_FONT_FORMATS_H
#include FT_GZIP_H
#include <zlib.h>

#define TTF "/usr/share/font/DejaVuSansMono.ttf"

static int failures;

static void check(int ok, const char *what)
{
    printf("fttest: %s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) failures++;
}

/* An 8x8 "A" as a BDF font: 18 pixels set. */
static const char bdf_font[] =
    "STARTFONT 2.1\n"
    "FONT -leptos-test-medium-r-normal--8-80-75-75-c-80-iso10646-1\n"
    "SIZE 8 75 75\n"
    "FONTBOUNDINGBOX 8 8 0 0\n"
    "STARTPROPERTIES 4\n"
    "FONT_ASCENT 8\n"
    "FONT_DESCENT 0\n"
    "CHARSET_REGISTRY \"ISO10646\"\n"
    "CHARSET_ENCODING \"1\"\n"
    "ENDPROPERTIES\n"
    "CHARS 1\n"
    "STARTCHAR A\n"
    "ENCODING 65\n"
    "SWIDTH 500 0\n"
    "DWIDTH 8 0\n"
    "BBX 8 8 0 0\n"
    "BITMAP\n"
    "18\n24\n42\n42\n7E\n42\n42\n00\n"
    "ENDCHAR\n"
    "ENDFONT\n";

/* The pixels set in a rendered bitmap: monochrome bits, or grey levels
   above half. */
static int pixels(const FT_Bitmap *b)
{
    int n = 0;
    for (unsigned y = 0; y < b->rows; y++) {
        const unsigned char *row = b->buffer + (long)y * b->pitch;
        for (unsigned x = 0; x < b->width; x++) {
            if (b->pixel_mode == FT_PIXEL_MODE_MONO)
                n += (row[x / 8] >> (7 - x % 8)) & 1;
            else
                n += row[x] >= 128;
        }
    }
    return n;
}

static void test_modules(FT_Library lib)
{
    static const char *const names[] = {
        "truetype", "type1", "cff", "t1cid", "pfr", "type42", "winfonts", "pcf", "bdf",
        "psaux", "psnames", "pshinter", "sfnt", "autofitter",
        "smooth", "raster1", "sdf", "bsdf", "ot-svg",
    };
    char missing[200] = "";
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++)
        if (!FT_Get_Module(lib, names[i]) && strlen(missing) + strlen(names[i]) + 2 < sizeof missing) {
            strcat(missing, " ");
            strcat(missing, names[i]);
        }
    char what[300];
    snprintf(what, sizeof what, "%zu modules registered%s%s", sizeof names / sizeof names[0],
             missing[0] ? ", missing:" : "", missing);
    check(!missing[0], what);
}

static void test_truetype(FT_Library lib)
{
    FT_Face face;
    if (FT_New_Face(lib, TTF, 0, &face)) {
        check(0, "TrueType: open " TTF);
        return;
    }
    char what[160];
    snprintf(what, sizeof what, "TrueType: %s %s, %ld glyphs", face->family_name, face->style_name,
             face->num_glyphs);
    check(!strcmp(face->family_name, "DejaVu Sans Mono") && face->num_glyphs > 1000, what);
    FT_Set_Pixel_Sizes(face, 0, 32);

    int smooth = 0, mono = 0, sdf = 0;
    if (!FT_Load_Char(face, 'A', FT_LOAD_RENDER))
        smooth = pixels(&face->glyph->bitmap);
    if (!FT_Load_Char(face, 'A', FT_LOAD_RENDER | FT_LOAD_TARGET_MONO | FT_LOAD_MONOCHROME))
        mono = face->glyph->bitmap.pixel_mode == FT_PIXEL_MODE_MONO ? pixels(&face->glyph->bitmap) : 0;
    if (!FT_Load_Char(face, 'A', FT_LOAD_DEFAULT) && !FT_Render_Glyph(face->glyph, FT_RENDER_MODE_SDF))
        sdf = face->glyph->bitmap.width * face->glyph->bitmap.rows;
    snprintf(what, sizeof what, "TrueType: 'A' at 32 px: %d pixels anti-aliased, %d monochrome, "
             "SDF %d", smooth, mono, sdf);
    check(smooth > 50 && mono > 50 && sdf > 0, what);

    /* An outline of the glyph, 2 px wide: its bounds grow by about that. */
    FT_Stroker stroker;
    FT_Glyph glyph = NULL;
    FT_BBox before = {0}, after = {0};
    int ok = !FT_Stroker_New(lib, &stroker) && !FT_Load_Char(face, 'A', FT_LOAD_DEFAULT) &&
             !FT_Get_Glyph(face->glyph, &glyph);
    if (ok) {
        FT_Glyph_Get_CBox(glyph, FT_GLYPH_BBOX_PIXELS, &before);
        FT_Stroker_Set(stroker, 2 * 64, FT_STROKER_LINECAP_ROUND, FT_STROKER_LINEJOIN_ROUND, 0);
        ok = !FT_Glyph_Stroke(&glyph, stroker, 1);
        FT_Glyph_Get_CBox(glyph, FT_GLYPH_BBOX_PIXELS, &after);
        FT_Stroker_Done(stroker);
    }
    snprintf(what, sizeof what, "stroker: 'A' %ld px wide, outlined %ld px", (long)(before.xMax - before.xMin),
             (long)(after.xMax - after.xMin));
    check(ok && after.xMax - after.xMin >= before.xMax - before.xMin + 3, what);
    if (glyph) FT_Done_Glyph(glyph);
    FT_Done_Face(face);
}

/* The checks of the BDF font, opened by `open_args`. */
static void test_bdf_face(FT_Library lib, const FT_Open_Args *args, const char *how)
{
    FT_Face face;
    char what[160];
    if (FT_Open_Face(lib, args, 0, &face)) {
        snprintf(what, sizeof what, "%s: open the font", how);
        check(0, what);
        return;
    }
    BDF_PropertyRec ascent = {0};
    int prop = !FT_Get_BDF_Property(face, "FONT_ASCENT", &ascent) &&
               ascent.type == BDF_PROPERTY_TYPE_INTEGER;
    int n = -1;
    if (!FT_Set_Pixel_Sizes(face, 8, 8) && !FT_Load_Char(face, 'A', FT_LOAD_RENDER | FT_LOAD_MONOCHROME))
        n = pixels(&face->glyph->bitmap);
    snprintf(what, sizeof what, "%s: %s, FONT_ASCENT %d, 'A' has %d pixels", how,
             FT_Get_Font_Format(face), prop ? (int)ascent.u.integer : -1, n);
    check(!strcmp(FT_Get_Font_Format(face), "BDF") && prop && ascent.u.integer == 8 && n == 18, what);
    FT_Done_Face(face);
}

static void test_bdf(FT_Library lib)
{
    FT_Open_Args args = {0};
    args.flags = FT_OPEN_MEMORY;
    args.memory_base = (const FT_Byte *)bdf_font;
    args.memory_size = sizeof bdf_font - 1;
    test_bdf_face(lib, &args, "BDF");
}

static void *ft_alloc(FT_Memory m, long size) { (void)m; return malloc((size_t)size); }
static void ft_free(FT_Memory m, void *block) { (void)m; free(block); }
static void *ft_realloc(FT_Memory m, long cur, long size, void *block)
{
    (void)m; (void)cur;
    return realloc(block, (size_t)size);
}

static void test_gzip(FT_Library lib)
{
    /* gzip, not zlib's own format: windowBits 15 + 16. */
    static unsigned char packed[1024];
    z_stream z = {0};
    int ok = deflateInit2(&z, 9, Z_DEFLATED, 15 + 16, 8, Z_DEFAULT_STRATEGY) == Z_OK;
    if (ok) {
        z.next_in = (Bytef *)bdf_font;
        z.avail_in = sizeof bdf_font - 1;
        z.next_out = packed;
        z.avail_out = sizeof packed;
        ok = deflate(&z, Z_FINISH) == Z_STREAM_END;
        deflateEnd(&z);
    }
    if (!ok) {
        check(0, "gzip: compress the BDF font");
        return;
    }

    /* A stream over the packed bytes (memory-based: `read` stays NULL),
       and FreeType's gzip stream reading it. The gzip stream allocates
       through the source's `memory`, which a stream FreeType opened itself
       would carry: here, the C library's. */
    static struct FT_MemoryRec_ memory = { NULL, ft_alloc, ft_free, ft_realloc };
    static FT_StreamRec source, unpacked;
    memset(&source, 0, sizeof source);
    source.memory = &memory;
    source.base = packed;
    source.size = z.total_out;
    if (FT_Stream_OpenGzip(&unpacked, &source)) {
        check(0, "gzip: FT_Stream_OpenGzip");
        return;
    }
    char how[64];
    snprintf(how, sizeof how, "gzip (%lu -> %lu bytes, zlib %s)", (unsigned long)z.total_in,
             (unsigned long)z.total_out, zlibVersion());
    FT_Open_Args args = {0};
    args.flags = FT_OPEN_STREAM;
    args.stream = &unpacked;
    test_bdf_face(lib, &args, how);
}

int main(void)
{
    FT_Library lib;
    if (FT_Init_FreeType(&lib)) {
        check(0, "FT_Init_FreeType");
        return 1;
    }
    FT_Int major, minor, patch;
    FT_Library_Version(lib, &major, &minor, &patch);
    char what[64];
    snprintf(what, sizeof what, "FreeType %d.%d.%d", major, minor, patch);
    check(major == 2, what);

    test_modules(lib);
    test_truetype(lib);
    test_bdf(lib);
    test_gzip(lib);
    FT_Done_FreeType(lib);
    if (!failures) printf("fttest: all checks passed\n");
    return failures ? 1 : 0;
}
