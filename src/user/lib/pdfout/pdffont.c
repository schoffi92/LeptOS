/*
 * pdffont.c - the fonts a PDF takes along.
 *
 * A TrueType font is written with the outlines of the letters used only;
 * the others stay as numbers without an outline, so the text can name each
 * letter by the font's own number (Identity-H). An OpenType font with CFF
 * outlines goes whole. A table from numbers to characters (ToUnicode) lets
 * readers find and copy the text.
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "pdf_internal.h"

static uint32_t be16(const uint8_t *p) { return (uint32_t)p[0] << 8 | p[1]; }
static uint32_t be32(const uint8_t *p) { return be16(p) << 16 | be16(p + 2); }
static void put16(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}
static void put32(uint8_t *p, uint32_t v)
{
    put16(p, v >> 16);
    put16(p + 2, v & 0xFFFF);
}

/* A table of the font file; NULL: it has none, or it goes past the end. */
static const uint8_t *table(const uint8_t *d, size_t size, const char *tag, uint32_t *length)
{
    if (size < 12 || !memcmp(d, "ttcf", 4))
        return NULL;
    uint32_t n = be16(d + 4);
    for (uint32_t i = 0; i < n && 28 + i * 16 <= size; i++) {
        const uint8_t *e = d + 12 + i * 16;
        uint32_t at = be32(e + 8), len = be32(e + 12);
        if (memcmp(e, tag, 4) != 0)
            continue;
        if (at > size || len > size - at)
            return NULL;
        *length = len;
        return d + at;
    }
    return NULL;
}

struct pdf_font *pdf_font_of(PdfOut *o, L2dFont *f)
{
    for (int i = 0; i < o->nfonts; i++)
        if (o->fonts[i].font == f)
            return &o->fonts[i];
    if (pdf_room(o, (void **)&o->fonts, o->nfonts, &o->capfonts, sizeof *o->fonts) != 0)
        return NULL;
    size_t size;
    uint32_t len, all;
    const uint8_t *d = l2d_font_data(f, &size), *maxp = table(d, size, "maxp", &len);
    struct pdf_font *a = &o->fonts[o->nfonts];
    *a = (struct pdf_font){ .font = f };
    if (maxp && len >= 6) {
        a->glyphs = (int)be16(maxp + 4);
        a->kind = table(d, size, "glyf", &all) && table(d, size, "loca", &all) && table(d, size, "head", &all) && all >= 54
                      ? PDF_TRUETYPE : table(d, size, "CFF ", &all) ? PDF_CFF : 0;
    }
    if (a->kind) {
        a->ch = calloc((size_t)a->glyphs + 1, sizeof *a->ch);
        a->object = pdf_object(o);
        if (!a->ch || !a->object) {
            free(a->ch);
            o->failed = 1;
            return NULL;
        }
    }
    l2d_font_ref(f);
    o->nfonts++;
    return a;
}

/* ---- The font file with only what is used ------------------------------------------ */

static uint32_t loca_at(const uint8_t *loca, int wide, int i) { return wide ? be32(loca + 4 * i) : be16(loca + 2 * i) * 2; }

/* The letters a letter is put together from are needed too. */
static void mark(uint8_t *need, int n, const uint8_t *glyf, uint32_t glyf_len, const uint8_t *loca, int wide, int g,
                 int depth)
{
    if (g < 0 || g >= n || depth > 8 || (need[g] && depth))
        return;
    need[g] = 1;
    uint32_t a = loca_at(loca, wide, g), b = loca_at(loca, wide, g + 1);
    if (b > glyf_len || a >= b || b - a < 14 || !(glyf[a] & 0x80))
        return;                         /* empty, or simple */
    for (uint32_t p = a + 10; p + 4 <= b;) {
        uint32_t flags = be16(glyf + p);
        mark(need, n, glyf, glyf_len, loca, wide, (int)be16(glyf + p + 2), depth + 1);
        p += 4 + (flags & 1 ? 4 : 2) + (flags & 8 ? 2 : flags & 0x40 ? 4 : flags & 0x80 ? 8 : 0);
        if (!(flags & 0x20))
            break;
    }
}

static uint32_t sum_of(const uint8_t *p, size_t n)
{
    uint32_t s = 0;
    for (size_t i = 0; i < n; i += 4)
        for (size_t k = 0; k < 4; k++)
            s += i + k < n ? (uint32_t)p[i + k] << (24 - 8 * k) : 0;
    return s;
}

