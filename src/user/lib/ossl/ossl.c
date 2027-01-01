/* ossl - the OpenSSL API subset of openssl/ssl.h, over Mbed TLS. See there.
 *
 * Each SSL owns a whole Mbed TLS connection: its context and its own
 * configuration, built at the first SSL_connect from the SSL_CTX's settings
 * and the options set on the SSL itself (OpenSSL lets both change until
 * then; Mbed TLS fixes them in mbedtls_ssl_setup). The SSL_CTX holds the
 * trusted authorities, shared by its connections.
 *
 * Mbed TLS's platform functions (entropy, the clock) are in lib/tls.c,
 * which this library uses for the CA file's name too. */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <sys/socket.h>

#include <psa/crypto.h>
#include <mbedtls/build_info.h>
#include <mbedtls/error.h>
#include <mbedtls/net_sockets.h>
#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>

#include <openssl/ssl.h>

#include "../tls.h"     /* TLS_CA_FILE */

/* ---- errors: a queue of one ---------------------------------------------------------- */

static unsigned long last_error;

static void push_error(int mbedtls_ret)
{
    last_error = (unsigned long)(mbedtls_ret < 0 ? -mbedtls_ret : mbedtls_ret);
}

unsigned long ERR_get_error(void)  { unsigned long e = last_error; last_error = 0; return e; }
unsigned long ERR_peek_error(void) { return last_error; }
void ERR_clear_error(void)         { last_error = 0; }

void ERR_error_string_n(unsigned long e, char *buf, size_t len)
{
    if (!len) return;
    char m[200];
    mbedtls_strerror(-(int)e, m, sizeof m);
    snprintf(buf, len, "error:%08lX:Mbed TLS:%s", e, m);
}

char *ERR_error_string(unsigned long e, char *buf)
{
    static char mine[256];
    if (!buf) buf = mine;
    ERR_error_string_n(e, buf, 256);
    return buf;
}

/* ---- start-up --------------------------------------------------------------------------- */

const char *OpenSSL_version(int type)
{
    (void)type;
    return "Mbed TLS " MBEDTLS_VERSION_STRING " (OpenSSL API subset)";
}

int OPENSSL_init_ssl(uint64_t opts, const void *settings)
{
    (void)opts; (void)settings;
    psa_status_t st = psa_crypto_init();     /* the random generator; again is fine */
    if (st != PSA_SUCCESS) {
        push_error(MBEDTLS_ERR_ERROR_GENERIC_ERROR);
        return 0;
    }
    return 1;
}

struct ssl_method_st { int client; };
static const SSL_METHOD client_method = { 1 };
const SSL_METHOD *TLS_client_method(void) { return &client_method; }

void RAND_add(const void *buf, int num, double randomness) { (void)buf; (void)num; (void)randomness; }
int  RAND_status(void) { return 1; }

int RAND_bytes(unsigned char *buf, int num)
{
    for (int done = 0; done < num; ) {
        int n = num - done < 256 ? num - done : 256;
        if (getentropy(buf + done, (size_t)n) != 0) return 0;
        done += n;
    }
    return 1;
}

/* ---- certificates -------------------------------------------------------------------- */

struct x509_st {
    mbedtls_x509_crt *crt;      /* ours below, or one in an SSL's peer chain */
    mbedtls_x509_crt own;
    int owned;
};

struct stack_st_X509 {
    int num;
    X509 **items;
};

struct x509_store_st {
    mbedtls_x509_crt cas;       /* empty while version == 0 */
};

/* Mbed TLS reads a certificate's key through PSA, which must be started
   first. OpenSSL 1.1+ starts itself too, so programs may not have called
   OPENSSL_init_ssl yet when they first read a certificate. */
static int started(void)
{
    static int done;
    return done || (done = OPENSSL_init_ssl(0, NULL));
}

