/*
 * officetest - liboffice (docs/office.md): an archive written and read, XML,
 * a DOCX and an ODT made here, set into pages, searched, exported; damaged
 * files refused. It leaves /tmp/officetest.docx for docview --test.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "doc.h"
#include "officefile.h"

#define DOCX "/tmp/officetest.docx"
#define ODT  "/tmp/officetest.odt"
#define PDF  "/tmp/officetest.pdf"
#define BAD  "/tmp/officetest.bad"

static int failures;
static void check(int ok, const char *what)
{
    printf("officetest: %s %s\n", ok ? "PASS" : "FAIL", what);
    failures += !ok;
}

static int add(OfZipOut *z, const char *name, const char *text)
{
    return of_zip_add(z, name, text, strlen(text), 1);
}

static uint8_t *slurp(const char *path, size_t *n)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    rewind(f);
    uint8_t *p = malloc((size_t)size + 1);
    *n = p ? fread(p, 1, (size_t)size, f) : 0;
    fclose(f);
    return p;
}

static void archive(void)
{
    char big[5000];
    size_t n = 0;
    for (size_t i = 0; i < sizeof big; i++)
        big[i] = (char)(i * i >> 5);
    OfZipOut *o = of_zip_create(BAD);
    int ok = o && of_zip_add(o, "mimetype", "abc", 3, 0) == 0 && of_zip_add(o, "a/b.bin", big, sizeof big, 1) == 0;
    ok = o && of_zip_finish(o) == 0 && ok;
    OfZip *z = of_zip_open(BAD);
    uint8_t *p = z ? of_zip_read(z, "a/b.bin", &n) : NULL;
    check(ok && z && of_zip_count(z) == 2 && !strcmp(of_zip_name(z, 0), "mimetype") && p && n == sizeof big &&
          !memcmp(p, big, n), "an archive, written and read back");
    free(p);
    p = z ? of_zip_read(z, "nothing", &n) : NULL;
    check(!p, "a file that is not in it");
    if (z)
        of_zip_close(z);
    /* One byte of the packed data changed: the checksum says so. */
    uint8_t *all = slurp(BAD, &n);
    z = NULL;
    if (all && n > 200) {
        all[150] ^= 0x55;
        z = of_zip_memory(all, n);
    }
    size_t got;
    p = z ? of_zip_read(z, "a/b.bin", &got) : NULL;
    check(z && !p, "a damaged one is not given out");
    free(p);
    if (z)
        of_zip_close(z);
    free(all);
}

static void xml(void)
{
    char why[100] = "";
    static const char s[] = "<x:r xmlns:x='http://schemas.openxmlformats.org/wordprocessingml/2006/main'>"
                            "<x:p x:val='1'>a &amp; b</x:p><x:p>c</x:p></x:r>";
    OfNode *r = of_xml_parse(s, sizeof s - 1, why, sizeof why);
    const OfNode *p = of_find(r, "w:r/w:p");
    const char *v = p ? of_attr(p, "w:val") : NULL;
    char *t = r ? of_text(r) : NULL;
    check(r && of_child(r, "w:r") && v && !strcmp(v, "1") && of_next(p, "w:p") && t && !strcmp(t, "a & bc"),
          "XML: names with the usual prefixes, whatever the file's");
    free(t);
    if (r)
        of_xml_free(r);
    r = of_xml_parse("<a><b></a>", 10, why, sizeof why);
    check(!r && *why, "XML that is not well-formed");
    OfOut o = { 0 };
    of_putf(&o, "<n v=\"%d\">", 7);
    of_put_text(&o, "a<b>&\"\x01");
    check(!o.failed && o.p && !strcmp(o.p, "<n v=\"7\">a&lt;b&gt;&amp;&quot;"), "XML written, escaped");
    free(o.p);
}

#define W "xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\" " \
          "xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\""
#define HEAD "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"

