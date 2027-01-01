/* tls - see tls.h. Also the two platform functions Mbed TLS asks of us. */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/socket.h>

#include <psa/crypto.h>
#include <mbedtls/error.h>
#include <mbedtls/net_sockets.h>
#include <mbedtls/platform.h>
#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>

#include "tls.h"

/* ---- what Mbed TLS needs from the platform ----------------------------------- */

/* Entropy for its random generator: the kernel's (SYS_GETRANDOM, through
   getentropy). Full entropy per byte -- the kernel generator is already a
   cryptographic one. */
int mbedtls_platform_get_entropy(psa_driver_get_entropy_flags_t flags, size_t *estimate_bits,
                                 unsigned char *output, size_t output_size)
{
    if (flags != PSA_DRIVER_GET_ENTROPY_FLAGS_NONE)
        return PSA_ERROR_NOT_SUPPORTED;
    for (size_t done = 0; done < output_size; ) {
        size_t n = output_size - done < 256 ? output_size - done : 256;
        if (getentropy(output + done, n) != 0)
            return PSA_ERROR_INSUFFICIENT_ENTROPY;
        done += n;
    }
    *estimate_bits = 8 * output_size;
    return 0;
}

/* Milliseconds from some fixed moment (TLS 1.3 ticket ages). */
mbedtls_ms_time_t mbedtls_ms_time(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (mbedtls_ms_time_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

/* ---- the connection ------------------------------------------------------------ */

struct tls {
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
    int fd;
    int timed_out;
};

static mbedtls_x509_crt authorities;    /* the CA list, read once per program */
static int authorities_loaded;

static void say(char *err, size_t errlen, const char *what, int ret)
{
    char m[160];
    mbedtls_strerror(ret, m, sizeof m);
    snprintf(err, errlen, "%s: %s", what, m);
}

/* PSA crypto (the library's random generator and algorithms) and the CA
   list, the first time a connection is made. */
static int setup(char *err, size_t errlen)
{
    if (authorities_loaded)
        return 0;
    psa_status_t st = psa_crypto_init();
    if (st != PSA_SUCCESS) {
        snprintf(err, errlen, "TLS: cannot start the crypto library (PSA error %d)", (int)st);
        return -1;
    }
    mbedtls_x509_crt_init(&authorities);
    int r = mbedtls_x509_crt_parse_file(&authorities, TLS_CA_FILE);
    /* r > 0: that many certificates of the file could not be read, the rest
       could -- fine; r < 0: none. */
    if (r < 0) {
        say(err, errlen, "TLS: cannot read the certificate authorities in " TLS_CA_FILE, r);
        return -1;
    }
    authorities_loaded = 1;
    return 0;
}

/* Mbed TLS's ways to the socket. A timeout (SO_RCVTIMEO) ends the wait. */
static int send_cb(void *ctx, const unsigned char *buf, size_t len)
{
    struct tls *t = ctx;
    ssize_t n = send(t->fd, buf, len, 0);
    if (n >= 0) return (int)n;
    if (errno == EINTR) return MBEDTLS_ERR_SSL_WANT_WRITE;
    return errno == ECONNRESET || errno == EPIPE ? MBEDTLS_ERR_NET_CONN_RESET
                                                 : MBEDTLS_ERR_NET_SEND_FAILED;
}

static int recv_cb(void *ctx, unsigned char *buf, size_t len)
{
    struct tls *t = ctx;
    ssize_t n = recv(t->fd, buf, len, 0);
    if (n >= 0) return (int)n;          /* 0: the other side closed */
    if (errno == EINTR) return MBEDTLS_ERR_SSL_WANT_READ;
    if (errno == EAGAIN || errno == ETIMEDOUT) {
        t->timed_out = 1;
        return MBEDTLS_ERR_SSL_TIMEOUT;
    }
    return errno == ECONNRESET ? MBEDTLS_ERR_NET_CONN_RESET : MBEDTLS_ERR_NET_RECV_FAILED;
}

struct tls *tls_connect(int fd, const char *host, char *err, size_t errlen)
{
    return tls_connect_ex(fd, host, 0, err, errlen);
}

struct tls *tls_connect_ex(int fd, const char *host, int flags, char *err, size_t errlen)
{
    if (setup(err, errlen) < 0)
        return NULL;
    struct tls *t = calloc(1, sizeof *t);
    if (!t) {
        snprintf(err, errlen, "TLS: out of memory");
        return NULL;
    }
    t->fd = fd;
    mbedtls_ssl_init(&t->ssl);
    mbedtls_ssl_config_init(&t->conf);
    int r = mbedtls_ssl_config_defaults(&t->conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM,
                                        MBEDTLS_SSL_PRESET_DEFAULT);
    if (r) {
        say(err, errlen, "TLS setup", r);
        goto failed;
    }
    /* The certificate must check out (unless the caller insisted). */
    mbedtls_ssl_conf_authmode(&t->conf, flags & TLS_INSECURE ? MBEDTLS_SSL_VERIFY_NONE
                                                             : MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_ca_chain(&t->conf, &authorities, NULL);
    if ((r = mbedtls_ssl_setup(&t->ssl, &t->conf)) != 0) {
        say(err, errlen, "TLS setup", r);
        goto failed;
    }
    /* The name goes to the server (SNI: which of its sites we want) and is
       what the certificate must be for. */
    if ((r = mbedtls_ssl_set_hostname(&t->ssl, host)) != 0) {
        say(err, errlen, "TLS setup", r);
        goto failed;
    }
    mbedtls_ssl_set_bio(&t->ssl, t, send_cb, recv_cb, NULL);

    while ((r = mbedtls_ssl_handshake(&t->ssl)) != 0) {
        if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE)
            continue;
        if (r == MBEDTLS_ERR_X509_CERT_VERIFY_FAILED) {
            /* Which check failed, in words: "The certificate validity has
               expired", "The certificate Common Name (CN) does not match ..." */
            char why[256];
            mbedtls_x509_crt_verify_info(why, sizeof why, "", mbedtls_ssl_get_verify_result(&t->ssl));
            size_t n = strlen(why);
            while (n && (why[n - 1] == '\n' || why[n - 1] == ' ')) why[--n] = 0;
            for (char *p = why; *p; p++) if (*p == '\n') *p = ';';
            snprintf(err, errlen, "the certificate of %s is not trusted: %s", host, why);
        } else if (t->timed_out) {
            snprintf(err, errlen, "TLS handshake with %s: no answer in time", host);
            errno = ETIMEDOUT;
        } else {
            char what[300];
            snprintf(what, sizeof what, "TLS handshake with %s", host);
            say(err, errlen, what, r);
        }
        goto failed;
    }
    return t;

failed:
    mbedtls_ssl_free(&t->ssl);
    mbedtls_ssl_config_free(&t->conf);
    free(t);
    if (errno != ETIMEDOUT) errno = ECONNABORTED;
    return NULL;
}

ssize_t tls_read(struct tls *t, void *buf, size_t len)
{
    for (;;) {
        int r = mbedtls_ssl_read(&t->ssl, buf, len);
        if (r >= 0) return r;
        switch (r) {
        case MBEDTLS_ERR_SSL_WANT_READ:
        case MBEDTLS_ERR_SSL_WANT_WRITE:
        case MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET:  /* TLS 1.3: offered resumption; ignored */
            continue;
        case MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY:            /* a proper goodbye */
        case MBEDTLS_ERR_SSL_CONN_EOF:                     /* TCP closed without one: many servers */
            return 0;
        case MBEDTLS_ERR_SSL_TIMEOUT:
            errno = ETIMEDOUT;
            return -1;
        case MBEDTLS_ERR_NET_CONN_RESET:
            errno = ECONNRESET;
            return -1;
        default:
            errno = EIO;
            return -1;
        }
    }
}

ssize_t tls_write(struct tls *t, const void *buf, size_t len)
{
    const unsigned char *p = buf;
    size_t done = 0;
    while (done < len) {
        int r = mbedtls_ssl_write(&t->ssl, p + done, len - done);
        if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE)
            continue;
        if (r < 0) {
            errno = r == MBEDTLS_ERR_NET_CONN_RESET ? ECONNRESET : EIO;
            return -1;
        }
        done += (size_t)r;
    }
    return (ssize_t)len;
}

void tls_close(struct tls *t)
{
    if (!t) return;
    mbedtls_ssl_close_notify(&t->ssl);          /* best effort: the socket may be gone */
    mbedtls_ssl_free(&t->ssl);
    mbedtls_ssl_config_free(&t->conf);
    free(t);
}

const char *tls_version(struct tls *t)
{
    return mbedtls_ssl_get_version(&t->ssl);
}

const char *tls_cipher(struct tls *t)
{
    return mbedtls_ssl_get_ciphersuite(&t->ssl);
}

int tls_peer_subject(struct tls *t, char *out, size_t cap)
{
    const mbedtls_x509_crt *c = mbedtls_ssl_get_peer_cert(&t->ssl);
    if (!c || cap == 0) return -1;
    return mbedtls_x509_dn_gets(out, cap, &c->subject) < 0 ? -1 : 0;
}