/* A TrueType file of the letters used; NULL: the font is not in order. */
static uint8_t *cut(const struct pdf_font *a, size_t *out_size)
{
    static const char tags[][5] = { "cvt ", "fpgm", "glyf", "head", "hhea", "hmtx", "loca", "maxp", "prep" };
    enum { N = 9, GLYF = 2, HEAD = 3, LOCA = 6 };
    size_t size;
    const uint8_t *d = l2d_font_data(a->font, &size), *t[N];
    uint32_t len[N] = { 0 };
    int n = a->glyphs, count = 0;
    for (int i = 0; i < N; i++) {
        t[i] = table(d, size, tags[i], &len[i]);
        count += t[i] != NULL;
    }
    if (!t[HEAD] || len[HEAD] < 54 || !t[4] || !t[5] || !t[7])
        return NULL;
    int wide = be16(t[HEAD] + 50) != 0;
    if (len[LOCA] < (size_t)(n + 1) * (wide ? 4 : 2))
        return NULL;
    uint8_t *need = calloc((size_t)n + 1, 1), *loca = malloc((size_t)(n + 1) * 4), *glyf = malloc(len[GLYF] + 4u), *out = NULL;
    if (!need || !loca || !glyf)
        goto done;
    mark(need, n, t[GLYF], len[GLYF], t[LOCA], wide, 0, 0);
    for (int i = 0; i < n; i++)
        if (a->ch[i])
            mark(need, n, t[GLYF], len[GLYF], t[LOCA], wide, i, 0);
    uint32_t used = 0;
    for (int i = 0; i < n; i++) {
        uint32_t from = loca_at(t[LOCA], wide, i), to = loca_at(t[LOCA], wide, i + 1);
        put32(loca + 4 * i, used);
        if (!need[i] || to > len[GLYF] || from >= to || used + (to - from) > len[GLYF])
            continue;
        memcpy(glyf + used, t[GLYF] + from, to - from);
        used += to - from;
        while (used & 3 && used < len[GLYF])
            glyf[used++] = 0;
    }
    put32(loca + 4 * n, used);
    t[GLYF] = glyf;
    len[GLYF] = used;
    t[LOCA] = loca;
    len[LOCA] = (uint32_t)(n + 1) * 4;
    size_t total = 12 + 16 * (size_t)count;
    for (int i = 0; i < N; i++)
        total += t[i] ? (len[i] + 3) & ~3u : 0;
    if (!(out = calloc(1, total)))
        goto done;
    int power = 1, bits = 0;
    while (power * 2 <= count) {
        power *= 2;
        bits++;
    }
    put32(out, 0x00010000);
    put16(out + 4, (uint32_t)count);
    put16(out + 6, (uint32_t)power * 16);
    put16(out + 8, (uint32_t)bits);
    put16(out + 10, (uint32_t)(count - power) * 16);
    size_t at = 12 + 16 * (size_t)count, head = 0;
    for (int i = 0, k = 0; i < N; i++) {
        if (!t[i])
            continue;
        memcpy(out + at, t[i], len[i]);
        if (i == HEAD) {
            put32(out + at + 8, 0);
            put16(out + at + 50, 1);    /* loca has 32-bit entries */
            head = at;
        }
        uint8_t *e = out + 12 + 16 * k++;
        memcpy(e, tags[i], 4);
        put32(e + 4, sum_of(out + at, len[i]));
        put32(e + 8, (uint32_t)at);
        put32(e + 12, len[i]);
        at += (len[i] + 3) & ~3u;
    }
    put32(out + head + 8, 0xB1B0AFBAu - sum_of(out, total));
    *out_size = total;
done:
    free(need);
    free(loca);
    free(glyf);
    return out;
}

/* ---- Its objects ----------------------------------------------------------------------- */

static void to_unicode(PdfOut *o, int object, const struct pdf_font *a)
{
    struct buf b = { 0 };
    buf_f(&b, "/CIDInit/ProcSet findresource begin 12 dict begin begincmap\n"
              "/CIDSystemInfo<</Registry(Adobe)/Ordering(UCS)/Supplement 0>>def\n"
              "/CMapName/Adobe-Identity-UCS def/CMapType 2 def\n"
              "1 begincodespacerange<0000><FFFF>endcodespacerange\n");
    int n = 0;
    for (int i = 0; i < a->glyphs; i++)
        n += a->ch[i] > 1;
    for (int i = 0, k = 0; i < a->glyphs; i++) {
        if (a->ch[i] <= 1)
            continue;
        if (k % 100 == 0)
            buf_f(&b, "%d beginbfchar\n", n - k < 100 ? n - k : 100);
        uint32_t c = a->ch[i] - 1;
        if (c >= 0x10000)
            buf_f(&b, "<%04X><%04X%04X>\n", (unsigned)i, (unsigned)(0xD800 + ((c - 0x10000) >> 10)),
                  (unsigned)(0xDC00 + ((c - 0x10000) & 0x3FF)));
        else
            buf_f(&b, "<%04X><%04X>\n", (unsigned)i, (unsigned)c);
        if (++k % 100 == 0 || k == n)
            buf_f(&b, "endbfchar\n");
    }
    buf_f(&b, "endcmap CMapName currentdict/CMap defineresource pop end end\n");
    if (b.failed)
        o->failed = 1;
    else
        pdf_stream(o, object, "", b.p, b.n, 1);
    buf_free(&b);
}

