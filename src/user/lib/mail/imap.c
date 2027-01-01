/*
 * imap.c - the mailbox's server: IMAP4rev1 (RFC 3501) with UIDPLUS, MOVE,
 * IDLE, SPECIAL-USE where the server has them.
 *
 * An answer is read whole, with its literals in place, and then taken
 * apart into a tree of lists and strings.
 */
#include <ctype.h>
#include <errno.h>
#include <time.h>

#include "mail_in.h"

#define BIGGEST (64u << 20)             /* a message bigger than this is not kept, only read past */
#define PASSED  (2000u << 20)           /* and this is no message */

struct MailImap {
    struct net *net;
    unsigned tag;
    char error[300];
    int lost, bye, too_big;
    int busy;                           /* the last NO said: not now */
    int can_move, can_idle, can_uidplus, can_special, can_plain, no_login;
    int changed;                        /* the folder is not as it was */
    MailState state;
    char selected[256];
};

struct node { enum { ATOM, STRING, LIST } kind; const char *s; size_t n; struct node *first, *next; };
struct pool { struct pool *next; int n; struct node node[200]; };

static struct node *node(struct pool **p)
{
    if (!*p || (*p)->n == 200) {
        struct pool *q = calloc(1, sizeof *q);
        if (!q)
            return NULL;
        q->next = *p;
        *p = q;
    }
    return &(*p)->node[(*p)->n++];
}
static void drain(struct pool *p) { for (struct pool *q; p; p = q) q = p->next, free(p); }

/* The line's things until its end or a ). Strings get a 0 after them. */
static struct node *parse(struct pool **pool, char **s, char *end, int depth)
{
    struct node *first = NULL, **to = &first;
    while (*s < end) {
        char *p = *s;
        if (*p == ' ' || *p == '\r' || *p == '\n') {
            ++*s;
            continue;
        }
        if (*p == ')') {
            if (depth) ++*s;
            else { ++*s; continue; }
            break;
        }
        struct node *n = node(pool);
        if (!n)
            break;
        *to = n;
        to = &n->next;
        if (*p == '(') {
            ++*s;
            n->kind = LIST;
            if (depth < 40) n->first = parse(pool, s, end, depth + 1);
        } else if (*p == '"') {
            char *w = ++p;
            n->kind = STRING;
            n->s = p;
            for (; p < end && *p != '"'; p++) {
                if (*p == '\\' && p + 1 < end) p++;
                *w++ = *p;
            }
            n->n = (size_t)(w - n->s);
            *s = p < end ? p + 1 : p;
            *w = '\0';
        } else if (*p == '{') {
            char *e;
            unsigned long k = strtoul(p + 1, &e, 10);
            while (e < end && *e != '\n') e++;
            if (e < end) e++;
            if (k > (unsigned long)(end - e)) k = (unsigned long)(end - e);
            n->kind = STRING;
            n->s = e;
            n->n = k;
            *s = e + k;                 /* (no 0: the length counts) */
        } else {
            int square = 0;             /* BODY[HEADER.FIELDS (FROM TO)] is one word */
            n->s = p;
            while (p < end && (square || !memchr(" ()\r\n", *p, 5))) {
                if (*p == '[') square++;
                if (*p == ']' && square) square--;
                p++;
            }
            n->n = (size_t)(p - n->s);
            *s = p;
        }
    }
    return first;
}

static int is(const struct node *n, const char *s) { return n && n->kind == ATOM && n->n == strlen(s) && !strncasecmp(n->s, s, n->n); }
static int starts(const struct node *n, const char *s) { return n && n->kind == ATOM && n->n >= strlen(s) && !strncasecmp(n->s, s, strlen(s)); }
static uint32_t number(const struct node *n) { return n && n->kind == ATOM && n->n && isdigit((unsigned char)*n->s) ? (uint32_t)strtoul(n->s, NULL, 10) : 0; }
static char *copy(const struct node *n)
{
    struct buf b = { 0 };
    if (n && n->s && !is(n, "NIL")) put(&b, n->s, n->n);
    return take(&b);
}

static int gone(MailImap *c, const char *why)
{
    if (!c->bye) snprintf(c->error, sizeof c->error, "%s", why);        /* (else it said why itself) */
    c->lost = 1;
    return -1;
}