static int make_docx(void)
{
    OfOut o = { 0 };
    of_put(&o, HEAD "<w:document " W "><w:body>"
           "<w:p><w:pPr><w:pStyle w:val=\"Heading1\"/></w:pPr><w:bookmarkStart w:id=\"1\" w:name=\"top\"/>"
           "<w:r><w:t>First chapter</w:t></w:r><w:bookmarkEnd w:id=\"1\"/></w:p>");
    for (int i = 0; i < 30; i++)
        of_putf(&o, "<w:p><w:pPr><w:jc w:val=\"both\"/></w:pPr><w:r><w:t xml:space=\"preserve\">Paragraph %d has </w:t></w:r>"
                "<w:r><w:rPr><w:b/></w:rPr><w:t>bold</w:t></w:r><w:r><w:t xml:space=\"preserve\"> words, and goes on for "
                "long enough to fill more than a single line of the page, so that it is broken and justified "
                "somewhere.</w:t></w:r></w:p>", i + 1);
    of_put(&o, "<w:tbl><w:tblPr><w:tblW w:w=\"0\" w:type=\"auto\"/></w:tblPr><w:tblGrid><w:gridCol w:w=\"3000\"/>"
           "<w:gridCol w:w=\"3000\"/></w:tblGrid><w:tr><w:tc><w:p><w:r><w:t>left</w:t></w:r></w:p></w:tc>"
           "<w:tc><w:p><w:r><w:t>right</w:t></w:r></w:p></w:tc></w:tr></w:tbl>"
           "<w:p><w:pPr><w:pStyle w:val=\"Heading1\"/><w:pageBreakBefore/></w:pPr><w:r><w:t>Second chapter</w:t></w:r></w:p>"
           "<w:p><w:hyperlink w:anchor=\"top\"><w:r><w:t>Backwards</w:t></w:r></w:hyperlink></w:p>"
           "<w:p><w:hyperlink r:id=\"web\"><w:r><w:t>Zebra</w:t></w:r></w:hyperlink></w:p>"
           "<w:sectPr><w:pgSz w:w=\"11906\" w:h=\"16838\"/><w:pgMar w:top=\"1134\" w:right=\"1134\" w:bottom=\"1134\" "
           "w:left=\"1134\"/></w:sectPr></w:body></w:document>");
    OfZipOut *z = of_zip_create(DOCX);
    int bad = !z || o.failed;
    if (z) {
        bad |= add(z, "[Content_Types].xml", HEAD "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
                   "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
                   "<Default Extension=\"xml\" ContentType=\"application/xml\"/><Override PartName=\"/word/document.xml\" ContentType="
                   "\"application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml\"/></Types>");
        bad |= add(z, "_rels/.rels", HEAD "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
                   "<Relationship Id=\"r1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/"
                   "officeDocument\" Target=\"word/document.xml\"/></Relationships>");
        bad |= add(z, "word/_rels/document.xml.rels", HEAD "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/"
                   "relationships\"><Relationship Id=\"web\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/"
                   "relationships/hyperlink\" Target=\"http://example.org/\" TargetMode=\"External\"/>"
                   "<Relationship Id=\"st\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/styles\" "
                   "Target=\"styles.xml\"/></Relationships>");
        bad |= add(z, "word/styles.xml", HEAD "<w:styles " W "><w:style w:type=\"paragraph\" w:styleId=\"Heading1\">"
                   "<w:name w:val=\"heading 1\"/><w:pPr><w:outlineLvl w:val=\"0\"/></w:pPr><w:rPr><w:b/><w:sz w:val=\"36\"/>"
                   "</w:rPr></w:style></w:styles>");
        bad |= of_zip_add(z, "word/document.xml", o.p, o.n, 1);
        bad |= of_zip_finish(z);
    }
    free(o.p);
    return bad;
}

static int make_odt(void)
{
    OfZipOut *z = of_zip_create(ODT);
    if (!z)
        return -1;
    int bad = of_zip_add(z, "mimetype", "application/vnd.oasis.opendocument.text", 39, 0);
    bad |= add(z, "content.xml", HEAD "<office:document-content xmlns:office=\"urn:oasis:names:tc:opendocument:xmlns:office:1.0\" "
               "xmlns:text=\"urn:oasis:names:tc:opendocument:xmlns:text:1.0\" office:version=\"1.2\"><office:body><office:text>"
               "<text:h text:outline-level=\"1\">\xC3\x81rv\xC3\xADzt\xC5\xB1r\xC5\x91</text:h>"
               "<text:p>one<text:s text:c=\"2\"/>two<text:note text:note-class=\"footnote\"><text:note-citation>1"
               "</text:note-citation><text:note-body><text:p>below</text:p></text:note-body></text:note></text:p>"
               "</office:text></office:body></office:document-content>");
    return bad | of_zip_finish(z);
}

