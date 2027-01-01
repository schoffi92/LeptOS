/*
 * text.c - what mail text goes through: base64, quoted-printable,
 * character sets, encoded words, dates; HTML as plain text.
 */
#include <ctype.h>

#include "mail_in.h"
#include "charsets.h"

void put(struct buf *b, const char *s, size_t n)
{
    if (b->failed)
        return;
    if (b->n + n + 1 > b->cap) {
        size_t cap = (b->n + n + 1) * 3 / 2 + 64;
        char *t = realloc(b->s, cap);
        if (!t) {
            b->failed = 1;
            return;
        }
        b->s = t;
        b->cap = cap;
    }
    if (n)
        memcpy(b->s + b->n, s, n);
    b->s[b->n += n] = '\0';
}
void puts_(struct buf *b, const char *s) { put(b, s, strlen(s)); }

void putf(struct buf *b, const char *fmt, ...)
{
    char t[1200];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(t, sizeof t, fmt, ap);
    va_end(ap);
    if (n > 0)
        put(b, t, (size_t)n < sizeof t ? (size_t)n : sizeof t - 1);
}

void put_rune(struct buf *b, uint32_t c)
{
    char t[4];
    if (c > 0x10FFFF || (c >= 0xD800 && c < 0xE000))
        c = 0xFFFD;
    if (c < 0x80) {
        t[0] = (char)c;
        put(b, t, 1);
    } else if (c < 0x800) {
        t[0] = (char)(0xC0 | c >> 6);
        t[1] = (char)(0x80 | (c & 63));
        put(b, t, 2);
    } else if (c < 0x10000) {
        t[0] = (char)(0xE0 | c >> 12);
        t[1] = (char)(0x80 | (c >> 6 & 63));
        t[2] = (char)(0x80 | (c & 63));
        put(b, t, 3);
    } else {
        t[0] = (char)(0xF0 | c >> 18);
        t[1] = (char)(0x80 | (c >> 12 & 63));
        t[2] = (char)(0x80 | (c >> 6 & 63));
        t[3] = (char)(0x80 | (c & 63));
        put(b, t, 4);
    }
}

char *take(struct buf *b)
{
    if (!b->s)
        put(b, "", 0);
    if (b->failed) {
        free(b->s);
        return NULL;
    }
    return b->s;
}

/* ---- Encodings -------------------------------------------------------------- */

static int six(int c)
{
    return c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52 : c == '+' || c == '-' ? 62 : c == '/' || c == '_' ? 63 : -1;
}

void unbase64(struct buf *out, const char *s, size_t n)
{
    uint32_t v = 0;
    int bits = 0;
    char t[768];
    size_t k = 0;
    for (size_t i = 0; i < n; i++) {
        int x = six((unsigned char)s[i]);
        if (s[i] == '=') {              /* the end; another piece may follow */
            bits = 0;
            continue;
        }
        if (x < 0)
            continue;
        v = v << 6 | (uint32_t)x;
        if ((bits += 6) >= 8) {
            t[k++] = (char)(v >> (bits -= 8));
            if (k == sizeof t) {
                put(out, t, k);
                k = 0;
            }
        }
    }
    put(out, t, k);
}

void base64(struct buf *out, const char *s, size_t n, int wrap)
{
    static const char a[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    int col = 0;
    for (size_t i = 0; i < n; i += 3) {
        uint32_t v = (uint32_t)(unsigned char)s[i] << 16 | (i + 1 < n ? (uint32_t)(unsigned char)s[i + 1] << 8 : 0) | (i + 2 < n ? (unsigned char)s[i + 2] : 0);
        char t[4] = { a[v >> 18], a[v >> 12 & 63], i + 1 < n ? a[v >> 6 & 63] : '=', i + 2 < n ? a[v & 63] : '=' };
        put(out, t, 4);
        if (wrap && (col += 4) >= 76) {
            put(out, "\r\n", 2);
            col = 0;
        }
    }
    if (wrap && col)
        put(out, "\r\n", 2);
}

static int hex(int c) { return c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1; }

void unquote(struct buf *out, const char *s, size_t n, int header)
{
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (c == '_' && header) {
            c = ' ';
        } else if (c == '=') {
            size_t k = i + 1;
            if (k + 1 < n && hex((unsigned char)s[k]) >= 0 && hex((unsigned char)s[k + 1]) >= 0) {
                c = (char)(hex((unsigned char)s[k]) << 4 | hex((unsigned char)s[k + 1]));
                i += 2;
            } else {                    /* a line that goes on (spaces may stand before its end) */
                while (k < n && (s[k] == ' ' || s[k] == '\t')) k++;
                if (k >= n || s[k] == '\n' || (s[k] == '\r' && (k + 1 >= n || s[k + 1] == '\n'))) {
                    i = k < n && s[k] == '\r' ? k + 1 : k;
                    continue;
                }
            }
        } else if ((c == ' ' || c == '\t') && !header) {        /* at a line's end they are not part of it */
            size_t k = i;
            while (k < n && (s[k] == ' ' || s[k] == '\t')) k++;
            if (k >= n || s[k] == '\r' || s[k] == '\n') {
                i = k - 1;
                continue;
            }
        }
        put(out, &c, 1);
    }
}

