/*
 * ossltest - boot checks of lib/ossl, the OpenSSL API subset over Mbed TLS
 * (the one Links is built against).
 *
 *   1. offline, a certificate built in below (self-signed, for
 *      "*.example.test", "leptos.test" and 10.0.0.1, organisation
 *      "LeptOS, Test"): PEM from a memory BIO, the names in OpenSSL's
 *      one-line form, the host-name and IP checks, the CA store.
 *   2. with the internet: example.com on a non-blocking socket, the way
 *      Links drives it (SSL_connect / SSL_read / SSL_write answer "want
 *      read/write" and poll waits); the verify result, host check, version,
 *      cipher and chain; a page fetched to its end.
 *   3. expired.badssl.com: the handshake still finishes (OpenSSL's
 *      default), and SSL_get_verify_result says "expired".
 *      wrong.host.badssl.com: the chain verifies, X509_check_host refuses.
 *
 * Without a network card (or the internet) 2 and 3 SKIP. Prints PASS/FAIL.
 */
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/socket.h>

#include <openssl/ssl.h>
#include <openssl/x509v3.h>
#include <openssl/err.h>

static int failures;

static void check(int ok, const char *what)
{
    printf("ossltest: %s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) failures++;
}

static const char test_pem[] =
    "-----BEGIN CERTIFICATE-----\n"
    "MIIB+jCCAaCgAwIBAgIUV5CiTsRLEvwCXcgDj1onw75uDAQwCgYIKoZIzj0EAwIw\n"
    "OjELMAkGA1UEBhMCSFUxFTATBgNVBAoMDExlcHRPUywgVGVzdDEUMBIGA1UEAwwL\n"
    "bGVwdG9zLnRlc3QwIBcNMjYxMjEyMTMyOTM5WhgPMjEyNjExMTgxMzI5MzlaMDox\n"
    "CzAJBgNVBAYTAkhVMRUwEwYDVQQKDAxMZXB0T1MsIFRlc3QxFDASBgNVBAMMC2xl\n"
    "cHRvcy50ZXN0MFkwEwYHKoZIzj0CAQYIKoZIzj0DAQcDQgAE/9c6bGIn+NMPk4b9\n"
    "NlZK+Y7wDC5XiaMhy7mKa4C4pa2mM7GILuBFS9S1EhZfotK8FDk5ZnVvmtpT6JO7\n"
    "KXu4J6OBgTB/MB0GA1UdDgQWBBQ8Q1KKHql+QBf8s7gloD9x3f6nwTAfBgNVHSME\n"
    "GDAWgBQ8Q1KKHql+QBf8s7gloD9x3f6nwTAPBgNVHRMBAf8EBTADAQH/MCwGA1Ud\n"
    "EQQlMCOCDiouZXhhbXBsZS50ZXN0ggtsZXB0b3MudGVzdIcECgAAATAKBggqhkjO\n"
    "PQQDAgNIADBFAiEAtnuBU8OvO+54UFjrxV4EXsI3YhC6o7rzIIwtnLaecCQCIEQC\n"
    "x7+JKyRFHhKOayIdKvuxnSMbdXZXxbPpEaC47jLj\n"
    "-----END CERTIFICATE-----\n";

static int host_ok(X509 *x, const char *name)
{
    return X509_check_host(x, name, strlen(name), 0, NULL);
}

static void test_offline(void)
{
    /* Two copies in one buffer: PEM_read_bio_X509 takes one per call. */
    static char two[2 * sizeof test_pem];
    snprintf(two, sizeof two, "%s%s", test_pem, test_pem);
    BIO *bio = BIO_new_mem_buf(two, -1);
    X509 *a = PEM_read_bio_X509(bio, NULL, NULL, NULL);
    if (!a) {
        char e[200];
        ERR_error_string_n(ERR_get_error(), e, sizeof e);
        printf("ossltest:   PEM_read_bio_X509: %s\n", e);
    }
    X509 *b = PEM_read_bio_X509(bio, NULL, NULL, NULL);
    X509 *c = PEM_read_bio_X509(bio, NULL, NULL, NULL);
    BIO_free(bio);
    check(a && b && !c, "PEM: a memory BIO gives its two certificates, then NULL");
    if (!a) return;

    char name[256];
    X509_NAME_oneline(X509_get_subject_name(a), name, sizeof name);
    char what[400];
    snprintf(what, sizeof what, "the subject in one line: \"%s\"", name);
    check(strcmp(name, "/C=HU/O=LeptOS, Test/CN=leptos.test") == 0, what);

    check(host_ok(a, "www.example.test") && host_ok(a, "WWW.Example.Test.") && host_ok(a, "leptos.test"),
          "X509_check_host: the wildcard, case and a final dot, an exact name");
    check(!host_ok(a, "example.test") && !host_ok(a, "a.b.example.test") && !host_ok(a, "www.example.com"),
          "X509_check_host: \"*.\" covers one label only; another domain does not match");
    /* It has DNS names, so the common name is not looked at -- here the
       same name, so instead: an IP address is not a DNS name. */
    check(!host_ok(a, "10.0.0.1"), "X509_check_host: an IP address is not a DNS name");
    const unsigned char ip_yes[4] = { 10, 0, 0, 1 }, ip_no[4] = { 10, 0, 0, 2 };
    check(X509_check_ip(a, ip_yes, 4, 0) == 1 && X509_check_ip(a, ip_no, 4, 0) == 0,
          "X509_check_ip: 10.0.0.1 yes, 10.0.0.2 no");

    SSL_CTX *ctx = SSL_CTX_new(TLS_client_method());
    check(ctx && X509_STORE_add_cert(SSL_CTX_get_cert_store(ctx), a) == 1,
          "the CA store takes a certificate");
    check(ctx && SSL_CTX_set_default_verify_paths(ctx) == 1, "the system's authorities load");
    SSL_CTX_free(ctx);
    X509_free(a);
    X509_free(b);

    char e[160];
    ERR_error_string_n(0x2700, e, sizeof e);     /* MBEDTLS_ERR_X509_CERT_VERIFY_FAILED */
    snprintf(what, sizeof what, "ERR_error_string_n: \"%s\"", e);
    check(strstr(e, "Mbed TLS") != NULL, what);
}

/* ---- online ------------------------------------------------------------------------- */

static long ms_now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static int wants;      /* how many times an op said "want read/write" */

/* Wait as SSL_get_error says. 0: try again; -1: a real error or too slow. */
static int wait_for(SSL *s, int fd, int ret, long deadline)
{
    int e = SSL_get_error(s, ret);
    if (e != SSL_ERROR_WANT_READ && e != SSL_ERROR_WANT_WRITE) return -1;
    wants++;
    struct pollfd p = { .fd = fd, .events = e == SSL_ERROR_WANT_READ ? POLLIN : POLLOUT };
    long left = deadline - ms_now();
    if (left <= 0) return -1;
    return poll(&p, 1, (int)left) > 0 ? 0 : -1;
}

/* A connected, non-blocking socket to host:443; -1 and a SKIP if not. */
static int dial(const char *host, const char *why)
{
    struct addrinfo hints = { .ai_family = AF_INET, .ai_socktype = SOCK_STREAM }, *res;
    int e = getaddrinfo(host, "443", &hints, &res);
    if (e) {
        printf("ossltest: SKIP %s: %s: %s (no internet?)\n", why, host, gai_strerror(e));
        return -1;
    }
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0 || connect(fd, res->ai_addr, res->ai_addrlen) < 0) {
        printf("ossltest: SKIP %s: connect %s: %s\n", why, host, strerror(errno));
        if (fd >= 0) close(fd);
        freeaddrinfo(res);
        return -1;
    }
    freeaddrinfo(res);
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
    return fd;
}

