/*
 * xmltree.c - an XML file as a tree (officefile.h), read with expat.
 *
 * Everything of a tree lies in a chain of large blocks of memory, freed at
 * once. expat gives each name with its namespace's address; the ones of the
 * office formats are replaced by a short prefix, so the readers can ask for
 * "w:p" whatever the file calls it (and "strict" files, which use other
 * addresses, look the same as the usual ones).
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <expat.h>

#include "officefile.h"

#define BLOCK 65536
#define TREE_MAX ((size_t)768 << 20)    /* a larger tree is refused: "<a/>" packs a thousand to one */
#define DEPTH 400                       /* deeper nesting is refused */

struct block { struct block *next; size_t used, size; char data[]; };

struct root { OfNode node; struct block *blocks; size_t size; };     /* what of_xml_parse gives points to node */

static const struct { const char *uri, *prefix; } spaces[] = {
    { "http://schemas.openxmlformats.org/wordprocessingml/2006/main", "w" },
    { "http://purl.oclc.org/ooxml/wordprocessingml/main", "w" },
    { "http://schemas.openxmlformats.org/spreadsheetml/2006/main", "x" },
    { "http://purl.oclc.org/ooxml/spreadsheetml/main", "x" },
    { "http://schemas.openxmlformats.org/officeDocument/2006/relationships", "r" },
    { "http://purl.oclc.org/ooxml/officeDocument/relationships", "r" },
    { "http://schemas.openxmlformats.org/package/2006/relationships", "rel" },
    { "http://schemas.openxmlformats.org/package/2006/content-types", "ct" },
    { "http://schemas.openxmlformats.org/drawingml/2006/main", "a" },
    { "http://purl.oclc.org/ooxml/drawingml/main", "a" },
    { "http://schemas.openxmlformats.org/drawingml/2006/chart", "c" },
    { "http://purl.oclc.org/ooxml/drawingml/chart", "c" },
    { "http://schemas.openxmlformats.org/drawingml/2006/picture", "pic" },
    { "http://purl.oclc.org/ooxml/drawingml/picture", "pic" },
    { "http://schemas.openxmlformats.org/drawingml/2006/wordprocessingDrawing", "wp" },
    { "http://purl.oclc.org/ooxml/drawingml/wordprocessingDrawing", "wp" },
    { "http://schemas.openxmlformats.org/drawingml/2006/spreadsheetDrawing", "xdr" },
    { "http://purl.oclc.org/ooxml/drawingml/spreadsheetDrawing", "xdr" },
    { "http://schemas.microsoft.com/office/word/2010/wordprocessingShape", "wps" },
    { "http://schemas.openxmlformats.org/markup-compatibility/2006", "mc" },
    { "http://schemas.openxmlformats.org/officeDocument/2006/math", "m" },
    { "http://purl.oclc.org/ooxml/officeDocument/math", "m" },
    { "http://schemas.openxmlformats.org/package/2006/metadata/core-properties", "cp" },
    { "urn:schemas-microsoft-com:vml", "v" },
    { "http://purl.org/dc/elements/1.1/", "dc" },
    { "http://purl.org/dc/terms/", "dcterms" },
    { "http://www.w3.org/1999/xlink", "xlink" },
    { "http://www.w3.org/XML/1998/namespace", "xml" },
    { "urn:oasis:names:tc:opendocument:xmlns:office:1.0", "office" },
    { "urn:oasis:names:tc:opendocument:xmlns:text:1.0", "text" },
    { "urn:oasis:names:tc:opendocument:xmlns:style:1.0", "style" },
    { "urn:oasis:names:tc:opendocument:xmlns:table:1.0", "table" },
    { "urn:oasis:names:tc:opendocument:xmlns:drawing:1.0", "draw" },
    { "urn:oasis:names:tc:opendocument:xmlns:xsl-fo-compatible:1.0", "fo" },
    { "urn:oasis:names:tc:opendocument:xmlns:svg-compatible:1.0", "svg" },
    { "urn:oasis:names:tc:opendocument:xmlns:datastyle:1.0", "number" },
    { "urn:oasis:names:tc:opendocument:xmlns:meta:1.0", "meta" },
    { "urn:oasis:names:tc:opendocument:xmlns:chart:1.0", "chart" },
    { "urn:oasis:names:tc:opendocument:xmlns:manifest:1.0", "manifest" },
    { "urn:oasis:names:tc:opendocument:xmlns:config:1.0", "config" },
    { "urn:org:documentfoundation:names:experimental:calc:xmlns:calcext:1.0", "calcext" },
    { "urn:org:documentfoundation:names:experimental:office:xmlns:loext:1.0", "loext" },
};