/* ---- Character sets --------------------------------------------------------------- */

static int is_utf8(const char *s, size_t n)
{
    const unsigned char *p = (const unsigned char *)s, *e = p + n;
    while (p < e) {
        int k = *p < 0x80 ? 0 : *p >= 0xC2 && *p < 0xE0 ? 1 : *p >= 0xE0 && *p < 0xF0 ? 2 : *p >= 0xF0 && *p < 0xF5 ? 3 : -1;
        if (k < 0 || e - p <= k)
            return 0;
        for (int i = 1; i <= k; i++)
            if ((p[i] & 0xC0) != 0x80)
                return 0;
        p += k + 1;
    }
    return 1;
}

/* The two-byte sets of older mail. */
enum { NO, SJIS, EUC_JP, JP_2022, GBK, BIG5, KOREAN };
static int two_byte(const char *name)
{
    static const struct { const char *name; int set; } known[] = {
        { "shift_jis", SJIS }, { "shift-jis", SJIS }, { "sjis", SJIS }, { "x-sjis", SJIS }, { "cp932", SJIS }, { "windows-31j", SJIS }, { "ms_kanji", SJIS },
        { "euc-jp", EUC_JP }, { "x-euc-jp", EUC_JP }, { "iso-2022-jp", JP_2022 }, { "iso-2022-jp-ms", JP_2022 }, { "iso-2022-jp-1", JP_2022 }, { "iso-2022-jp-2", JP_2022 }, { "csiso2022jp", JP_2022 },
        { "gb2312", GBK }, { "gbk", GBK }, { "gb18030", GBK }, { "gb_2312-80", GBK }, { "x-gbk", GBK }, { "cp936", GBK }, { "euc-cn", GBK }, { "big5", BIG5 }, { "big5-hkscs", BIG5 }, { "cn-big5", BIG5 }, { "cp950", BIG5 },
        { "euc-kr", KOREAN }, { "ks_c_5601-1987", KOREAN }, { "ks_c_5601", KOREAN }, { "cp949", KOREAN }, { "windows-949", KOREAN }, { "uhc", KOREAN },
    };
    for (size_t i = 0; i < sizeof known / sizeof *known; i++)
        if (!strcasecmp(name, known[i].name)) return known[i].set;
    return NO;
}

