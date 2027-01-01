/* ipp.c - see print_in.h: IPP's requests and answers, over HTTP. */
#define _GNU_SOURCE
#include <curl/curl.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "print_in.h"

static void put(struct ippbuf *b, const void *p, size_t n)
{
    if (b->n + n > b->cap) {
        size_t cap = (b->cap + n) * 2 + 256;
        uint8_t *q = realloc(b->p, cap);
        if (!q) {
            b->bad = 1;
            return;
        }
        b->p = q;
        b->cap = cap;
    }
    memcpy(b->p + b->n, p, n);
    b->n += n;
}
static void put1(struct ippbuf *b, int v) { uint8_t c = (uint8_t)v; put(b, &c, 1); }
static void put2(struct ippbuf *b, int v) { put1(b, v >> 8); put1(b, v); }
static void put4(struct ippbuf *b, uint32_t v) { put2(b, (int)(v >> 16)); put2(b, (int)(v & 0xFFFF)); }

static void attribute(struct ippbuf *b, int tag, const char *name, const void *value, size_t n)
{
    size_t k = name ? strlen(name) : 0;
    put1(b, tag);
    put2(b, (int)k);
    if (k) put(b, name, k);
    put2(b, (int)n);
    put(b, value, n);
}

void prt_ipp_group(struct ippbuf *b, int group) { put1(b, group); }
void prt_ipp_str(struct ippbuf *b, int tag, const char *name, const char *value)
{
    size_t n = strlen(value), most = tag == IPP_NAME || tag == IPP_KEYWORD || tag == IPP_MIME ? 255 : 1023;
    if (n > most)
        for (n = most; n && ((uint8_t)value[n] & 0xC0) == 0x80; n--) ;
    attribute(b, tag, name, value, n);
}
void prt_ipp_int(struct ippbuf *b, int tag, const char *name, int value)
{
    uint8_t v[4] = { (uint8_t)(value >> 24), (uint8_t)(value >> 16), (uint8_t)(value >> 8), (uint8_t)value };
    if (tag == IPP_BOOLEAN) attribute(b, tag, name, &v[3], 1);
    else attribute(b, tag, name, v, 4);
}

void prt_ipp_begin(struct ippbuf *b, int op, const char *uri)
{
    static uint32_t id;
    memset(b, 0, sizeof *b);
    put2(b, 0x0200);                            /* IPP 2.0 */
    put2(b, op);
    put4(b, __atomic_add_fetch(&id, 1, __ATOMIC_RELAXED));
    prt_ipp_group(b, IPP_OPERATION);
    prt_ipp_str(b, IPP_CHARSET, "attributes-charset", "utf-8");
    prt_ipp_str(b, IPP_LANGUAGE, "attributes-natural-language", "en");
    prt_ipp_str(b, IPP_URI, "printer-uri", uri);
}

/* ---- Answers -------------------------------------------------------------------- */

int prt_ipp_parse(uint8_t *raw, size_t n, struct ippans *a)
{
    memset(a, 0, sizeof *a);
    a->raw = raw;
    if (n < 9 || raw[0] < 1 || raw[0] > 2)
        return -1;
    a->status = raw[2] << 8 | raw[3];
    a->names = malloc(n + 1);
    size_t at = 8, used = 0;
    int cap = 0, group = 0, depth = 0;
    const char *name = "";
    while (a->names && at < n) {
        int tag = raw[at++];
        if (tag == IPP_END) return 0;
        if (tag < 0x10) {
            group = tag;
            name = "";
            continue;
        }
        if (at + 2 > n) break;
        size_t k = (size_t)(raw[at] << 8 | raw[at + 1]);
        at += 2;
        if (at + k + 2 > n) break;
        if (k && !depth) {                      /* (each is shorter than what stood for it) */
            name = a->names + used;
            memcpy(a->names + used, raw + at, k);
            used += k;
            a->names[used++] = 0;
        }
        at += k;
        k = (size_t)(raw[at] << 8 | raw[at + 1]);
        at += 2;
        if (at + k > n) break;
        const uint8_t *v = raw + at;
        at += k;
        if (tag == 0x34) depth++;               /* a collection: what is in it is not looked at */
        else if (tag == 0x37 && depth) depth--;
        else if (!depth) {
            if (a->n == cap) {
                struct ippval *p = realloc(a->v, (size_t)(cap = cap ? cap * 2 : 64) * sizeof *p);
                if (!p) break;
                a->v = p;
            }
            a->v[a->n++] = (struct ippval){ group, tag, name, v, (int)k };
        }
    }
    return a->names && at >= n ? 0 : -1;        /* (one without its end is taken) */
}