static X509 *x509_copy_der(const unsigned char *der, size_t len)
{
    if (!started()) return NULL;
    X509 *x = calloc(1, sizeof *x);
    if (!x) return NULL;
    mbedtls_x509_crt_init(&x->own);
    int r = mbedtls_x509_crt_parse_der(&x->own, der, len);
    if (r) {
        push_error(r);
        mbedtls_x509_crt_free(&x->own);
        free(x);
        return NULL;
    }
    x->crt = &x->own;
    x->owned = 1;
    return x;
}

void X509_free(X509 *x)
{
    if (!x) return;
    if (x->owned) mbedtls_x509_crt_free(&x->own);
    free(x);
}

X509_NAME *X509_get_subject_name(const X509 *x) { return x ? &x->crt->subject : NULL; }
X509_NAME *X509_get_issuer_name(const X509 *x)  { return x ? &x->crt->issuer : NULL; }

char *X509_NAME_oneline(const X509_NAME *name, char *buf, int size)
{
    if (!buf) {
        size = 1024;
        if (!(buf = malloc((size_t)size))) return NULL;
    }
    if (size <= 0) return NULL;
    size_t len = 0;
    buf[0] = 0;
    /* One attribute at a time ("CN=R11"), so a ", " inside a value cannot
       be taken for a separator; Mbed TLS escapes such characters with a
       backslash, which OpenSSL's one-line form does not. */
    for (const mbedtls_x509_name *n = name; n; n = n->next) {
        if (!n->oid.p) continue;
        mbedtls_x509_name one = *n;
        one.next = NULL;
        char piece[512];
        if (mbedtls_x509_dn_gets(piece, sizeof piece, &one) < 0) continue;
        if (len + 1 < (size_t)size) buf[len++] = '/';
        for (const char *p = piece; *p && len + 1 < (size_t)size; p++) {
            if (*p == '\\' && p[1]) p++;
            buf[len++] = *p;
        }
        buf[len] = 0;
    }
    return buf;
}

/* "*.example.com" covers "www.example.com", not "example.com" or
   "a.b.example.com"; otherwise the names must be equal, case aside. A dot
   at the end of either name does not count. */
static int name_matches(const char *pat, size_t plen, const char *host, size_t hlen)
{
    if (plen && pat[plen - 1] == '.') plen--;
    if (hlen && host[hlen - 1] == '.') hlen--;
    if (!plen || !hlen) return 0;
    if (plen > 2 && pat[0] == '*' && pat[1] == '.') {
        const char *dot = memchr(host, '.', hlen);
        if (!dot || dot == host) return 0;
        size_t rest = hlen - (size_t)(dot - host);      /* ".example.com" */
        return rest == plen - 1 && strncasecmp(dot, pat + 1, rest) == 0;
    }
    return plen == hlen && strncasecmp(pat, host, hlen) == 0;
}

int X509_check_host(X509 *x, const char *name, size_t namelen, unsigned int flags, char **peername)
{
    (void)flags;
    if (peername) *peername = NULL;
    if (!x || !name) return 0;
    if (!namelen) namelen = strlen(name);
    int have_dns = 0;
    for (const mbedtls_x509_sequence *s = &x->crt->subject_alt_names; s; s = s->next) {
        if (!s->buf.p) continue;
        if ((s->buf.tag & MBEDTLS_ASN1_TAG_VALUE_MASK) != MBEDTLS_X509_SAN_DNS_NAME) continue;
        have_dns = 1;
        if (name_matches((const char *)s->buf.p, s->buf.len, name, namelen)) return 1;
    }
    if (have_dns) return 0;
    /* No DNS names: the common name (2.5.4.3), as older certificates do. */
    static const unsigned char cn_oid[] = { 0x55, 0x04, 0x03 };
    for (const mbedtls_x509_name *n = &x->crt->subject; n; n = n->next)
        if (n->oid.len == sizeof cn_oid && memcmp(n->oid.p, cn_oid, sizeof cn_oid) == 0 &&
            name_matches((const char *)n->val.p, n->val.len, name, namelen))
            return 1;
    return 0;
}

