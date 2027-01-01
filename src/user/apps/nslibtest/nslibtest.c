/*
 * nslibtest - boot checks of NetSurf's libraries (third_party/netsurf),
 * the parts of the browser that are not the browser:
 *
 *   1. hubbub + libdom: HTML parsed into a DOM the way a browser must --
 *      implied end tags, entities, a broken table repaired, the character
 *      set taken from <meta charset> (the parse restarts when it changes,
 *      as NetSurf restarts it).
 *   2. libcss: a style sheet parsed, then styles selected for elements of
 *      that DOM through a select handler (the callbacks libcss asks a
 *      browser to answer about its tree): type, class, id, descendant and
 *      sibling selectors, and inheritance by composing with the parent.
 *   3. the small ones: the public suffix list, Unicode normalisation,
 *      base64, a GIF and a BMP decoded to pixels.
 *
 * No network. Prints PASS/FAIL lines.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <dom/dom.h>
#include <dom/bindings/hubbub/parser.h>
#include <libcss/libcss.h>
#include <libnsbmp.h>
#include <libutf8proc/utf8proc.h>
#include <nsgif.h>
#include <nspsl.h>
#include <nsutils/base64.h>

static int failures;

static void check(int ok, const char *what)
{
    printf("nslibtest: %s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) failures++;
}

/* ---- the DOM ---------------------------------------------------------------- */

/* Parse a whole document. enc NULL: let hubbub find the character set. If
   it meets a <meta charset> naming another set than the one it started
   with, it stops with ENCODINGCHANGE: start again with that one. */
static dom_document *parse_html(const char *data, size_t len, const char *enc, int *restarted)
{
    for (int attempt = 0; attempt < 2; attempt++) {
        dom_hubbub_parser_params params = { .enc = enc, .fix_enc = true };
        dom_hubbub_parser *parser;
        dom_document *doc;
        if (dom_hubbub_parser_create(&params, &parser, &doc) != DOM_HUBBUB_OK)
            return NULL;
        dom_hubbub_error e = dom_hubbub_parser_parse_chunk(parser, (const uint8_t *)data, len);
        if (e == DOM_HUBBUB_HUBBUB_ERR_ENCODINGCHANGE) {
            dom_hubbub_encoding_source src;
            static char again[64];
            snprintf(again, sizeof again, "%s", dom_hubbub_parser_get_encoding(parser, &src));
            enc = again;
            if (restarted) *restarted = 1;
            dom_hubbub_parser_destroy(parser);
            dom_node_unref(doc);
            continue;
        }
        if (e == DOM_HUBBUB_OK) e = dom_hubbub_parser_completed(parser);
        dom_hubbub_parser_destroy(parser);
        if (e != DOM_HUBBUB_OK) {
            dom_node_unref(doc);
            return NULL;
        }
        return doc;
    }
    return NULL;
}

static int is_element(dom_node *n)
{
    dom_node_type t;
    return dom_node_get_node_type(n, &t) == DOM_NO_ERR && t == DOM_ELEMENT_NODE;
}

static int name_is(dom_node *n, const char *name)
{
    dom_string *s;
    if (dom_node_get_node_name(n, &s) != DOM_NO_ERR || !s) return 0;
    int eq = dom_string_byte_length(s) == strlen(name) &&
             !strncasecmp(dom_string_data(s), name, strlen(name));
    dom_string_unref(s);
    return eq;
}

/* The which'th element called name, depth first under n (counted from 0);
   *count gets how many there are. Borrowed: the tree holds it. */
static dom_node *find(dom_node *n, const char *name, int which, int *count)
{
    dom_node *found = NULL, *child;
    if (is_element(n) && name_is(n, name) && (*count)++ == which) found = n;
    dom_node_get_first_child(n, &child);
    while (child) {
        dom_node *r = find(child, name, which, count), *next;
        if (r && !found) found = r;
        dom_node_get_next_sibling(child, &next);
        dom_node_unref(child);
        child = next;
    }
    return found;
}

static dom_node *element(dom_document *doc, const char *name, int which)
{
    int count = 0;
    return find((dom_node *)doc, name, which, &count);
}

