/*
 * mime.c - a message: its headers, its parts (RFC 5322, 2045-2047, 2231,
 * 3676), and writing one.
 */
#include <ctype.h>
#include <errno.h>
#include <sys/stat.h>
#include <unistd.h>

#include "mail_in.h"

#define PARTS  500                      /* more are not looked at */
#define DEPTH  12

struct part { char *type, *name, *id, *charset; int attachment, flowed, delsp, encoding, alternative; const char *s; size_t n; };
enum { AS_IT_IS, BASE64, QUOTED };
struct header { char *name, *value; struct header *next; };

struct MailMsg {
    char *raw;
    size_t n, head;                     /* the headers' length */
    struct part *part;
    int nparts, forks;
    struct header *asked;               /* decoded ones, kept */
};

/* ---- Headers ---------------------------------------------------------------------- */

/* Where the headers end; *body: where what follows begins. */
static size_t head_end(const char *s, size_t n, size_t *body)
{
    for (size_t i = 0; i < n;) {
        const char *e = memchr(s + i, '\n', n - i);
        size_t len = e ? (size_t)(e - s) - i : n - i;
        if (!len || (len == 1 && s[i] == '\r')) {
            *body = i + len + (e != NULL);
            return i;
        }
        if (!e)
            break;
        i += len + 1;
    }
    return *body = n;
}

char *raw_header(const char *s, size_t n, const char *name)
{
    size_t k = strlen(name);
    for (size_t i = 0; i < n;) {
        const char *e = memchr(s + i, '\n', n - i);
        size_t next = e ? (size_t)(e - s) + 1 : n;
        if (n - i > k && !strncasecmp(s + i, name, k)) {
            struct buf b = { 0 };
            size_t a = i + k;
            while (a < next && (s[a] == ' ' || s[a] == '\t')) a++;
            if (a >= next || s[a] != ':') {     /* ("From jack Mon...", a mailbox file's line) */
                i = next;
                continue;
            }
            a++;
            for (;;) {                  /* and the lines that begin with a space */
                size_t end = next;
                while (a < end && (s[a] == ' ' || s[a] == '\t')) a++;
                while (end > a && (s[end - 1] == '\n' || s[end - 1] == '\r' || s[end - 1] == ' ')) end--;
                if (end > a) {
                    if (b.n) put(&b, " ", 1);
                    put(&b, s + a, end - a);
                }
                if (next >= n || (s[next] != ' ' && s[next] != '\t'))
                    break;
                a = next;
                e = memchr(s + a, '\n', n - a);
                next = e ? (size_t)(e - s) + 1 : n;
            }
            return take(&b);
        }
        i = next;
    }
    return NULL;
}

/* "text/plain; charset=..": the value of a parameter, decoded; NULL. Also
   name*=utf-8''.. and name*0=.. name*1*=.. (RFC 2231). */
