/*
 * xml.c - a small in-place XML parser (see xml.h for what it accepts).
 *
 * The parser walks the buffer once with a cursor. Every string it hands out
 * points into the buffer and is 0-terminated there; writing that 0 can
 * overwrite the character right after the string (a '>' or '<'), so where
 * that matters the character is remembered before it is overwritten.
 * Decoding an entity always makes the text shorter, so it is done in place.
 */
#include "xml.h"

struct parser {
    char *p, *end;
    int line;
    unsigned char *arena;
    size_t used, size;
    struct xml_err *err;
};

int xml_eq(const char *a, const char *b)
{
    if (!a || !b)
        return 0;
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

static void fail(struct parser *ps, const char *msg)
{
    if (ps->err->msg[0])
        return;                             /* keep the first error */
    ps->err->line = ps->line;
    size_t i = 0;
    for (; msg[i] && i < sizeof ps->err->msg - 1; i++)
        ps->err->msg[i] = msg[i];
    ps->err->msg[i] = '\0';
}

/* Like fail, with one string spliced in: "unknown entity '&foo;'". */
static void fail2(struct parser *ps, const char *a, const char *b, const char *c)
{
    char m[160];
    size_t o = 0;
    for (const char *s = a; *s && o < sizeof m - 1; s++) m[o++] = *s;
    for (const char *s = b; *s && o < sizeof m - 1; s++) m[o++] = *s;
    for (const char *s = c; *s && o < sizeof m - 1; s++) m[o++] = *s;
    m[o] = '\0';
    fail(ps, m);
}

static void *alloc(struct parser *ps, size_t n)
{
    n = (n + 7) & ~(size_t)7;
    if (ps->used + n > ps->size) {
        fail(ps, "the form is too big (out of parser memory)");
        return 0;
    }
    void *r = ps->arena + ps->used;
    ps->used += n;
    unsigned char *z = r;
    for (size_t i = 0; i < n; i++) z[i] = 0;
    return r;
}

static int at_end(struct parser *ps) { return ps->p >= ps->end; }

static void adv(struct parser *ps)
{
    if (*ps->p == '\n') ps->line++;
    ps->p++;
}

static int is_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

static int is_name(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
           c == '_' || c == '-' || c == '.' || c == ':';
}

static void skip_space(struct parser *ps)
{
    while (!at_end(ps) && is_space(*ps->p)) adv(ps);
}

/* Does the input continue with `s`? */
static int looking_at(struct parser *ps, const char *s)
{
    const char *q = ps->p;
    for (; *s; s++, q++)
        if (q >= ps->end || *q != *s)
            return 0;
    return 1;
}

/* Skip to just past `s`; 0 if it never comes. */
static int skip_past(struct parser *ps, const char *s)
{
    while (!at_end(ps)) {
        if (looking_at(ps, s)) {
            for (const char *q = s; *q; q++) adv(ps);
            return 1;
        }
        adv(ps);
    }
    return 0;
}

/* Write code point `cp` as UTF-8 at *o. */
static void put_utf8(char **o, unsigned long cp)
{
    char *d = *o;
    if (cp < 0x80) { *d++ = (char)cp; }
    else if (cp < 0x800) { *d++ = (char)(0xC0 | (cp >> 6)); *d++ = (char)(0x80 | (cp & 0x3F)); }
    else if (cp < 0x10000) {
        *d++ = (char)(0xE0 | (cp >> 12)); *d++ = (char)(0x80 | ((cp >> 6) & 0x3F));
        *d++ = (char)(0x80 | (cp & 0x3F));
    } else {
        *d++ = (char)(0xF0 | (cp >> 18)); *d++ = (char)(0x80 | ((cp >> 12) & 0x3F));
        *d++ = (char)(0x80 | ((cp >> 6) & 0x3F)); *d++ = (char)(0x80 | (cp & 0x3F));
    }
    *o = d;
}

/* Decode the entities of s[0..n) in place and 0-terminate it. */
static int decode(struct parser *ps, char *s, size_t n)
{
    char *o = s, *e = s + n;
    for (char *i = s; i < e; ) {
        if (*i != '&') { *o++ = *i++; continue; }
        char *semi = i + 1;
        while (semi < e && *semi != ';' && semi - i < 12) semi++;
        if (semi >= e || *semi != ';') { fail(ps, "a '&' that does not start an entity (write &amp;)"); return 0; }
        char *nm = i + 1;
        size_t nl = (size_t)(semi - nm);
        if (nl == 2 && nm[0] == 'l' && nm[1] == 't') *o++ = '<';
        else if (nl == 2 && nm[0] == 'g' && nm[1] == 't') *o++ = '>';
        else if (nl == 3 && nm[0] == 'a' && nm[1] == 'm' && nm[2] == 'p') *o++ = '&';
        else if (nl == 4 && nm[0] == 'q' && nm[1] == 'u' && nm[2] == 'o' && nm[3] == 't') *o++ = '"';
        else if (nl == 4 && nm[0] == 'a' && nm[1] == 'p' && nm[2] == 'o' && nm[3] == 's') *o++ = '\'';
        else if (nl >= 2 && nm[0] == '#') {
            unsigned long cp = 0;
            int hex = (nm[1] == 'x' || nm[1] == 'X'), digits = 0;
            for (char *d = nm + 1 + hex; d < semi; d++, digits++) {
                char c = *d;
                int v = (c >= '0' && c <= '9') ? c - '0'
                      : hex && (c >= 'a' && c <= 'f') ? c - 'a' + 10
                      : hex && (c >= 'A' && c <= 'F') ? c - 'A' + 10 : -1;
                if (v < 0) { fail(ps, "a bad character reference (&#...;)"); return 0; }
                cp = cp * (hex ? 16 : 10) + (unsigned long)v;
            }
            if (!digits || cp == 0 || cp > 0x10FFFF) { fail(ps, "a bad character reference (&#...;)"); return 0; }
            put_utf8(&o, cp);
        } else {
            char save = *semi; *semi = '\0';
            fail2(ps, "unknown entity '&", nm, ";'");
            *semi = save;
            return 0;
        }
        i = semi + 1;
    }
    *o = '\0';
    return 1;
}

static int only_space(const char *s)
{
    for (; *s; s++)
        if (!is_space(*s))
            return 0;
    return 1;
}

/* Parse the attributes of a start tag, up to (not past) '>' or "/>". */
static int parse_attrs(struct parser *ps, struct xml_node *n)
{
    struct xml_attr **tail = &n->attrs;
    for (;;) {
        skip_space(ps);
        if (at_end(ps)) { fail(ps, "the file ends inside a tag"); return 0; }
        if (*ps->p == '>' || *ps->p == '/')
            return 1;
        if (!is_name(*ps->p)) { fail(ps, "a bad character in a tag"); return 0; }
        char *nm = ps->p;
        while (!at_end(ps) && is_name(*ps->p)) adv(ps);
        char *nm_end = ps->p;
        skip_space(ps);
        if (at_end(ps) || *ps->p != '=') { fail(ps, "an attribute without '=' and a value"); return 0; }
        adv(ps);
        skip_space(ps);
        if (at_end(ps) || (*ps->p != '"' && *ps->p != '\'')) { fail(ps, "an attribute value must be quoted"); return 0; }
        char q = *ps->p;
        adv(ps);
        char *v = ps->p;
        while (!at_end(ps) && *ps->p != q) {
            if (*ps->p == '<') { fail(ps, "a '<' inside an attribute value"); return 0; }
            adv(ps);
        }
        if (at_end(ps)) { fail(ps, "an attribute value is not closed"); return 0; }
        char *v_end = ps->p;
        adv(ps);                            /* past the closing quote */
        *nm_end = '\0';                     /* '=', a space or the name end: all consumed */
        if (!decode(ps, v, (size_t)(v_end - v)))
            return 0;
        struct xml_attr *a = alloc(ps, sizeof *a);
        if (!a) return 0;
        a->name = nm;
        a->value = v;
        *tail = a;
        tail = &a->next;
    }
}

struct xml_node *xml_parse(char *buf, size_t len, void *arena, size_t arena_size,
                           struct xml_err *err)
{
    struct parser ps = { buf, buf + len, 1, arena, 0, arena_size, err };
    err->line = 0;
    err->msg[0] = '\0';

    struct xml_node *root = 0, *cur = 0;
    char *text = 0;                         /* the text run being collected */

    while (!at_end(&ps)) {
        if (*ps.p != '<') {                 /* text */
            if (!text) text = ps.p;
            adv(&ps);
            continue;
        }
        /* A '<'. First close the text run before it (it ends here). */
        char *lt = ps.p;
        if (text) {
            if (!cur) {
                *lt = '\0';
                if (!only_space(text)) { fail(&ps, "text outside the root element"); return 0; }
                *lt = '<';
            } else {
                /* Decode into place; the 0 may land on this '<', which we have
                   already seen, so carry on as if it were still there. */
                if (!decode(&ps, text, (size_t)(lt - text))) return 0;
                if (!cur->first && (!cur->text || only_space(cur->text) || !*cur->text))
                    cur->text = text;
            }
            text = 0;
        }
        adv(&ps);                           /* past '<' (it may now be a 0) */
        if (at_end(&ps)) { fail(&ps, "the file ends after '<'"); return 0; }

        if (looking_at(&ps, "!--")) {       /* comment */
            if (!skip_past(&ps, "-->")) { fail(&ps, "a comment is not closed"); return 0; }
            continue;
        }
        if (*ps.p == '!') {
            fail(&ps, looking_at(&ps, "![CDATA[") ? "CDATA sections are not supported"
                                                  : "DOCTYPE declarations are not supported");
            return 0;
        }
        if (*ps.p == '?') {                 /* only the <?xml ...?> declaration */
            if (!looking_at(&ps, "?xml") || root) { fail(&ps, "processing instructions are not supported"); return 0; }
            if (!skip_past(&ps, "?>")) { fail(&ps, "the <?xml ...?> declaration is not closed"); return 0; }
            continue;
        }
        if (*ps.p == '/') {                 /* end tag */
            adv(&ps);
            char *nm = ps.p;
            while (!at_end(&ps) && is_name(*ps.p)) adv(&ps);
            char *nm_end = ps.p;
            skip_space(&ps);
            if (at_end(&ps) || *ps.p != '>') { fail(&ps, "a bad end tag"); return 0; }
            adv(&ps);
            *nm_end = '\0';
            if (!cur || !xml_eq(nm, cur->name)) {
                fail2(&ps, "</", nm, cur ? "> does not match the open tag" : "> without an open tag");
                return 0;
            }
            if (!cur->text) cur->text = "";
            cur = cur->parent;
            continue;
        }

        /* start tag */
        if (!is_name(*ps.p)) { fail(&ps, "a bad tag name"); return 0; }
        if (root && !cur) { fail(&ps, "more than one root element"); return 0; }
        struct xml_node *n = alloc(&ps, sizeof *n);
        if (!n) return 0;
        n->line = ps.line;
        char *nm = ps.p;
        while (!at_end(&ps) && is_name(*ps.p)) adv(&ps);
        char *nm_end = ps.p;
        char after = at_end(&ps) ? '\0' : *ps.p;   /* '>', '/' or a space */
        if (after == '>' || after == '/') {
            /* The name runs right up to '>' or '/': terminating it would erase
               that character, so step over it here instead. */
            *nm_end = '\0';
            n->name = nm;
            if (after == '/') {
                adv(&ps);
                if (at_end(&ps) || *ps.p != '>') { fail(&ps, "expected '>' after '/'"); return 0; }
            }
            adv(&ps);                       /* past '>' */
        } else {
            if (!is_space(after)) { fail(&ps, "a bad character in a tag name"); return 0; }
            adv(&ps);
            *nm_end = '\0';
            n->name = nm;
            if (!parse_attrs(&ps, n)) return 0;
            after = *ps.p;
            if (after == '/') {
                adv(&ps);
                if (at_end(&ps) || *ps.p != '>') { fail(&ps, "expected '>' after '/'"); return 0; }
            }
            adv(&ps);                       /* past '>' */
        }

        n->parent = cur;
        if (cur) {
            cur->text = 0;                  /* it has a child: its text is "" */
            if (cur->last) cur->last->next = n; else cur->first = n;
            cur->last = n;
        } else {
            root = n;
        }
        if (after == '/')
            n->text = "";                   /* self-closing: done */
        else
            cur = n;
    }
    if (text && cur) { fail(&ps, "the file ends inside an element"); return 0; }
    if (cur) { fail2(&ps, "<", cur->name, "> is never closed"); return 0; }
    if (!root) { fail(&ps, "no root element"); return 0; }
    return root;
}

const char *xml_attr(const struct xml_node *n, const char *name)
{
    for (const struct xml_attr *a = n ? n->attrs : 0; a; a = a->next)
        if (xml_eq(a->name, name))
            return a->value;
    return 0;
}

struct xml_node *xml_child(const struct xml_node *n, const char *name)
{
    for (struct xml_node *c = n ? n->first : 0; c; c = c->next)
        if (!name || xml_eq(c->name, name))
            return c;
    return 0;
}

struct xml_node *xml_next(const struct xml_node *n, const char *name)
{
    for (struct xml_node *c = n ? n->next : 0; c; c = c->next)
        if (!name || xml_eq(c->name, name))
            return c;
    return 0;
}
