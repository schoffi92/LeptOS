/*
 * dav.c - calendars and address books on a server: CalDAV (RFC 4791) and
 * CardDAV (RFC 6352), which are WebDAV: XML over HTTP, here through
 * libcurl and expat.
 *
 * The password goes only over TLS (or to this computer itself), and only
 * to the account's own domain, wherever the server points.
 */
#include <ctype.h>
#include <curl/curl.h>
#include <expat.h>
#include <unistd.h>

#include "pim_in.h"

#define MOST_ANSWER (64u << 20)
#define BATCH 40                        /* items asked for at once */

/* ---- XML ------------------------------------------------------------------------- */

/* Elements by their name alone, without the namespace. */
typedef struct el El;
struct el { char *name, *key; struct buf text; El *parent, *child, *last, *next; };  /* key: the attribute "name" */

static void el_free(El *e)
{
    while (e) {
        El *n = e->next;
        el_free(e->child);
        free(e->name);
        free(e->key);
        free(e->text.s);
        free(e);
        e = n;
    }
}

struct reading { XML_Parser p; El *root, *at; int depth; };

static void XMLCALL on_start(void *data, const XML_Char *name, const XML_Char **attrs)
{
    struct reading *r = data;
    const char *local = strrchr(name, ' ');
    El *e = ++r->depth > 40 ? NULL : calloc(1, sizeof *e);
    if (!e || !(e->name = strdup(local ? local + 1 : name))) {
        free(e);
        XML_StopParser(r->p, XML_FALSE);
        return;
    }
    for (; *attrs; attrs += 2)
        if (!strcmp(attrs[0], "name") && !e->key) e->key = strdup(attrs[1]);
    e->parent = r->at;
    if (!r->at) r->root = e;
    else if (r->at->last) r->at->last = r->at->last->next = e;
    else r->at->child = r->at->last = e;
    r->at = e;
}

static void XMLCALL on_end(void *data, const XML_Char *name)
{
    struct reading *r = data;
    (void)name;
    r->depth--;
    if (r->at && r->at->parent) r->at = r->at->parent;
}

static void XMLCALL on_text(void *data, const XML_Char *s, int n)
{
    struct reading *r = data;
    if (r->at) put(&r->at->text, s, (size_t)n);
}

static El *read_xml(const char *s, size_t n)
{
    struct reading r = { .p = XML_ParserCreateNS(NULL, ' ') };
    if (!r.p)
        return NULL;
    XML_SetUserData(r.p, &r);
    XML_SetElementHandler(r.p, on_start, on_end);
    XML_SetCharacterDataHandler(r.p, on_text);
    int ok = XML_Parse(r.p, s, (int)n, 1) == XML_STATUS_OK;
    XML_ParserFree(r.p);
    if (!ok) {
        el_free(r.root);
        return NULL;
    }
    return r.root;
}

static El *el_child(const El *e, const char *name)
{
    El *c = e ? e->child : NULL;
    while (c && strcmp(c->name, name)) c = c->next;
    return c;
}

static const char *el_text(const El *e)         /* without the spaces around it */
{
    if (!e || !e->text.s)
        return "";
    char *s = e->text.s, *z = s + strlen(s);
    while (z > s && isspace((unsigned char)z[-1])) *--z = 0;
    while (isspace((unsigned char)*s)) s++;
    return s;
}

static int is_ok(const char *status) { return strstr(status, " 2") != NULL; }

/* A property of a <response>, from the propstat that has it. */
static El *prop_of(const El *response, const char *name)
{
    for (const El *c = response->child; c; c = c->next) {
        if (strcmp(c->name, "propstat") || !is_ok(el_text(el_child(c, "status")))) continue;
        El *p = el_child(el_child(c, "prop"), name);
        if (p) return p;
    }
    return NULL;
}

static void put_xml(struct buf *b, const char *s)
{
    for (; *s; s++) {
        if (*s == '&') puts_(b, "&amp;");
        else if (*s == '<') puts_(b, "&lt;");
        else if (*s == '>') puts_(b, "&gt;");
        else put(b, s, 1);
    }
}

/* ---- Requests ---------------------------------------------------------------------- */

struct dav {
    CURL *c;
    const PimAccount *a;
    long auth;
    char error[CURL_ERROR_SIZE];
    /* The last answer. */
    int status;
    struct buf body;
    char etag[256], location[600];      /* where it came from, after redirections */
    int conflicts;                      /* items of ours kept as new ones */
};

static char *part_of(const char *url, CURLUPart part)
{
    CURLU *u = curl_url();
    char *s = NULL, *r = NULL;
    if (u && curl_url_set(u, CURLUPART_URL, url, 0) == CURLUE_OK && curl_url_get(u, part, &s, 0) == CURLUE_OK) r = strdup(s);
    curl_free(s);
    curl_url_cleanup(u);
    return r;
}

/* (127.example.org is somewhere else.) */
static int local_host(const char *h)
{
    return !strcasecmp(h, "localhost") || !strcmp(h, "[::1]") || (!strncmp(h, "127.", 4) && strspn(h, "0123456789.") == strlen(h));
}

