/*
 * sh: memory, growing strings and lists (see sh.h).
 */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sh.h"

/* Out of memory is the end of a shell: say so and stop. */
static void out_of_memory(void)
{
    fprintf(stderr, "sh: out of memory\n");
    exit(2);
}

void *xmalloc(size_t n)
{
    void *p = malloc(n ? n : 1);
    if (!p)
        out_of_memory();
    return p;
}

void *xrealloc(void *p, size_t n)
{
    p = realloc(p, n ? n : 1);
    if (!p)
        out_of_memory();
    return p;
}

char *xstrndup(const char *s, size_t n)
{
    char *d = xmalloc(n + 1);
    memcpy(d, s, n);
    d[n] = '\0';
    return d;
}

char *xstrdup(const char *s)
{
    return xstrndup(s, strlen(s));
}

/* ---- the arena ---------------------------------------------------------- */

/* Blocks of 16 KiB (or one of its own for a bigger piece), chained. */
struct block {
    struct block *next;
    size_t used, size;
    _Alignas(16) char data[];
};

static struct block *blocks;

void *ar_alloc(size_t n)
{
    n = (n + 15) & ~(size_t)15;
    if (!blocks || blocks->size - blocks->used < n) {
        size_t size = n > 16384 ? n : 16384;
        struct block *b = xmalloc(sizeof *b + size);
        b->used = 0;
        b->size = size;
        b->next = blocks;
        blocks = b;
    }
    void *p = blocks->data + blocks->used;
    blocks->used += n;
    memset(p, 0, n);
    return p;
}

char *ar_strndup(const char *s, size_t n)
{
    char *d = ar_alloc(n + 1);
    memcpy(d, s, n);
    return d;
}

struct ar_mark ar_mark(void)
{
    return (struct ar_mark){ blocks, blocks ? blocks->used : 0 };
}

/* Everything taken since the mark goes back: newer blocks are freed and
   the block that was on top is cut back to where it was. */
void ar_release(struct ar_mark m)
{
    while (blocks && blocks != (struct block *)m.block) {
        struct block *next = blocks->next;
        free(blocks);
        blocks = next;
    }
    if (blocks)
        blocks->used = m.used;
}

void ar_reset(void)
{
    ar_release((struct ar_mark){ NULL, 0 });
}

/* ---- strings and lists ---------------------------------------------------- */

static void sb_room(struct sbuf *b, size_t more)
{
    if (b->len + more + 1 > b->cap) {
        b->cap = (b->len + more + 1) * 2;
        b->s = xrealloc(b->s, b->cap);
    }
}

void sb_addn(struct sbuf *b, const char *s, size_t n)
{
    sb_room(b, n);
    memcpy(b->s + b->len, s, n);
    b->len += n;
    b->s[b->len] = '\0';
}

void sb_addc(struct sbuf *b, char c)
{
    sb_addn(b, &c, 1);
}

void sb_adds(struct sbuf *b, const char *s)
{
    sb_addn(b, s, strlen(s));
}

void sb_printf(struct sbuf *b, const char *fmt, ...)
{
    char tmp[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    if (n > 0)
        sb_addn(b, tmp, (size_t)n < sizeof tmp ? (size_t)n : sizeof tmp - 1);
}

const char *sb_str(struct sbuf *b)
{
    return b->s ? b->s : "";
}

char *sb_take(struct sbuf *b)
{
    char *s = b->s ? b->s : xstrdup("");
    b->s = NULL;
    b->len = b->cap = 0;
    return s;
}

void sb_free(struct sbuf *b)
{
    free(b->s);
    b->s = NULL;
    b->len = b->cap = 0;
}

void sl_add(struct strlist *l, char *s)
{
    if (l->n + 2 > l->cap) {
        l->cap = l->cap ? l->cap * 2 : 8;
        l->v = xrealloc(l->v, (size_t)l->cap * sizeof *l->v);
    }
    l->v[l->n++] = s;
    l->v[l->n] = NULL;
}

void sl_free(struct strlist *l)
{
    for (int i = 0; i < l->n; i++)
        free(l->v[i]);
    free(l->v);
    l->v = NULL;
    l->n = l->cap = 0;
}

void sh_quote(struct sbuf *b, const char *text)
{
    sb_addc(b, '\'');
    for (; *text; text++) {
        if (*text == '\'')
            sb_adds(b, "'\\''");        /* end the quote, a quoted ', go on */
        else
            sb_addc(b, *text);
    }
    sb_addc(b, '\'');
}