/* One answer with its literals. */
static int answer(MailImap *c, struct buf *b)
{
    b->n = 0;
    for (;;) {
        long n = net_line(c->net, b);
        if (n < 0)
            return gone(c, n == -2 ? "the server's answer is too long" : "the server closed the connection");
        /* ends with {123}: that many bytes, then the line goes on */
        char *e = b->s + b->n;
        if (n < 3 || e[-1] != '}')
            return 0;
        char *d = e - 1;
        if (d[-1] == '+') d--;
        char *digits = d;
        while (digits > b->s && isdigit((unsigned char)digits[-1])) digits--;
        if (digits == d || digits == b->s || digits[-1] != '{' || d - digits > 10)
            return 0;
        unsigned long k = strtoul(digits, NULL, 10);
        if (k > PASSED)
            return gone(c, "a message is too big");
        if (k > BIGGEST || b->n + k > BIGGEST + (16u << 20)) {  /* an empty one in its place */
            char skip[8192];
            for (size_t m; k; k -= m) {
                m = k < sizeof skip ? k : sizeof skip;
                if (net_read(c->net, skip, m) != 0)
                    return gone(c, "the server closed the connection");
            }
            c->too_big = 1;
            b->n = (size_t)(digits - b->s);
            puts_(b, "0}\n");
            if (b->failed)
                return gone(c, "out of memory");
            continue;
        }
        if (b->n > BIGGEST + (32u << 20))
            return gone(c, "the server's answer is too long");
        put(b, "\n", 1);
        size_t at = b->n;
        if (at + k + 1 > b->cap) {
            char *t = realloc(b->s, at + k + 4096);
            if (!t)
                return gone(c, "out of memory");
            b->s = t;
            b->cap = at + k + 4096;
        }
        if (net_read(c->net, b->s + at, k) != 0)
            return gone(c, "the server closed the connection");
        b->n = at + k;
        b->s[b->n] = '\0';
    }
}

typedef void (*Fn)(MailImap *c, struct node *n, void *data);

static void capabilities(MailImap *c, struct node *n)
{
    c->can_move = c->can_idle = c->can_uidplus = c->can_special = c->can_plain = c->no_login = 0;
    for (; n; n = n->next) {
        c->can_move |= is(n, "MOVE");
        c->can_idle |= is(n, "IDLE");
        c->can_uidplus |= is(n, "UIDPLUS");
        c->can_special |= is(n, "SPECIAL-USE");
        c->can_plain |= is(n, "AUTH=PLAIN");
        c->no_login |= is(n, "LOGINDISABLED");
    }
}

/* What the server says without being asked. */
static void untagged(MailImap *c, char *s, char *end, Fn fn, void *data)
{
    struct pool *pool = NULL;
    char *p = s;
    struct node *n = parse(&pool, &p, end, 0);
    if (is(n, "CAPABILITY")) {
        capabilities(c, n->next);
    } else if (is(n, "BYE")) {
        const char *w = s + 3;
        while (*w == ' ') w++;
        if (!c->bye) snprintf(c->error, sizeof c->error, "the server says goodbye: %.200s", w);
        c->bye = 1;
    } else if (is(n, "OK") && starts(n->next, "[UIDVALIDITY")) {
        c->state.validity = (uint32_t)strtoul(n->next->s + 13, NULL, 10);
    } else if (is(n, "OK") && starts(n->next, "[UIDNEXT")) {
        c->state.next = (uint32_t)strtoul(n->next->s + 9, NULL, 10);
    } else if (n && is(n->next, "EXISTS")) {
        if (number(n) != c->state.messages) c->changed = 1;
        c->state.messages = number(n);
    } else if (n && is(n->next, "EXPUNGE")) {
        c->changed = 1;
        if (c->state.messages) c->state.messages--;
    } else {
        if (n && is(n->next, "FETCH") && !fn) c->changed = 1;   /* a flag, set elsewhere */
        if (fn && n) fn(c, n, data);
    }
    drain(pool);
}

/* Read until the answer tagged so. 0: OK, 1: NO or BAD (error says), -1: gone.
   tag "+": until the server wants more. */