static int ends_in(const char *host, const char *domain)        /* it, or a part of it */
{
    size_t h = strlen(host), d = strlen(domain);
    return !strcasecmp(host, domain) || (h > d && host[h - d - 1] == '.' && !strcasecmp(host + h - d, domain));
}

/* Is a host one of the account's? Its own, and those below it. Those beside
   it only if its first part is a service's name: caldav.icloud.com sends us
   to p42-caldav.icloud.com, but what is beside name.co.uk is a stranger's. */
static int same_owner(const char *own, const char *host)
{
    static const char *const services[] = { "caldav", "carddav", "dav", "webdav", "calendar", "calendars", "contacts" };
    const char *dot = strchr(own, '.');
    if (ends_in(host, own))
        return 1;
    for (size_t i = 0; dot && strchr(dot + 1, '.') && i < sizeof services / sizeof *services; i++)
        if (strlen(services[i]) == (size_t)(dot - own) && !strncasecmp(own, services[i], strlen(services[i]))) return ends_in(host, dot + 1);
    return 0;
}

/* May the account's password go there? */
static int trusted(const PimAccount *a, const char *url)
{
    char *scheme = part_of(url, CURLUPART_SCHEME), *host = part_of(url, CURLUPART_HOST);
    int ok = 0;
    if (scheme && host && (!strcmp(scheme, "https") || (!strcmp(scheme, "http") && local_host(host))))
        for (int i = 0; i < 2 && !ok; i++) {
            const char *given = i ? a->contacts : a->url;
            char *own = *given ? part_of(given, CURLUPART_HOST) : NULL;
            ok = own && same_owner(own, host);
            free(own);
        }
    free(scheme);
    free(host);
    return ok;
}

static size_t on_body(char *p, size_t size, size_t n, void *data)
{
    struct dav *d = data;
    if (d->body.n + size * n > MOST_ANSWER) return 0;
    put(&d->body, p, size * n);
    return d->body.failed ? 0 : size * n;
}

static size_t on_header(char *p, size_t size, size_t n, void *data)
{
    struct dav *d = data;
    n *= size;
    if (n > 5 && !strncasecmp(p, "ETag:", 5)) {
        const char *s = p + 5, *e = p + n;
        while (s < e && isspace((unsigned char)*s)) s++;
        while (e > s && isspace((unsigned char)e[-1])) e--;
        snprintf(d->etag, sizeof d->etag, "%.*s", (int)(e - s), s);
    } else if (n > 5 && !strncmp(p, "HTTP/", 5)) *d->etag = 0;
    return n;
}

static int dav_open(struct dav *d, const PimAccount *a)
{
    static int ready;
    if (!ready) curl_global_init(CURL_GLOBAL_DEFAULT), ready = 1;
    memset(d, 0, sizeof *d);
    d->a = a;
    d->auth = CURLAUTH_BASIC;
    d->c = curl_easy_init();
    return d->c ? 0 : -1;
}

static void dav_close(struct dav *d)
{
    curl_easy_cleanup(d->c);
    free(d->body.s);
}

/* match: an ETag for If-Match, "*" for If-None-Match: *, NULL. 0: there is
   an answer (d->status), -1: d->error says why not. */