static int count_of(dom_document *doc, const char *name)
{
    int count = 0;
    find((dom_node *)doc, name, -1, &count);
    return count;
}

/* Text content into buf; "" if none. */
static const char *text(dom_node *n, char *buf, size_t size)
{
    dom_string *s = NULL;
    buf[0] = 0;
    if (n && dom_node_get_text_content(n, &s) == DOM_NO_ERR && s) {
        snprintf(buf, size, "%.*s", (int)dom_string_byte_length(s), dom_string_data(s));
        dom_string_unref(s);
    }
    return buf;
}

static const char PAGE[] =
    "<!DOCTYPE html><html><head><title>Hares &amp; rabbits</title></head><body>"
    "<p id=intro class=\"lead note\">Hello <b>world</b>"
    "<p>Second <i>one</i>"
    "<table><tr><td>A<td>B</table>"
    "</body></html>";

static dom_document *test_dom(void)
{
    char what[300], t1[64], t2[64];
    dom_document *doc = parse_html(PAGE, sizeof PAGE - 1, NULL, NULL);
    check(doc != NULL, "hubbub parses a page into a libdom document");
    if (!doc) return NULL;

    dom_string *title = NULL;
    dom_html_document_get_title((dom_html_document *)doc, &title);
    snprintf(what, sizeof what, "the title, its entity decoded: \"%.*s\"",
             title ? (int)dom_string_byte_length(title) : 0, title ? dom_string_data(title) : "");
    check(title && !strcmp(dom_string_data(title), "Hares & rabbits"), what);
    if (title) dom_string_unref(title);

    /* <p> is closed by the next <p>: two paragraphs, side by side. */
    snprintf(what, sizeof what, "implied end tags: %d paragraphs, \"%s\" and \"%s\"",
             count_of(doc, "p"), text(element(doc, "p", 0), t1, sizeof t1),
             text(element(doc, "p", 1), t2, sizeof t2));
    check(count_of(doc, "p") == 2 && !strcmp(t1, "Hello world") && !strncmp(t2, "Second one", 10), what);

    /* The table may not sit inside a <p>: the tree builder closes the
       paragraph, and fills in the <tbody> nobody wrote. */
    dom_node *table = element(doc, "table", 0), *parent = NULL;
    if (table) dom_node_get_parent_node(table, &parent);
    snprintf(what, sizeof what, "a table: %d cells, %d tbody, its parent <%s>", count_of(doc, "td"),
             count_of(doc, "tbody"), parent && name_is(parent, "body") ? "body" : "?");
    check(count_of(doc, "td") == 2 && count_of(doc, "tbody") == 1 && parent && name_is(parent, "body"), what);
    if (parent) dom_node_unref(parent);

    /* The bytes say windows-1252 (0xE9 is é there); in the DOM it is UTF-8. */
    static const char LATIN[] = "<html><head><meta charset=\"windows-1252\"></head><body><p>caf\xe9</p></body></html>";
    int restarted = 0;
    dom_document *d2 = parse_html(LATIN, sizeof LATIN - 1, NULL, &restarted);
    text(d2 ? element(d2, "p", 0) : NULL, t1, sizeof t1);
    snprintf(what, sizeof what, "<meta charset=windows-1252>: caf\\xe9 becomes \"%s\"%s", t1,
             restarted ? " (parse restarted)" : "");
    check(d2 && !strcmp(t1, "caf\xc3\xa9"), what);
    if (d2) dom_node_unref(d2);
    return doc;
}

/* ---- selection: libcss asks about the tree ------------------------------------- */

/* Node data libcss keeps per element (it caches matches). One slot per
   element is enough for this test: a short list. */
static struct { void *node, *data; } node_data[64];
static int n_node_data;

static dom_node *parent_element(dom_node *n)
{
    dom_node *p = NULL;
    dom_node_get_parent_node(n, &p);
    if (p) dom_node_unref(p);       /* the tree keeps it alive */
    return p && is_element(p) ? p : NULL;
}