static char *param(const char *h, const char *want)
{
    size_t k = strlen(want);
    struct buf b = { 0 };
    char set[40] = "";
    enum { PIECES = 100 };
    struct { char *text; int coded; } piece[PIECES] = { { 0 } };        /* name*0, name*1...: in any order */
    int found = 0, coded = 0;
    const char *p = strchr(h, ';');
    while (p && *p) {
        while (*p == ';' || isspace((unsigned char)*p)) p++;
        const char *a = p;
        while (*p && *p != '=' && *p != ';') p++;
        size_t n = (size_t)(p - a);
        while (n && isspace((unsigned char)a[n - 1])) n--;
        if (*p != '=')
            continue;
        for (p++; isspace((unsigned char)*p); p++)
            ;
        struct buf v = { 0 };
        if (*p == '"') {
            for (p++; *p && *p != '"'; p++) {
                if (*p == '\\' && p[1]) p++;
                put(&v, p, 1);
            }
            while (*p && *p != ';') p++;
        } else {
            const char *from = p;
            while (*p && *p != ';') p++;
            size_t l = (size_t)(p - from);
            while (l && isspace((unsigned char)from[l - 1])) l--;
            put(&v, from, l);
        }
        char *t = take(&v);
        if (t && n >= k && !strncasecmp(a, want, k) && (n == k || a[k] == '*')) {
            if (n == k) {               /* the plain way; the other one, if given too, is better */
                if (!found) put(&b, t, strlen(t));
                found |= 1;
            } else {
                int i = 0, d = 0;
                for (size_t c = k + 1; c < n && isdigit((unsigned char)a[c]) && d < 4; c++, d++) i = i * 10 + a[c] - '0';
                if (i < PIECES && !piece[i].text) {
                    piece[i].text = t;
                    piece[i].coded = a[n - 1] == '*';
                    t = NULL;
                    found |= 2;
                }
            }
        }
        free(t);
    }
    if (found & 2) b.n = 0;
    for (int i = 0; i < PIECES; i++) {
        char *x = piece[i].text;
        if (x && piece[i].coded) {
            if (!coded) {               /* charset'language'text */
                char *q = strchr(x, '\''), *q2 = q ? strchr(q + 1, '\'') : NULL;
                if (q2) {
                    snprintf(set, sizeof set, "%.*s", (int)(q - x), x);
                    x = q2 + 1;
                }
                coded = 1;
            }
            for (; *x; x++) {
                unsigned c;
                if (*x == '%' && isxdigit((unsigned char)x[1]) && isxdigit((unsigned char)x[2])) {
                    sscanf(x + 1, "%2x", &c);
                    char ch = (char)c;
                    put(&b, &ch, 1);
                    x += 2;
                } else {
                    put(&b, x, 1);
                }
            }
        } else if (x) {
            put(&b, x, strlen(x));
        }
        free(piece[i].text);
    }
    if (!found) {
        free(b.s);
        return NULL;
    }
    char *r = take(&b), *u = NULL;
    if (r)
        u = coded ? mail_to_utf8(r, strlen(r), set) : mail_decode_words(r);
    free(r);
    return u;
}

/* ---- Parts ------------------------------------------------------------------------------ */

static void lower(char *s) { for (; s && *s; s++) *s = (char)tolower((unsigned char)*s); }

static void split(MailMsg *m, const char *s, size_t n, int depth, int alternative, const char *usual)
{
    size_t body, head = head_end(s, n, &body);
    char *h = raw_header(s, head, "Content-Type"), *type = strdup(h ? h : usual), *t;
    if (!type) {
        free(h);
        return;
    }
    size_t k = strcspn(type, "; \t");
    type[k] = '\0';
    lower(type);
    if (!strncmp(type, "multipart/", 10) && depth < DEPTH) {
        char *edge = h ? param(h, "boundary") : NULL;
        size_t e = edge ? strlen(edge) : 0, start = 0, i = body;
        int open = 0, found = 0, fork = !strcmp(type, "multipart/alternative") ? ++m->forks : alternative;
        const char *inner = !strcmp(type, "multipart/digest") ? "message/rfc822" : "text/plain";
        while (e && i <= n) {
            const char *nl = i < n ? memchr(s + i, '\n', n - i) : NULL;
            size_t next = nl ? (size_t)(nl - s) + 1 : n;
            int here = next - i >= e + 2 && s[i] == '-' && s[i + 1] == '-' && !memcmp(s + i + 2, edge, e);
            /* An inner boundary may begin like this one. */
            for (size_t k = i + 2 + e; here && k < next; k++)
                if (!isspace((unsigned char)s[k]) && !(s[k] == '-' && k < i + 4 + e)) here = 0;
            if (here || i >= n) {
                if (open) {
                    size_t end = i;     /* the line end before belongs to the boundary */
                    if (here && end > start && s[end - 1] == '\n') end--;
                    if (here && end > start && s[end - 1] == '\r') end--;
                    split(m, s + start, end - start, depth + 1, fork, inner);
                }
                found |= here;
                open = here && !(next - i >= e + 4 && s[i + 2 + e] == '-' && s[i + 3 + e] == '-');
                start = next;
                if (!open)
                    break;
            }
            if (i >= n)
                break;
            i = next;
        }
        free(edge);
        if (found || body >= n) {
            free(type);
            free(h);
            return;
        }
        free(type);                     /* the parts cannot be told apart: all of it, as text */
        if (!(type = strdup("text/plain"))) {
            free(h);
            return;
        }
    }
    if (m->nparts < PARTS) {
        struct part *p = realloc(m->part, (size_t)(m->nparts + 1) * sizeof *p);
        if (p) {
            m->part = p;
            p += m->nparts++;
            memset(p, 0, sizeof *p);
            p->s = s + body;
            p->n = n - body;
            p->alternative = alternative;
            p->type = type;
            type = NULL;
            char *d = raw_header(s, head, "Content-Disposition"), *enc = raw_header(s, head, "Content-Transfer-Encoding"), *id = raw_header(s, head, "Content-ID");
            p->name = d ? param(d, "filename") : NULL;
            if (!p->name && h) p->name = param(h, "name");
            p->charset = h ? param(h, "charset") : NULL;
            if (h && (t = param(h, "format")) != NULL) {
                p->flowed = !strcasecmp(t, "flowed");
                free(t);
            }
            if (h && (t = param(h, "delsp")) != NULL) {
                p->delsp = !strcasecmp(t, "yes");
                free(t);
            }
            p->encoding = !enc ? AS_IT_IS : !strncasecmp(enc, "base64", 6) ? BASE64 : !strncasecmp(enc, "quoted-printable", 16) ? QUOTED : AS_IT_IS;
            if (id && *id == '<') {
                id[strcspn(id, ">")] = '\0';
                p->id = strdup(id + 1);
            }
            int text = !strcmp(p->type, "text/plain") || !strcmp(p->type, "text/html");
            p->attachment = d && !strncasecmp(d, "attachment", 10) ? 1 : text ? p->name && d == NULL && m->nparts > 1 : !p->id || strncmp(p->type, "image/", 6);
            /* A name is only a name: no way to another directory. */
            for (char *q = p->name; q && *q; q++)
                if (*q == '/' || *q == '\\' || (unsigned char)*q < 32) *q = '_';
                else if (!strncmp(q, "\xE2\x80", 2) && (((unsigned char)q[2] >= 0xAA && (unsigned char)q[2] <= 0xAE) || ((unsigned char)q[2] & 0xFE) == 0x8E))
                    q[0] = q[1] = q[2] = '_';   /* no turning around: "gpj.exe" must not look like "exe.jpg" */
                else if (!strncmp(q, "\xE2\x81", 2) && (unsigned char)q[2] >= 0xA6 && (unsigned char)q[2] <= 0xA9)
                    q[0] = q[1] = q[2] = '_';
            if (p->name && (!strcmp(p->name, ".") || !strcmp(p->name, "..")))
                *p->name = '_';
            free(d);
            free(enc);
            free(id);
        }
    }
    free(type);
    free(h);
}