static int until(MailImap *c, const char *tag, Fn fn, void *data)
{
    struct buf b = { 0 };
    int r = -1;
    while (answer(c, &b) == 0) {
        char *s = b.s, *end = b.s + b.n;
        if (!strncmp(s, "* ", 2)) {
            untagged(c, s + 2, end, fn, data);
        } else if (*s == '+') {
            if (*tag == '+') { r = 0; break; }
        } else {
            size_t n = strcspn(s, " ");
            if (*tag != '+' && (strlen(tag) != n || strncmp(s, tag, n)))
                continue;
            s += n + (s[n] == ' ');
            r = strncasecmp(s, "OK", 2) != 0;
            if (r) {
                s += strcspn(s, " ");
                while (*s == ' ') s++;
                c->busy = !strncasecmp(s, "[UNAVAILABLE]", 13) || !strncasecmp(s, "[INUSE]", 7) || !strncasecmp(s, "[SERVERBUG]", 11) || !strncasecmp(s, "[LIMIT]", 7);
                if (*s == '[' && strchr(s, ']')) s = strchr(s, ']') + 1;
                while (*s == ' ') s++;
                snprintf(c->error, sizeof c->error, "%.280s", *s ? s : "the server refused");
            } else {
                char *cap = strstr(s, "[CAPABILITY ");
                if (cap) {
                    struct pool *pool = NULL;
                    char *q = cap + 12, *e = strchr(q, ']');
                    if (e) capabilities(c, parse(&pool, &q, e, 0));
                    drain(pool);
                }
            }
            break;
        }
    }
    free(b.s);
    return r;
}

/* A command: %s as it is, %q a string in quotes (or as a literal), %u a
   number. As until(). */
static int ask(MailImap *c, Fn fn, void *data, const char *fmt, ...)
{
    struct buf b = { 0 };
    char tag[16];
    va_list ap;
    int r = 0;
    if (c->lost)
        return -1;
    snprintf(tag, sizeof tag, "L%u", ++c->tag);
    putf(&b, "%s ", tag);
    *c->error = '\0';
    va_start(ap, fmt);
    for (; *fmt && !r; fmt++) {
        if (*fmt != '%') {
            put(&b, fmt, 1);
            continue;
        }
        if (*++fmt == 'u') {
            putf(&b, "%u", va_arg(ap, unsigned));
            continue;
        }
        const char *s = va_arg(ap, const char *);
        if (*fmt == 's') {
            puts_(&b, s);
            continue;
        }
        int simple = 1;
        for (const char *p = s; *p; p++) simple &= (unsigned char)*p >= 32 && (unsigned char)*p < 127;
        if (simple) {
            put(&b, "\"", 1);
            for (; *s; s++) {
                if (*s == '"' || *s == '\\') put(&b, "\\", 1);
                put(&b, s, 1);
            }
            put(&b, "\"", 1);
        } else {
            putf(&b, "{%u}\r\n", (unsigned)strlen(s));
            if (b.failed || net_write(c->net, b.s, b.n) != 0) r = gone(c, "the connection broke");
            else r = until(c, "+", NULL, NULL);
            b.n = 0;
            puts_(&b, s);
        }
    }
    va_end(ap);
    puts_(&b, "\r\n");
    if (!r && (b.failed || net_write(c->net, b.s, b.n) != 0))
        r = gone(c, "the connection broke");
    if (b.s) memset(b.s, 0, b.n);       /* a password was in it, perhaps */
    free(b.s);
    return r ? r : until(c, tag, fn, data);
}

/* ---- Connecting ----------------------------------------------------------------- */

MailImap *imap_open(const MailServer *s, char *why, size_t nwhy)
{
    MailImap *c;
    if (s->security == MAIL_PLAIN && !mail_host_local(s->host)) {
        snprintf(why, nwhy, "without encryption only a server on this computer is used");
        return NULL;
    }
    if (!(c = calloc(1, sizeof *c))) {
        snprintf(why, nwhy, "out of memory");
        return NULL;
    }
    if (!(c->net = net_open(s, s->security == MAIL_TLS, why, nwhy))) {
        free(c);
        return NULL;
    }
    struct buf b = { 0 };
    int r = answer(c, &b), refused = 0;
    if (r == 0 && strncasecmp(b.s, "* OK", 4)) {
        snprintf(c->error, sizeof c->error, "not a mail server, or it is busy: %.150s", b.s);
        r = -1;
    }
    free(b.s);
    if (r == 0) r = ask(c, NULL, NULL, "CAPABILITY");
    if (r == 0 && s->security == MAIL_STARTTLS) {
        r = ask(c, NULL, NULL, "STARTTLS");
        if (r == 0) r = net_tls(c->net, s->host, c->error, sizeof c->error);
        if (r == 0) r = ask(c, NULL, NULL, "CAPABILITY");
    }
    if (r == 0 && c->can_plain) {
        struct buf p = { 0 };
        char tag[16];
        put(&p, "", 1);
        put(&p, s->user, strlen(s->user) + 1);
        puts_(&p, s->password);
        snprintf(tag, sizeof tag, "L%u", ++c->tag);
        struct buf l = { 0 };
        putf(&l, "%s AUTHENTICATE PLAIN\r\n", tag);
        r = l.failed || net_write(c->net, l.s, l.n) != 0 ? gone(c, "the connection broke") : until(c, "+", NULL, NULL);
        l.n = 0;
        if (!r) {
            base64(&l, p.s, p.n, 0);
            puts_(&l, "\r\n");
            r = l.failed || net_write(c->net, l.s, l.n) != 0 ? gone(c, "the connection broke") : until(c, tag, NULL, NULL);
            refused = r > 0;
        }
        if (p.s) memset(p.s, 0, p.n);
        if (l.s) memset(l.s, 0, l.n);
        free(p.s);
        free(l.s);
    } else if (r == 0) {
        if (c->no_login) {
            snprintf(c->error, sizeof c->error, "the server takes no password this way");
            r = 1;
        } else {
            r = ask(c, NULL, NULL, "LOGIN %q %q", s->user, s->password);
            refused = r > 0;
        }
    }
    if (r == 0) r = ask(c, NULL, NULL, "CAPABILITY");
    if (r) {
        /* "NO [UNAVAILABLE]", "[INUSE]": not the password's fault. */
        refused &= !c->busy;
        snprintf(why, nwhy, "%s", c->error);
        imap_close(c);
        errno = refused ? EACCES : EIO;
        return NULL;
    }
    return c;
}