static int ask(struct dav *d, const char *method, const char *url, int depth, const char *type, const char *match, const char *body)
{
    snprintf(d->location, sizeof d->location, "%s", url);
    for (int turn = 0; turn < 7; turn++) {
        if (!trusted(d->a, d->location)) {
            snprintf(d->error, sizeof d->error, "the server points to %.120s, where the password must not go", d->location);
            return -1;
        }
        struct curl_slist *h = NULL;
        char t[400];
        snprintf(t, sizeof t, "Content-Type: %s; charset=utf-8", type);
        if (body) h = curl_slist_append(h, t);
        if (depth >= 0) h = curl_slist_append(h, depth ? "Depth: 1" : "Depth: 0");
        if (match && !strcmp(match, "*")) h = curl_slist_append(h, "If-None-Match: *");
        else if (match && *match) {
            snprintf(t, sizeof t, "If-Match: %.300s", match);
            h = curl_slist_append(h, t);
        }
        h = curl_slist_append(h, "Expect:");
        d->body.n = 0;
        if (d->body.s) *d->body.s = 0;
        *d->etag = *d->error = 0;
        curl_easy_reset(d->c);
        curl_easy_setopt(d->c, CURLOPT_URL, d->location);
        curl_easy_setopt(d->c, CURLOPT_CUSTOMREQUEST, method);
        curl_easy_setopt(d->c, CURLOPT_HTTPHEADER, h);
        curl_easy_setopt(d->c, CURLOPT_USERNAME, d->a->user);
        curl_easy_setopt(d->c, CURLOPT_PASSWORD, d->a->password);
        curl_easy_setopt(d->c, CURLOPT_HTTPAUTH, d->auth);
        curl_easy_setopt(d->c, CURLOPT_USERAGENT, "LeptOS");
        curl_easy_setopt(d->c, CURLOPT_ACCEPT_ENCODING, "");
        curl_easy_setopt(d->c, CURLOPT_ERRORBUFFER, d->error);
        curl_easy_setopt(d->c, CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(d->c, CURLOPT_CONNECTTIMEOUT, 20L);
        curl_easy_setopt(d->c, CURLOPT_LOW_SPEED_LIMIT, 1L);
        curl_easy_setopt(d->c, CURLOPT_LOW_SPEED_TIME, 60L);
        curl_easy_setopt(d->c, CURLOPT_WRITEFUNCTION, on_body);
        curl_easy_setopt(d->c, CURLOPT_WRITEDATA, d);
        curl_easy_setopt(d->c, CURLOPT_HEADERFUNCTION, on_header);
        curl_easy_setopt(d->c, CURLOPT_HEADERDATA, d);
        if (body) {
            curl_easy_setopt(d->c, CURLOPT_POSTFIELDSIZE, (long)strlen(body));
            curl_easy_setopt(d->c, CURLOPT_POSTFIELDS, body);
        }
        CURLcode e = curl_easy_perform(d->c);
        curl_slist_free_all(h);
        long status = 0, offered = 0;
        char *to = NULL;
        if (e != CURLE_OK) {
            if (!*d->error) snprintf(d->error, sizeof d->error, "%s", curl_easy_strerror(e));
            return -1;
        }
        curl_easy_getinfo(d->c, CURLINFO_RESPONSE_CODE, &status);
        curl_easy_getinfo(d->c, CURLINFO_HTTPAUTH_AVAIL, &offered);
        curl_easy_getinfo(d->c, CURLINFO_REDIRECT_URL, &to);
        d->status = (int)status;
        if (!d->body.s) put(&d->body, "", 0);
        if (status == 401 && d->auth == CURLAUTH_BASIC && (offered & CURLAUTH_DIGEST) && !(offered & CURLAUTH_BASIC)) {
            d->auth = CURLAUTH_DIGEST;
            continue;
        }
        if (status >= 301 && status <= 308 && status != 304 && to) {
            char next[600];
            snprintf(next, sizeof next, "%s", to);
            snprintf(d->location, sizeof d->location, "%s", next);
            continue;
        }
        return 0;
    }
    snprintf(d->error, sizeof d->error, "the server sends us round and round");
    return -1;
}

static void explain(struct dav *d, int r, char *why, size_t n)
{
    if (r != 0) snprintf(why, n, "%s", d->error);
    else if (d->status == 401) snprintf(why, n, "the server does not take this name and password");
    else if (d->status == 403) snprintf(why, n, "the server does not allow it");
    else snprintf(why, n, "the server answered %d", d->status);
}

/* PROPFIND or REPORT: the <multistatus>. NULL: why says. */
static El *ask_xml(struct dav *d, const char *method, const char *url, int depth, const char *body, char *why, size_t n)
{
    int r = ask(d, method, url, depth, "application/xml", NULL, body);
    if (r != 0 || d->status != 207) {
        explain(d, r, why, n);
        return NULL;
    }
    El *e = read_xml(d->body.s, d->body.n);
    if (!e || strcmp(e->name, "multistatus")) {
        el_free(e);
        snprintf(why, n, "the server's answer cannot be read");
        return NULL;
    }
    return e;
}

/* An address in an answer, made whole. */
static int whole(const char *base, const char *href, char *out, size_t n)
{
    CURLU *u = curl_url();
    char *s = NULL;
    int ok = u && curl_url_set(u, CURLUPART_URL, base, 0) == CURLUE_OK && curl_url_set(u, CURLUPART_URL, href, 0) == CURLUE_OK
             && curl_url_get(u, CURLUPART_URL, &s, 0) == CURLUE_OK && strlen(s) < n;
    if (ok) snprintf(out, n, "%s", s);
    curl_free(s);
    curl_url_cleanup(u);
    return ok ? 0 : -1;
}

/* ---- What an account has --------------------------------------------------------------- */

#define PROPFIND(props) "<?xml version=\"1.0\" encoding=\"utf-8\"?><d:propfind xmlns:d=\"DAV:\" xmlns:c=\"urn:ietf:params:xml:ns:caldav\" " \
                        "xmlns:a=\"urn:ietf:params:xml:ns:carddav\" xmlns:i=\"http://apple.com/ns/ical/\" xmlns:s=\"http://calendarserver.org/ns/\"><d:prop>" props "</d:prop></d:propfind>"

/* The address in the property `name` of what is at url. 0, -1. */
static int find_address(struct dav *d, const char *url, const char *body, const char *name, char *out, size_t n, char *why, size_t nwhy)
{
    El *m = ask_xml(d, "PROPFIND", url, 0, body, why, nwhy);
    int r = -1;
    for (const El *c = m ? m->child : NULL; c && r != 0; c = c->next) {
        const char *h = strcmp(c->name, "response") ? "" : el_text(el_child(prop_of(c, name), "href"));
        if (*h) r = whole(d->location, h, out, n);
    }
    if (m && r != 0) snprintf(why, nwhy, "the server does not say where the calendars are");
    el_free(m);
    return r;
}

static int may_write(const El *response)
{
    const El *set = prop_of(response, "current-user-privilege-set");
    if (!set)
        return 1;
    for (const El *p = set->child; p; p = p->next)
        if (el_child(p, "all") || el_child(p, "write") || el_child(p, "write-content")) return 1;
    return 0;
}

static int list_kind(struct dav *d, const char *home, int kind, PimCollection **out, int n, char *why, size_t nwhy)
{
    El *m = ask_xml(d, "PROPFIND", home, 1, PROPFIND("<d:resourcetype/><d:displayname/><i:calendar-color/><c:supported-calendar-component-set/><d:current-user-privilege-set/>"), why, nwhy);
    if (!m)
        return -1;
    for (const El *c = m->child; c; c = c->next) {
        if (strcmp(c->name, "response") || !el_child(prop_of(c, "resourcetype"), kind == PIM_CALENDAR ? "calendar" : "addressbook")) continue;
        const El *comps = prop_of(c, "supported-calendar-component-set");
        int events = !comps || !comps->child;
        for (const El *k = comps ? comps->child : NULL; k; k = k->next) events |= k->key && !strcasecmp(k->key, "VEVENT");
        if (kind == PIM_CALENDAR && !events) continue;          /* (a list of tasks) */
        PimCollection *p = realloc(*out, (size_t)(n + 1) * sizeof *p);
        if (!p)
            break;
        *out = p;
        p += n;
        memset(p, 0, sizeof *p);
        p->kind = kind;
        p->readonly = !may_write(c);
        if (whole(d->location, el_text(el_child(c, "href")), p->url, sizeof p->url) != 0 || !trusted(d->a, p->url)) continue;
        int twice = 0;
        for (int i = 0; i < n; i++) twice |= !strcmp((*out)[i].url, p->url);
        if (twice) continue;
        snprintf(p->name, sizeof p->name, "%.127s", el_text(prop_of(c, "displayname")));
        const char *color = el_text(prop_of(c, "calendar-color"));
        if (*color == '#' && strlen(color) >= 7 && strspn(color + 1, "0123456789abcdefABCDEF") >= 6) snprintf(p->color, sizeof p->color, "%.7s", color);
        n++;
    }
    el_free(m);
    return n;
}

static int discover_kind(struct dav *d, const char *given, int kind, PimCollection **out, int n, char *why, size_t nwhy)
{
    static const char who[] = PROPFIND("<d:current-user-principal/><d:resourcetype/>");
    char at[600], me[600], home[600];
    if (whole(given, kind == PIM_CALENDAR ? "/.well-known/caldav" : "/.well-known/carddav", at, sizeof at) != 0) {
        snprintf(why, nwhy, "%.200s is no address", given);
        return -1;
    }
    /* Who are we there; if the address given does not say it, the usual one does. */
    int r = find_address(d, given, who, "current-user-principal", me, sizeof me, why, nwhy);
    if (r != 0 && d->status != 401) r = find_address(d, at, who, "current-user-principal", me, sizeof me, why, nwhy);
    if (r != 0 && d->status == 401) {
        snprintf(why, nwhy, "the server does not take this name and password");
        return -1;
    }
    if (r == 0) r = kind == PIM_CALENDAR ? find_address(d, me, PROPFIND("<c:calendar-home-set/>"), "calendar-home-set", home, sizeof home, why, nwhy)
                                         : find_address(d, me, PROPFIND("<a:addressbook-home-set/>"), "addressbook-home-set", home, sizeof home, why, nwhy);
    if (r != 0) snprintf(home, sizeof home, "%.599s", given);     /* perhaps it is one itself, or holds them */
    return list_kind(d, home, kind, out, n, why, nwhy);
}

int pim_discover(const PimAccount *a, PimCollection **out, char *why, size_t nwhy)
{
    struct dav d;
    char other[300] = "";
    *out = NULL;
    *why = 0;
    if (!trusted(a, a->url)) {
        snprintf(why, nwhy, "the address must begin with https://");
        return -1;
    }
    if (dav_open(&d, a) != 0) {
        snprintf(why, nwhy, "out of memory");
        return -1;
    }
    int n = discover_kind(&d, a->url, PIM_CALENDAR, out, 0, why, nwhy);
    int m = d.status == 401 && n < 0 ? -1 : discover_kind(&d, *a->contacts ? a->contacts : a->url, PIM_CONTACTS, out, n < 0 ? 0 : n, other, sizeof other);
    if (n < 0 && m >= 0) n = m;
    else if (m >= 0) n = m;
    if (n == 0) {
        snprintf(why, nwhy, "there are no calendars and no address books there");
        n = -1;
    }
    if (n < 0) {
        free(*out);
        *out = NULL;
    }
    dav_close(&d);
    return n;
}

/* ---- Synchronising ------------------------------------------------------------------------ */

static int hex(int c) { return isdigit(c) ? c - '0' : isxdigit(c) ? toupper(c) - 'A' + 10 : -1; }

/* Some servers give the whole address of an item, some the path, some now
   this and now that: the path is what we keep and compare. */
static const char *path_in(const char *href)
{
    const char *p = strstr(href, "://");
    if (!p || strcspn(href, "/") != (size_t)(p - href) + 1)
        return href;
    p = strchr(p + 3, '/');
    return p ? p : "/";
}

/* One address may be written in several ways: %40 or @. */
static int same_href(const char *a, const char *b)
{
    a = path_in(a);
    b = path_in(b);
    while (*a && *b) {
        int x = (unsigned char)*a++, y = (unsigned char)*b++;
        if (x == '%' && hex((unsigned char)a[0]) >= 0 && hex((unsigned char)a[1]) >= 0) x = hex((unsigned char)a[0]) * 16 + hex((unsigned char)a[1]), a += 2;
        if (y == '%' && hex((unsigned char)b[0]) >= 0 && hex((unsigned char)b[1]) >= 0) y = hex((unsigned char)b[0]) * 16 + hex((unsigned char)b[1]), b += 2;
        if (x != y) return 0;
    }
    return *a == *b;
}

static int by_href(const PimStore *s, const char *href)
{
    for (int i = 0; i < s->nitems; i++)
        if (*s->items[i].href && same_href(s->items[i].href, href)) return i;
    return -1;
}

static void set_text(char **to, const char *s)
{
    char *p = strdup(s);
    if (p) {
        free(*to);
        *to = p;
    }
}

/* What a file is a version of (its UID, free()), and which: when it was
   changed last, how many times. */
static char *version(const char *text, int kind, int64_t *when, int *times)
{
    PimItem it = { .text = (char *)text, .href = "" };
    *when = *times = 0;
    item_parse(&it, kind);
    char *uid = strdup(item_uid(&it));
    int cal = kind == PIM_CALENDAR;
    for (const PimNode *n = cal && it.node ? it.node->child : it.node; n; n = cal ? n->next : NULL) {
        PimTime t;
        if (!strcmp(n->name, "VTIMEZONE")) continue;
        if (pim_time(pim_prop(n, cal ? "LAST-MODIFIED" : "REV"), &t) == 0 && t.clock > *when) *when = t.clock;
        *times += atoi(pim_value(n, "SEQUENCE")) & 0xFFFFF;
    }
    pim_free(it.node ? it.node->parent : NULL);
    return uid;
}

/* Is theirs our item? 0: another one. Then *newer: 1 ours is the newer
   version, 0 they are the same, -1 theirs is (or it does not say). */
static int same_item(const char *ours, const char *theirs, int kind, int *newer)
{
    int64_t a, b;
    int n, m;
    char *u = version(ours, kind, &a, &n), *v = version(theirs, kind, &b, &m);
    int same = u && v && *u && !strcmp(u, v);
    if (a != b) *newer = a > b && b ? 1 : -1;
    else *newer = (n > m) - (n < m);
    free(u);
    free(v);
    return same;
}

/* Our version, kept beside the server's: a new item. Without its guests: a
   server sends invitations to those of a meeting it does not know. */
static void keep_ours(PimStore *s, const char *text)
{
    PimNode *f = pim_parse(text, strlen(text)), *top = f ? pim_child(f, s->kind == PIM_CALENDAR ? "VCALENDAR" : "VCARD") : NULL;
    char uid[40];
    pim_new_uid(uid);
    int cal = s->kind == PIM_CALENDAR;
    for (PimNode *n = cal && top ? top->child : top; n; n = cal ? n->next : NULL) {
        if (!strcmp(n->name, "VTIMEZONE")) continue;
        const char *what = cal ? "SUMMARY" : "FN";
        char *was = pim_text_of(n, what);
        struct buf b = { 0 };
        puts_(&b, was ? was : "");
        puts_(&b, " (2)");
        free(was);
        char *t = take(&b);
        if (t) pim_set_text(n, what, t);
        free(t);
        pim_set(n, "UID", uid);
        if (cal) {
            pim_set(n, "ORGANIZER", NULL);
            pim_set(n, "ATTENDEE", NULL);
        }
    }
    char *t = top ? pim_write(top, NULL) : NULL;
    if (t) {
        PimItem *it = store_append(s, "", "", t, PIM_CHANGED);
        if (it) it->rev = 1;
    }
    free(t);
    pim_free(f);
}

/* Find again, in the store as it is now, the item we sent. */
static PimItem *again(PimStore *s, const char *uid, const char *href)
{
    if (*href) {
        int i = by_href(s, href);
        return i < 0 ? NULL : &s->items[i];
    }
    return pim_store_find(s, uid);
}

/* A file's name on the server: the UID if it is harmless, else made of it
   (always the same one: so an item is found that was sent, but whose answer
   was lost); uid "": a new name. */
static void new_url(const PimStore *s, const char *uid, char out[700])
{
    char name[130];
    size_t n = strlen(uid);
    if (!n) pim_new_uid(name);
    else if (n > 100 || strspn(uid, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_.") != n || *uid == '.') {
        uint64_t a = 0xCBF29CE484222325u, b = 0x9E3779B97F4A7C15u;
        for (const char *p = uid; *p; p++) {
            a = (a ^ (unsigned char)*p) * 0x100000001B3u;
            b = (b ^ (unsigned char)*p) * 0x100000001B3u;
        }
        snprintf(name, sizeof name, "%016llx%016llx", (unsigned long long)a, (unsigned long long)b);
    } else snprintf(name, sizeof name, "%s", uid);
    size_t u = strlen(s->url);
    snprintf(out, 700, "%s%s%s%s", s->url, u && s->url[u - 1] == '/' ? "" : "/", name, s->kind == PIM_CALENDAR ? ".ics" : ".vcf");
}

/* The server did not take one: which, and why. */
static void refused(struct dav *d, int kind, const char *text, char *why, size_t nwhy)
{
    PimItem it = { .text = (char *)text };
    char said[200];
    item_parse(&it, kind);
    const PimNode *n = kind == PIM_CALENDAR ? pim_child(it.node, "VEVENT") : it.node;
    char *name = pim_text_of(n, kind == PIM_CALENDAR ? "SUMMARY" : "FN");
    explain(d, 0, said, sizeof said);
    snprintf(why, nwhy, "%.80s%s%s", name ? name : "", name && *name ? ": " : "", said);
    free(name);
    pim_free(it.node ? it.node->parent : NULL);
}

/* 0; 1: the server failed at this one, the others may still go; -1: no
   sense in going on. */
static int push_one(struct dav *d, PimStore *s, const char *uid, const char *href, const char *etag, const char *text, unsigned rev, int gone, char *why, size_t nwhy)
{
    char url[700], *path = NULL;
    const char *type = s->kind == PIM_CALENDAR ? "text/calendar" : "text/vcard";
    int r = 0, new = !*href, there = 0;
    if (new) new_url(s, uid, url);
    else if (whole(s->url, href, url, sizeof url) != 0)
        return 0;
    r = gone ? ask(d, "DELETE", url, -1, type, etag, NULL) : ask(d, "PUT", url, -1, type, new ? "*" : etag, text);
    if (r == 0 && !gone && !new && (d->status == 404 || d->status == 410 || d->status == 412)) {
        /* Deleted there and changed here: ours stays. (412: another version, or none.) */
        int st = d->status;
        if (st == 412 && (r = ask(d, "PROPFIND", url, 0, "application/xml", NULL, PROPFIND("<d:getetag/>"))) == 0 && d->status != 404 && d->status != 410) d->status = 412;
        else if (r == 0) {
            new = 1;
            r = ask(d, "PUT", url, -1, type, "*", text);
        }
    }
    if (r == 0 && new && d->status == 412) {    /* another has this name */
        /* Ourselves, perhaps: it was sent, and the answer was lost. */
        int newer = 0;
        r = ask(d, "GET", url, -1, type, NULL, NULL);
        there = r == 0 && d->status == 200 && same_item(text, d->body.s, s->kind, &newer);
        if (there && newer > 0) {
            char now[256];
            snprintf(now, sizeof now, "%s", strncmp(d->etag, "W/", 2) ? d->etag : "");
            r = ask(d, "PUT", url, -1, type, now, text);
        } else if (there) {
            *d->etag = 0;                       /* fetched in a moment */
            if (newer < 0) d->status = 412;
        } else if (r == 0) {
            new_url(s, "", url);
            r = ask(d, "PUT", url, -1, type, "*", text);
        }
    }
    if (r != 0 || d->status == 401) {
        explain(d, r, why, nwhy);
        return -1;
    }
    if (d->status >= 500) {
        refused(d, s->kind, text, why, nwhy);
        return 1;
    }
    int ok = d->status >= 200 && d->status < 300, st = d->status;
    if (new && (ok || there)) path = part_of(d->location, CURLUPART_PATH);
    if (pim_store_begin(s) != 0) {
        free(path);
        snprintf(why, nwhy, "the copy here cannot be written");
        return -1;
    }
    PimItem *it = again(s, uid, href);
    if (it) {
        int touched = it->rev != rev;           /* changed once more while we were sending */
        if (gone) {
            if (ok || st == 404 || st == 410) store_drop(s, (int)(it - s->items));
            else {
                it->flags = 0;                  /* the server keeps it */
                set_text(&it->etag, "");
            }
        } else if (ok) {
            if (path) set_text(&it->href, path);
            set_text(&it->etag, strncmp(d->etag, "W/", 2) ? d->etag : "");
            if (!touched) it->flags = 0;
        } else if (st == 412 && (path || *it->href)) {  /* changed there, too */
            it->flags = 0;
            if (path) set_text(&it->href, path);
            set_text(&it->etag, "");            /* theirs is fetched in a moment */
            char *ours = strdup(it->text);
            if (ours) keep_ours(s, ours);
            d->conflicts++;
            free(ours);
        }
        if (!ok && st != 412 && !(gone && (st == 404 || st == 410))) refused(d, s->kind, text, why, nwhy);
    }
    free(path);
    return pim_store_end(s);
}

static int push(struct dav *d, PimStore *s, char *why, size_t nwhy)
{
    /* From a copy: the store may be read anew while we send. */
    int n = 0, r = 0, failed = 0;           /* failed: one after the other; it is the server, not the item */
    struct job { char *uid, *href, *etag, *text; unsigned rev; int gone; } *j = calloc((size_t)s->nitems + 1, sizeof *j);
    for (int i = 0; j && i < s->nitems; i++) {
        const PimItem *it = &s->items[i];
        if (it->flags & PIM_CHANGED) j[n++] = (struct job){ strdup(item_uid(it)), strdup(it->href), strdup(it->etag), strdup(it->text), it->rev, it->flags & PIM_DELETED };
    }
    for (int i = 0; i < n; i++) {
        if (r == 0 && failed < 3 && j[i].uid && j[i].href && j[i].etag && j[i].text) {
            r = push_one(d, s, j[i].uid, j[i].href, j[i].etag, j[i].text, j[i].rev, j[i].gone, why, nwhy);
            failed = r > 0 ? failed + 1 : 0;
            if (r > 0) r = 0;
        }
        free(j[i].uid);
        free(j[i].href);
        free(j[i].etag);
        free(j[i].text);
    }
    free(j);
    return r;
}

struct names { char **p; int n, cap; };
static void add_name(struct names *l, const char *s)
{
    if (l->n == l->cap) {
        int c = l->cap ? l->cap * 2 : 64;
        char **p = realloc(l->p, (size_t)c * sizeof *p);
        if (!p) return;
        l->p = p;
        l->cap = c;
    }
    if ((l->p[l->n] = strdup(s))) l->n++;
}
static void free_names(struct names *l)
{
    for (int i = 0; i < l->n; i++) free(l->p[i]);
    free(l->p);
}
static int by_text(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

/* Gone from the server: here too, unless it was changed here. */
static int take_away(PimStore *s, int i)
{
    PimItem *it = &s->items[i];
    if (it->flags == PIM_CHANGED) {
        set_text(&it->href, "");
        set_text(&it->etag, "");
        return 0;
    }
    store_drop(s, i);
    return 1;
}

/* One of the server's that is new here, but which we made or added, too, and
   have not sent: they become one. 1: done, 0: there is no such thing. */
static int meet(struct dav *d, PimStore *s, const char *href, const char *etag, const char *theirs)
{
    for (int i = 0; i < s->nitems; i++) {
        PimItem *it = &s->items[i];
        int newer = 0;
        if (*it->href || it->flags != PIM_CHANGED || !same_item(it->text, theirs, s->kind, &newer)) continue;
        if (newer > 0) {                        /* sent in a moment */
            set_text(&it->href, href);
            set_text(&it->etag, etag);
            d->conflicts++;
            return 1;
        }
        char *ours = newer < 0 ? strdup(it->text) : NULL;
        if (!store_append(s, href, etag, theirs, 0)) {
            free(ours);
            return 1;
        }
        store_drop(s, i);
        if (ours) {
            keep_ours(s, ours);
            d->conflicts++;
        }
        free(ours);
        return 1;
    }
    return 0;
}

/* Fetch some items and put them into the store. How many changed, -1. */
static int fetch(struct dav *d, PimStore *s, char **hrefs, int n, char *why, size_t nwhy)
{
    struct buf b = { 0 };
    int cal = s->kind == PIM_CALENDAR, changed = 0;
    putf(&b, "<?xml version=\"1.0\" encoding=\"utf-8\"?><c:%s xmlns:d=\"DAV:\" xmlns:c=\"urn:ietf:params:xml:ns:%s\"><d:prop><d:getetag/><c:%s/></d:prop>",
         cal ? "calendar-multiget" : "addressbook-multiget", cal ? "caldav" : "carddav", cal ? "calendar-data" : "address-data");
    for (int i = 0; i < n; i++) {
        puts_(&b, "<d:href>");
        put_xml(&b, hrefs[i]);
        puts_(&b, "</d:href>");
    }
    putf(&b, "</c:%s>", cal ? "calendar-multiget" : "addressbook-multiget");
    char *body = take(&b);
    El *m = body ? ask_xml(d, "REPORT", s->url, 1, body, why, nwhy) : NULL;
    free(body);
    if (!m)
        return -1;
    if (pim_store_begin(s) != 0) {
        el_free(m);
        snprintf(why, nwhy, "the copy here cannot be written");
        return -1;
    }
    for (const El *c = m->child; c; c = c->next) {
        const char *href = strcmp(c->name, "response") ? "" : path_in(el_text(el_child(c, "href")));
        if (!*href) continue;
        const El *data = prop_of(c, cal ? "calendar-data" : "address-data");
        const char *etag = el_text(prop_of(c, "getetag"));
        int i = by_href(s, href);
        if (!data) {
            if (i >= 0 && strstr(el_text(el_child(c, "status")), " 404")) changed += take_away(s, i);
            continue;
        }
        if (i >= 0 && s->items[i].flags) continue;              /* changed here meanwhile: sent the next time */
        if (i >= 0) {
            if (data->text.s && !strcmp(s->items[i].text, data->text.s)) {
                set_text(&s->items[i].etag, etag);
                continue;
            }
            store_drop(s, i);
        }
        if (i >= 0 || !data->text.s || !meet(d, s, href, etag, data->text.s)) store_append(s, href, etag, data->text.s ? data->text.s : "", 0);
        changed++;
    }
    el_free(m);
    if (pim_store_end(s) != 0) {
        snprintf(why, nwhy, "the copy here cannot be written");
        return -1;
    }
    return changed;
}

static int missing(const PimItem *it, const struct names *there)
{
    int found = !*it->href;
    for (int k = 0; k < there->n && !found; k++) found = same_href(there->p[k], it->href);
    return !found;
}

static int pull(struct dav *d, PimStore *s, char *why, size_t nwhy)
{
    struct names want = { 0 }, there = { 0 };
    char token[512], *own = part_of(s->url, CURLUPART_PATH);
    int changed = 0, bad = 0, all = !*s->token, more = 1;
    snprintf(token, sizeof token, "%s", s->token);
    for (int turn = 0; more && !bad && turn < 200; turn++) {
        struct buf b = { 0 };
        puts_(&b, "<?xml version=\"1.0\" encoding=\"utf-8\"?><d:sync-collection xmlns:d=\"DAV:\"><d:sync-token>");
        put_xml(&b, token);
        puts_(&b, "</d:sync-token><d:sync-level>1</d:sync-level><d:prop><d:getetag/></d:prop></d:sync-collection>");
        char *body = take(&b);
        El *m = body ? ask_xml(d, "REPORT", s->url, -1, body, why, nwhy) : NULL;
        int st = d->status;
        free(body);
        more = 0;
        if (!m && *token && (st == 403 || st == 409 || st == 412 || st == 410 || st == 507)) {  /* it does not know the state any more */
            *token = 0;
            all = more = 1;
            continue;
        }
        if (!m && st >= 400 && st < 600 && st != 401) {         /* it has no sync-collection: what is there now */
            all = 1;
            *token = 0;
            m = ask_xml(d, "PROPFIND", s->url, 1, PROPFIND("<d:getetag/><d:resourcetype/>"), why, nwhy);
        }
        if (!m) {
            bad = 1;
            break;
        }
        for (const El *c = m->child; c; c = c->next) {
            if (!strcmp(c->name, "sync-token")) snprintf(token, sizeof token, "%s", el_text(c));
            if (strcmp(c->name, "response")) continue;
            const char *path = path_in(el_text(el_child(c, "href"))), *status = el_text(el_child(c, "status"));
            size_t n = strlen(path);
            if (!n || (own && same_href(path, own))) {
                if (strstr(status, " 507")) more = 1;           /* a part of the answer */
                continue;
            }
            if (path[n - 1] == '/' || el_child(prop_of(c, "resourcetype"), "collection")) continue;
            int i = by_href(s, path);
            if (strstr(status, " 404")) {
                if (pim_store_begin(s) == 0) {
                    i = by_href(s, path);
                    if (i >= 0) changed += take_away(s, i);
                    pim_store_end(s);
                }
                continue;
            }
            if (all) add_name(&there, path);
            const char *etag = el_text(prop_of(c, "getetag"));
            if (i < 0 || !*s->items[i].etag || strcmp(s->items[i].etag, etag)) add_name(&want, path);
        }
        el_free(m);
    }
    /* What is without the server's version (a conflict, a new one), and what is no more. */
    for (int i = 0; !bad && i < s->nitems; i++)
        if (*s->items[i].href && !*s->items[i].etag && !s->items[i].flags) add_name(&want, s->items[i].href);
    int gone = 0;                       /* (none: nothing is written) */
    for (int i = 0; !bad && all && i < s->nitems && !gone; i++) gone = missing(&s->items[i], &there);
    if (gone && pim_store_begin(s) == 0) {
        for (int i = s->nitems - 1; i >= 0; i--)
            if (missing(&s->items[i], &there)) changed += take_away(s, i);
        pim_store_end(s);
    }
    int n = 0;
    if (want.n) qsort(want.p, (size_t)want.n, sizeof *want.p, by_text);
    for (int i = 0; i < want.n; i++) {
        if (n && !strcmp(want.p[n - 1], want.p[i])) free(want.p[i]);
        else want.p[n++] = want.p[i];
    }
    want.n = n;
    for (int i = 0; !bad && i < want.n; i += BATCH) {
        int got = fetch(d, s, want.p + i, want.n - i < BATCH ? want.n - i : BATCH, why, nwhy);
        if (got < 0) bad = 1;
        else changed += got;
    }
    if (!bad && strcmp(token, s->token) && pim_store_begin(s) == 0) {
        snprintf(s->token, sizeof s->token, "%s", token);
        pim_store_end(s);
    }
    free_names(&want);
    free_names(&there);
    free(own);
    return bad ? -1 : changed;
}

int pim_sync(const char *dir, int kind, const PimAccount *a, char *why, size_t nwhy)
{
    struct dav d;
    char note[300] = "";
    *why = 0;
    int lock = store_lock(dir, "sync", 0);
    if (lock < 0)
        return -2;
    PimStore *s = pim_store_open(dir, kind, 0);
    int r = -1;
    if (!s) snprintf(why, nwhy, "the copy here cannot be read");
    else if (!*s->url) r = 0;
    else if (!trusted(a, s->url)) snprintf(why, nwhy, "the address must begin with https:// and belong to the account");
    else if (dav_open(&d, a) != 0) snprintf(why, nwhy, "out of memory");
    else {
        if (s->readonly || push(&d, s, note, sizeof note) == 0) r = pull(&d, s, why, nwhy);
        if (r >= 0 && d.conflicts && !s->readonly) push(&d, s, note, sizeof note);
        if (r < 0 && !*why) snprintf(why, nwhy, "%s", note);
        if (r >= 0 && *note) {                  /* one was refused; the others went well */
            snprintf(why, nwhy, "%s", note);
            r = -1;
        }
        dav_close(&d);
    }
    pim_store_close(s);
    close(lock);
    return r > 0 ? 1 : r;
}