int X509_check_ip(X509 *x, const unsigned char *addr, size_t addrlen, unsigned int flags)
{
    (void)flags;
    if (!x || !addr) return 0;
    for (const mbedtls_x509_sequence *s = &x->crt->subject_alt_names; s; s = s->next)
        if (s->buf.p && (s->buf.tag & MBEDTLS_ASN1_TAG_VALUE_MASK) == MBEDTLS_X509_SAN_IP_ADDRESS &&
            s->buf.len == addrlen && memcmp(s->buf.p, addr, addrlen) == 0)
            return 1;
    return 0;
}

int X509_STORE_add_cert(X509_STORE *store, X509 *x)
{
    if (!store || !x || !started()) return 0;
    int r = mbedtls_x509_crt_parse_der(&store->cas, x->crt->raw.p, x->crt->raw.len);
    if (r) { push_error(r); return 0; }
    return 1;
}

const char *X509_verify_cert_error_string(long n)
{
    switch (n) {
    case X509_V_OK:                                    return "ok";
    case X509_V_ERR_CERT_NOT_YET_VALID:                return "certificate is not yet valid";
    case X509_V_ERR_CERT_HAS_EXPIRED:                  return "certificate has expired";
    case X509_V_ERR_DEPTH_ZERO_SELF_SIGNED_CERT:       return "self-signed certificate";
    case X509_V_ERR_UNABLE_TO_GET_ISSUER_CERT_LOCALLY: return "unable to get local issuer certificate";
    case X509_V_ERR_CERT_REVOKED:                      return "certificate revoked";
    case X509_V_ERR_INVALID_PURPOSE:                   return "unsupported certificate purpose";
    case X509_V_ERR_CERT_UNTRUSTED:                    return "certificate not trusted";
    default:                                           return "certificate verify error";
    }
}

/* ---- memory BIOs and PEM ------------------------------------------------------------- */

struct bio_st {
    const char *data;
    size_t len, pos;
};

BIO *BIO_new_mem_buf(const void *buf, int len)
{
    if (!buf) return NULL;
    BIO *b = calloc(1, sizeof *b);
    if (!b) return NULL;
    b->data = buf;
    b->len = len < 0 ? strlen(buf) : (size_t)len;
    return b;
}

int BIO_free(BIO *b) { free(b); return 1; }

static const char *find(const char *hay, size_t n, const char *needle)
{
    size_t k = strlen(needle);
    for (size_t i = 0; i + k <= n; i++)
        if (memcmp(hay + i, needle, k) == 0) return hay + i;
    return NULL;
}

X509 *PEM_read_bio_X509(BIO *bp, X509 **x, pem_password_cb *cb, void *u)
{
    (void)cb; (void)u;
    static const char begin[] = "-----BEGIN CERTIFICATE-----", end[] = "-----END CERTIFICATE-----";
    if (!bp || !started()) return NULL;
    const char *rest = bp->data + bp->pos;
    size_t left = bp->len - bp->pos;
    const char *b = find(rest, left, begin);
    const char *e = b ? find(b, left - (size_t)(b - rest), end) : NULL;
    if (!e) { bp->pos = bp->len; return NULL; }
    e += sizeof end - 1;
    bp->pos = (size_t)(e - bp->data);
    /* Mbed TLS wants PEM to end in a NUL, counted in the length. */
    size_t n = (size_t)(e - b);
    char *pem = malloc(n + 2);
    if (!pem) return NULL;
    memcpy(pem, b, n);
    pem[n] = '\n';
    pem[n + 1] = 0;
    X509 *c = calloc(1, sizeof *c);
    if (!c) { free(pem); return NULL; }
    mbedtls_x509_crt_init(&c->own);
    int r = mbedtls_x509_crt_parse(&c->own, (const unsigned char *)pem, n + 2);
    free(pem);
    if (r) {
        push_error(r);
        mbedtls_x509_crt_free(&c->own);
        free(c);
        return NULL;
    }
    c->crt = &c->own;
    c->owned = 1;
    if (x) {
        X509_free(*x);
        *x = c;
    }
    return c;
}