static dom_node *prev_element(dom_node *n)
{
    dom_node *s = NULL, *prev;
    dom_node_get_previous_sibling(n, &s);
    while (s && !is_element(s)) {
        dom_node_get_previous_sibling(s, &prev);
        dom_node_unref(s);
        s = prev;
    }
    if (s) dom_node_unref(s);
    return s;
}

static int lwc_is(dom_node *n, lwc_string *name)
{
    dom_string *s;
    if (dom_node_get_node_name(n, &s) != DOM_NO_ERR || !s) return 0;
    bool eq = dom_string_caseless_lwc_isequal(s, name);
    dom_string_unref(s);
    return eq;
}

static css_error node_name(void *pw, void *n, css_qname *q)
{
    (void)pw;
    dom_string *s, *lower;
    if (dom_node_get_node_name(n, &s) != DOM_NO_ERR) return CSS_NOMEM;
    dom_string_tolower(s, true, &lower);
    dom_string_unref(s);
    q->ns = NULL;
    dom_string_intern(lower, &q->name);
    dom_string_unref(lower);
    return CSS_OK;
}

static css_error node_classes(void *pw, void *n, lwc_string ***classes, uint32_t *count)
{
    (void)pw;
    return dom_element_get_classes(n, classes, count) == DOM_NO_ERR ? CSS_OK : CSS_NOMEM;
}

static dom_string *attribute(dom_node *n, const char *name)
{
    dom_string *key, *value = NULL;
    dom_string_create((const uint8_t *)name, strlen(name), &key);
    dom_element_get_attribute(n, key, &value);
    dom_string_unref(key);
    return value;
}

static css_error node_id(void *pw, void *n, lwc_string **id)
{
    (void)pw;
    dom_string *v = attribute(n, "id");
    *id = NULL;
    if (v) {
        dom_string_intern(v, id);
        dom_string_unref(v);
    }
    return CSS_OK;
}

static css_error named_ancestor_node(void *pw, void *n, const css_qname *q, void **out)
{
    (void)pw;
    for (dom_node *p = parent_element(n); p; p = parent_element(p))
        if (lwc_is(p, q->name)) { *out = p; return CSS_OK; }
    *out = NULL;
    return CSS_OK;
}

static css_error named_parent_node(void *pw, void *n, const css_qname *q, void **out)
{
    (void)pw;
    dom_node *p = parent_element(n);
    *out = p && lwc_is(p, q->name) ? p : NULL;
    return CSS_OK;
}

static css_error named_sibling_node(void *pw, void *n, const css_qname *q, void **out)
{
    (void)pw;
    dom_node *s = prev_element(n);
    *out = s && lwc_is(s, q->name) ? s : NULL;
    return CSS_OK;
}

static css_error named_generic_sibling_node(void *pw, void *n, const css_qname *q, void **out)
{
    (void)pw;
    for (dom_node *s = prev_element(n); s; s = prev_element(s))
        if (lwc_is(s, q->name)) { *out = s; return CSS_OK; }
    *out = NULL;
    return CSS_OK;
}

static css_error parent_node(void *pw, void *n, void **out)
{
    (void)pw;
    *out = parent_element(n);
    return CSS_OK;
}

static css_error sibling_node(void *pw, void *n, void **out)
{
    (void)pw;
    *out = prev_element(n);
    return CSS_OK;
}

static css_error node_has_name(void *pw, void *n, const css_qname *q, bool *match)
{
    (void)pw;
    *match = lwc_is(n, q->name);
    return CSS_OK;
}

static css_error node_has_class(void *pw, void *n, lwc_string *name, bool *match)
{
    (void)pw;
    return dom_element_has_class(n, name, match) == DOM_NO_ERR ? CSS_OK : CSS_NOMEM;
}

static css_error node_has_id(void *pw, void *n, lwc_string *name, bool *match)
{
    (void)pw;
    dom_string *v = attribute(n, "id");
    *match = v && dom_string_caseless_lwc_isequal(v, name);
    if (v) dom_string_unref(v);
    return CSS_OK;
}

