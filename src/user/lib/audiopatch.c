/*
 * audiopatch.c - the user's sound links, remembered (see audiopatch.h).
 *
 * It calls nothing, not even the string functions: the tray (a native
 * program), the patch window (a POSIX one) and the build machine all
 * compile it as it is.
 */

#include "audiopatch.h"

static int same(const char *a, const char *b)
{
    while (*a && *a == *b)
        a++, b++;
    return *a == *b;
}

static void copy_name(char *to, const char *from)
{
    uint32_t i = 0;
    for (; i + 1 < AUDIO_NAME_MAX && from[i]; i++)
        to[i] = from[i];
    for (; i < AUDIO_NAME_MAX; i++)
        to[i] = 0;
}

/* ---- Nodes and names ----------------------------------------------------- */

static const struct audio_graph_node *node_by_id(const struct audio_graph *g, uint32_t id)
{
    for (uint32_t i = 0; i < g->nodes; i++)
        if (g->node[i].id == id)
            return &g->node[i];
    return 0;
}

/* Of audiod's own nodes only the card has inputs. */
static int is_card(const struct audio_graph_node *n)
{
    return n->uid == AUDIO_SYSTEM && n->ins;
}

static const char *name_of(const struct audio_graph_node *n)
{
    return is_card(n) ? AUDIO_PATCH_CARD : n->name;
}

/* The first node of that name. */
static const struct audio_graph_node *node_by_name(const struct audio_graph *g, const char *name)
{
    for (uint32_t i = 0; i < g->nodes; i++)
        if (same(name_of(&g->node[i]), name))
            return &g->node[i];
    return 0;
}

/* ---- The file's text ----------------------------------------------------- */

/* A name up to ':' at *s. 1, and *s after the ':', or 0. */
static int read_name(const char **s, const char *end, char *name)
{
    uint32_t n = 0;
    while (*s < end && **s != ':') {
        if (n + 1 >= AUDIO_NAME_MAX)
            return 0;
        name[n++] = *(*s)++;
    }
    if (*s == end || !n)
        return 0;
    (*s)++;
    for (; n < AUDIO_NAME_MAX; n++)
        name[n] = 0;
    return 1;
}

/* A port, 0..AUDIO_PORTS_MAX - 1, up to `stop` or the line's end. */
static int read_port(const char **s, const char *end, int last, uint32_t *port)
{
    uint32_t v = 0;
    const char *start = *s;
    while (*s < end && **s >= '0' && **s <= '9' && v <= AUDIO_PORTS_MAX)
        v = v * 10 + (uint32_t)(*(*s)++ - '0');
    if (*s == start || v >= AUDIO_PORTS_MAX)
        return 0;
    *port = v;
    if (last)
        return *s == end;
    return *s < end && *(*s)++ == ':';
}

static int has(const struct audio_patch *p, const struct audio_patch_link *l)
{
    for (uint32_t i = 0; i < p->count; i++) {
        const struct audio_patch_link *q = &p->link[i];
        if (q->out == l->out && q->in == l->in && same(q->from, l->from) && same(q->to, l->to))
            return 1;
    }
    return 0;
}

static void put(struct audio_patch *p, const struct audio_patch_link *l)
{
    if (p->count < AUDIO_LINKS_MAX && !has(p, l))
        p->link[p->count++] = *l;
}

void audio_patch_read(struct audio_patch *p, const char *text, size_t length)
{
    const char *s = text, *all = text + length;
    p->count = 0;
    while (s < all) {
        const char *end = s, *next;
        while (end < all && *end != '\n')
            end++;
        next = end < all ? end + 1 : end;
        if (end > s && end[-1] == '\r')
            end--;
        const char *key = "link=";
        while (*key && s < end && *s == *key)
            s++, key++;
        struct audio_patch_link l;
        if (!*key && read_name(&s, end, l.from) && read_port(&s, end, 0, &l.out) &&
            read_name(&s, end, l.to) && read_port(&s, end, 1, &l.in))
            put(p, &l);
        s = next;
    }
}

/* s after what is in text already; `at` moves on even if there is no room,
   so the caller sees that. */
static void add_text(char *text, size_t size, size_t *at, const char *s)
{
    for (; *s; s++, (*at)++)
        if (*at < size)
            text[*at] = *s;
}

static void add_number(char *text, size_t size, size_t *at, uint32_t v)
{
    char digits[11];
    int n = 10;
    digits[n] = 0;
    do
        digits[--n] = (char)('0' + v % 10);
    while (v /= 10);
    add_text(text, size, at, digits + n);
}