void imap_close(MailImap *c)
{
    if (!c)
        return;
    if (!c->lost) net_write(c->net, "L0 LOGOUT\r\n", 11);
    net_close(c->net);
    free(c);
}
const char *imap_error(const MailImap *c) { return c->error; }
int imap_lost(const MailImap *c) { return c->lost; }

/* ---- Folders ------------------------------------------------------------------------- */

/* Names are in "modified UTF-7": &-, &AOE- */
static void name_shown(char *out, size_t max, const char *s)
{
    struct buf b = { 0 };
    while (*s) {
        const char *e = *s == '&' ? strchr(s, '-') : NULL;
        if (e == s + 1) {
            put(&b, "&", 1);
        } else if (e) {
            struct buf in = { 0 }, u = { 0 };
            for (const char *p = s + 1; p < e; p++) put(&in, *p == ',' ? "/" : p, 1);
            if (in.s) unbase64(&u, in.s, in.n);
            char *t = u.s ? mail_to_utf8(u.s, u.n & ~(size_t)1, "utf-16be") : NULL;
            if (t) puts_(&b, t);
            free(t);
            free(in.s);
            free(u.s);
        } else {
            put(&b, s++, 1);
            continue;
        }
        s = e + 1;
    }
    snprintf(out, max, "%s", b.s ? b.s : "");
    free(b.s);
}

static char *name_sent(const char *s)
{
    struct buf b = { 0 }, w = { 0 };
    for (const unsigned char *p = (const unsigned char *)s;; ) {
        uint32_t c = *p;
        int n = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
        if (n > 1) {
            c &= 0x7Fu >> n;
            for (int i = 1; i < n; i++) {
                if ((p[i] & 0xC0) != 0x80) { n = i; break; }
                c = c << 6 | (p[i] & 63);
            }
            for (int i = 0; i < (c > 0xFFFF ? 2 : 1); i++) {
                uint32_t v = c <= 0xFFFF ? c : i ? 0xDC00 + ((c - 0x10000) & 0x3FF) : 0xD800 + ((c - 0x10000) >> 10);
                char t[2] = { (char)(v >> 8), (char)v };
                put(&w, t, 2);
            }
            p += n;
            continue;
        }
        if (w.n) {
            struct buf o = { 0 };
            base64(&o, w.s, w.n, 0);
            put(&b, "&", 1);
            for (char *q = o.s; q && *q && *q != '='; q++) put(&b, *q == '/' ? "," : q, 1);
            put(&b, "-", 1);
            free(o.s);
            w.n = 0;
        }
        if (!c)
            break;
        put(&b, (const char *)p, 1);
        if (c == '&') put(&b, "-", 1);
        p++;
    }
    free(w.s);
    return take(&b);
}