MailMsg *mail_parse(const char *raw, size_t n)
{
    MailMsg *m = calloc(1, sizeof *m);
    size_t body;
    if (!m || !(m->raw = malloc(n + 1))) {
        free(m);
        return NULL;
    }
    if (n) memcpy(m->raw, raw, n);
    m->raw[m->n = n] = '\0';
    m->head = head_end(m->raw, n, &body);
    split(m, m->raw, n, 0, 0, "text/plain");
    return m;
}

void mail_free(MailMsg *m)
{
    if (!m)
        return;
    for (int i = 0; i < m->nparts; i++) {
        free(m->part[i].type);
        free(m->part[i].name);
        free(m->part[i].id);
        free(m->part[i].charset);
    }
    for (struct header *h = m->asked, *n; h; h = n) {
        n = h->next;
        free(h->name);
        free(h->value);
        free(h);
    }
    free(m->part);
    free(m->raw);
    free(m);
}

const char *mail_header(const MailMsg *cm, const char *name)
{
    MailMsg *m = (MailMsg *)cm;         /* what was decoded is kept; the message is the same */
    for (struct header *h = m->asked; h; h = h->next)
        if (!strcasecmp(h->name, name))
            return h->value;
    char *raw = raw_header(m->raw, m->head, name);
    struct header *h = calloc(1, sizeof *h);
    if (h) {
        h->name = strdup(name);
        static const char *const lists[] = { "From", "To", "Cc", "Bcc", "Reply-To", "Sender" };
        int list = 0;
        for (size_t i = 0; i < sizeof lists / sizeof *lists; i++) list |= !strcasecmp(name, lists[i]);
        h->value = !raw ? strdup("") : list ? decode_list(raw) : mail_decode_words(raw);
    }
    free(raw);
    if (!h || !h->name || !h->value) {
        if (h) free(h->name), free(h->value);
        free(h);
        return "";
    }
    h->next = m->asked;
    m->asked = h;
    return h->value;
}