/* ---- the context ------------------------------------------------------------------------ */

struct ssl_ctx_st {
    X509_STORE store;
    long options, mode;
    int min_version, max_version;   /* TLS1_2_VERSION ...; 0: any */
    int verify_mode;
    pem_password_cb *passwd_cb;
};

SSL_CTX *SSL_CTX_new(const SSL_METHOD *method)
{
    if (!method || !started()) return NULL;
    SSL_CTX *ctx = calloc(1, sizeof *ctx);
    if (!ctx) return NULL;
    mbedtls_x509_crt_init(&ctx->store.cas);
    return ctx;
}

void SSL_CTX_free(SSL_CTX *ctx)
{
    if (!ctx) return;
    mbedtls_x509_crt_free(&ctx->store.cas);
    free(ctx);
}

int SSL_CTX_load_verify_locations(SSL_CTX *ctx, const char *file, const char *path)
{
    if (!ctx || !file || path) return 0;
    /* > 0: that many certificates of the file could not be read; the rest
       could. < 0: none. */
    int r = mbedtls_x509_crt_parse_file(&ctx->store.cas, file);
    if (r < 0) { push_error(r); return 0; }
    return 1;
}

int SSL_CTX_set_default_verify_paths(SSL_CTX *ctx)
{
    return SSL_CTX_load_verify_locations(ctx, TLS_CA_FILE, NULL);
}

X509_STORE *SSL_CTX_get_cert_store(const SSL_CTX *ctx) { return ctx ? (X509_STORE *)&ctx->store : NULL; }
void SSL_CTX_set_default_passwd_cb(SSL_CTX *ctx, pem_password_cb *cb) { if (ctx) ctx->passwd_cb = cb; }
void SSL_CTX_set_verify(SSL_CTX *ctx, int mode, int (*callback)(int, void *)) { (void)callback; if (ctx) ctx->verify_mode = mode; }
long SSL_CTX_set_options(SSL_CTX *ctx, long op) { return ctx->options |= op; }
long SSL_CTX_set_mode(SSL_CTX *ctx, long mode)  { return ctx->mode |= mode; }

int SSL_CTX_set_min_proto_version_fn(SSL_CTX *ctx, int version)
{
    if (version && version != TLS1_2_VERSION && version != TLS1_3_VERSION) {
        /* Older ones than 1.2: allowed, but Mbed TLS has none of them. */
        if (version > TLS1_3_VERSION) return 0;
        version = 0;
    }
    ctx->min_version = version;
    return 1;
}

int SSL_CTX_set_max_proto_version_fn(SSL_CTX *ctx, int version)
{
    if (version && version < TLS1_2_VERSION) return 0;   /* nothing would be left */
    ctx->max_version = version > TLS1_3_VERSION ? 0 : version;
    return 1;
}

/* ---- a connection ------------------------------------------------------------------- */

struct ssl_st {
    SSL_CTX *ctx;
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
    int fd;
    int set_up;             /* mbedtls_ssl_setup done */
    int connected;          /* handshake done */
    int no_authorities;     /* the store was empty: nothing to trust */
    int quiet_shutdown;
    long options, mode;
    char *host;
    int error;              /* SSL_get_error's answer for the last call */
    int sys_errno;          /* errno of a failed send/recv */
    STACK_OF(X509) *chain;
};

SSL *SSL_new(SSL_CTX *ctx)
{
    if (!ctx) return NULL;
    SSL *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    s->ctx = ctx;
    s->fd = -1;
    s->options = ctx->options;
    s->mode = ctx->mode;
    mbedtls_ssl_init(&s->ssl);
    mbedtls_ssl_config_init(&s->conf);
    return s;
}