static void from_two(struct buf *o, const unsigned char *p, size_t n, int set)
{
    enum { LETTERS, KANJI, KANA, OTHER } mode = LETTERS;        /* ISO-2022-JP: what the last escape chose */
    for (size_t i = 0; i < n;) {
        unsigned a = p[i], b = i + 1 < n ? p[i + 1] : 0, c = 0;
        size_t k = 2;
        if (set == JP_2022) {
            if (a == 27 && i + 2 < n && (b == '(' || b == '$')) {
                c = p[i + 2];
                mode = b == '(' ? c == 'I' ? KANA : LETTERS : c == 'B' || c == '@' ? KANJI : OTHER;
                i += b == '$' && c == '(' ? 4 : 3;
                continue;
            }
            if (a == '\n' || a == '\r') mode = LETTERS;
            if (a > 32 && a < 127 && mode >= KANJI) {
                if (mode == KANA) c = 0xFF40 + a, k = 1;
                else if (mode == KANJI && b > 32 && b < 127) c = cjk_jis[a - 33][b - 33];
                put_rune(o, c ? c : 0xFFFD);
                i += k;
                continue;
            }
        }
        if (a < 0x80) {
            put_rune(o, a);
            i++;
            continue;
        }
        if (set == SJIS) {
            unsigned r = a < 0xA0 ? a - 0x81 : a - 0xC1, t = b - 0x40 - (b > 0x7F);
            if (a >= 0xA1 && a <= 0xDF) c = 0xFEC0 + a, k = 1;
            else if (a >= 0x81 && a <= 0xEF && a != 0xA0 && b >= 0x40 && b != 0x7F && b <= 0xFC) c = cjk_jis[r * 2 + t / 94][t % 94];
        } else if (set == EUC_JP) {
            if (a == 0x8E && b >= 0xA1 && b <= 0xDF) c = 0xFEC0 + b;
            else if (a == 0x8F) k = 3;  /* (JIS X 0212: not known) */
            else if (a >= 0xA1 && a <= 0xFE && b >= 0xA1 && b <= 0xFE) c = cjk_jis[a - 0xA1][b - 0xA1];
        } else if (a >= 0x81 && a <= 0xFE) {
            if (set == GBK && b >= '0' && b <= '9') k = 4;      /* (four bytes: rare signs, not known) */
            else if (b >= 0x40 && b <= 0xFE) c = (set == GBK ? cjk_gbk : set == BIG5 ? cjk_big5 : cjk_korean)[a - 0x81][b - 0x40];
        }
        if (!c && k == 2 && (b < 0x80 || a == 0x80 || a == 0xFF)) k = 1;    /* (what follows may be a letter of its own) */
        put_rune(o, c ? c : 0xFFFD);
        i += k;
    }
}

static const unsigned short *one_byte(const char *name)
{
    size_t n = strlen(name);
    for (size_t i = 0; n && i < sizeof charsets / sizeof *charsets; i++)
        for (const char *p = charsets[i].names; *p;) {
            size_t k = strcspn(p, " ");
            if (k == n && !strncasecmp(p, name, n))
                return charsets[i].u;
            p += k + (p[k] == ' ');
        }
    return NULL;
}

static void to_utf8(struct buf *o, const char *s, size_t n, const char *charset)
{
    const unsigned char *p = (const unsigned char *)s;
    if (!strncasecmp(charset, "utf-16", 6) || !strncasecmp(charset, "utf-32", 6)) {
        int w = charset[4] == '1' ? 2 : 4, big = strcasecmp(charset + 6, "le") != 0;
        if (n >= 2 && p[0] == 0xFF && p[1] == 0xFE) big = 0;
        if (n >= 2 && p[0] == 0xFE && p[1] == 0xFF) big = 1;
        for (size_t i = 0; i + (size_t)w <= n; i += (size_t)w) {
            uint32_t c = 0;
            for (int k = 0; k < w; k++)
                c |= (uint32_t)p[i + (size_t)k] << 8 * (big ? w - 1 - k : k);
            if (w == 2 && c >= 0xD800 && c < 0xDC00 && i + 4 <= n) {
                uint32_t d = big ? (uint32_t)p[i + 2] << 8 | p[i + 3] : (uint32_t)p[i + 3] << 8 | p[i + 2];
                if (d >= 0xDC00 && d < 0xE000) {
                    c = 0x10000 + ((c - 0xD800) << 10) + (d - 0xDC00);
                    i += 2;
                }
            }
            if (c != 0xFEFF && c)
                put_rune(o, c);
        }
        return;
    }
    int two = two_byte(charset);
    if (two == JP_2022 || (two && !is_utf8(s, n))) {
        from_two(o, p, n, two);
        return;
    }
    const unsigned short *t = strncasecmp(charset, "utf-8", 5) && strcasecmp(charset, "utf8") ? one_byte(charset) : NULL;
    if (!t || !strcasecmp(charset, "us-ascii")) {
        if (is_utf8(s, n)) {
            if (n >= 3 && !memcmp(s, "\xEF\xBB\xBF", 3)) s += 3, n -= 3;
            put(o, s, n);
            return;
        }
        if (!strncasecmp(charset, "utf", 3)) {  /* said to be, and is only partly */
            for (size_t i = 0; i < n;) {
                size_t k = p[i] < 0x80 ? 1 : p[i] < 0xE0 ? 2 : p[i] < 0xF0 ? 3 : 4;
                if (i + k <= n && is_utf8(s + i, k)) put(o, s + i, k), i += k;
                else put_rune(o, 0xFFFD), i++;
            }
            return;
        }
        t = one_byte("windows-1252");
    }
    for (size_t i = 0; i < n; i++)
        put_rune(o, p[i] < 0x80 ? p[i] : t[p[i] - 128] ? t[p[i] - 128] : 0xFFFD);
}