struct boxes { int n; double y; };
static void box(void *data, double x, double y, double w, double h)
{
    struct boxes *b = data;
    (void)x;
    (void)w;
    b->n++;
    b->y = y + h / 2;
}

static void docx(TlFonts *fonts)
{
    char why[200] = "";
    check(make_docx() == 0, "a DOCX is made");
    OfDoc *d = doc_open(DOCX, why, sizeof why);
    check(d && doc_layout(d, fonts) == 0, "it is opened and set");
    if (!d) {
        printf("officetest: %s\n", why);
        return;
    }
    double w, h, y = -1;
    int pages = doc_pages(d);
    doc_page_size(d, 0, &w, &h);
    check(pages == 3 && w > 595 && w < 596 && h > 841 && h < 842.5, "three pages of A4");
    size_t all, n = 0;
    const char *t = doc_text(d, &all);
    check(strlen(t) == all && !strncmp(t, "First chapter\nParagraph 1 has bold words", 40) && strstr(t, "left") &&
          strstr(t, "right"), "its text");
    DocHeading g, g2, g3;
    check(doc_heading(d, 0, &g) == 0 && doc_heading(d, 1, &g2) == 0 && doc_heading(d, 2, &g3) == -1 && g.page == 0 &&
          g2.page == pages - 1 && !strcmp(g2.title, "Second chapter"), "its headings");
    long at = doc_find(d, "zEBRA", 0, 0, &n);
    check(at > 0 && n == 5 && !strncmp(t + at, "Zebra", 5) && doc_find(d, "zebra", (size_t)at + 1, 0, &n) == -1 &&
          doc_find(d, "zebra", all, 1, &n) == at && doc_find(d, "no such", 0, 0, &n) == -1, "finding, forward and back");
    int page = doc_page_of(d, (size_t)at, &y);
    struct boxes b = { 0, 0 };
    doc_boxes(d, page, (size_t)at, (size_t)at + 5, box, &b);
    check(page == pages - 1 && b.n == 1, "where a word is");
    long hit = doc_hit(d, page, 58, b.y);
    const char *link = doc_link_at(d, page, 60, b.y);
    check(hit >= at && hit <= at + 1 && link && !strcmp(link, "http://example.org/"), "what is at a point: the word, its link");
    check(doc_anchor(d, "#top", &y) == 0 && doc_anchor(d, "#nowhere", &y) == -1, "a place with a name");

    L2dSurface *s = l2d_surface_new((int)w, (int)h);
    L2dCanvas *c = s ? l2d_canvas_new(s) : NULL;
    int ink = 0;
    if (c) {
        doc_draw(d, 0, c);
        for (int i = 0; i < s->width * s->height; i++)
            ink += (s->pixels[i] & 0xFF) < 100;
        l2d_canvas_free(c);
    }
    check(ink > 3000 && ink < s->width * s->height / 4 && (s->pixels[0] & 0xFFFFFF) == 0xFFFFFF, "drawn: ink on white");
    l2d_surface_free(s);

    int r = doc_export_pdf(d, PDF);
    uint8_t *p = slurp(PDF, &n);
    check(r == 0 && p && n > 3000 && !memcmp(p, "%PDF-", 5), "exported as PDF");
    free(p);
    doc_close(d);
}

static void odt(TlFonts *fonts)
{
    char why[200] = "";
    DocHeading g;
    check(make_odt() == 0, "an ODT is made");
    OfDoc *d = doc_open(ODT, why, sizeof why);
    int ok = d && doc_layout(d, fonts) == 0;
    const char *t = ok ? doc_text(d, NULL) : "";
    check(ok && doc_pages(d) == 1 && strstr(t, "one  two") && strstr(t, "below") && doc_heading(d, 0, &g) == 0 &&
          !strcmp(g.title, "\xC3\x81rv\xC3\xADzt\xC5\xB1r\xC5\x91"), "opened: heading, spaces, footnote");
    if (d)
        doc_close(d);
}