/* The attribute selectors: [a], [a=v], [a|=v], [a~=v], [a^=v], [a$=v], [a*=v]. */
enum { HAS, EQUAL, DASH, INCLUDES, PREFIX, SUFFIX, SUBSTRING };

static css_error attr_match(void *n, const css_qname *q, lwc_string *value, int how, bool *match)
{
    char name[64];
    snprintf(name, sizeof name, "%.*s", (int)lwc_string_length(q->name), lwc_string_data(q->name));
    dom_string *v = attribute(n, name);
    *match = false;
    if (!v) return CSS_OK;
    const char *a = dom_string_data(v), *b = value ? lwc_string_data(value) : "";
    size_t al = dom_string_byte_length(v), bl = value ? lwc_string_length(value) : 0;
    switch (how) {
    case HAS:       *match = true; break;
    case EQUAL:     *match = al == bl && !memcmp(a, b, bl); break;
    case DASH:      *match = al >= bl && !memcmp(a, b, bl) && (al == bl || a[bl] == '-'); break;
    case PREFIX:    *match = bl && al >= bl && !memcmp(a, b, bl); break;
    case SUFFIX:    *match = bl && al >= bl && !memcmp(a + al - bl, b, bl); break;
    case SUBSTRING:
        for (size_t i = 0; bl && i + bl <= al && !*match; i++) *match = !memcmp(a + i, b, bl);
        break;
    case INCLUDES:
        for (size_t i = 0; bl && i < al && !*match;) {
            size_t j = i;
            while (j < al && a[j] != ' ') j++;
            *match = j - i == bl && !memcmp(a + i, b, bl);
            i = j + 1;
        }
        break;
    }
    dom_string_unref(v);
    return CSS_OK;
}

static css_error node_has_attribute(void *pw, void *n, const css_qname *q, bool *m)
{ (void)pw; return attr_match(n, q, NULL, HAS, m); }
static css_error node_has_attribute_equal(void *pw, void *n, const css_qname *q, lwc_string *v, bool *m)
{ (void)pw; return attr_match(n, q, v, EQUAL, m); }
static css_error node_has_attribute_dashmatch(void *pw, void *n, const css_qname *q, lwc_string *v, bool *m)
{ (void)pw; return attr_match(n, q, v, DASH, m); }
static css_error node_has_attribute_includes(void *pw, void *n, const css_qname *q, lwc_string *v, bool *m)
{ (void)pw; return attr_match(n, q, v, INCLUDES, m); }
static css_error node_has_attribute_prefix(void *pw, void *n, const css_qname *q, lwc_string *v, bool *m)
{ (void)pw; return attr_match(n, q, v, PREFIX, m); }
static css_error node_has_attribute_suffix(void *pw, void *n, const css_qname *q, lwc_string *v, bool *m)
{ (void)pw; return attr_match(n, q, v, SUFFIX, m); }
static css_error node_has_attribute_substring(void *pw, void *n, const css_qname *q, lwc_string *v, bool *m)
{ (void)pw; return attr_match(n, q, v, SUBSTRING, m); }

static css_error node_is_root(void *pw, void *n, bool *match)
{
    (void)pw;
    *match = parent_element(n) == NULL;
    return CSS_OK;
}

static css_error node_count_siblings(void *pw, void *n, bool same_name, bool after, int32_t *count)
{
    (void)pw;
    *count = 0;
    dom_string *mine = NULL;
    if (same_name) dom_node_get_node_name(n, &mine);
    dom_node *s = NULL, *next;
    if (after) dom_node_get_next_sibling(n, &s); else dom_node_get_previous_sibling(n, &s);
    while (s) {
        if (is_element(s)) {
            dom_string *theirs = NULL;
            if (!same_name) (*count)++;
            else if (dom_node_get_node_name(s, &theirs) == DOM_NO_ERR && theirs) {
                if (dom_string_caseless_isequal(mine, theirs)) (*count)++;
                dom_string_unref(theirs);
            }
        }
        if (after) dom_node_get_next_sibling(s, &next); else dom_node_get_previous_sibling(s, &next);
        dom_node_unref(s);
        s = next;
    }
    if (mine) dom_string_unref(mine);
    return CSS_OK;
}