struct folders { MailFolder *f; int n; };
static void a_folder(MailImap *c, struct node *n, void *data)
{
    struct folders *l = data;
    static const struct { const char *flag; int role; } roles[] = {
        { "\\Sent", MAIL_SENT }, { "\\Drafts", MAIL_DRAFTS }, { "\\Trash", MAIL_TRASH }, { "\\Junk", MAIL_JUNK }, { "\\Archive", MAIL_ARCHIVE }, { "\\All", MAIL_ALL },
    };
    (void)c;
    if (!is(n, "LIST") || !n->next || n->next->kind != LIST || !n->next->next || !n->next->next->next)
        return;
    struct node *sep = n->next->next, *name = sep->next;
    char *raw = copy(name);
    MailFolder *f = realloc(l->f, (size_t)(l->n + 1) * sizeof *f);
    if (f) l->f = f;
    if (f && raw && strlen(raw) < sizeof f->raw) {
        f += l->n++;
        memset(f, 0, sizeof *f);
        strcpy(f->raw, raw);
        name_shown(f->name, sizeof f->name, raw);
        f->separator = sep->kind == STRING && sep->n ? *sep->s : 0;
        for (struct node *a = n->next->first; a; a = a->next) {
            f->closed |= is(a, "\\Noselect") || is(a, "\\NonExistent");
            for (size_t i = 0; i < sizeof roles / sizeof *roles; i++)
                if (is(a, roles[i].flag)) f->role = roles[i].role;
        }
        if (!strcasecmp(raw, "INBOX")) f->role = MAIL_INBOX;
    }
    free(raw);
}

static int folder_order(const void *pa, const void *pb)
{
    const MailFolder *a = pa, *b = pb;
    int ra = a->role ? a->role : 99, rb = b->role ? b->role : 99;
    return ra != rb ? ra - rb : strcasecmp(a->name, b->name);
}

int imap_folders(MailImap *c, MailFolder **out)
{
    struct folders l = { 0 };
    if (ask(c, a_folder, &l, "LIST \"\" \"*\"") != 0) {
        free(l.f);
        return -1;
    }
    /* A server that does not say which is which: by their usual names. */
    static const struct { const char *names; int role; } usual[] = {
        { "|sent|sent items|sent messages|sent mail|elk\xC3\xBCld\xC3\xB6tt|gesendet|envoy\xC3\xA9s|", MAIL_SENT },
        { "|drafts|draft|piszkozatok|entw\xC3\xBCrfe|brouillons|", MAIL_DRAFTS },
        { "|trash|deleted items|deleted messages|deleted|kuka|papierkorb|corbeille|", MAIL_TRASH },
        { "|junk|spam|junk e-mail|bulk mail|", MAIL_JUNK }, { "|archive|archives|archiv|arch\xC3\xADvum|", MAIL_ARCHIVE },
    };
    for (size_t k = 0; k < sizeof usual / sizeof *usual; k++) {
        int have = 0;
        for (int i = 0; i < l.n; i++) have |= l.f[i].role == usual[k].role;
        for (int i = 0; i < l.n && !have; i++) {
            const char *base = l.f[i].separator && strrchr(l.f[i].name, l.f[i].separator) ? strrchr(l.f[i].name, l.f[i].separator) + 1 : l.f[i].name;
            char w[80];
            if (strlen(base) > 40) continue;
            snprintf(w, sizeof w, "|%s|", base);
            for (char *p = w; *p; p++) *p = (char)tolower((unsigned char)*p);
            if (strstr(usual[k].names, w)) l.f[i].role = usual[k].role, have = 1;
        }
    }
    if (l.n) qsort(l.f, (size_t)l.n, sizeof *l.f, folder_order);
    *out = l.f;
    return l.n;
}

int imap_select(MailImap *c, const char *raw, MailState *out)
{
    c->state = (MailState){ 0 };
    *c->selected = '\0';
    if (ask(c, NULL, NULL, "SELECT %q", raw) != 0)
        return -1;
    snprintf(c->selected, sizeof c->selected, "%s", raw);
    c->changed = 0;
    if (out) *out = c->state;
    return 0;
}

int imap_create(MailImap *c, const char *name)
{
    char *raw = name_sent(name);
    int r = raw ? ask(c, NULL, NULL, "CREATE %q", raw) : -1;
    free(raw);
    return r ? -1 : 0;
}

/* ---- Messages ------------------------------------------------------------------------------ */

void mail_head_free(MailHead *h)
{
    free(h->from);
    free(h->to);
    free(h->subject);
    free(h->id);
    free(h->refs);
    memset(h, 0, sizeof *h);
}

static int flags_of(const struct node *n)
{
    static const struct { const char *name; int flag; } known[] = {
        { "\\Seen", MAIL_SEEN }, { "\\Answered", MAIL_ANSWERED }, { "\\Flagged", MAIL_FLAGGED }, { "\\Deleted", MAIL_DELETED }, { "\\Draft", MAIL_DRAFT },
    };
    int f = 0;
    for (n = n ? n->first : NULL; n; n = n->next)
        for (size_t i = 0; i < sizeof known / sizeof *known; i++)
            if (is(n, known[i].name)) f |= known[i].flag;
    return f;
}