static void damaged(TlFonts *fonts)
{
    char why[200] = "";
    OfDoc *d = doc_open("/etc/passwd", why, sizeof why);
    check(!d && !strcmp(why, "not a DOCX or ODT document"), "a text file is refused");
    size_t n = 0;
    uint8_t *p = slurp(DOCX, &n);
    int opened = 0;
    /* Bytes changed here and there: refused or shown, never a crash. */
    for (int i = 0; p && i < 24; i++) {
        size_t at = (n - 1) / 24 * (size_t)i + 7;
        uint8_t was = p[at];
        p[at] ^= 0x41;
        FILE *f = fopen(BAD, "wb");
        if (f) {
            fwrite(p, 1, n, f);
            fclose(f);
        }
        p[at] = was;
        d = doc_open(BAD, why, sizeof why);
        if (d) {
            opened += doc_layout(d, fonts) == 0;
            doc_close(d);
        }
    }
    check(p != NULL, "damaged files do no harm");
    printf("officetest: %d of 24 damaged files still opened\n", opened);
    free(p);
}

/* What a file may say and ours do not: too much, too many, elsewhere. */
#define P(text) "<w:p><w:r><w:t>" text "</w:t></w:r></w:p>"
#define OREL "http://schemas.openxmlformats.org/officeDocument/2006/relationships/"

static OfDoc *odd_docx(TlFonts *fonts, const char *body)
{
    OfOut o = { 0 };
    of_put(&o, HEAD "<w:document " W "><w:body>");
    of_put(&o, body);
    of_put(&o, "<w:sectPr><w:pgSz w:w=\"11906\" w:h=\"16838\"/></w:sectPr></w:body></w:document>");
    OfZipOut *z = of_zip_create(BAD);
    int bad = !z || o.failed;
    if (z) {
        bad |= add(z, "word/_rels/document.xml.rels", HEAD "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/"
                   "relationships\"><Relationship Id=\"a\" Type=\"" OREL "styles\" Target=\"styles2.xml\"/>"
                   "<Relationship Id=\"b\" Type=\"" OREL "footnotes\" Target=\"notes7.xml\"/></Relationships>");
        bad |= add(z, "word/styles2.xml", HEAD "<w:styles " W "><w:style w:type=\"paragraph\" w:styleId=\"H\">"
                   "<w:pPr><w:outlineLvl w:val=\"0\"/></w:pPr></w:style></w:styles>");
        bad |= add(z, "word/notes7.xml", HEAD "<w:footnotes " W "><w:footnote w:id=\"2\">" P("Undernote") "</w:footnote></w:footnotes>");
        bad |= of_zip_add(z, "word/document.xml", o.p, o.n, 1);
        bad |= of_zip_finish(z);
    }
    free(o.p);
    char why[200] = "";
    OfDoc *d = bad ? NULL : doc_open(BAD, why, sizeof why);
    if (d && doc_layout(d, fonts) != 0) {
        doc_close(d);
        d = NULL;
    }
    if (!d)
        printf("officetest: %s\n", why);
    return d;
}

/* How often a word is seen on the pages. */
static int seen(OfDoc *d, const char *word)
{
    size_t n = 0;
    struct boxes b = { 0, 0 };
    for (long at = doc_find(d, word, 0, 0, &n); at >= 0; at = doc_find(d, word, (size_t)at + 1, 0, &n))
        for (int i = 0; i < doc_pages(d); i++)
            doc_boxes(d, i, (size_t)at, (size_t)at + n, box, &b);
    return b.n;
}

static OfDoc *odd_odt(TlFonts *fonts, const char *styles, const char *body, char *why, size_t n)
{
#define ODF "xmlns:office=\"urn:oasis:names:tc:opendocument:xmlns:office:1.0\" xmlns:text=\"urn:oasis:names:tc:opendocument:xmlns:text:1.0\" " \
            "xmlns:table=\"urn:oasis:names:tc:opendocument:xmlns:table:1.0\" xmlns:draw=\"urn:oasis:names:tc:opendocument:xmlns:drawing:1.0\" " \
            "xmlns:style=\"urn:oasis:names:tc:opendocument:xmlns:style:1.0\""
    OfOut o = { 0 };
    of_put(&o, HEAD "<office:document-content " ODF "><office:body><office:text>");
    of_put(&o, body);
    of_put(&o, "</office:text></office:body></office:document-content>");
    OfZipOut *z = of_zip_create(BAD);
    int bad = !z || o.failed;
    if (z) {
        bad |= of_zip_add(z, "mimetype", "application/vnd.oasis.opendocument.text", 39, 0);
        bad |= add(z, "styles.xml", styles);
        bad |= of_zip_add(z, "content.xml", o.p, o.n, 1);
        bad |= of_zip_finish(z);
    }
    free(o.p);
    *why = '\0';
    OfDoc *d = bad ? NULL : doc_open(BAD, why, n);
    if (d && doc_layout(d, fonts) != 0) {
        doc_close(d);
        d = NULL;
    }
    return d;
}