static css_error node_is_empty(void *pw, void *n, bool *match)
{
    (void)pw;
    dom_node *c = NULL;
    dom_node_get_first_child(n, &c);
    *match = c == NULL;
    if (c) dom_node_unref(c);
    return CSS_OK;
}

/* The states of an interactive page: none, in a test. */
static css_error no(void *pw, void *n, bool *match)
{
    (void)pw; (void)n;
    *match = false;
    return CSS_OK;
}

static css_error node_is_lang(void *pw, void *n, lwc_string *lang, bool *match)
{
    (void)lang;
    return no(pw, n, match);
}

static css_error node_presentational_hint(void *pw, void *n, uint32_t *nhints, css_hint **hints)
{
    (void)pw; (void)n;
    *nhints = 0;
    *hints = NULL;
    return CSS_OK;
}

static css_error ua_default_for_property(void *pw, uint32_t property, css_hint *hint)
{
    (void)pw;
    if (property == CSS_PROP_COLOR) {
        hint->data.color = 0xff000000;
        hint->status = CSS_COLOR_COLOR;
    } else if (property == CSS_PROP_FONT_FAMILY) {
        hint->data.strings = NULL;
        hint->status = CSS_FONT_FAMILY_SANS_SERIF;
    } else if (property == CSS_PROP_QUOTES) {
        hint->data.strings = NULL;
        hint->status = CSS_QUOTES_NONE;
    } else if (property == CSS_PROP_VOICE_FAMILY) {
        hint->data.strings = NULL;
        hint->status = 0;
    } else
        return CSS_INVALID;
    return CSS_OK;
}

static css_error set_libcss_node_data(void *pw, void *n, void *data)
{
    (void)pw;
    for (int i = 0; i < n_node_data; i++)
        if (node_data[i].node == n) { node_data[i].data = data; return CSS_OK; }
    if (n_node_data == (int)(sizeof node_data / sizeof node_data[0])) return CSS_NOMEM;
    node_data[n_node_data].node = n;
    node_data[n_node_data++].data = data;
    return CSS_OK;
}

static css_error get_libcss_node_data(void *pw, void *n, void **data)
{
    (void)pw;
    *data = NULL;
    for (int i = 0; i < n_node_data; i++)
        if (node_data[i].node == n) *data = node_data[i].data;
    return CSS_OK;
}

static css_select_handler handler = {
    CSS_SELECT_HANDLER_VERSION_1,
    node_name, node_classes, node_id,
    named_ancestor_node, named_parent_node, named_sibling_node, named_generic_sibling_node,
    parent_node, sibling_node,
    node_has_name, node_has_class, node_has_id,
    node_has_attribute, node_has_attribute_equal, node_has_attribute_dashmatch,
    node_has_attribute_includes, node_has_attribute_prefix, node_has_attribute_suffix,
    node_has_attribute_substring,
    node_is_root, node_count_siblings, node_is_empty,
    no, no, no, no, no, no, no, no, no,     /* link visited hover active focus enabled disabled checked target */
    node_is_lang, node_presentational_hint, ua_default_for_property,
    set_libcss_node_data, get_libcss_node_data,
};

static css_error resolve_url(void *pw, const char *base, lwc_string *rel, lwc_string **abs)
{
    (void)pw; (void)base;
    *abs = lwc_string_ref(rel);
    return CSS_OK;
}

static css_unit_ctx units = {
    .viewport_width    = 800 * (1 << CSS_RADIX_POINT),
    .viewport_height   = 600 * (1 << CSS_RADIX_POINT),
    .font_size_default = 16 * (1 << CSS_RADIX_POINT),
    .font_size_minimum = 6 * (1 << CSS_RADIX_POINT),
    .device_dpi        = 96 * (1 << CSS_RADIX_POINT),
};