static void free_chain(SSL *s)
{
    if (!s->chain) return;
    for (int i = 0; i < s->chain->num; i++) X509_free(s->chain->items[i]);
    free(s->chain->items);
    free(s->chain);
    s->chain = NULL;
}

void SSL_free(SSL *s)
{
    if (!s) return;
    free_chain(s);
    mbedtls_ssl_free(&s->ssl);
    mbedtls_ssl_config_free(&s->conf);
    free(s->host);
    free(s);
}

int SSL_set_fd(SSL *s, int fd) { s->fd = fd; return 1; }
long SSL_set_options(SSL *s, long op) { return s->options |= op; }
long SSL_set_mode(SSL *s, long mode)  { return s->mode |= mode; }
void SSL_set_quiet_shutdown(SSL *s, int mode) { s->quiet_shutdown = mode; }
int SSL_session_reused(const SSL *s) { (void)s; return 0; }

int SSL_set_tlsext_host_name(SSL *s, const char *name)
{
    char *copy = name ? strdup(name) : NULL;
    if (name && !copy) return 0;
    free(s->host);
    s->host = copy;
    return 1;
}

/* Mbed TLS's ways to the socket. The socket may be non-blocking: then
   "not now" goes back up as WANT_READ / WANT_WRITE. */
static int send_cb(void *ctx, const unsigned char *buf, size_t len)
{
    SSL *s = ctx;
    ssize_t n = send(s->fd, buf, len, 0);
    if (n >= 0) return (int)n;
    if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return MBEDTLS_ERR_SSL_WANT_WRITE;
    s->sys_errno = errno;
    return errno == ECONNRESET || errno == EPIPE ? MBEDTLS_ERR_NET_CONN_RESET : MBEDTLS_ERR_NET_SEND_FAILED;
}

static int recv_cb(void *ctx, unsigned char *buf, size_t len)
{
    SSL *s = ctx;
    ssize_t n = recv(s->fd, buf, len, 0);
    if (n >= 0) return (int)n;          /* 0: the other side closed */
    if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return MBEDTLS_ERR_SSL_WANT_READ;
    s->sys_errno = errno;
    return errno == ECONNRESET ? MBEDTLS_ERR_NET_CONN_RESET : MBEDTLS_ERR_NET_RECV_FAILED;
}

static int setup(SSL *s)
{
    SSL_CTX *ctx = s->ctx;
    int r = mbedtls_ssl_config_defaults(&s->conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM,
                                        MBEDTLS_SSL_PRESET_DEFAULT);
    if (r) return r;
    /* OPTIONAL: the certificate is checked, but a bad one does not end
       the handshake -- the program asks SSL_get_verify_result. With nothing
       to trust, everything would be bad: not checked at all, and reported
       as untrusted. */
    s->no_authorities = ctx->store.cas.version == 0;
    if (s->no_authorities)
        mbedtls_ssl_conf_authmode(&s->conf, MBEDTLS_SSL_VERIFY_NONE);
    else {
        mbedtls_ssl_conf_authmode(&s->conf, ctx->verify_mode & SSL_VERIFY_PEER ? MBEDTLS_SSL_VERIFY_REQUIRED
                                                                                : MBEDTLS_SSL_VERIFY_OPTIONAL);
        mbedtls_ssl_conf_ca_chain(&s->conf, &ctx->store.cas, NULL);
    }
    mbedtls_ssl_protocol_version lo = MBEDTLS_SSL_VERSION_TLS1_2, hi = MBEDTLS_SSL_VERSION_TLS1_3;
    if (ctx->min_version == TLS1_3_VERSION) lo = MBEDTLS_SSL_VERSION_TLS1_3;
    if (ctx->max_version == TLS1_2_VERSION || (s->options & SSL_OP_NO_TLSv1_3)) hi = MBEDTLS_SSL_VERSION_TLS1_2;
    if (lo > hi) return MBEDTLS_ERR_SSL_BAD_CONFIG;
    mbedtls_ssl_conf_min_tls_version(&s->conf, lo);
    mbedtls_ssl_conf_max_tls_version(&s->conf, hi);
    if ((r = mbedtls_ssl_setup(&s->ssl, &s->conf)) != 0) return r;
    /* The name for SNI. Mbed TLS would check the certificate against it
       too; X509_check_host does that here, so a mismatch is masked out of
       the verify result. No name (an IP address): say so explicitly, as
       Mbed TLS insists. */
    if ((r = mbedtls_ssl_set_hostname(&s->ssl, s->host)) != 0) return r;
    mbedtls_ssl_set_bio(&s->ssl, s, send_cb, recv_cb, NULL);
    s->set_up = 1;
    return 0;
}