static void odd(TlFonts *fonts)
{
    static const char *const spans[] = {
        "<w:trPr><w:gridBefore w:val=\"-500000\"/></w:trPr><w:tc>", "<w:trPr><w:gridBefore w:val=\"2147483647\"/></w:trPr><w:tc>",
        "<w:tc><w:tcPr><w:gridSpan w:val=\"2147483647\"/></w:tcPr>", "<w:tc><w:tcPr><w:gridSpan w:val=\"-3\"/></w:tcPr>",
    };
    int bad = 0;
    for (size_t i = 0; i < sizeof spans / sizeof *spans; i++) {
        char s[600];
        snprintf(s, sizeof s, "<w:tbl><w:tblGrid><w:gridCol w:w=\"900\"/></w:tblGrid><w:tr>%s" P("cell") "</w:tc><w:tc>" P("two") "</w:tc></w:tr>"
                 "<w:tr><w:tc>" P("x") "</w:tc></w:tr></w:tbl>" P("end"), spans[i]);
        OfDoc *d = odd_docx(fonts, s);
        bad += !d || seen(d, "end") != 1;
        if (d)
            doc_close(d);
    }
    check(!bad, "a cell before the first column, or wider than the table");

    OfOut o = { 0 };
    for (int i = 0; i < 120; i++)
        of_putf(&o, "<w:p><w:pPr><w:keepNext/></w:pPr><w:r><w:t>kept %d</w:t></w:r></w:p>", i);
    OfDoc *d = odd_docx(fonts, o.p);
    check(d && doc_pages(d) <= 5 && seen(d, "kept 119") == 1, "more lines kept together than a page has");
    if (d) {
        printf("officetest: %d pages\n", doc_pages(d));
        doc_close(d);
    }
    free(o.p);

    d = odd_docx(fonts, "<w:p><w:pPr><w:pStyle w:val=\"H\"/></w:pPr><w:r><w:t>Styled</w:t></w:r></w:p>"
                 "<w:tbl><w:tblGrid><w:gridCol w:w=\"2000\"/></w:tblGrid><w:tr><w:tc><w:p><w:r><w:t>cell</w:t></w:r><w:r>"
                 "<w:footnoteReference w:id=\"2\"/></w:r><w:r><w:br w:type=\"page\"/><w:t>behindbreak</w:t></w:r></w:p></w:tc></w:tr></w:tbl>"
                 "<w:p><w:r><w:pict xmlns:v=\"urn:schemas-microsoft-com:vml\"><v:group><v:shape><v:textbox><w:txbxContent>" P("Boxone")
                 "</w:txbxContent></v:textbox></v:shape><v:shape><v:textbox><w:txbxContent>" P("Boxtwo") "</w:txbxContent></v:textbox>"
                 "</v:shape></v:group></w:pict></w:r></w:p>");
    DocHeading g;
    check(d && doc_heading(d, 0, &g) == 0, "styles in a part of another name");
    check(d && seen(d, "Undernote") == 1, "a footnote called in a table is at the page's foot");
    check(d && seen(d, "behindbreak") == 1 && doc_pages(d) == 1, "the text behind a page break in a cell");
    check(d && seen(d, "Boxone") == 1 && seen(d, "Boxtwo") == 1, "both text boxes of a group");
    if (d)
        doc_close(d);

    char why[200];
#define MASTER(more) HEAD "<office:document-styles " ODF "><office:master-styles><style:master-page style:name=\"M\"" more "/></office:master-styles>" \
                     "</office:document-styles>"
    d = odd_odt(fonts, MASTER(""), "<text:p>before</text:p><text:p><draw:g><draw:custom-shape><text:p>Inshape</text:p></draw:custom-shape>"
                "</draw:g></text:p><draw:rect><text:p>Onpage</text:p></draw:rect>", why, sizeof why);
    check(d && seen(d, "before") == 1, "a master page without a layout");
    check(d && seen(d, "Inshape") == 1 && seen(d, "Onpage") == 1, "text in drawn shapes");
    if (d)
        doc_close(d);
    d = odd_odt(fonts, MASTER(""), "<table:table><table:table-column table:number-columns-repeated=\"256\"/><table:table-row "
                "table:number-rows-repeated=\"100000\"><table:table-cell table:number-columns-repeated=\"256\"><text:p>x</text:p>"
                "</table:table-cell></table:table-row></table:table>", why, sizeof why);
    check(!d && !strcmp(why, "too large to be shown"), "millions of cells in a small file are refused");
    if (d)
        doc_close(d);
}