size_t audio_patch_write(const struct audio_patch *p, char *text, size_t size)
{
    size_t at = 0, whole;
    add_text(text, size, &at, "# Sound links made by hand (written by the patch window).\n");
    whole = at < size ? at : 0;
    for (uint32_t i = 0; i < p->count && at < size; i++) {
        const struct audio_patch_link *l = &p->link[i];
        add_text(text, size, &at, "link=");
        add_text(text, size, &at, l->from);
        add_text(text, size, &at, ":");
        add_number(text, size, &at, l->out);
        add_text(text, size, &at, ":");
        add_text(text, size, &at, l->to);
        add_text(text, size, &at, ":");
        add_number(text, size, &at, l->in);
        add_text(text, size, &at, "\n");
        if (at < size)
            whole = at;
    }
    if (size)
        text[whole] = 0;
    return whole;
}

/* ---- Remembering --------------------------------------------------------- */

int audio_patch_remember(struct audio_patch *p, const struct audio_graph *g, uint32_t to, uint32_t in)
{
    const struct audio_graph_node *t = node_by_id(g, to);
    if (!t || !t->outs)
        return 0;

    /* What it heard: gone, unless its program is not running. */
    int changed = 0;
    uint32_t kept = 0;
    for (uint32_t i = 0; i < p->count; i++) {
        struct audio_patch_link l = p->link[i];
        const struct audio_graph_node *f = node_by_name(g, l.from);
        int now = !f;
        for (uint32_t k = 0; f && k < g->links; k++)
            now |= g->link[k].from == f->id && g->link[k].out == l.out && g->link[k].to == to &&
                   g->link[k].in == in;
        if (l.in == in && same(l.to, name_of(t)) && !now)
            changed = 1;
        else
            p->link[kept++] = l;
    }
    p->count = kept;

    /* What it hears. */
    for (uint32_t k = 0; k < g->links; k++) {
        const struct audio_graph_node *f = node_by_id(g, g->link[k].from);
        if (g->link[k].to != to || g->link[k].in != in || !f)
            continue;
        struct audio_patch_link l = { .out = g->link[k].out, .in = in };
        copy_name(l.from, name_of(f));
        copy_name(l.to, name_of(t));
        uint32_t before = p->count;
        put(p, &l);
        changed |= p->count != before;
    }
    return changed;
}

/* ---- Linking again ------------------------------------------------------- */

static int is_new(uint32_t id, const uint32_t *known, uint32_t count)
{
    for (uint32_t i = 0; i < count; i++)
        if (known[i] == id)
            return 0;
    return 1;
}

void audio_patch_plan(const struct audio_patch *p, const struct audio_graph *g,
                      const uint32_t *known, uint32_t known_count,
                      struct audio_graph_link *add, uint32_t *adds,
                      struct audio_graph_link *cut, uint32_t *cuts)
{
    /* The remembered links whose nodes are both here. */
    struct { struct audio_graph_link l; int fresh; } want[AUDIO_LINKS_MAX];
    uint32_t wants = 0;
    *adds = *cuts = 0;
    for (uint32_t i = 0; i < p->count; i++) {
        const struct audio_graph_node *f = node_by_name(g, p->link[i].from);
        const struct audio_graph_node *t = node_by_name(g, p->link[i].to);
        if (!f || !t || p->link[i].out >= f->outs || p->link[i].in >= t->ins)
            continue;
        want[wants].l = (struct audio_graph_link){ f->id, p->link[i].out, t->id, p->link[i].in };
        want[wants++].fresh = is_new(f->id, known, known_count) || is_new(t->id, known, known_count);
    }

    for (uint32_t i = 0; i < wants; i++) {
        int there = 0;
        for (uint32_t k = 0; k < g->links; k++)
            there |= g->link[k].from == want[i].l.from && g->link[k].out == want[i].l.out &&
                     g->link[k].to == want[i].l.to && g->link[k].in == want[i].l.in;
        if (want[i].fresh && !there)
            add[(*adds)++] = want[i].l;
    }

    for (uint32_t k = 0; k < g->links; k++) {
        const struct audio_graph_node *f = node_by_id(g, g->link[k].from);
        int touched = 0, wanted = 0;
        for (uint32_t i = 0; i < wants; i++) {
            if (want[i].l.to != g->link[k].to || want[i].l.in != g->link[k].in)
                continue;
            touched |= want[i].fresh;
            wanted |= want[i].l.from == g->link[k].from && want[i].l.out == g->link[k].out;
        }
        if (f && f->uid == AUDIO_SYSTEM && touched && !wanted)
            cut[(*cuts)++] = g->link[k];
    }
}