void prt_ipp_free(struct ippans *a)
{
    free(a->v);
    free(a->raw);
    free(a->names);
    memset(a, 0, sizeof *a);
}

const struct ippval *prt_ipp_find(const struct ippans *a, const char *name, int i)
{
    for (int k = 0; k < a->n; k++)
        if (a->v[k].group != IPP_UNSUPPORTED && !strcmp(a->v[k].name, name) && i-- == 0) return &a->v[k];
    return NULL;
}

int prt_ipp_number(const struct ippval *v, int other)
{
    if (!v) return other;
    if (v->tag == IPP_BOOLEAN && v->n == 1) return v->p[0];
    if (v->tag == IPP_RANGE && v->n == 8) return (int)((uint32_t)v->p[4] << 24 | v->p[5] << 16 | v->p[6] << 8 | v->p[7]);      /* its upper end */
    if (v->n < 4 || v->tag >= 0x40) return other;
    return (int)((uint32_t)v->p[0] << 24 | v->p[1] << 16 | v->p[2] << 8 | v->p[3]);
}

void prt_ipp_copy(const struct ippval *v, char *out, size_t n)
{
    size_t k = 0;
    const uint8_t *p = v ? v->p : NULL;
    int len = v && v->tag >= 0x35 && v->tag < 0x4B ? v->n : 0;
    if (v && (v->tag == 0x35 || v->tag == 0x36) && len >= 4) {          /* with a language before it */
        int l = p[0] << 8 | p[1];
        if (l + 4 <= len) {
            p += l + 4;
            len -= l + 4;
        }
    }
    for (int i = 0; i < len && k + 1 < n; i++) out[k++] = p[i] < 32 ? ' ' : (char)p[i];
    while (k && ((uint8_t)out[k - 1] & 0xC0) == 0x80 && k + 1 == n) k--;
    out[k] = 0;
}

int prt_ipp_has(const struct ippans *a, const char *name, const char *value)
{
    char t[300];
    const struct ippval *v;
    for (int i = 0; (v = prt_ipp_find(a, name, i)); i++) {
        prt_ipp_copy(v, t, sizeof t);
        if (!strcasecmp(t, value)) return 1;
    }
    return 0;
}

void prt_ipp_status(int status, char *out, size_t n)
{
    static const struct { int status; const char *what; } t[] = {
        { 0x0400, N_("The printer did not understand the request.") }, { 0x0401, N_("The printer wants a password, which LeptOS cannot give it.") },
        { 0x0402, N_("The printer wants a password, which LeptOS cannot give it.") }, { 0x0403, N_("The printer does not let us print.") },
        { 0x0406, N_("There is no printer at this address.") }, { 0x0408, N_("The document is too large for the printer.") },
        { 0x040A, N_("The printer does not take this kind of document.") }, { 0x040B, N_("The printer cannot print it so.") },
        { 0x0500, N_("The printer has an error.") }, { 0x0501, N_("The printer cannot do this.") }, { 0x0504, N_("The printer has an error.") },
        { 0x0506, N_("The printer takes no jobs at the moment.") }, { 0x0507, N_("The printer is busy.") },
    };
    for (size_t i = 0; i < sizeof t / sizeof *t; i++)
        if (t[i].status == status) {
            snprintf(out, n, "%s", _(t[i].what));
            return;
        }
    snprintf(out, n, _("The printer refused it (0x%04X)."), (unsigned)status);
}