time_t mail_date(const MailMsg *m) { return parse_date(mail_header(m, "Date")); }
int    mail_parts(const MailMsg *m) { return m->nparts; }

int mail_part(const MailMsg *m, int i, MailPart *o)
{
    if (i < 0 || i >= m->nparts)
        return -1;
    const struct part *p = &m->part[i];
    *o = (MailPart){ p->type, p->name ? p->name : "", p->id ? p->id : "", p->attachment };
    return 0;
}

char *mail_part_data(const MailMsg *m, int i, size_t *n)
{
    struct buf b = { 0 };
    if (i < 0 || i >= m->nparts)
        return NULL;
    const struct part *p = &m->part[i];
    if (p->encoding == BASE64) unbase64(&b, p->s, p->n);
    else if (p->encoding == QUOTED) unquote(&b, p->s, p->n, 0);
    else put(&b, p->s, p->n);
    if (n) *n = b.n;
    return take(&b);
}

char *mail_part_text(const MailMsg *m, int i)
{
    size_t n;
    char *d = mail_part_data(m, i, &n);
    if (!d)
        return NULL;
    const struct part *p = &m->part[i];
    char *u = mail_to_utf8(d, n, p->charset ? p->charset : "");
    free(d);
    if (!u)
        return NULL;
    char *w = u;
    for (char *r = u; *r; r++) {
        if (*r == '\r' && r[1] == '\n') continue;
        *w++ = *r == '\r' ? '\n' : *r;
    }
    *w = '\0';
    if (!p->flowed || strcmp(p->type, "text/plain"))
        return u;
    /* format=flowed: a line that ends with a space goes on in the next one
       with as many > before it. */
    struct buf b = { 0 };
    int open = -1;                      /* the quotes of the paragraph that goes on */
    for (char *l = u; *l;) {
        char *e = l + strcspn(l, "\n"), *s = l;
        int q = 0;
        while (*s == '>') s++, q++;
        if (s < e && *s == ' ') s++;
        size_t len = (size_t)(e - s);
        int sig = len == 3 && !memcmp(s, "-- ", 3), soft = len && s[len - 1] == ' ' && !sig;
        if (open >= 0 && (open != q || sig))
            put(&b, "\n", 1), open = -1;
        if (open < 0) {
            for (int k = 0; k < q; k++) put(&b, ">", 1);
            if (q) put(&b, " ", 1);
        }
        put(&b, s, soft && p->delsp ? len - 1 : len);
        if (soft) open = q;
        else put(&b, "\n", 1), open = -1;
        l = *e ? e + 1 : e;
    }
    if (open >= 0) put(&b, "\n", 1);
    free(u);
    return take(&b);
}

int mail_body(const MailMsg *m, int html)
{
    const char *want = html ? "text/html" : "text/plain", *other = html ? "text/plain" : "text/html";
    int second = -1;
    for (int i = 0; i < m->nparts; i++) {
        const struct part *p = &m->part[i];
        if (p->attachment)
            continue;
        if (!strcmp(p->type, want) && (second < 0 || (p->alternative && p->alternative == m->part[second].alternative)))
            return i;
        if (!strcmp(p->type, other) && second < 0)
            second = i;
    }
    return second;
}

/* ---- Addresses ------------------------------------------------------------------------------ */

static void add(char *s, size_t max, char c)
{
    size_t n = strlen(s);
    if (n + 1 < max) {
        s[n] = c;
        s[n + 1] = '\0';
    }
}

int mail_address(const char *p, int i, MailAddress *o)
{
    int r;
    while ((r = mail_address_next(&p, o)) == 0 && i-- > 0)
        ;
    return r;
}

