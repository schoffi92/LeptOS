/*
 * libcurltest - boot checks of libcurl (third_party/curl, for NetSurf):
 *
 *   1. offline: curl_version_info (http/https, Mbed TLS, zlib), the URL API,
 *      escaping, curl_getdate.
 *   2. with the internet: the easy interface, http and https to
 *      example.com, and a gzip-compressed response; the multi interface, two transfers at once driven by
 *      curl_multi_poll (as NetSurf drives its fetches); an expired
 *      certificate and a wrong host name refused with their own errors.
 *
 * SKIP for 2 without the internet, and for a certificate whose server
 * (badssl.com's, not ours to keep up) cannot be reached. Prints PASS/FAIL lines.
 */
#include <netdb.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>

#include <curl/curl.h>

static int failures;

static void check(int ok, const char *what)
{
    printf("libcurltest: %s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) failures++;
}

/* ---- offline ------------------------------------------------------------------------ */

static void test_offline(void)
{
    curl_version_info_data *v = curl_version_info(CURLVERSION_NOW);
    int http = 0, https = 0;
    for (const char *const *p = v->protocols; *p; p++) {
        if (!strcmp(*p, "http")) http = 1;
        if (!strcmp(*p, "https")) https = 1;
    }
    char what[400];
    snprintf(what, sizeof what, "curl %s, TLS: %s; http %s, https %s", v->version,
             v->ssl_version ? v->ssl_version : "none", http ? "yes" : "no", https ? "yes" : "no");
    check(http && https && v->ssl_version && strstr(v->ssl_version, "mbedTLS"), what);
    snprintf(what, sizeof what, "compressed transfers: zlib %s", v->libz_version ? v->libz_version : "none");
    check((v->features & CURL_VERSION_LIBZ) && v->libz_version, what);

    CURLU *u = curl_url();
    char *host = NULL, *path = NULL, *query = NULL, *port = NULL, *joined = NULL;
    int ok = curl_url_set(u, CURLUPART_URL, "https://Example.COM:8443/a/b/../c?x=1#frag", 0) == CURLUE_OK &&
             curl_url_get(u, CURLUPART_HOST, &host, 0) == CURLUE_OK &&
             curl_url_get(u, CURLUPART_PATH, &path, 0) == CURLUE_OK &&
             curl_url_get(u, CURLUPART_QUERY, &query, 0) == CURLUE_OK &&
             curl_url_get(u, CURLUPART_PORT, &port, 0) == CURLUE_OK &&
             curl_url_set(u, CURLUPART_URL, "../d?y=2", 0) == CURLUE_OK &&       /* relative */
             curl_url_get(u, CURLUPART_URL, &joined, 0) == CURLUE_OK;
    snprintf(what, sizeof what, "the URL API: host %s, path %s, query %s, port %s; ../d?y=2 -> %s",
             host, path, query, port, joined);
    /* The host keeps its case (curl does not lower it); the path is
       normalised; a relative URL resolves against the one before. */
    check(ok && !strcmp(host, "Example.COM") && !strcmp(path, "/a/c") && !strcmp(query, "x=1") &&
          !strcmp(port, "8443") && !strcmp(joined, "https://Example.COM:8443/d?y=2"), what);
    curl_free(host); curl_free(path); curl_free(query); curl_free(port); curl_free(joined);
    curl_url_cleanup(u);

    CURL *e = curl_easy_init();
    char *esc = curl_easy_escape(e, "a b&c/ü", 0);
    int n = 0;
    char *back = esc ? curl_easy_unescape(e, esc, 0, &n) : NULL;
    snprintf(what, sizeof what, "escape \"a b&c/\\xc3\\xbc\" -> %s, and back", esc ? esc : "-");
    check(esc && !strcmp(esc, "a%20b%26c%2F%C3%BC") && back && !strcmp(back, "a b&c/\xc3\xbc"), what);
    curl_free(esc);
    curl_free(back);
    curl_easy_cleanup(e);

    time_t t = curl_getdate("Sun, 06 Nov 1994 08:49:37 GMT", NULL);
    check(t == 784111777, "curl_getdate: an HTTP date (RFC 1123)");
}

/* ---- online ------------------------------------------------------------------------- */

struct body {
    long bytes;
    int found;          /* the marker was seen */
    const char *marker;
    char tail[64];      /* the last bytes of the previous chunk: a marker may straddle two */
};

static size_t on_body(char *data, size_t size, size_t n, void *ctx)
{
    struct body *b = ctx;
    size_t len = size * n;
    char join[256];
    size_t t = strlen(b->tail), k = len < sizeof join - 1 - t ? len : sizeof join - 1 - t;
    memcpy(join, b->tail, t);
    memcpy(join + t, data, k);
    join[t + k] = 0;
    if (strstr(join, b->marker)) b->found = 1;
    for (size_t i = 0; !b->found && i + strlen(b->marker) <= len; i++)
        if (!memcmp(data + i, b->marker, strlen(b->marker))) b->found = 1;
    size_t keep = len < sizeof b->tail - 1 ? len : sizeof b->tail - 1;
    memcpy(b->tail, data + len - keep, keep);
    b->tail[keep] = 0;
    b->bytes += (long)len;
    return len;
}

static CURL *new_get(const char *url, struct body *b)
{
    CURL *e = curl_easy_init();
    curl_easy_setopt(e, CURLOPT_URL, url);
    curl_easy_setopt(e, CURLOPT_WRITEFUNCTION, on_body);
    curl_easy_setopt(e, CURLOPT_WRITEDATA, b);
    curl_easy_setopt(e, CURLOPT_TIMEOUT, 30L);
    curl_easy_setopt(e, CURLOPT_USERAGENT, "libcurltest (LeptOS)");
    return e;
}

static void test_easy(const char *url)
{
    struct body b = { .marker = "documentation examples" };
    CURL *e = new_get(url, &b);
    CURLcode r = curl_easy_perform(e);
    long status = 0;
    curl_easy_getinfo(e, CURLINFO_RESPONSE_CODE, &status);
    char what[300];
    snprintf(what, sizeof what, "easy: %s -- %s, status %ld, %ld bytes", url, curl_easy_strerror(r), status, b.bytes);
    check(r == CURLE_OK && status == 200 && b.found, what);
    curl_easy_cleanup(e);
}

/* A gzip-compressed response (as NetSurf asks for every one): curl must
   say the server compressed it, and hand over the page inflated. */
static size_t on_header(char *data, size_t size, size_t n, void *ctx)
{
    size_t len = size * n;
    if (len >= 22 && !strncasecmp(data, "content-encoding: gzip", 22))
        *(int *)ctx = 1;
    return len;
}

static void test_gzip(const char *url)
{
    struct body b = { .marker = "documentation examples" };
    int gzipped = 0;
    CURL *e = new_get(url, &b);
    curl_easy_setopt(e, CURLOPT_ACCEPT_ENCODING, "gzip");
    curl_easy_setopt(e, CURLOPT_HEADERFUNCTION, on_header);
    curl_easy_setopt(e, CURLOPT_HEADERDATA, &gzipped);
    CURLcode r = curl_easy_perform(e);
    curl_off_t wire = 0;
    curl_easy_getinfo(e, CURLINFO_SIZE_DOWNLOAD_T, &wire);
    char what[300];
    snprintf(what, sizeof what, "gzip: %s -- %s, %s, %ld bytes on the wire, %ld inflated", url,
             curl_easy_strerror(r), gzipped ? "compressed" : "not compressed", (long)wire, b.bytes);
    check(r == CURLE_OK && gzipped && b.found && b.bytes > (long)wire, what);
    curl_easy_cleanup(e);
}

static void test_multi(void)
{
    const char *urls[2] = { "https://example.com/", "http://example.org/" };
    struct body b[2] = { { .marker = "documentation examples" }, { .marker = "documentation examples" } };
    CURLM *m = curl_multi_init();
    CURL *e[2];
    for (int i = 0; i < 2; i++) {
        e[i] = new_get(urls[i], &b[i]);
        curl_multi_add_handle(m, e[i]);
    }
    int running = 1, polls = 0, done_ok = 0;
    while (running) {
        if (curl_multi_perform(m, &running) != CURLM_OK) break;
        if (running && curl_multi_poll(m, NULL, 0, 1000, NULL) != CURLM_OK) break;
        polls++;
    }
    CURLMsg *msg;
    int left;
    while ((msg = curl_multi_info_read(m, &left)))
        if (msg->msg == CURLMSG_DONE && msg->data.result == CURLE_OK) done_ok++;
    char what[300];
    snprintf(what, sizeof what, "multi: two transfers at once (%d polls): %ld and %ld bytes", polls, b[0].bytes, b[1].bytes);
    check(done_ok == 2 && b[0].found && b[1].found, what);
    for (int i = 0; i < 2; i++) {
        curl_multi_remove_handle(m, e[i]);
        curl_easy_cleanup(e[i]);
    }
    curl_multi_cleanup(m);
}

static void test_refused(const char *url, CURLcode want, const char *why)
{
    struct body b = { .marker = "<html" };
    CURL *e = new_get(url, &b);
    char err[CURL_ERROR_SIZE] = "";
    curl_easy_setopt(e, CURLOPT_ERRORBUFFER, err);
    CURLcode r = curl_easy_perform(e);
    err[strcspn(err, "\n")] = 0;      /* Mbed TLS's messages end in a newline */
    /* No connection at all: nothing was shown, so nothing to refuse. Once
       connected, whatever goes wrong is a failure. */
    curl_off_t connected = 0;
    curl_easy_getinfo(e, CURLINFO_CONNECT_TIME_T, &connected);
    if (connected == 0 && (r == CURLE_COULDNT_RESOLVE_HOST || r == CURLE_COULDNT_CONNECT ||
                           r == CURLE_OPERATION_TIMEDOUT)) {
        printf("libcurltest: SKIP %s: %s: %s\n", why, url, err);
        curl_easy_cleanup(e);
        return;
    }
    char what[400];
    snprintf(what, sizeof what, "%s: %s refused, %d: %s", why, url, (int)r, err);
    check(r == want && b.bytes == 0, what);
    curl_easy_cleanup(e);
}

int main(void)
{
    if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) {
        check(0, "curl_global_init");
        return 1;
    }
    test_offline();
    struct addrinfo hints = { .ai_family = AF_INET, .ai_socktype = SOCK_STREAM }, *res;
    int e = getaddrinfo("example.com", "443", &hints, &res);
    if (e)
        printf("libcurltest: SKIP online: example.com: %s (no internet?)\n", gai_strerror(e));
    else {
        freeaddrinfo(res);
        test_easy("http://example.com/");
        test_easy("https://example.com/");
        test_gzip("https://example.com/");
        test_multi();
        test_refused("https://expired.badssl.com/", CURLE_PEER_FAILED_VERIFICATION, "an expired certificate");
        test_refused("https://wrong.host.badssl.com/", CURLE_PEER_FAILED_VERIFICATION, "a certificate for another name");
    }
    curl_global_cleanup();
    if (!failures) printf("libcurltest: all checks passed\n");
    return failures ? 1 : 0;
}