static const char SHEET[] =
    "p { color: red }\n"
    ".note { font-weight: bold }\n"
    "#intro b { color: #0000ff }\n"
    "p + p { color: rgb(0, 128, 0) }\n"
    "td:first-child { color: #abc }\n"
    "[class~=lead] { text-align: center }\n"
    "p { colour: nonsense; }\n";             /* an unknown property: skipped */

/* Every selection made, destroyed at the end. */
static css_select_results *results[32];
static int n_results;

/* What css_select_style gives: the element's own style, "partial" --
   whatever it inherits is marked inherit, not filled in. */
static css_select_results *partial_style(css_select_ctx *ctx, dom_node *n)
{
    css_media media = { .type = CSS_MEDIA_SCREEN };
    css_select_results *r;
    if (!n || n_results == (int)(sizeof results / sizeof results[0]) ||
        css_select_style(ctx, n, &units, &media, NULL, &handler, NULL, &r) != CSS_OK)
        return NULL;
    return results[n_results++] = r;
}

/* The full style: the partial one composed with the parent's full style,
   so from the root down (the root's own is already complete). libcss
   needs the parent complete: composed onto a partial one, properties come
   out wrong. A browser has these at hand, walking the tree to lay it out. */
static css_computed_style *style_of(css_select_ctx *ctx, dom_node *n)
{
    css_select_results *r = partial_style(ctx, n);
    if (!r) return NULL;
    css_computed_style *own = r->styles[CSS_PSEUDO_ELEMENT_NONE], *parent, *composed;
    dom_node *p = parent_element(n);
    if (!p) return own;
    if (!(parent = style_of(ctx, p)) || css_computed_style_compose(parent, own, &units, &composed) != CSS_OK)
        return NULL;
    css_computed_style_destroy(own);                /* the composed one takes its place */
    r->styles[CSS_PSEUDO_ELEMENT_NONE] = composed;
    return composed;
}

static css_color color(const css_computed_style *s, uint8_t *type)
{
    css_color c = 0;
    *type = s ? css_computed_color(s, &c) : 0;
    return c;
}