/* ---- HTTP ---------------------------------------------------------------------------------- */

int prt_patience = 900;                 /* seconds: one without paper reads on when it has some */

struct call { struct ippbuf *b; size_t at; FILE *f; uint8_t *ans; size_t n; int (*stop)(void *); void *data; int bad; };

static size_t give(char *to, size_t one, size_t room, void *data)
{
    struct call *c = data;
    size_t n = one * room, k = 0;
    if (c->at < c->b->n) {
        k = c->b->n - c->at < n ? c->b->n - c->at : n;
        memcpy(to, c->b->p + c->at, k);
        c->at += k;
    } else if (c->f) {
        k = fread(to, 1, n, c->f);
        if (!k && ferror(c->f)) return CURL_READFUNC_ABORT;
    }
    return k;
}

static int rewind_(void *data, curl_off_t to, int from)         /* (after a refused HTTP/1.1 connection) */
{
    struct call *c = data;
    if (to != 0 || from != SEEK_SET) return CURL_SEEKFUNC_CANTSEEK;
    c->at = 0;
    if (c->f) rewind(c->f);
    return CURL_SEEKFUNC_OK;
}

static size_t take(char *p, size_t one, size_t n, void *data)
{
    struct call *c = data;
    n *= one;
    if (c->n + n > (4u << 20)) return 0;
    uint8_t *q = realloc(c->ans, c->n + n + 1);
    if (!q) return 0;
    c->ans = q;
    memcpy(q + c->n, p, n);
    c->n += n;
    return n;
}

static int progress(void *data, curl_off_t a, curl_off_t b, curl_off_t x, curl_off_t y)
{
    struct call *c = data;
    (void)a, (void)b, (void)x, (void)y;
    return c->stop && c->stop(c->data);
}

/* On this network: an address of our own ranges, or a .local name. */
static int near_by(const char *host)
{
    unsigned a, b;
    size_t n = strcspn(host, ":/");
    if (n > 6 && !strncasecmp(host + n - 6, ".local", 6)) return 1;
    if (sscanf(host, "%u.%u.", &a, &b) != 2) return 0;
    return a == 10 || a == 127 || (a == 192 && b == 168) || (a == 172 && b >= 16 && b < 32) || (a == 169 && b == 254);
}