char *mail_to_utf8(const char *s, size_t n, const char *charset)
{
    struct buf b = { 0 };
    to_utf8(&b, s, n, charset ? charset : "");
    if (b.s && memchr(b.s, 0, b.n)) {   /* a 0 would end the text for whoever reads it */
        size_t k = 0;
        for (size_t i = 0; i < b.n; i++)
            if (b.s[i]) b.s[k++] = b.s[i];
        b.s[b.n = k] = '\0';
    }
    return take(&b);
}

void whole_letters(char *s)
{
    size_t n = strlen(s), k = n;
    while (k && ((unsigned char)s[k - 1] & 0xC0) == 0x80) k--;
    if (!k || (unsigned char)s[k - 1] < 0xC0)
        return;
    unsigned char c = (unsigned char)s[k - 1];
    if (n - k + 1 < (c < 0xE0 ? 2u : c < 0xF0 ? 3u : 4u)) s[k - 1] = '\0';
}

/* An encoded word at p: where its text begins, and *e where that ends. The
   last "?=" found is remembered: a long line is looked through once. */
static const char *word_at(const char *p, const char **e)
{
    if (p[0] != '=' || p[1] != '?')
        return NULL;
    const char *q = p + 2;
    while (*q && *q != '?' && *q != ' ' && q - p < 42) q++;
    if (*q != '?' || !q[1] || !strchr("bBqQ", q[1]) || q[2] != '?')
        return NULL;
    q += 3;
    if (*e && *e < q) *e = strstr(q, "?=");
    return *e ? q : NULL;
}

/* Bytes that say nothing about themselves are guessed; no control characters. */
static char *tidy(char *r)
{
    if (r && !is_utf8(r, strlen(r))) {
        char *u = mail_to_utf8(r, strlen(r), "");
        free(r);
        r = u;
    }
    for (char *p = r; p && *p; p++)
        if ((unsigned char)*p < 32 || *p == 127)
            *p = ' ';
    return r;
}

char *decode_list(const char *h)
{
    struct buf b = { 0 };
    int quote = 0, note = 0, angle = 0;
    const char *e = h, *q;
    for (const char *p = h; *p;) {
        if (angle || !(q = word_at(p, &e))) {
            if (*p == '\\' && (quote || note) && p[1]) put(&b, p++, 1);
            else if (*p == '"' && !note && !angle) quote = !quote;
            else if (!quote && *p == '(' && !angle) note++;
            else if (!quote && *p == ')' && note) note--;
            else if (!quote && !note && *p == '<') angle = 1;
            else if (*p == '>') angle = 0;
            put(&b, p++, 1);
            continue;
        }
        const char *end = e + 2;        /* and the words after it, as long as nothing else stands between */
        for (;;) {
            const char *next = end + strspn(end, " \t");
            if (!word_at(next, &e)) break;
            end = e + 2;
        }
        struct buf raw = { 0 };
        put(&raw, p, (size_t)(end - p));
        char *t = raw.s && !raw.failed ? mail_decode_words(raw.s) : NULL;
        free(raw.s);
        if (!t) {
            b.failed = 1;
            break;
        }
        int own = !quote && !note && strpbrk(t, "()<>[]:;@\\,.\"") != NULL;
        if (own) put(&b, "\"", 1);
        for (const char *s = t; *s; s++) {
            if (note && strchr("()\\", *s)) {
                put(&b, "'", 1);
                continue;
            }
            if (!note && (quote || own) && (*s == '"' || *s == '\\')) put(&b, "\\", 1);
            put(&b, s, 1);
        }
        if (own) put(&b, "\"", 1);
        free(t);
        p = end;
    }
    return tidy(take(&b));
}