/* In a FETCH answer: what follows `name`. */
static const struct node *item(const struct node *n, const char *name)
{
    if (!n || !is(n->next, "FETCH") || !n->next->next || n->next->next->kind != LIST)
        return NULL;
    for (n = n->next->next->first; n && n->next; n = n->next->next)
        if (starts(n, name)) return n->next;
    return NULL;
}

static char *decoded(const char *s, size_t n, const char *name)
{
    char *raw = raw_header(s, n, name), *r = !raw ? strdup("") : !strcmp(name, "From") || !strcmp(name, "To") ? decode_list(raw) : mail_decode_words(raw);
    free(raw);
    return r;
}

struct heads { int (*fn)(void *, MailHead *); void *data; uint32_t from; int stop; };
static void a_head(MailImap *c, struct node *n, void *data)
{
    struct heads *l = data;
    MailHead h = { .uid = number(item(n, "UID")) };
    const struct node *t = item(n, "BODY[");
    (void)c;
    if (!h.uid || h.uid < l->from || !t || l->stop)
        return;
    h.size = number(item(n, "RFC822.SIZE"));
    h.flags = flags_of(item(n, "FLAGS"));
    h.from = decoded(t->s, t->n, "From");
    h.to = decoded(t->s, t->n, "To");
    h.subject = decoded(t->s, t->n, "Subject");
    h.id = decoded(t->s, t->n, "Message-ID");
    char *refs = raw_header(t->s, t->n, "References"), *re = raw_header(t->s, t->n, "In-Reply-To"), *type = raw_header(t->s, t->n, "Content-Type"), *date = raw_header(t->s, t->n, "Date");
    struct buf b = { 0 };
    if (refs) puts_(&b, refs);
    if (re && !(refs && strstr(refs, re))) {
        put(&b, " ", refs != NULL);
        puts_(&b, re);
    }
    h.refs = take(&b);
    if (type && !strncasecmp(type, "multipart/mixed", 15)) h.flags |= MAIL_FILES;
    h.date = date ? (int64_t)parse_date(date) : 0;
    if (!h.date) {
        char *in = copy(item(n, "INTERNALDATE"));
        if (in) h.date = (int64_t)parse_date(in);
        free(in);
    }
    free(refs);
    free(re);
    free(type);
    free(date);
    if (!h.from || !h.to || !h.subject || !h.id || !h.refs) mail_head_free(&h);
    else l->stop = l->fn(l->data, &h);
}

static const char *range(char out[40], uint32_t from, uint32_t to)
{
    if (to) snprintf(out, 40, "%u:%u", (unsigned)from, (unsigned)to);
    else snprintf(out, 40, "%u:*", (unsigned)from);
    return out;
}

int imap_heads(MailImap *c, uint32_t from, uint32_t to, int (*fn)(void *, MailHead *), void *data)
{
    struct heads l = { fn, data, from ? from : 1, 0 };
    char r[40];
    return ask(c, a_head, &l, "UID FETCH %s (UID FLAGS RFC822.SIZE INTERNALDATE BODY.PEEK[HEADER.FIELDS (FROM TO SUBJECT DATE MESSAGE-ID REFERENCES IN-REPLY-TO CONTENT-TYPE)])",
               range(r, l.from, to)) ? -1 : 0;
}

struct marks { uint32_t *uid, from; int *flags, n, cap, failed; };
static void a_mark(MailImap *c, struct node *n, void *data)
{
    struct marks *l = data;
    uint32_t uid = number(item(n, "UID"));
    (void)c;
    if (!uid || uid < l->from)
        return;
    if (l->n == l->cap) {
        int cap = l->cap ? l->cap * 2 : 256;
        uint32_t *u = realloc(l->uid, (size_t)cap * sizeof *u);
        if (u) l->uid = u;
        int *f = u ? realloc(l->flags, (size_t)cap * sizeof *f) : NULL;
        if (f) l->flags = f;
        if (!f) {
            l->failed = 1;
            return;
        }
        l->cap = cap;
    }
    l->uid[l->n] = uid;
    l->flags[l->n++] = flags_of(item(n, "FLAGS"));
}

int imap_flags(MailImap *c, uint32_t from, uint32_t to, uint32_t **uids, int **flags)
{
    struct marks l = { .from = from ? from : 1 };
    char r[40];
    if (ask(c, a_mark, &l, "UID FETCH %s (UID FLAGS)", range(r, l.from, to)) != 0 || l.failed) {
        free(l.uid);
        free(l.flags);
        return -1;
    }
    *uids = l.uid;
    *flags = l.flags;
    return l.n;
}