int mail_address_next(const char **list, MailAddress *o)
{
    for (const char *p = *list;;) {
        char words[256] = "", in[256] = "", note[128] = "";
        int angle = 0, any = 0;
        while (*p == ',' || *p == ';' || isspace((unsigned char)*p)) p++;
        if (!*p) {
            *list = p;
            return -1;
        }
        for (int depth = 0; *p; p++) {
            if (depth || *p == '(') {   /* (a comment): in old mail, the name */
                if (*p == '(' && depth++ == 0) continue;
                if (*p == ')' && --depth == 0) continue;
                add(note, sizeof note, *p);
            } else if (*p == '"') {
                for (p++; *p && *p != '"'; p++) {
                    if (*p == '\\' && p[1]) p++;
                    add(words, sizeof words, *p);
                }
                if (!*p) break;
            } else if (*p == '<') {
                angle = 1;
                for (p++; *p && *p != '>'; p++)
                    if (!isspace((unsigned char)*p)) add(in, sizeof in, *p);
                if (!*p) break;
            } else if (*p == ',' || *p == ';') {
                break;
            } else if (*p == ':' && !angle && !strchr(words, '@')) {
                *words = '\0';          /* a group's name: its members follow */
            } else {
                add(words, sizeof words, *p);
            }
            any = 1;
        }
        size_t n = strlen(words);
        while (n && isspace((unsigned char)words[n - 1])) words[--n] = '\0';
        char *w = words;
        while (isspace((unsigned char)*w)) w++;
        if (!any || (!angle && !*w))
            continue;
        *list = p;
        snprintf(o->address, sizeof o->address, "%s", angle ? in : w);
        snprintf(o->name, sizeof o->name, "%.*s", (int)sizeof o->name - 1, angle ? w : note);
        whole_letters(o->name);
        return 0;
    }
}

void mail_address_text(const MailAddress *a, char *out, size_t n)
{
    struct buf b = { 0 };
    if (!*a->name) {
        snprintf(out, n, "%s", a->address);
        return;
    }
    int quote = strpbrk(a->name, "()<>[]:;@\\,.\"") != NULL;
    if (quote) put(&b, "\"", 1);
    for (const char *p = a->name; *p; p++) {
        if (*p == '"' || *p == '\\') put(&b, "\\", 1);
        put(&b, p, 1);
    }
    if (quote) put(&b, "\"", 1);
    snprintf(out, n, "%s <%s>", b.s ? b.s : "", a->address);
    free(b.s);
}

int mail_address_ok(const char *a)
{
    const char *at = strrchr(a, '@');
    if (!at || at == a || !at[1] || at[1] == '.' || strlen(a) > 254)
        return 0;
    for (const char *p = a; *p; p++)
        if ((unsigned char)*p <= 32 || *p == 127 || strchr("<>(),;:\\\"[]", *p))
            return 0;
    return 1;
}

/* ---- Writing ----------------------------------------------------------------------------------- */

static int plain(const char *s) { for (; *s; s++) if ((unsigned char)*s >= 127 || (unsigned char)*s < 32) return 0; return 1; }

/* A header's text: as it is, folded at spaces, or in encoded words. col:
   how far the line is already. */
static void put_text(struct buf *b, const char *s, int col)
{
    if (plain(s) && !strstr(s, "=?")) {
        while (*s) {
            size_t n = strcspn(s + (*s == ' '), " ") + (*s == ' ');
            if (col + (int)n > 76 && *s == ' ' && col > 1 && s[1] && s[1] != ' ') {
                puts_(b, "\r\n");
                col = 0;
            }
            put(b, s, n);
            col += (int)n;
            s += n;
        }
        return;
    }
    while (*s) {                        /* 45 bytes a word, no letter cut in two */
        size_t n = strlen(s) > 42 ? 42 : strlen(s);
        while (n > 1 && ((unsigned char)s[n] & 0xC0) == 0x80) n--;
        puts_(b, "=?utf-8?B?");
        struct buf clean = { 0 };
        for (size_t i = 0; i < n; i++) {
            char c = (unsigned char)s[i] < 32 ? ' ' : s[i];
            put(&clean, &c, 1);
        }
        if (clean.s) base64(b, clean.s, clean.n, 0);
        free(clean.s);
        puts_(b, "?=");
        s += n;
        if (*s) puts_(b, "\r\n ");
    }
}

static int put_list(struct buf *b, const char *head, const char *list, char *why, size_t nwhy)
{
    MailAddress a;
    const char *p = list;
    if (!list || mail_address_next(&p, &a) != 0)
        return 0;
    putf(b, "%s: ", head);
    p = list;
    for (int i = 0; mail_address_next(&p, &a) == 0; i++) {
        if (!mail_address_ok(a.address) || !plain(a.address)) {
            snprintf(why, nwhy, "not an address: %.150s", a.address);
            return -1;
        }
        if (i) puts_(b, ",\r\n ");
        if (*a.name && !plain(a.name)) {
            put_text(b, a.name, 10);
            putf(b, " <%s>", a.address);
        } else {
            char t[600];
            mail_address_text(&a, t, sizeof t);
            puts_(b, t);
        }
    }
    puts_(b, "\r\n");
    return 0;
}