/* An Mbed TLS failure, as OpenSSL reports it: -1 and an SSL_get_error code. */
static int failed(SSL *s, int r)
{
    switch (r) {
    case MBEDTLS_ERR_SSL_WANT_READ:
        s->error = SSL_ERROR_WANT_READ;
        break;
    case MBEDTLS_ERR_SSL_WANT_WRITE:
        s->error = SSL_ERROR_WANT_WRITE;
        break;
    case MBEDTLS_ERR_NET_CONN_RESET:
    case MBEDTLS_ERR_NET_SEND_FAILED:
    case MBEDTLS_ERR_NET_RECV_FAILED:
        s->error = SSL_ERROR_SYSCALL;
        errno = s->sys_errno ? s->sys_errno : ECONNRESET;
        push_error(r);
        break;
    default:
        s->error = SSL_ERROR_SSL;
        push_error(r);
        break;
    }
    return -1;
}

int SSL_connect(SSL *s)
{
    if (!s->set_up) {
        int r = setup(s);
        if (r) return failed(s, r);
    }
    if (s->connected) {
        s->error = SSL_ERROR_NONE;
        return 1;
    }
    int r = mbedtls_ssl_handshake(&s->ssl);
    if (r) return failed(s, r);
    s->connected = 1;
    s->error = SSL_ERROR_NONE;
    return 1;
}

int SSL_read(SSL *s, void *buf, int num)
{
    if (!s->connected) {
        int c = SSL_connect(s);
        if (c != 1) return c;
    }
    for (;;) {
        int r = mbedtls_ssl_read(&s->ssl, buf, num < 0 ? 0 : (size_t)num);
        if (r > 0) {
            s->error = SSL_ERROR_NONE;
            return r;
        }
        switch (r) {
        case MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET:  /* TLS 1.3 offers a resumption: ignored */
            continue;
        case MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY:            /* a proper goodbye */
            s->error = SSL_ERROR_ZERO_RETURN;
            return 0;
        case 0:
        case MBEDTLS_ERR_SSL_CONN_EOF:                     /* TCP closed without one: many servers */
            s->error = SSL_ERROR_SYSCALL;
            errno = 0;
            return 0;
        default:
            return failed(s, r);
        }
    }
}

int SSL_write(SSL *s, const void *buf, int num)
{
    if (!s->connected) {
        int c = SSL_connect(s);
        if (c != 1) return c;
    }
    int r = mbedtls_ssl_write(&s->ssl, buf, num < 0 ? 0 : (size_t)num);
    if (r < 0) return failed(s, r);
    s->error = SSL_ERROR_NONE;
    return r;
}

int SSL_pending(const SSL *s)
{
    return s->connected ? (int)mbedtls_ssl_get_bytes_avail(&s->ssl) : 0;
}

int SSL_shutdown(SSL *s)
{
    if (s->connected && !s->quiet_shutdown)
        mbedtls_ssl_close_notify(&s->ssl);      /* best effort: the socket may be gone */
    return 1;
}

int SSL_get_error(const SSL *s, int ret)
{
    if (ret > 0) return SSL_ERROR_NONE;
    return s->error;
}

const char *SSL_get_version(const SSL *s)
{
    return s->connected ? mbedtls_ssl_get_version(&s->ssl) : "unknown";
}