static void test_css(dom_document *doc)
{
    char what[300];
    css_stylesheet_params params = {
        .params_version = CSS_STYLESHEET_PARAMS_VERSION_1,
        .level = CSS_LEVEL_DEFAULT, .charset = "UTF-8", .url = "about:test", .title = "test",
        .resolve = resolve_url,
    };
    css_stylesheet *sheet;
    css_select_ctx *ctx;
    css_error e = css_stylesheet_create(&params, &sheet);
    if (e == CSS_OK) {
        e = css_stylesheet_append_data(sheet, (const uint8_t *)SHEET, sizeof SHEET - 1);
        if (e == CSS_NEEDDATA) e = CSS_OK;
        if (e == CSS_OK) e = css_stylesheet_data_done(sheet);
    }
    size_t size = 0;
    if (e == CSS_OK) css_stylesheet_size(sheet, &size);
    snprintf(what, sizeof what, "libcss parses a style sheet (%zu bytes compiled): %s", size,
             css_error_to_string(e));
    check(e == CSS_OK && size > 0, what);
    if (e != CSS_OK) return;
    css_select_ctx_create(&ctx);
    css_select_ctx_append_sheet(ctx, sheet, CSS_ORIGIN_AUTHOR, NULL);

    dom_node *p1 = element(doc, "p", 0), *p2 = element(doc, "p", 1), *b = element(doc, "b", 0),
             *i = element(doc, "i", 0), *td1 = element(doc, "td", 0), *td2 = element(doc, "td", 1);
    css_computed_style *s1 = style_of(ctx, p1), *s2 = style_of(ctx, p2), *sb = style_of(ctx, b),
                       *t1 = style_of(ctx, td1), *t2 = style_of(ctx, td2);
    uint8_t ty1, ty2, tyb, tyt1, tyt2, tyi_own, tyi;
    css_color c1 = color(s1, &ty1), c2 = color(s2, &ty2), cb = color(sb, &tyb),
              ct1 = color(t1, &tyt1), ct2 = color(t2, &tyt2);

    snprintf(what, sizeof what, "type and class: <p class=\"lead note\"> is #%08x, weight %s, align %s",
             (unsigned)c1, s1 && css_computed_font_weight(s1) == CSS_FONT_WEIGHT_BOLD ? "bold" : "?",
             s1 && css_computed_text_align(s1) == CSS_TEXT_ALIGN_CENTER ? "center" : "?");
    check(s1 && ty1 == CSS_COLOR_COLOR && c1 == 0xffff0000 && css_computed_font_weight(s1) == CSS_FONT_WEIGHT_BOLD &&
          css_computed_text_align(s1) == CSS_TEXT_ALIGN_CENTER, what);

    snprintf(what, sizeof what, "id and descendant: #intro b is #%08x; sibling: p + p is #%08x", (unsigned)cb,
             (unsigned)c2);
    check(sb && s2 && tyb == CSS_COLOR_COLOR && cb == 0xff0000ff && ty2 == CSS_COLOR_COLOR && c2 == 0xff008000,
          what);

    /* The second cell has no rule: its colour comes down from the root,
       where the browser's default (ua_default_for_property) is black. */
    snprintf(what, sizeof what, ":first-child: the first cell #%08x, the second #%08x (inherited)",
             (unsigned)ct1, (unsigned)ct2);
    check(t1 && t2 && tyt1 == CSS_COLOR_COLOR && ct1 == 0xffaabbcc && tyt2 == CSS_COLOR_COLOR &&
          ct2 == 0xff000000, what);

    /* <i> has no rule of its own: selected alone its colour is "inherit";
       composed with its paragraph, it is the paragraph's green. */
    css_select_results *alone = partial_style(ctx, i);
    color(alone ? alone->styles[CSS_PSEUDO_ELEMENT_NONE] : NULL, &tyi_own);
    css_computed_style *si = style_of(ctx, i);
    css_color ci = color(si, &tyi);
    snprintf(what, sizeof what, "inheritance: <i> alone is %s; composed, #%08x",
             tyi_own == CSS_COLOR_INHERIT ? "inherit" : "?", (unsigned)ci);
    check(alone && si && tyi_own == CSS_COLOR_INHERIT && tyi == CSS_COLOR_COLOR && ci == 0xff008000, what);

    while (n_results) css_select_results_destroy(results[--n_results]);
    css_select_ctx_destroy(ctx);
    css_stylesheet_destroy(sheet);
}

/* ---- the small libraries ---------------------------------------------------- */

static void *gif_create(int w, int h) { return calloc((size_t)w * h, 4); }
static void gif_destroy(void *b) { free(b); }
static uint8_t *gif_buffer(void *b) { return b; }
static void *bmp_cb_create(int w, int h, unsigned int state) { (void)state; return calloc((size_t)w * h, 4); }
static unsigned char *bmp_cb_buffer(void *b) { return b; }