/* The uid of the seq-th message; 0: not known. */
PRIVATE uint32_t imap_uid(MailImap *c, uint32_t seq);
uint32_t imap_uid(MailImap *c, uint32_t seq)
{
    struct marks l = { .from = 1 };
    uint32_t uid = ask(c, a_mark, &l, "FETCH %u (UID)", (unsigned)seq) == 0 && l.n ? l.uid[0] : 0;
    free(l.uid);
    free(l.flags);
    return uid;
}

struct body { uint32_t uid; char *s; size_t n; };
static void a_body(MailImap *c, struct node *n, void *data)
{
    struct body *b = data;
    const struct node *t = item(n, "BODY[]");
    (void)c;
    if (t && !b->s && number(item(n, "UID")) == b->uid && (b->s = malloc(t->n + 1)) != NULL) {
        memcpy(b->s, t->s ? t->s : "", t->n);
        b->s[b->n = t->n] = '\0';
    }
}

char *imap_message(MailImap *c, uint32_t uid, size_t *n)
{
    struct body b = { .uid = uid };
    c->too_big = 0;
    int r = ask(c, a_body, &b, "UID FETCH %u (UID BODY.PEEK[])", (unsigned)uid);
    if (r) {
        free(b.s);
        return NULL;
    }
    if (c->too_big) {
        snprintf(c->error, sizeof c->error, "the message is too big: only up to %u MB are read", BIGGEST >> 20);
        free(b.s);
        return NULL;
    }
    if (!b.s) snprintf(c->error, sizeof c->error, "the message is not there any more");
    if (n) *n = b.n;
    return b.s;
}

static void found(MailImap *c, struct node *n, void *data)
{
    struct marks *l = data;
    (void)c;
    if (!is(n, "SEARCH"))
        return;
    for (n = n->next; n; n = n->next) {
        uint32_t uid = number(n), *u;
        if (!uid)
            continue;
        if (l->n == l->cap) {
            if (!(u = realloc(l->uid, (size_t)(l->cap + 256) * sizeof *u))) return;
            l->uid = u;
            l->cap += 256;
        }
        l->uid[l->n++] = uid;
    }
}

int imap_search(MailImap *c, const char *text, uint32_t **uids)
{
    struct marks l = { 0 };
    int simple = 1;
    for (const char *p = text; *p; p++) simple &= (unsigned char)*p < 128;
    if (ask(c, found, &l, simple ? "UID SEARCH TEXT %q" : "UID SEARCH CHARSET UTF-8 TEXT %q", text) != 0) {
        free(l.uid);
        return -1;
    }
    *uids = l.uid;
    return l.n;
}

static int uid_order(const void *a, const void *b)
{
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : x > y;
}

/* "3:7,12", at most so long a time: a server reads only so long a line. */
static char *set_of(const uint32_t *sorted, int n, int *at)
{
    struct buf b = { 0 };
    while (*at < n && b.n < 900) {
        int i = *at, k = i;
        while (k + 1 < n && sorted[k + 1] - sorted[k] <= 1) k++;
        putf(&b, b.n ? ",%u" : "%u", (unsigned)sorted[i]);
        if (k > i && sorted[k] != sorted[i]) putf(&b, ":%u", (unsigned)sorted[k]);
        *at = k + 1;
    }
    return take(&b);
}

static void quiet(MailImap *c, struct node *n, void *data) { (void)c; (void)n; (void)data; }   /* our own changes are no news */

static int each_set(MailImap *c, const uint32_t *uids, int n, int (*fn)(MailImap *, const char *set, const void *data), const void *data)
{
    uint32_t *s = malloc((size_t)(n > 0 ? n : 1) * sizeof *s);
    int r = s ? 0 : -1;
    if (s && n > 0) {
        memcpy(s, uids, (size_t)n * sizeof *s);
        qsort(s, (size_t)n, sizeof *s, uid_order);
        for (int at = 0; at < n && !r;) {
            char *set = set_of(s, n, &at);
            r = set ? fn(c, set, data) : -1;
            free(set);
        }
    }
    free(s);
    return r ? -1 : 0;
}