/* The handshake, non-blocking. 1 done; 0 failed (said why). */
static int handshake(SSL *s, int fd, const char *host)
{
    long deadline = ms_now() + 20000;
    int r;
    while ((r = SSL_connect(s)) != 1)
        if (wait_for(s, fd, r, deadline) < 0) {
            char e[200];
            ERR_error_string_n(ERR_get_error(), e, sizeof e);
            printf("ossltest:   handshake with %s: SSL_get_error %d, %s\n", host, SSL_get_error(s, r), e);
            return 0;
        }
    return 1;
}

static void test_example(SSL_CTX *ctx)
{
    const char *host = "example.com";
    int fd = dial(host, "online");
    if (fd < 0) return;
    SSL *s = SSL_new(ctx);
    SSL_set_fd(s, fd);
    SSL_set_tlsext_host_name(s, host);
    wants = 0;
    int ok = handshake(s, fd, host);
    char what[700];
    snprintf(what, sizeof what, "%s: a non-blocking handshake (%d waits), %s, %s, %d-bit",
             host, wants, SSL_get_version(s), ok ? SSL_get_cipher_name(s) : "-", SSL_get_cipher_bits(s, NULL));
    check(ok && wants > 0 && SSL_get_cipher_bits(s, NULL) >= 128, what);
    if (!ok) goto out;

    long v = SSL_get_verify_result(s);
    X509 *peer = SSL_get1_peer_certificate(s);
    snprintf(what, sizeof what, "%s: the certificate verifies (%s) and is for %s, not other.invalid",
             host, X509_verify_cert_error_string(v), host);
    check(v == X509_V_OK && peer && host_ok(peer, host) && !host_ok(peer, "other.invalid"), what);
    X509_free(peer);

    STACK_OF(X509) *chain = SSL_get_peer_cert_chain(s);
    char issuer[512] = "";
    if (chain && sk_X509_num(chain) > 0)
        X509_NAME_oneline(X509_get_issuer_name(sk_X509_value(chain, 0)), issuer, sizeof issuer);
    snprintf(what, sizeof what, "%s: the chain (%d) and its issuer: %s", host, sk_X509_num(chain), issuer);
    check(sk_X509_num(chain) >= 1 && strstr(issuer, "/O=") != NULL, what);

    /* The page, to its end. */
    static const char rq[] = "GET / HTTP/1.1\r\nHost: example.com\r\nConnection: close\r\n\r\n";
    long deadline = ms_now() + 20000;
    int done = 0, r;
    while (done < (int)sizeof rq - 1) {
        if ((r = SSL_write(s, rq + done, (int)sizeof rq - 1 - done)) > 0) done += r;
        else if (wait_for(s, fd, r, deadline) < 0) break;
    }
    char buf[4096], head[64] = "";
    long total = 0;
    int end = 0;
    for (;;) {
        r = SSL_read(s, buf, sizeof buf);
        if (r > 0) {
            if (!total) {           /* the status line */
                int n = 0;
                while (n < r && n < (int)sizeof head - 1 && buf[n] != '\r' && buf[n] != '\n') n++;
                memcpy(head, buf, (size_t)n);
                head[n] = 0;
            }
            total += r;
            continue;
        }
        if (r == 0) { end = 1; break; }
        if (wait_for(s, fd, r, deadline) < 0) break;
    }
    snprintf(what, sizeof what, "%s: GET / -- \"%s\", %ld bytes, then the end", host, head, total);
    check(strncmp(head, "HTTP/1.1 200", 12) == 0 && total > 500 && end, what);
out:
    SSL_shutdown(s);
    SSL_free(s);
    close(fd);
}