static void write_font(PdfOut *o, const struct pdf_font *a)
{
    size_t size = 0;
    uint32_t len = 0;
    const uint8_t *d = l2d_font_data(a->font, &size), *head = table(d, size, "head", &len);
    uint8_t *mine = a->kind == PDF_TRUETYPE ? cut(a, &size) : NULL;
    const uint8_t *file = mine;
    if (a->kind == PDF_CFF && (file = table(d, size, "CFF ", &len)) != NULL)
        size = len;
    if (!file) {
        o->failed = 1;
        return;
    }
    /* "ABCDEF+Name": a part of the font; the letters tell parts apart. */
    char name[96];
    uint32_t h = 2166136261u;
    int k = 0;
    for (int i = 0; i < a->glyphs; i++)
        h = (h ^ (a->ch[i] != 0) ^ (uint32_t)i << 1) * 16777619u;
    if (a->kind == PDF_TRUETYPE) {
        for (; k < 6; k++, h /= 26)
            name[k] = (char)('A' + h % 26);
        name[k++] = '+';
    }
    for (const char *s = l2d_font_family(a->font); *s && k < 70; s++)
        if ((*s >= '0' && *s <= '9') || (*s >= 'A' && *s <= 'Z') || (*s >= 'a' && *s <= 'z'))
            name[k++] = *s;
    int bold = l2d_font_bold(a->font), italic = l2d_font_italic(a->font);
    snprintf(name + k, sizeof name - (size_t)k, "%s%s%s", bold || italic ? "-" : "", bold ? "Bold" : "", italic ? "Italic" : "");

    int data = pdf_object(o), about = pdf_object(o), part = pdf_object(o), text = pdf_object(o);
    char dict[96];
    snprintf(dict, sizeof dict, a->kind == PDF_TRUETYPE ? "/Length1 %zu" : "/Subtype/CIDFontType0C", size);
    pdf_stream(o, data, dict, file, size, 1);
    free(mine);

    L2dFontMetrics m;
    l2d_font_metrics(a->font, &m);
    double em = head ? be16(head + 18) / 1000.0 : 1;
    struct buf b = { 0 };
    buf_f(&b, "<</Type/FontDescriptor/FontName/%s/Flags %d/FontBBox[", name, 4 | (italic ? 64 : 0));
    for (int i = 0; i < 4; i++)
        buf_num(&b, head && em > 0 ? (int16_t)be16(head + 36 + 2 * i) / em : i < 2 ? -200 : 1000);
    buf_f(&b, "]/ItalicAngle %d/Ascent ", italic ? -11 : 0);
    buf_num(&b, m.ascent * 1000);
    buf_f(&b, "/Descent ");
    buf_num(&b, -m.descent * 1000);
    buf_f(&b, "/CapHeight ");
    buf_num(&b, (m.cap_height > 0 ? m.cap_height : 0.7) * 1000);
    buf_f(&b, "/StemV %d/FontFile%d %d 0 R>>", bold ? 140 : 80, a->kind == PDF_TRUETYPE ? 2 : 3, data);
    pdf_begin(o, about);
    fwrite(b.p, 1, b.p ? b.n : 0, o->f);
    pdf_end(o);
    int failed = b.failed;
    b.n = 0;

    buf_f(&b, "<</Type/Font/Subtype/CIDFontType%d/BaseFont/%s/CIDSystemInfo<</Registry(Adobe)/Ordering(Identity)/Supplement 0>>",
          a->kind == PDF_TRUETYPE ? 2 : 0, name);
    buf_f(&b, "/FontDescriptor %d 0 R%s/DW 0/W[", about, a->kind == PDF_TRUETYPE ? "/CIDToGIDMap/Identity" : "");
    for (int i = 0; i < a->glyphs; i++) {
        if (!a->ch[i])
            continue;
        if (i == 0 || !a->ch[i - 1])
            buf_f(&b, "%d[", i);
        buf_num(&b, round(l2d_font_advance(a->font, i) * 1000));
        if (i + 1 == a->glyphs || !a->ch[i + 1])
            buf_f(&b, "]\n");
    }
    buf_f(&b, "]>>");
    pdf_begin(o, part);
    fwrite(b.p, 1, b.p ? b.n : 0, o->f);
    pdf_end(o);
    if (b.failed || failed)
        o->failed = 1;
    buf_free(&b);

    to_unicode(o, text, a);
    pdf_begin(o, a->object);
    fprintf(o->f, "<</Type/Font/Subtype/Type0/BaseFont/%s/Encoding/Identity-H/DescendantFonts[%d 0 R]/ToUnicode %d 0 R>>",
            name, part, text);
    pdf_end(o);
}

void pdf_fonts_write(PdfOut *o)
{
    for (int i = 0; i < o->nfonts; i++)
        if (o->fonts[i].kind)
            write_font(o, &o->fonts[i]);
}