static void put_id_list(struct buf *b, const char *head, const char *ids)
{
    if (!ids || !*ids)
        return;
    putf(b, "%s:", head);
    for (const char *p = ids; (p = strchr(p, '<')) != NULL;) {
        size_t n = strcspn(p, "> \r\n");
        if (p[n] == '>' && n < 500) {
            puts_(b, p == ids || b->s[b->n - 1] == ':' ? " " : "\r\n ");
            put(b, p, n + 1);
        }
        p += n;
    }
    puts_(b, "\r\n");
}

/* Text as it was typed: quoted-printable, so nothing on the way changes
   it; long paragraphs stay one line. */
static void put_quoted(struct buf *b, const char *s)
{
    int col = 0;
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        char t[4];
        size_t n = 1;
        if (c == '\r' && s[1] == '\n')
            continue;
        if (c == '\n') {
            puts_(b, "\r\n");
            col = 0;
            continue;
        }
        t[0] = (char)c;
        int last = s[1] == '\n' || s[1] == '\0' || (s[1] == '\r' && s[2] == '\n');
        if (c >= 127 || (c < 32 && c != '\t') || c == '=' || ((c == ' ' || c == '\t') && last) || (c == '.' && !col) || (c == 'F' && !col))
            n = (size_t)snprintf(t, sizeof t, "=%02X", c);
        if (col + (int)n > 75) {
            puts_(b, "=\r\n");
            col = 0;
        }
        put(b, t, n);
        col += (int)n;
    }
    if (col) puts_(b, "\r\n");
}

static const char *type_of(const char *name)
{
    static const char *const known[] = {
        "txt", "text/plain", "htm", "text/html", "html", "text/html", "csv", "text/csv", "pdf", "application/pdf", "png", "image/png", "jpg", "image/jpeg", "jpeg", "image/jpeg",
        "gif", "image/gif", "webp", "image/webp", "bmp", "image/bmp", "zip", "application/zip", "gz", "application/gzip", "tar", "application/x-tar", "7z", "application/x-7z-compressed",
        "docx", "application/vnd.openxmlformats-officedocument.wordprocessingml.document", "xlsx", "application/vnd.openxmlformats-officedocument.spreadsheetml.sheet",
        "odt", "application/vnd.oasis.opendocument.text", "ods", "application/vnd.oasis.opendocument.spreadsheet", "mp3", "audio/mpeg", "ogg", "audio/ogg", "flac", "audio/flac",
        "wav", "audio/x-wav", "mp4", "video/mp4", "ics", "text/calendar", "vcf", "text/vcard", "eml", "message/rfc822", "json", "application/json", "xml", "application/xml",
    };
    const char *dot = strrchr(name, '.');
    for (size_t i = 0; dot && i < sizeof known / sizeof *known; i += 2)
        if (!strcasecmp(dot + 1, known[i])) return known[i + 1];
    return "application/octet-stream";
}

static void random_text(char out[25])
{
    unsigned char r[12];
    FILE *f = fopen("/dev/urandom", "rb");
    if (!f || fread(r, 1, sizeof r, f) != sizeof r) {
        struct timespec t;              /* only to be different each time */
        clock_gettime(CLOCK_REALTIME, &t);
        uint64_t x = (uint64_t)t.tv_nsec * 6364136223846793005u ^ (uint64_t)t.tv_sec ^ (uint64_t)getpid() << 40;
        for (size_t i = 0; i < sizeof r; i++) r[i] = (unsigned char)((x = x * 6364136223846793005u + 1442695040888963407u) >> 56);
    }
    if (f) fclose(f);
    for (int i = 0; i < 12; i++) sprintf(out + 2 * i, "%02x", r[i]);
}