static void test_badssl(SSL_CTX *ctx)
{
    const char *host = "expired.badssl.com";
    int fd = dial(host, "expired");
    if (fd >= 0) {
        SSL *s = SSL_new(ctx);
        SSL_set_fd(s, fd);
        SSL_set_tlsext_host_name(s, host);
        int ok = handshake(s, fd, host);
        long v = ok ? SSL_get_verify_result(s) : -1;
        char what[300];
        snprintf(what, sizeof what, "%s: the handshake finishes; verify result %ld (%s)",
                 host, v, X509_verify_cert_error_string(v));
        check(ok && v == X509_V_ERR_CERT_HAS_EXPIRED, what);
        SSL_free(s);
        close(fd);
    }

    host = "wrong.host.badssl.com";
    fd = dial(host, "wrong host");
    if (fd >= 0) {
        SSL *s = SSL_new(ctx);
        SSL_set_fd(s, fd);
        SSL_set_tlsext_host_name(s, host);
        int ok = handshake(s, fd, host);
        X509 *peer = ok ? SSL_get1_peer_certificate(s) : NULL;
        long v = ok ? SSL_get_verify_result(s) : -1;
        char what[300];
        snprintf(what, sizeof what, "%s: the chain verifies (%ld), but X509_check_host says no", host, v);
        check(ok && v == X509_V_OK && peer && !host_ok(peer, host), what);
        X509_free(peer);
        SSL_free(s);
        close(fd);
    }
}

int main(void)
{
    printf("ossltest: %s\n", OpenSSL_version(OPENSSL_VERSION));
    test_offline();
    SSL_CTX *ctx = SSL_CTX_new(TLS_client_method());
    if (!ctx || SSL_CTX_set_default_verify_paths(ctx) != 1) {
        check(0, "a context with the system's authorities");
        return 1;
    }
    test_example(ctx);
    test_badssl(ctx);
    SSL_CTX_free(ctx);
    if (!failures) printf("ossltest: all checks passed\n");
    return failures ? 1 : 0;
}
