/*
 * tree.c - iCalendar (RFC 5545) and vCard (RFC 6350, and the older 2.1 of
 * many telephones) as trees: lines, folded ones put together, with their
 * parameters. What we do not know is kept and written again.
 */
#include <ctype.h>

#include "pim_in.h"

#define MOST_DEPTH 12

void put(struct buf *b, const char *s, size_t n)
{
    if (b->failed)
        return;
    if (b->n + n + 1 > b->cap) {
        size_t cap = (b->n + n + 1) * 2;
        char *p = realloc(b->s, cap);
        if (!p) {
            b->failed = 1;
            return;
        }
        b->s = p;
        b->cap = cap;
    }
    memcpy(b->s + b->n, s, n);
    b->n += n;
    b->s[b->n] = 0;
}

void puts_(struct buf *b, const char *s) { put(b, s, strlen(s)); }

void putf(struct buf *b, const char *fmt, ...)
{
    char t[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(t, sizeof t, fmt, ap);
    va_end(ap);
    put(b, t, n < 0 ? 0 : (size_t)n < sizeof t ? (size_t)n : sizeof t - 1);
}

char *take(struct buf *b)
{
    if (!b->s) put(b, "", 0);
    if (b->failed) {
        free(b->s);
        b->s = NULL;
    }
    return b->s;
}

static char *dup_n(const char *s, size_t n)
{
    char *p = malloc(n + 1);
    if (p) {
        memcpy(p, s, n);
        p[n] = 0;
    }
    return p;
}

static char *upper(char *s)
{
    for (char *p = s; p && *p; p++) *p = (char)toupper((unsigned char)*p);
    return s;
}

/* ---- Properties ---------------------------------------------------------------- */

static void prop_free(PimProp *p)
{
    if (!p)
        return;
    for (int i = 0; i < p->nparams * 2; i++) free(p->params[i]);
    free(p->params);
    free(p->name);
    free(p->group);
    free(p->value);
    free(p);
}

static int add_param(PimProp *p, char *name, char *value)
{
    char **q = name && value ? realloc(p->params, (size_t)(p->nparams + 1) * 2 * sizeof *q) : NULL;
    if (!q) {
        free(name);
        free(value);
        return -1;
    }
    p->params = q;
    q[p->nparams * 2] = upper(name);
    q[p->nparams * 2 + 1] = value;
    p->nparams++;
    return 0;
}

static PimProp *append(PimNode *n, PimProp *p)
{
    PimProp **at = &n->props;
    while (*at) at = &(*at)->next;
    return *at = p;
}

/* RFC 6868 in a parameter: ^n a line end, ^' a quote, ^^ one ^. */
static void unhat(char *s)
{
    char *o = s;
    for (; *s; s++) {
        if (*s == '^' && s[1] == 'n') *o++ = '\n', s++;
        else if (*s == '^' && s[1] == '\'') *o++ = '"', s++;
        else if (*s == '^' && s[1] == '^') *o++ = '^', s++;
        else *o++ = *s;
    }
    *o = 0;
}

static int hex(int c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; }

/* vCard 2.1's quoted-printable: undone, and its line ends and backslashes
   written as later versions do. */
static char *from_quoted(const char *s, int latin1)
{
    struct buf b = { 0 };
    for (; *s; s++) {
        int c = (unsigned char)*s;
        if (c == '=' && hex(s[1]) >= 0 && hex(s[2]) >= 0) {
            c = hex(s[1]) * 16 + hex(s[2]);
            s += 2;
        }
        if (c == '\n') puts_(&b, "\\n");
        else if (c == ',') puts_(&b, "\\,");
        else if (c >= 0x80 && latin1) {
            char u[2] = { (char)(0xC0 | c >> 6), (char)(0x80 | (c & 63)) };
            put(&b, u, 2);
        } else if (c && c != '\r') {
            char k = (char)c;
            put(&b, &k, 1);
        }
    }
    return take(&b);
}

/* One whole line. NULL: it is none, or no memory. */
static PimProp *parse_line(const char *s, size_t n)
{
    const char *end = s + n, *p = s;
    while (p < end && (isalnum((unsigned char)*p) || *p == '-' || *p == '_' || *p == '.')) p++;
    if (p == s || p == end || (*p != ':' && *p != ';'))
        return NULL;
    PimProp *r = calloc(1, sizeof *r);
    if (!r)
        return NULL;
    const char *dot = memchr(s, '.', (size_t)(p - s));
    if (dot) r->group = dup_n(s, (size_t)(dot - s));
    r->name = upper(dot ? dup_n(dot + 1, (size_t)(p - dot - 1)) : dup_n(s, (size_t)(p - s)));
    while (p < end && *p == ';') {
        const char *a = ++p;
        while (p < end && *p != '=' && *p != ';' && *p != ':') p++;
        size_t an = (size_t)(p - a);
        if (p >= end || *p != '=') {            /* 2.1: TEL;HOME:... */
            if (an) {
                int enc = an == 16 && !strncasecmp(a, "QUOTED-PRINTABLE", 16);
                add_param(r, dup_n(enc ? "ENCODING" : "TYPE", enc ? 8 : 4), dup_n(a, an));
            }
            continue;
        }
        struct buf v = { 0 };
        for (p++; p < end && *p != ';' && *p != ':'; p++) {
            if (*p != '"') {
                put(&v, p, 1);
                continue;
            }
            const char *q = memchr(p + 1, '"', (size_t)(end - p - 1));
            if (!q)
                break;
            put(&v, p + 1, (size_t)(q - p - 1));
            p = q;
        }
        if (p < end && *p == '"') p = end;      /* never closed */
        char *val = take(&v);
        if (val) unhat(val);
        add_param(r, dup_n(a, an), val);
    }
    if (p < end && *p == ':') r->value = dup_n(p + 1, (size_t)(end - p - 1));
    if (r->value && !strcasecmp(pim_param(r, "ENCODING"), "QUOTED-PRINTABLE")) {
        const char *cs = pim_param(r, "CHARSET");
        char *v = from_quoted(r->value, *cs && strcasecmp(cs, "UTF-8") != 0);
        free(r->value);
        r->value = v;
        pim_set_param(r, "ENCODING", NULL);
        pim_set_param(r, "CHARSET", NULL);
    }
    if (!r->name || !*r->name || !r->value) {
        prop_free(r);
        return NULL;
    }
    return r;
}

PimNode *pim_parse(const char *s, size_t n)
{
    PimNode *root = pim_new(NULL, ""), *at = root;
    int depth = 0, skip = 0;
    if (!root)
        return NULL;
    if (n >= 3 && !memcmp(s, "\xEF\xBB\xBF", 3)) s += 3, n -= 3;
    const char *end = s + n;
    struct buf line = { 0 };
    while (s < end) {
        line.n = 0;
        int quoted = 0;
        for (;;) {                              /* a line, and those folded onto it */
            const char *e = memchr(s, '\n', (size_t)(end - s));
            size_t len = (size_t)((e ? e : end) - s);
            while (len && s[len - 1] == '\r') len--;
            put(&line, s, len);
            s = e ? e + 1 : end;
            if (s < end && (*s == ' ' || *s == '\t')) s++;
            else if (line.n && line.s[line.n - 1] == '=' && (quoted || strcasestr(line.s, "QUOTED-PRINTABLE"))) {
                quoted = 1;                     /* 2.1's own way */
                line.n--;
            } else break;
            if (s >= end)
                break;
        }
        PimProp *p = line.failed || !line.n ? NULL : parse_line(line.s, line.n);
        if (!p)
            continue;
        int begin = !strcmp(p->name, "BEGIN"), over = !strcmp(p->name, "END");
        if (begin || over) {
            char *v = p->value;
            while (*v && isspace((unsigned char)v[strlen(v) - 1])) v[strlen(v) - 1] = 0;
            if (begin) {
                PimNode *c = skip || depth >= MOST_DEPTH ? NULL : pim_new(at, v);
                if (c) {
                    at = c;
                    depth++;
                } else skip++;
            } else if (skip) skip--;
            else {                              /* up to the one it ends */
                PimNode *u = at;
                int up = 1;
                while (u != root && strcasecmp(u->name, v)) u = u->parent, up++;
                if (u != root) {
                    at = u->parent;
                    depth -= up;
                }
            }
            prop_free(p);
        } else if (skip || at == root) prop_free(p);
        else append(at, p);
    }
    free(line.s);
    return root;
}

/* A line, folded: at most 75 bytes, never within a character. */
static void put_folded(struct buf *out, const char *s, size_t n)
{
    size_t room = 75;
    while (n > room) {
        size_t k = room;
        while (k > 1 && ((unsigned char)s[k] & 0xC0) == 0x80) k--;
        put(out, s, k);
        puts_(out, "\r\n ");
        s += k;
        n -= k;
        room = 74;
    }
    put(out, s, n);
    puts_(out, "\r\n");
}

static void write_prop(struct buf *out, const PimProp *p)
{
    struct buf l = { 0 };
    if (p->group) putf(&l, "%.60s.", p->group);
    puts_(&l, p->name);
    for (int i = 0; i < p->nparams; i++) {
        const char *v = p->params[i * 2 + 1];
        int q = strpbrk(v, ":;") != NULL || (strchr(v, ',') && strcmp(p->params[i * 2], "TYPE"));
        puts_(&l, ";");
        puts_(&l, p->params[i * 2]);
        puts_(&l, q ? "=\"" : "=");
        for (; *v; v++) {
            if (*v == '\n') puts_(&l, "^n");
            else if (*v == '"') puts_(&l, "^'");
            else if (*v == '^') puts_(&l, "^^");
            else put(&l, v, 1);
        }
        if (q) puts_(&l, "\"");
    }
    puts_(&l, ":");
    for (const char *v = p->value; *v; v++)     /* a line end would begin a line of its own */
        if (*v == '\n') puts_(&l, "\\n");
        else if (*v != '\r') put(&l, v, 1);
    if (l.failed) out->failed = 1;
    else put_folded(out, l.s, l.n);
    free(l.s);
}

static void write_node(struct buf *out, const PimNode *n)
{
    if (*n->name) putf(out, "BEGIN:%.200s\r\n", n->name);
    for (const PimProp *p = n->props; p; p = p->next) write_prop(out, p);
    for (const PimNode *c = n->child; c; c = c->next) write_node(out, c);
    if (*n->name) putf(out, "END:%.200s\r\n", n->name);
}

char *pim_write(const PimNode *n, size_t *size)
{
    struct buf b = { 0 };
    write_node(&b, n);
    char *s = take(&b);
    if (size) *size = s ? b.n : 0;
    return s;
}

/* ---- Nodes ------------------------------------------------------------------------ */

static void unlink_node(PimNode *n)
{
    if (!n->parent)
        return;
    PimNode **at = &n->parent->child;
    while (*at && *at != n) at = &(*at)->next;
    if (*at) *at = n->next;
    n->parent = n->next = NULL;
}

void pim_adopt(PimNode *parent, PimNode *n)
{
    unlink_node(n);
    PimNode **at = &parent->child;
    while (*at) at = &(*at)->next;
    *at = n;
    n->parent = parent;
}

PimNode *pim_new(PimNode *parent, const char *name)
{
    PimNode *n = calloc(1, sizeof *n);
    if (!n || !(n->name = upper(strdup(name)))) {
        free(n);
        return NULL;
    }
    if (parent) pim_adopt(parent, n);
    return n;
}

void pim_free(PimNode *n)
{
    if (!n)
        return;
    unlink_node(n);
    while (n->child) pim_free(n->child);
    while (n->props) {
        PimProp *p = n->props;
        n->props = p->next;
        prop_free(p);
    }
    free(n->name);
    free(n);
}

PimNode *pim_copy(const PimNode *n)
{
    PimNode *c = pim_new(NULL, n->name);
    int bad = !c;
    for (const PimProp *p = n->props; p && !bad; p = p->next) {
        PimProp *q = pim_add(c, p->name, p->value);
        if (!q || (p->group && !(q->group = strdup(p->group)))) bad = 1;
        for (int i = 0; i < p->nparams && !bad; i++) bad = add_param(q, strdup(p->params[i * 2]), strdup(p->params[i * 2 + 1])) != 0;
    }
    for (const PimNode *k = n->child; k && !bad; k = k->next) {
        PimNode *q = pim_copy(k);
        if (q) pim_adopt(c, q);
        else bad = 1;
    }
    if (bad) {
        pim_free(c);
        return NULL;
    }
    return c;
}

PimNode *pim_child(const PimNode *n, const char *name)
{
    PimNode *c = n ? n->child : NULL;
    while (c && strcmp(c->name, name)) c = c->next;
    return c;
}

PimNode *pim_next(const PimNode *n, const char *name)
{
    PimNode *c = n ? n->next : NULL;
    while (c && strcmp(c->name, name)) c = c->next;
    return c;
}

PimProp *pim_prop(const PimNode *n, const char *name)
{
    PimProp *p = n ? n->props : NULL;
    while (p && strcmp(p->name, name)) p = p->next;
    return p;
}

PimProp *pim_prop_next(const PimProp *p)
{
    PimProp *q = p->next;
    while (q && strcmp(q->name, p->name)) q = q->next;
    return q;
}

const char *pim_value(const PimNode *n, const char *name)
{
    const PimProp *p = pim_prop(n, name);
    return p ? p->value : "";
}

const char *pim_param(const PimProp *p, const char *name)
{
    for (int i = 0; p && i < p->nparams; i++)
        if (!strcmp(p->params[i * 2], name)) return p->params[i * 2 + 1];
    return "";
}

int pim_has_type(const PimProp *p, const char *type)
{
    size_t n = strlen(type);
    for (int i = 0; p && i < p->nparams; i++) {
        if (strcmp(p->params[i * 2], "TYPE")) continue;
        for (const char *s = p->params[i * 2 + 1]; *s; ) {
            size_t k = strcspn(s, ",");
            if (k == n && !strncasecmp(s, type, n)) return 1;
            s += k + (s[k] == ',');
        }
    }
    return 0;
}

/* From..the next `stop` that has no backslash before it, as text. */
static char *unescape(const char *s, int stop)
{
    struct buf b = { 0 };
    for (; *s && *s != stop; s++) {
        if (*s != '\\' || !s[1]) put(&b, s, 1);
        else {
            s++;
            put(&b, *s == 'n' || *s == 'N' ? "\n" : s, 1);
        }
    }
    return take(&b);
}

char *pim_text(const PimProp *p) { return unescape(p ? p->value : "", 0); }
char *pim_text_of(const PimNode *n, const char *name) { return pim_text(pim_prop(n, name)); }

char *pim_field(const PimProp *p, int i)
{
    const char *s = p ? p->value : "";
    while (i > 0 && *s) {
        if (*s == '\\' && s[1]) s++;
        else if (*s == ';') i--;
        s++;
    }
    return unescape(i ? "" : s, ';');
}

char *pim_escape(const char *s)
{
    struct buf b = { 0 };
    for (; *s; s++) {
        if (*s == '\n') puts_(&b, "\\n");
        else if (*s == '\\' || *s == ';' || *s == ',') {
            puts_(&b, "\\");
            put(&b, s, 1);
        } else if ((unsigned char)*s >= 0x20 || *s == '\t') put(&b, s, 1);
    }
    return take(&b);
}

/* ---- Changing ------------------------------------------------------------------------ */

PimProp *pim_add(PimNode *n, const char *name, const char *value)
{
    PimProp *p = n ? calloc(1, sizeof *p) : NULL;
    if (!p)
        return NULL;
    p->name = upper(strdup(name));
    p->value = strdup(value);
    if (!p->name || !p->value) {
        prop_free(p);
        return NULL;
    }
    return append(n, p);
}

void pim_remove(PimNode *n, PimProp *p)
{
    PimProp **at = &n->props;
    while (*at && *at != p) at = &(*at)->next;
    if (*at) {
        *at = p->next;
        prop_free(p);
    }
}

PimProp *pim_set(PimNode *n, const char *name, const char *value)
{
    PimProp *p = pim_prop(n, name), *q;
    if (p && value) {
        while ((q = pim_prop_next(p))) pim_remove(n, q);
        char *v = strdup(value);
        if (!v)
            return NULL;
        free(p->value);
        p->value = v;
        return p;
    }
    while ((p = pim_prop(n, name))) pim_remove(n, p);
    return value ? pim_add(n, name, value) : NULL;
}

PimProp *pim_set_text(PimNode *n, const char *name, const char *text)
{
    char *v = text && *text ? pim_escape(text) : NULL;
    PimProp *p = pim_set(n, name, v);
    free(v);
    return p;
}

PimProp *pim_add_text(PimNode *n, const char *name, const char *text)
{
    char *v = pim_escape(text);
    PimProp *p = v ? pim_add(n, name, v) : NULL;
    free(v);
    return p;
}

void pim_set_param(PimProp *p, const char *name, const char *value)
{
    if (!p)
        return;
    int k = 0;
    for (int i = 0; i < p->nparams; i++) {
        if (!strcmp(p->params[i * 2], name)) {
            free(p->params[i * 2]);
            free(p->params[i * 2 + 1]);
            continue;
        }
        p->params[k * 2] = p->params[i * 2];
        p->params[k * 2 + 1] = p->params[i * 2 + 1];
        k++;
    }
    p->nparams = k;
    if (value) add_param(p, strdup(name), strdup(value));
}