struct reading {
    XML_Parser parser;
    struct root *root;
    OfNode *now;
    int depth, failed;
    struct { char *full; const char *name; } names[1024];      /* the names already met, by hash */
    char *text;                         /* the text being read: it comes in pieces */
    size_t ntext, captext;
};

static void *more(struct root *r, size_t n)
{
    n = (n + 7) & ~(size_t)7;
    struct block *b = r->blocks;
    if (!b || b->size - b->used < n) {
        size_t size = n > BLOCK ? n : BLOCK;
        b = r->size + size > TREE_MAX ? NULL : malloc(sizeof *b + size);
        if (!b)
            return NULL;
        r->size += size;
        *b = (struct block){ r->blocks, 0, size };
        r->blocks = b;
    }
    void *p = b->data + b->used;
    b->used += n;
    return p;
}

static char *keep(struct reading *r, const char *s, size_t n)
{
    char *p = more(r->root, n + 1);
    if (!p) {
        r->failed = 1;
        return NULL;
    }
    memcpy(p, s, n);
    p[n] = '\0';
    return p;
}

/* "address|name" as "prefix:name". */
static const char *short_name(struct reading *r, const char *full)
{
    uint32_t h = 2166136261u;
    for (const char *p = full; *p; p++)
        h = (h ^ (uint8_t)*p) * 16777619u;
    h = (h ^ h >> 15) & 1023;
    if (r->names[h].full && !strcmp(r->names[h].full, full))
        return r->names[h].name;
    const char *bar = strrchr(full, '|'), *name = NULL;
    for (size_t i = 0; bar && !name && i < sizeof spaces / sizeof *spaces; i++) {
        size_t n = strlen(spaces[i].uri);
        if (n != (size_t)(bar - full) || memcmp(full, spaces[i].uri, n) != 0)
            continue;
        char s[256];
        int k = snprintf(s, sizeof s, "%s:%s", spaces[i].prefix, bar + 1);
        if (k < (int)sizeof s)
            name = keep(r, s, (size_t)k);
    }
    if (!name) {
        /* In a namespace nobody asked for: "?:name", or it might be taken for ours. */
        char s[256];
        int k = snprintf(s, sizeof s, "%s%s", bar ? "?:" : "", bar ? bar + 1 : full);
        name = keep(r, s, k < (int)sizeof s ? (size_t)k : sizeof s - 1);
    }
    char *f = keep(r, full, strlen(full));
    if (f && name) {
        r->names[h].full = f;
        r->names[h].name = name;
    }
    return name ? name : "";
}

static OfNode *add_node(struct reading *r)
{
    OfNode *n = more(r->root, sizeof *n);
    if (!n) {
        r->failed = 1;
        return NULL;
    }
    memset(n, 0, sizeof *n);
    n->parent = r->now;
    if (r->now->last)
        r->now->last->next = n;
    else
        r->now->child = n;
    r->now->last = n;
    return n;
}

static void end_text(struct reading *r)
{
    if (!r->ntext)
        return;
    OfNode *n = add_node(r);
    if (n)
        n->text = keep(r, r->text, r->ntext);
    r->ntext = 0;
}

static void on_start(void *u, const XML_Char *name, const XML_Char **at)
{
    struct reading *r = u;
    static const char *none[] = { NULL };
    int n = 0;
    end_text(r);
    if (++r->depth > DEPTH)
        r->failed = 1;
    OfNode *e = r->failed ? NULL : add_node(r);
    if (!e) {
        XML_StopParser(r->parser, XML_FALSE);
        return;
    }
    e->name = short_name(r, name);
    while (at[n])
        n++;
    e->attrs = none;
    if (n) {
        const char **v = more(r->root, (size_t)(n + 1) * sizeof *v);
        if (v) {
            for (int i = 0; i < n; i++)
                v[i] = i & 1 ? keep(r, at[i], strlen(at[i])) : short_name(r, at[i]);
            v[n] = NULL;
            e->attrs = v;
        }
    }
    r->now = e;
}

static void on_end(void *u, const XML_Char *name)
{
    struct reading *r = u;
    (void)name;
    end_text(r);
    r->depth--;
    r->now = r->now->parent;
}

static void on_text(void *u, const XML_Char *s, int n)
{
    struct reading *r = u;
    if (r->ntext + (size_t)n > r->captext) {
        size_t cap = r->captext ? r->captext : 1024;
        while (cap < r->ntext + (size_t)n)
            cap *= 2;
        char *p = realloc(r->text, cap);
        if (!p) {
            r->failed = 1;
            return;
        }
        r->text = p;
        r->captext = cap;
    }
    memcpy(r->text + r->ntext, s, (size_t)n);
    r->ntext += (size_t)n;
}