static int put_file(struct buf *b, const char *path, const char *edge, char *why, size_t nwhy)
{
    const char *name = strrchr(path, '/') ? strrchr(path, '/') + 1 : path;
    struct buf data = { 0 };
    struct stat st;
    char t[16384];
    size_t n;
    FILE *f = fopen(path, "rb");
    if (!f || fstat(fileno(f), &st) != 0 || !S_ISREG(st.st_mode)) {
        snprintf(why, nwhy, "%.150s: %s", name, f ? "not a file" : strerror(errno));
        if (f) fclose(f);
        return -1;
    }
    while ((n = fread(t, 1, sizeof t, f)) > 0) put(&data, t, n);
    int bad = ferror(f);
    fclose(f);
    if (bad || data.failed) {
        snprintf(why, nwhy, "%.150s: %s", name, bad ? "it cannot be read" : "out of memory");
        free(data.s);
        return -1;
    }
    /* A message is not encoded again (RFC 2046, 5.2.1): sent as a plain file. */
    const char *type = type_of(name);
    if (!strncmp(type, "message/", 8)) type = "application/octet-stream";
    putf(b, "--%s\r\nContent-Type: %s", edge, type);
    char put_name[1000], *o = put_name;
    if (plain(name) && !strpbrk(name, "\"\\")) {
        snprintf(put_name, sizeof put_name, "filename=\"%.250s\"", name);
    } else {
        o += sprintf(o, "filename*=utf-8''");
        for (const char *p = name; *p && o < put_name + sizeof put_name - 5; p++)
            o += sprintf(o, isalnum((unsigned char)*p) || strchr("._-", *p) ? "%c" : "%%%02X", (unsigned char)*p);
    }
    putf(b, "\r\nContent-Transfer-Encoding: base64\r\nContent-Disposition: attachment;\r\n %s\r\n\r\n", put_name);
    base64(b, data.s ? data.s : "", data.n, 1);
    free(data.s);
    return 0;
}

char *mail_write(const MailDraft *d, int bcc, size_t *n, char *why, size_t nwhy)
{
    static const char days[] = "SunMonTueWedThuFriSat", months[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
    struct buf b = { 0 };
    char id[25], from[600];
    time_t now = d->date ? d->date : time(NULL);
    struct tm l;
    snprintf(why, nwhy, "out of memory");
    localtime_r(&now, &l);
    int off = (int)((utc(l.tm_year + 1900, l.tm_mon + 1, l.tm_mday, l.tm_hour, l.tm_min, l.tm_sec) - now) / 60);
    putf(&b, "Date: %.3s, %d %.3s %d %02d:%02d:%02d %c%02d%02d\r\n", days + l.tm_wday * 3, l.tm_mday, months + l.tm_mon * 3, l.tm_year + 1900, l.tm_hour, l.tm_min, l.tm_sec,
         off < 0 ? '-' : '+', abs(off) / 60, abs(off) % 60);
    mail_address_text(&d->from, from, sizeof from);
    if (put_list(&b, "From", from, why, nwhy) != 0 || put_list(&b, "To", d->to, why, nwhy) != 0 || put_list(&b, "Cc", d->cc, why, nwhy) != 0 ||
        (bcc && put_list(&b, "Bcc", d->bcc, why, nwhy) != 0)) {
        free(b.s);
        return NULL;
    }
    puts_(&b, "Subject: ");
    put_text(&b, d->subject ? d->subject : "", 9);
    random_text(id);
    const char *at = strrchr(d->from.address, '@');
    putf(&b, "\r\nMessage-ID: <%s%s>\r\n", id, at ? at : "@localhost");
    put_id_list(&b, "In-Reply-To", d->in_reply_to);
    put_id_list(&b, "References", d->references);
    puts_(&b, "MIME-Version: 1.0\r\n");
    int files = d->files && d->files[0];
    char edge[40];
    random_text(id);
    snprintf(edge, sizeof edge, "=_%s", id);
    if (files)
        putf(&b, "Content-Type: multipart/mixed; boundary=\"%s\"\r\n\r\n--%s\r\n", edge, edge);
    puts_(&b, "Content-Type: text/plain; charset=utf-8\r\nContent-Transfer-Encoding: quoted-printable\r\n\r\n");
    put_quoted(&b, d->body ? d->body : "");
    for (int i = 0; files && d->files[i]; i++) {
        if (i == 0) puts_(&b, "\r\n");
        if (put_file(&b, d->files[i], edge, why, nwhy) != 0) {
            free(b.s);
            return NULL;
        }
    }
    if (files)
        putf(&b, "--%s--\r\n", edge);
    if (n) *n = b.n;
    char *r = take(&b);
    if (r && nwhy) *why = '\0';
    return r;
}