int prt_ipp_call(const char *uri, struct ippbuf *b, const char *file, int (*stop)(void *), void *data, struct ippans *a, char *why, size_t nwhy)
{
    char url[460], error[CURL_ERROR_SIZE] = "";
    struct call c = { .b = b, .stop = stop, .data = data };
    int tls = !strncasecmp(uri, "ipps://", 7), result = -1;
    memset(a, 0, sizeof *a);
    prt_ipp_group(b, IPP_END);
    const char *rest = strstr(uri, "://");
    if (b->bad || !rest) {
        snprintf(why, nwhy, "%s", b->bad ? _("Out of memory.") : _("That is not a printer's address."));
        free(b->p);
        return -1;
    }
    rest += 3;
    size_t host = strcspn(rest, "/");
    int port = memchr(rest, ':', host) != NULL;
    snprintf(url, sizeof url, "%s://%.*s%s%.300s", tls ? "https" : "http", (int)host, rest, port ? "" : ":631", rest + host);
    curl_off_t size = (curl_off_t)b->n;
    if (file) {
        if (!(c.f = fopen(file, "rb"))) {
            snprintf(why, nwhy, "%s", _("The job's file is gone."));
            free(b->p);
            return -1;
        }
        fseeko(c.f, 0, SEEK_END);
        size += ftello(c.f);
        rewind(c.f);
    }
    CURL *h = curl_easy_init();
    struct curl_slist *head = curl_slist_append(NULL, "Content-Type: application/ipp");
    head = curl_slist_append(head, "Expect:");
    CURLcode e = CURLE_OUT_OF_MEMORY;
    long http = 0;
    for (int turn = 0; h && turn < 2; turn++) {
        rewind_(&c, 0, SEEK_SET);
        c.n = 0;
        curl_easy_reset(h);
        curl_easy_setopt(h, CURLOPT_URL, url);
        curl_easy_setopt(h, CURLOPT_PROTOCOLS_STR, tls ? "https" : "http");
        curl_easy_setopt(h, CURLOPT_POST, 1L);
        curl_easy_setopt(h, CURLOPT_POSTFIELDSIZE_LARGE, size);
        curl_easy_setopt(h, CURLOPT_HTTPHEADER, head);
        curl_easy_setopt(h, CURLOPT_USERAGENT, "LeptOS");
        curl_easy_setopt(h, CURLOPT_NOPROXY, "*");
        curl_easy_setopt(h, CURLOPT_ERRORBUFFER, error);
        curl_easy_setopt(h, CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(h, CURLOPT_VERBOSE, getenv("PRINT_DEBUG") != NULL ? 1L : 0L);
        curl_easy_setopt(h, CURLOPT_CONNECTTIMEOUT, 10L);
        curl_easy_setopt(h, CURLOPT_LOW_SPEED_LIMIT, 1L);
        curl_easy_setopt(h, CURLOPT_LOW_SPEED_TIME, file ? (long)prt_patience : 30L);
        curl_easy_setopt(h, CURLOPT_READFUNCTION, give);
        curl_easy_setopt(h, CURLOPT_READDATA, &c);
        curl_easy_setopt(h, CURLOPT_SEEKFUNCTION, rewind_);
        curl_easy_setopt(h, CURLOPT_SEEKDATA, &c);
        curl_easy_setopt(h, CURLOPT_WRITEFUNCTION, take);
        curl_easy_setopt(h, CURLOPT_WRITEDATA, &c);
        curl_easy_setopt(h, CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(h, CURLOPT_XFERINFOFUNCTION, progress);
        curl_easy_setopt(h, CURLOPT_XFERINFODATA, &c);
        if (turn) {
            /* Printers sign their certificates themselves: nobody could vouch for
               one. Encrypted without knowing to whom is still more than ipp://
               has, and no password is ever sent. */
            curl_easy_setopt(h, CURLOPT_SSL_VERIFYPEER, 0L);
            curl_easy_setopt(h, CURLOPT_SSL_VERIFYHOST, 0L);
        }
        e = curl_easy_perform(h);
        if (e != CURLE_PEER_FAILED_VERIFICATION || !near_by(rest)) break;
    }
    if (h) curl_easy_getinfo(h, CURLINFO_RESPONSE_CODE, &http);
    curl_easy_cleanup(h);
    curl_slist_free_all(head);
    if (c.f) fclose(c.f);
    free(b->p);
    memset(b, 0, sizeof *b);
    if (e == CURLE_ABORTED_BY_CALLBACK) result = -3;
    else if (e == CURLE_COULDNT_CONNECT || e == CURLE_COULDNT_RESOLVE_HOST || (e == CURLE_OPERATION_TIMEDOUT && !http)) {
        snprintf(why, nwhy, "%s", _("The printer does not answer. Is it switched on?"));
        /* With some of the document gone out it may have printed pages of it:
           sent again by itself it would print them again and again. */
        result = file && c.at ? -1 : -2;
    } else if (e != CURLE_OK) snprintf(why, nwhy, "%s", *error ? error : curl_easy_strerror(e));
    else if (http == 401) snprintf(why, nwhy, "%s", _("The printer wants a password, which LeptOS cannot give it."));
    else if (http == 426) snprintf(why, nwhy, "%s", _("The printer wants an encrypted connection: use an ipps:// address."));
    else if (http == 404) snprintf(why, nwhy, "%s", _("There is no printer at this address."));
    else if (http != 200) snprintf(why, nwhy, _("The printer answered with an error (HTTP %ld)."), http);
    else if (prt_ipp_parse(c.ans, c.n, a) != 0) {
        prt_ipp_free(a);
        snprintf(why, nwhy, "%s", _("What answered there is no printer."));
        return -1;
    } else return 0;
    free(c.ans);
    return result;
}