struct marking { int flags, on; };
static int mark(MailImap *c, const char *set, const void *data)
{
    const struct marking *m = data;
    char f[80] = "";
    static const char *const names[] = { "\\Seen", "\\Answered", "\\Flagged", "\\Deleted", "\\Draft" };
    for (int i = 0; i < 5; i++)
        if (m->flags & 1 << i) {
            if (*f) strcat(f, " ");
            strcat(f, names[i]);
        }
    return *f ? ask(c, quiet, NULL, "UID STORE %s %sFLAGS (%s)", set, m->on ? "+" : "-", f) : 0;
}
int imap_mark(MailImap *c, const uint32_t *uids, int n, int flags, int on) { return each_set(c, uids, n, mark, &(struct marking){ flags, on }); }

static int erase(MailImap *c, const char *set, const void *data)
{
    (void)data;
    int r = mark(c, set, &(struct marking){ MAIL_DELETED, 1 });
    if (r)
        return r;
    /* Without UIDPLUS this also takes what others marked: that is what
       marking is for. */
    return c->can_uidplus ? ask(c, quiet, NULL, "UID EXPUNGE %s", set) : ask(c, quiet, NULL, "EXPUNGE");
}
int imap_delete(MailImap *c, const uint32_t *uids, int n) { return each_set(c, uids, n, erase, NULL); }

static int move(MailImap *c, const char *set, const void *data)
{
    if (c->can_move)
        return ask(c, quiet, NULL, "UID MOVE %s %q", set, (const char *)data);
    int r = ask(c, quiet, NULL, "UID COPY %s %q", set, (const char *)data);
    return r ? r : erase(c, set, NULL);
}
int imap_move(MailImap *c, const uint32_t *uids, int n, const char *to) { return each_set(c, uids, n, move, to); }

int imap_append(MailImap *c, const char *folder, int flags, const char *raw, size_t n)
{
    struct buf b = { 0 };
    char tag[16];
    if (c->lost)
        return -1;
    snprintf(tag, sizeof tag, "L%u", ++c->tag);
    putf(&b, "%s APPEND \"", tag);
    for (const char *p = folder; *p; p++) {
        if (*p == '"' || *p == '\\') put(&b, "\\", 1);
        put(&b, p, 1);
    }
    putf(&b, "\" (%s%s) {%lu}\r\n", flags & MAIL_SEEN ? "\\Seen" : "", flags & MAIL_DRAFT ? flags & MAIL_SEEN ? " \\Draft" : "\\Draft" : "", (unsigned long)n);
    int r = b.failed || net_write(c->net, b.s, b.n) != 0 ? gone(c, "the connection broke") : until(c, "+", NULL, NULL);
    free(b.s);
    if (!r) r = net_write(c->net, raw, n) != 0 || net_write(c->net, "\r\n", 2) != 0 ? gone(c, "the connection broke") : until(c, tag, quiet, NULL);
    return r ? -1 : 0;
}

/* ---- Waiting ----------------------------------------------------------------------------------- */

static int64_t clock_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

int imap_wait(MailImap *c, int ms)
{
    if (c->lost)
        return -1;
    if (c->changed) {
        c->changed = 0;
        return 1;
    }
    if (!c->can_idle) {
        int r = net_wait(c->net, ms, 0);
        if (r < 0)
            return gone(c, "the connection broke");
        if (ask(c, NULL, NULL, "NOOP") != 0)
            return -1;
        r = c->changed;
        c->changed = 0;
        return r;
    }
    char tag[16], line[40];
    struct buf b = { 0 };
    int r = 0;
    snprintf(tag, sizeof tag, "L%u", ++c->tag);
    snprintf(line, sizeof line, "%s IDLE\r\n", tag);
    if (net_write(c->net, line, strlen(line)) != 0)
        return gone(c, "the connection broke");
    if ((r = until(c, "+", NULL, NULL)) != 0) {
        if (r > 0) c->can_idle = 0;
        return r > 0 ? 0 : -1;
    }
    /* ("* OK still here" now and then does not make the time longer.) */
    for (int64_t end = clock_ms() + ms, now; !c->changed && (now = clock_ms(), r = net_wait(c->net, now < end ? (int)(end - now) : 0, 0)) == 1;) {
        if (answer(c, &b) != 0) {
            free(b.s);
            return -1;
        }
        if (!strncmp(b.s, "* ", 2)) untagged(c, b.s + 2, b.s + b.n, NULL, NULL);
    }
    free(b.s);
    if (r < 0 || net_write(c->net, "DONE\r\n", 6) != 0)
        return gone(c, "the connection broke");
    if (until(c, tag, NULL, NULL) < 0)
        return -1;
    r = c->changed;
    c->changed = 0;
    return r;
}

void imap_wake(MailImap *c) { net_wait(c->net, 0, 1); }
void imap_abort(MailImap *c) { net_abort(c->net); }