/* ---- HTML ------------------------------------------------------------------ */

static int asked;
static void *picture(void *data, const char *address, size_t *n)
{
    (void)data;
    asked += !strcmp(address, "https://example.org/a.png");
    *n = 0;
    return NULL;
}

static long pixels_of(OfDoc *d, uint32_t color)
{
    L2dSurface *s = l2d_surface_new(400, 300);
    L2dCanvas *c = s ? l2d_canvas_new(s) : NULL;
    long n = 0;
    if (c) doc_draw_part(d, 0, c, 0, 300);
    for (int i = 0; c && i < s->height; i++)
        for (int k = 0; k < s->width; k++) n += s->pixels[i * s->stride + k] == color;
    l2d_canvas_free(c);
    l2d_surface_free(s);
    return n;
}

static void html(TlFonts *fonts)
{
    static const char t[] = "<html><head><title>no</title><style>p { color: red }</style></head><body><script>no()</script>"
        "<p>One &amp; <b>two</b>&#8364;&eacute;</p><div style='display:none'>hidden</div>"
        "<table width=300 bgcolor=#112233><tr><td>left</td><td align=right>right</td></tr></table>"
        "<img src='https://example.org/a.png' width=50><a href='https://example.org/x?a=1&amp;b=2'>link</a><a href='javascript:no()'>none</a>";
    OfDoc *d = doc_from_html(t, sizeof t - 1, 400, picture, NULL);
    check(d && doc_layout(d, fonts) == 0 && doc_pages(d) == 1, "HTML is set on a page");
    if (!d)
        return;
    const char *s = doc_text(d, NULL);
    check(strstr(s, "One & two\xE2\x82\xAC\xC3\xA9") && strstr(s, "left") && !strstr(s, "hidden") && !strstr(s, "no()") && !strstr(s, "red"), "its text, without styles, scripts and what is hidden");
    check(asked == 1 && doc_remote(d) == 1, "a picture on the net is asked for, and told");
    double y = 0;
    size_t n;
    long at = doc_find(d, "link", 0, 0, &n);
    int page = doc_page_of(d, (size_t)at, &y), links = 0, wrong = 0;
    for (int x = 0; x < 400; x += 3) {
        const char *l = doc_link_at(d, page, x, y + 5);
        if (l) links++, wrong += strcmp(l, "https://example.org/x?a=1&b=2") != 0;
    }
    check(at >= 0 && links && !wrong, "a link to a page, none to a script");
    check(pixels_of(d, 0xFF112233) > 1000, "a table's colour");
    check(doc_page_used(d, 0) > 40 && doc_page_used(d, 0) < 250, "how far down it goes");
    doc_close(d);
    /* Cut off anywhere. */
    int bad = 0;
    for (size_t i = 0; i < sizeof t; i += 7) {
        d = doc_from_html(t, i, 200, NULL, NULL);
        bad += !d || doc_layout(d, fonts) != 0;
        doc_close(d);
    }
    check(!bad, "cut off anywhere it is still shown");
}

int main(void)
{
    TlFonts *fonts = tl_fonts_new();     /* the system's only: a pack's fonts would change the pages */
    tl_fonts_add(fonts, "/usr/share/font");
    archive();
    xml();
    docx(fonts);
    odt(fonts);
    damaged(fonts);
    odd(fonts);
    html(fonts);
    unlink(ODT);
    unlink(PDF);
    unlink(BAD);
    printf(failures ? "officetest: %d FAILED\n" : "officetest: all passed\n", failures);
    return failures != 0;
}