OfNode *of_xml_parse(const void *data, size_t size, char *error, size_t error_size)
{
    struct reading *r = calloc(1, sizeof *r);
    struct root *root = calloc(1, sizeof *root);
    XML_Parser p = XML_ParserCreateNS(NULL, '|');
    if (error && error_size)
        *error = '\0';
    if (!r || !root || !p) {
        free(r);
        free(root);
        if (p)
            XML_ParserFree(p);
        return NULL;
    }
    r->parser = p;
    r->root = root;
    r->now = &root->node;
    root->node.name = "";
    static const char *none[] = { NULL };
    root->node.attrs = none;
    XML_SetUserData(p, r);
    XML_SetElementHandler(p, on_start, on_end);
    XML_SetCharacterDataHandler(p, on_text);
    int ok = size < 0x7FFFFFFF && XML_Parse(p, data, (int)size, 1) == XML_STATUS_OK && !r->failed;
    if (!ok && error && error_size)
        snprintf(error, error_size, "line %llu: %s", (unsigned long long)XML_GetCurrentLineNumber64(p),
                 r->failed ? "too deep, or too large" : XML_ErrorString(XML_GetErrorCode(p)));
    XML_ParserFree(p);
    free(r->text);
    free(r);
    if (!ok) {
        of_xml_free(&root->node);
        return NULL;
    }
    return &root->node;
}

OfNode *of_xml_read(OfZip *z, const char *name)
{
    size_t n;
    uint8_t *d = of_zip_read(z, name, &n);
    OfNode *r = d ? of_xml_parse(d, n, NULL, 0) : NULL;
    free(d);
    return r;
}

void of_xml_free(OfNode *n)
{
    struct root *r = (struct root *)n;
    if (!r)
        return;
    for (struct block *b = r->blocks, *next; b; b = next) {
        next = b->next;
        free(b);
    }
    free(r);
}

int of_is(const OfNode *n, const char *name) { return n && n->name && !strcmp(n->name, name); }

OfNode *of_child(const OfNode *n, const char *name)
{
    OfNode *c = n ? n->child : NULL;
    while (c && !of_is(c, name))
        c = c->next;
    return c;
}

OfNode *of_next(const OfNode *n, const char *name)
{
    OfNode *c = n ? n->next : NULL;
    while (c && !of_is(c, name))
        c = c->next;
    return c;
}

OfNode *of_find(const OfNode *n, const char *path)
{
    char step[128];
    while (n && *path) {
        size_t k = strcspn(path, "/");
        if (k >= sizeof step)
            return NULL;
        memcpy(step, path, k);
        step[k] = '\0';
        n = of_child(n, step);
        path += k + (path[k] == '/');
    }
    return (OfNode *)(uintptr_t)n;
}

const char *of_attr(const OfNode *n, const char *name)
{
    for (const char **a = n && n->attrs ? n->attrs : NULL; a && a[0]; a += 2)
        if (!strcmp(a[0], name))
            return a[1];
    return NULL;
}

static void gather(const OfNode *n, OfOut *o)
{
    if (n->text)
        of_put(o, n->text);
    for (const OfNode *c = n->child; c; c = c->next)
        gather(c, o);
}

char *of_text(const OfNode *n)
{
    OfOut o = { 0 };
    of_put(&o, "");
    if (n)
        gather(n, &o);
    return o.p;
}

/* ---- Writing ------------------------------------------------------------------- */

static void put(OfOut *o, const char *s, size_t n)
{
    if (o->n + n + 1 > o->cap) {
        size_t cap = o->cap ? o->cap : 256;
        while (cap < o->n + n + 1)
            cap *= 2;
        char *p = realloc(o->p, cap);
        if (!p) {
            o->failed = 1;
            return;
        }
        o->p = p;
        o->cap = cap;
    }
    memcpy(o->p + o->n, s, n);
    o->n += n;
    o->p[o->n] = '\0';
}

void of_put(OfOut *o, const char *s) { put(o, s, strlen(s)); }

void of_putf(OfOut *o, const char *how, ...)
{
    char s[1024];
    va_list a;
    va_start(a, how);
    int n = vsnprintf(s, sizeof s, how, a);
    va_end(a);
    if (n < 0 || n >= (int)sizeof s)
        o->failed = 1;
    else
        put(o, s, (size_t)n);
}

void of_put_text(OfOut *o, const char *s)
{
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '&')
            of_put(o, "&amp;");
        else if (c == '<')
            of_put(o, "&lt;");
        else if (c == '>')
            of_put(o, "&gt;");
        else if (c == '"')
            of_put(o, "&quot;");
        else if (c == '\n' || c == '\t' || c == '\r')
            of_putf(o, "&#%d;", c);     /* or an attribute would lose it */
        else if (c >= ' ')
            put(o, s, 1);
    }
}