char *mail_decode_words(const char *h)
{
    struct buf b = { 0 }, bytes = { 0 };
    char set[40] = "";                  /* of the words before, whose bytes wait: a letter may be cut in two */
    const char *gap = NULL;             /* spaces after an encoded word: dropped before another */
    size_t plain = 0;
    const char *e = h;
    for (const char *p = h;; p++) {
        const char *q2 = word_at(p, &e);
        if (q2) {
            char name[40];
            size_t n = strcspn(p + 2, "?*");    /* (a language may follow after a *) */
            if (n >= sizeof name) n = sizeof name - 1;
            memcpy(name, p + 2, n);
            name[n] = '\0';
            if (plain) {
                if (!gap) {
                    put(&b, h, plain);
                }
            }
            if (bytes.n && strcasecmp(name, set)) {
                to_utf8(&b, bytes.s, bytes.n, set);
                bytes.n = 0;
            }
            strcpy(set, name);
            if ((q2[-2] | 32) == 'b') unbase64(&bytes, q2, (size_t)(e - q2));
            else unquote(&bytes, q2, (size_t)(e - q2), 1);
            p = h = e + 2;
            gap = h;
            plain = 0;
            while (h[plain] == ' ' || h[plain] == '\t') plain++;
            p = h + plain - 1;
            continue;
        }
        if (gap && (*p != ' ' && *p != '\t')) {
            to_utf8(&b, bytes.s ? bytes.s : "", bytes.n, set);
            bytes.n = 0;
            gap = NULL;
        }
        if (!*p) {
            put(&b, h, strlen(h));
            break;
        }
        plain = (size_t)(p + 1 - h);
    }
    free(bytes.s);
    return tidy(take(&b));
}

/* ---- Dates ----------------------------------------------------------------------------- */