const char *SSL_get_cipher_name(const SSL *s)
{
    return s->connected ? mbedtls_ssl_get_ciphersuite(&s->ssl) : NULL;
}

/* From the suite's name: "...-AES-256-GCM-..." is 256, ChaCha20 is 256,
   "...-AES-128-..." 128. Every suite Mbed TLS offers has one of these. */
int SSL_get_cipher_bits(const SSL *s, int *alg_bits)
{
    const char *name = SSL_get_cipher_name(s);
    int bits = 0;
    if (name) {
        if (strstr(name, "CHACHA20") || strstr(name, "-256-")) bits = 256;
        else if (strstr(name, "-128-")) bits = 128;
        else if (strstr(name, "-192-")) bits = 192;
    }
    if (alg_bits) *alg_bits = bits;
    return bits;
}

long SSL_get_verify_result(const SSL *s)
{
    if (!s->connected) return X509_V_OK;     /* as OpenSSL: nothing checked yet */
    if (s->no_authorities) return X509_V_ERR_UNABLE_TO_GET_ISSUER_CERT_LOCALLY;
    uint32_t f = mbedtls_ssl_get_verify_result(&s->ssl);
    f &= ~(uint32_t)MBEDTLS_X509_BADCERT_CN_MISMATCH;     /* X509_check_host's job */
    if (!f) return X509_V_OK;
    if (f & MBEDTLS_X509_BADCERT_EXPIRED) return X509_V_ERR_CERT_HAS_EXPIRED;
    if (f & MBEDTLS_X509_BADCERT_FUTURE) return X509_V_ERR_CERT_NOT_YET_VALID;
    if (f & MBEDTLS_X509_BADCERT_REVOKED) return X509_V_ERR_CERT_REVOKED;
    if (f & MBEDTLS_X509_BADCERT_NOT_TRUSTED) return X509_V_ERR_UNABLE_TO_GET_ISSUER_CERT_LOCALLY;
    if (f & (MBEDTLS_X509_BADCERT_KEY_USAGE | MBEDTLS_X509_BADCERT_EXT_KEY_USAGE)) return X509_V_ERR_INVALID_PURPOSE;
    return X509_V_ERR_UNSPECIFIED;
}

X509 *SSL_get1_peer_certificate(const SSL *s)
{
    const mbedtls_x509_crt *c = s->connected ? mbedtls_ssl_get_peer_cert(&s->ssl) : NULL;
    return c ? x509_copy_der(c->raw.p, c->raw.len) : NULL;
}

STACK_OF(X509) *SSL_get_peer_cert_chain(const SSL *s)
{
    SSL *m = (SSL *)s;      /* built once, on demand; kept until SSL_free */
    if (m->chain) return m->chain;
    const mbedtls_x509_crt *first = s->connected ? mbedtls_ssl_get_peer_cert(&s->ssl) : NULL;
    if (!first) return NULL;
    int n = 0;
    for (const mbedtls_x509_crt *c = first; c && c->raw.p; c = c->next) n++;
    STACK_OF(X509) *sk = calloc(1, sizeof *sk);
    if (!sk || !(sk->items = calloc((size_t)n, sizeof *sk->items))) { free(sk); return NULL; }
    for (const mbedtls_x509_crt *c = first; c && c->raw.p; c = c->next) {
        X509 *x = calloc(1, sizeof *x);
        if (!x) break;
        x->crt = (mbedtls_x509_crt *)c;     /* the session's: not owned */
        sk->items[sk->num++] = x;
    }
    return m->chain = sk;
}

STACK_OF(X509) *SSL_get0_verified_chain(const SSL *s) { return SSL_get_peer_cert_chain(s); }
int   sk_X509_num(const STACK_OF(X509) *sk) { return sk ? sk->num : -1; }
X509 *sk_X509_value(const STACK_OF(X509) *sk, int i) { return sk && i >= 0 && i < sk->num ? sk->items[i] : NULL; }