static void test_small(void)
{
    char what[300];

    /* The public suffix list: what is registrable ("example" under co.uk). */
    const char *s1 = nspsl_getpublicsuffix("www.example.co.uk"), *s2 = nspsl_getpublicsuffix("example.com");
    snprintf(what, sizeof what, "public suffixes: www.example.co.uk -> %s, example.com -> %s", s1 ? s1 : "(none)",
             s2 ? s2 : "(none)");
    check(s1 && s2 && (!strcmp(s1, "co.uk") || !strcmp(s1, "example.co.uk")) &&
          (!strcmp(s2, "com") || !strcmp(s2, "example.com")), what);

    /* e + combining acute, composed into one é; upper case of é. */
    utf8proc_uint8_t *nfc = utf8proc_NFC((const utf8proc_uint8_t *)"Le\xcc\x81vrier");
    snprintf(what, sizeof what, "Unicode: NFC of \"Le\\u0301vrier\" is %zu bytes, toupper(U+00E9) = U+%04X",
             nfc ? strlen((char *)nfc) : 0, (unsigned)utf8proc_toupper(0xe9));
    check(nfc && !strcmp((char *)nfc, "L\xc3\xa9vrier") && utf8proc_toupper(0xe9) == 0xc9, what);
    free(nfc);

    uint8_t *out = NULL;
    size_t outlen = 0;
    nsuerror ne = nsu_base64_decode_alloc((const uint8_t *)"TGVwdE9T", 8, &out, &outlen);
    snprintf(what, sizeof what, "base64: TGVwdE9T -> \"%.*s\"", out ? (int)outlen : 0, out ? (char *)out : "");
    check(ne == NSUERROR_OK && outlen == 6 && !memcmp(out, "LeptOS", 6), what);
    free(out);

    /* A 1x1 GIF, one red pixel. */
    static const uint8_t GIF[] = {
        'G', 'I', 'F', '8', '9', 'a', 1, 0, 1, 0, 0x80, 0, 0,  /* screen 1x1, 2-colour table */
        0xff, 0, 0, 0, 0, 0,                                   /* red, black */
        0x2c, 0, 0, 0, 0, 1, 0, 1, 0, 0,                       /* image 1x1 at 0,0 */
        2, 2, 0x44, 0x01, 0,                                   /* LZW: clear, 0, end */
        0x3b };
    nsgif_bitmap_cb_vt gvt = { .create = gif_create, .destroy = gif_destroy, .get_buffer = gif_buffer };
    nsgif_t *gif = NULL;
    nsgif_bitmap_t *frame = NULL;
    nsgif_error ge = nsgif_create(&gvt, NSGIF_BITMAP_FMT_R8G8B8A8, &gif);
    if (ge == NSGIF_OK) ge = nsgif_data_scan(gif, sizeof GIF, GIF);
    if (ge == NSGIF_OK) {
        nsgif_data_complete(gif);
        ge = nsgif_frame_decode(gif, 0, &frame);
    }
    const uint8_t *px = (const uint8_t *)frame;
    const nsgif_info_t *gi = gif ? nsgif_get_info(gif) : NULL;
    snprintf(what, sizeof what, "nsgif: %ux%u, pixel %02x %02x %02x %02x (%s)", gi ? gi->width : 0,
             gi ? gi->height : 0, px ? px[0] : 0, px ? px[1] : 0, px ? px[2] : 0, px ? px[3] : 0,
             nsgif_strerror(ge));
    check(ge == NSGIF_OK && px && gi->width == 1 && px[0] == 0xff && px[1] == 0 && px[2] == 0 && px[3] == 0xff, what);
    if (gif) nsgif_destroy(gif);

    /* A 1x1 BMP, 24 bits a pixel: orange, stored blue-green-red. */
    uint8_t BMP[58] = { 'B', 'M', 58, 0, 0, 0, 0, 0, 0, 0, 54, 0, 0, 0,
                        40, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 24, 0, 0, 0, 0, 0, 4, 0, 0, 0,
                        0x13, 0x0b, 0, 0, 0x13, 0x0b, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                        0x00, 0x80, 0xff, 0 };
    bmp_bitmap_callback_vt bvt = { bmp_cb_create, gif_destroy, bmp_cb_buffer };
    bmp_image bmp;
    bmp_result be = bmp_create(&bmp, &bvt);
    if (be == BMP_OK) be = bmp_analyse(&bmp, sizeof BMP, BMP);
    if (be == BMP_OK) be = bmp_decode(&bmp);
    px = be == BMP_OK ? (const uint8_t *)bmp.bitmap : NULL;
    snprintf(what, sizeof what, "nsbmp: %ux%u, pixel %02x %02x %02x %02x", be == BMP_OK ? bmp.width : 0,
             be == BMP_OK ? bmp.height : 0, px ? px[0] : 0, px ? px[1] : 0, px ? px[2] : 0, px ? px[3] : 0);
    check(px && bmp.width == 1 && px[0] == 0xff && px[1] == 0x80 && px[2] == 0 && px[3] == 0xff, what);
    bmp_finalise(&bmp);
}

int main(void)
{
    dom_document *doc = test_dom();
    if (doc) {
        test_css(doc);
        dom_node_unref(doc);
    }
    test_small();
    if (!failures) printf("nslibtest: all checks passed\n");
    return failures ? 1 : 0;
}