time_t utc(int y, int mo, int d, int h, int mi, int s)
{
    y -= mo <= 2;                       /* days since 1970, by years that begin in March */
    int era = (y >= 0 ? y : y - 399) / 400, yoe = y - era * 400, doy = (153 * (mo + (mo > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    int64_t days = (int64_t)era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
    return (time_t)(days * 86400 + h * 3600 + mi * 60 + s);
}

time_t parse_date(const char *s)        /* Fri, 21 Nov 1997 09:55:06 -0600 (comment) */
{
    static const char mon[] = "janfebmaraprmayjunjulaugsepoctnovdec";
    int d, y, h = 0, mi = 0, sec = 0, n = 0, m = -1;
    char name[4] = "", zone[8] = "";
    const char *c = strchr(s, ',');
    if (c) s = c + 1;
    while (*s && !isdigit((unsigned char)*s)) s++;
    if (sscanf(s, "%d%*1[ -]%3[A-Za-z]%*[^0-9]%d%n", &d, name, &y, &n) < 3)
        return 0;
    for (int i = 0; i < 12; i++)
        if (!strncasecmp(mon + i * 3, name, 3)) m = i;
    if (m < 0 || d < 1 || d > 31)
        return 0;
    if (y < 50) y += 2000;
    else if (y < 1000) y += 1900;
    if (y < 1970 || y > 9999)
        return 0;
    if (sscanf(s + n, "%d:%d:%d", &h, &mi, &sec) < 2) h = mi = sec = 0;
    s += n;
    while (*s && *s != '+' && *s != '-' && !isalpha((unsigned char)*s)) s++;
    sscanf(s, "%7[-+0-9A-Za-z]", zone);
    int off = 0;
    if ((*zone == '+' || *zone == '-') && strlen(zone) >= 5) {
        off = ((zone[1] - '0') * 10 + zone[2] - '0') * 60 + (zone[3] - '0') * 10 + zone[4] - '0';
        if (*zone == '-') off = -off;
    } else {
        static const char *const old[] = { "EST", "EDT", "CST", "CDT", "MST", "MDT", "PST", "PDT" };
        static const int hours[] = { -5, -4, -6, -5, -7, -6, -8, -7 };
        for (int i = 0; i < 8; i++)
            if (!strcasecmp(zone, old[i])) off = hours[i] * 60;
    }
    if (h < 0 || h > 24 || mi < 0 || mi > 59 || sec < 0 || sec > 61 || off < -1500 || off > 1500)
        return 0;
    return utc(y, m + 1, d, h, mi, sec) - off * 60;
}

/* ---- HTML as text --------------------------------------------------------------------------- */

static size_t entity(struct buf *o, const char *s)      /* at an &: how long it is */
{
    static const struct { const char *name; unsigned c; } known[] = {
        { "amp", '&' }, { "lt", '<' }, { "gt", '>' }, { "quot", '"' }, { "apos", '\'' }, { "nbsp", 0xA0 }, { "copy", 0xA9 }, { "reg", 0xAE }, { "euro", 0x20AC }, { "pound", 0xA3 },
        { "ndash", 0x2013 }, { "mdash", 0x2014 }, { "lsquo", 0x2018 }, { "rsquo", 0x2019 }, { "ldquo", 0x201C }, { "rdquo", 0x201D }, { "bdquo", 0x201E }, { "hellip", 0x2026 }, { "bull", 0x2022 },
        { "middot", 0xB7 }, { "laquo", 0xAB }, { "raquo", 0xBB }, { "trade", 0x2122 }, { "deg", 0xB0 }, { "times", 0xD7 }, { "zwnj", 0x200C }, { "shy", 0xAD }, { "rarr", 0x2192 }, { "larr", 0x2190 },
        { "aacute", 0xE1 }, { "eacute", 0xE9 }, { "iacute", 0xED }, { "oacute", 0xF3 }, { "uacute", 0xFA }, { "auml", 0xE4 }, { "ouml", 0xF6 }, { "uuml", 0xFC }, { "szlig", 0xDF }, { "agrave", 0xE0 },
        { "egrave", 0xE8 }, { "ugrave", 0xF9 }, { "acirc", 0xE2 }, { "ecirc", 0xEA }, { "icirc", 0xEE }, { "ocirc", 0xF4 }, { "ucirc", 0xFB }, { "ccedil", 0xE7 }, { "Aacute", 0xC1 }, { "Eacute", 0xC9 },
        { "Iacute", 0xCD }, { "Oacute", 0xD3 }, { "Uacute", 0xDA }, { "Auml", 0xC4 }, { "Ouml", 0xD6 }, { "Uuml", 0xDC }, { "ntilde", 0xF1 }, { "aring", 0xE5 }, { "oslash", 0xF8 }, { "aelig", 0xE6 },
    };
    if (s[1] == '#') {
        char *e;
        unsigned long c = (s[2] | 32) == 'x' ? strtoul(s + 3, &e, 16) : strtoul(s + 2, &e, 10);
        if (c && c < 0x110000) {
            put_rune(o, c >= 128 && c < 160 ? one_byte("windows-1252")[c - 128] : (uint32_t)c);
            return (size_t)(e - s) + (*e == ';');
        }
    }
    size_t n = 0;
    while (isalnum((unsigned char)s[1 + n])) n++;
    for (size_t i = 0; i < sizeof known / sizeof *known; i++)
        if (strlen(known[i].name) == n && !strncmp(known[i].name, s + 1, n)) {
            put_rune(o, known[i].c);
            return n + 1 + (s[n + 1] == ';');
        }
    put(o, "&", 1);
    return 1;
}

static int tag_is(const char *p, const char *name)
{
    size_t n = strlen(name);
    return !strncasecmp(p, name, n) && !isalnum((unsigned char)p[n]);
}

char *mail_html_text(const char *p)
{
    struct buf b = { 0 };
    int lines = 2, space = 0, pre = 0;  /* newlines at the end of b (as if 2 at the start) */
    size_t link_at = 0;
    char link[600] = "";
    int unclosed[4] = { 0 };            /* of the skipped ones: no end of it comes any more */
    const char *e;
    while (*p) {
        if (!strncmp(p, "<!--", 4)) {
            e = strstr(p + 4, "-->");
            p = e ? e + 3 : p + strlen(p);
            continue;
        }
        if (*p == '<' && (isalpha((unsigned char)p[1]) || p[1] == '/' || p[1] == '!' || p[1] == '?')) {
            const char *t = p + 1;
            int end = *t == '/', want = 0;
            char q = 0;
            t += end;
            int value = 0;              /* after a =: only there quotes begin (title=it's) */
            for (e = t; *e && (*e != '>' || q); e++) {  /* a > may stand in quotes */
                if (q ? *e == q : value && (*e == '"' || *e == '\'')) q = q ? 0 : *e;
                if (!isspace((unsigned char)*e)) value = *e == '=';
            }
            if (!*e && q) e = t + strcspn(t, ">");      /* one that never ends: only the tag is lost */
            static const char *const skip[] = { "style", "script", "head", "title" };
            for (int i = 0; i < 4 && !end; i++)
                if (tag_is(t, skip[i]) && !unclosed[i]) {
                    char close[12];
                    const char *f = e;
                    snprintf(close, sizeof close, "</%s", skip[i]);
                    while (*f && strncasecmp(f, close, strlen(close))) f++;
                    while (*f && *f != '>') f++;
                    if (*f) e = f;
                    else unclosed[i] = 1;
                }
            if (tag_is(t, "br")) {
                put(&b, "\n", 1);
                lines++;
                space = 0;
            } else if (tag_is(t, "p") || tag_is(t, "blockquote") || tag_is(t, "ul") || tag_is(t, "ol") || tag_is(t, "table") || tag_is(t, "hr") || (((*t | 32) == 'h') && isdigit((unsigned char)t[1]))) {
                want = 2;
            } else if (tag_is(t, "div") || tag_is(t, "tr") || tag_is(t, "li") || tag_is(t, "pre")) {
                want = 1;
            } else if ((tag_is(t, "td") || tag_is(t, "th")) && end) {
                space = 1;
            }
            if (tag_is(t, "pre")) pre = !end;
            while (want && lines < want) {
                put(&b, "\n", 1);
                lines++;
                space = 0;
            }
            if (tag_is(t, "li") && !end) {
                puts_(&b, "\xE2\x80\xA2 ");
                lines = space = 0;
            }
            if (tag_is(t, "hr")) {
                puts_(&b, "----------\n");
                lines = 1;
            }
            if (tag_is(t, "a") && !end) {
                const char *h = t;
                *link = '\0';
                while (h < e && strncasecmp(h, "href", 4)) h++;
                if (h < e) {
                    h += 4;
                    while (h < e && (*h == ' ' || *h == '=')) h++;
                    char quote = *h == '"' || *h == '\'' ? *h++ : 0;
                    size_t n = 0;
                    while (h < e && n < sizeof link - 1 && (quote ? *h != quote : !isspace((unsigned char)*h))) link[n++] = *h++;
                    link[n] = '\0';
                }
                link_at = b.n + (space ? 1 : 0);
            } else if (tag_is(t, "a") && end && *link) {
                /* The address, unless the text is it. */
                if ((!strncasecmp(link, "http", 4)) && b.n > link_at && b.s) {
                    const char *shown = b.s + link_at, *bare = strstr(link, "//") ? strstr(link, "//") + 2 : link;
                    size_t n = strlen(shown);
                    if (strcspn(shown, "\n") == n && strncasecmp(shown, link, n) && strncasecmp(shown, bare, n)) {
                        puts_(&b, " <");
                        struct buf l = { 0 };
                        for (const char *k = link; *k;) {
                            if (*k == '&') k += entity(&l, k);
                            else put(&l, k++, 1);
                        }
                        if (l.s) puts_(&b, l.s);
                        free(l.s);
                        puts_(&b, ">");
                        lines = 0;
                    }
                }
                *link = '\0';
            }
            p = *e ? e + 1 : e;
            continue;
        }
        if (isspace((unsigned char)*p) && !pre) {
            space = 1;
            p++;
            continue;
        }
        if (space && !lines)
            put(&b, " ", 1);
        space = 0;
        lines = 0;
        if (*p == '&') {
            p += entity(&b, p);
        } else {
            if (*p == '\n') lines = 1;
            put(&b, p++, 1);
        }
    }
    while (b.n && isspace((unsigned char)b.s[b.n - 1])) b.n--;
    put(&b, "\n", b.n ? 1 : 0);
    return take(&b);
}
