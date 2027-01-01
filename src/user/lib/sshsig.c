/* lib/sshsig.c - OpenSSH Ed25519 keys and SSHSIG signatures. See sshsig.h. */
#include "sshsig.h"
#include "base64.h"
#include "sha256.h"
#include <monocypher.h>
#include <monocypher-ed25519.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>

#define KEY_TYPE "ssh-ed25519"
#define SIG_BEGIN "-----BEGIN SSH SIGNATURE-----"
#define SIG_END "-----END SSH SIGNATURE-----"
#define KEY_BEGIN "-----BEGIN OPENSSH PRIVATE KEY-----"
#define KEY_END "-----END OPENSSH PRIVATE KEY-----"
#define WRAP 70                     /* ssh-keygen's armor width */

static int fail(char *err, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err, SSHSIG_ERR_MAX, fmt, ap);
    va_end(ap);
    return -1;
}

/* ---- SSH's wire format: a growing buffer, and a reader ---- */

struct buf {
    uint8_t *p;
    size_t n, cap;
};

static void put(struct buf *b, const void *data, size_t n)
{
    if (b->n + n > b->cap) {
        size_t cap = (b->n + n) * 2 + 64;
        uint8_t *p = realloc(b->p, cap);
        if (!p)
            abort();
        b->p = p;
        b->cap = cap;
    }
    memcpy(b->p + b->n, data, n);
    b->n += n;
}

static void put_u32(struct buf *b, uint32_t v)
{
    uint8_t x[4] = { (uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v };
    put(b, x, 4);
}

static void put_string(struct buf *b, const void *data, size_t n)
{
    put_u32(b, (uint32_t)n);
    put(b, data, n);
}

static void put_cstring(struct buf *b, const char *s)
{
    put_string(b, s, strlen(s));
}

static void buf_free(struct buf *b)
{
    if (b->p)
        crypto_wipe(b->p, b->cap);
    free(b->p);
}

struct reader {
    const uint8_t *p;
    size_t n;
    int bad;
};

static uint32_t get_u32(struct reader *r)
{
    if (r->n < 4) {
        r->bad = 1;
        return 0;
    }
    uint32_t v = (uint32_t)r->p[0] << 24 | (uint32_t)r->p[1] << 16 | (uint32_t)r->p[2] << 8 | r->p[3];
    r->p += 4;
    r->n -= 4;
    return v;
}

/* A string: its bytes (in place) and length. */
static const uint8_t *get_string(struct reader *r, size_t *len)
{
    uint32_t n = get_u32(r);
    if (r->bad || n > r->n) {
        r->bad = 1;
        *len = 0;
        return NULL;
    }
    const uint8_t *s = r->p;
    r->p += n;
    r->n -= n;
    *len = n;
    return s;
}

static int get_is(struct reader *r, const char *want)
{
    size_t n;
    const uint8_t *s = get_string(r, &n);
    return s && n == strlen(want) && memcmp(s, want, n) == 0;
}

/* The public key blob: string "ssh-ed25519", string pk. */
static void pub_blob(struct buf *b, const uint8_t pk[32])
{
    put_cstring(b, KEY_TYPE);
    put_string(b, pk, 32);
}

static int read_pub_blob(const uint8_t *p, size_t n, uint8_t pk[32])
{
    struct reader r = { p, n, 0 };
    if (!get_is(&r, KEY_TYPE))
        return -1;
    size_t len;
    const uint8_t *k = get_string(&r, &len);
    if (!k || len != 32 || r.n != 0)
        return -1;
    memcpy(pk, k, 32);
    return 0;
}

/* ---- armor ---- */

static char *armor(const char *begin, const char *end, const uint8_t *data, size_t n)
{
    size_t t = base64_length(n, BASE64_PAD);
    char *b64 = malloc(t + 1), *out = malloc(t + t / WRAP + strlen(begin) + strlen(end) + 8);
    if (!b64 || !out) {
        free(b64);
        free(out);
        return NULL;
    }
    base64_encode(data, n, b64, BASE64_PAD);
    size_t o = (size_t)sprintf(out, "%s\n", begin);
    for (size_t i = 0; i < t; i += WRAP) {
        size_t c = t - i < WRAP ? t - i : WRAP;
        memcpy(out + o, b64 + i, c);
        o += c;
        out[o++] = '\n';
    }
    o += (size_t)sprintf(out + o, "%s\n", end);
    crypto_wipe(b64, t);
    free(b64);
    return out;
}

/* The bytes inside an armor (between begin and end, whitespace ignored);
   malloc'd, *n their count. */
static uint8_t *dearmor(const char *text, size_t len, const char *begin, const char *end, size_t *n)
{
    const char *s = NULL, *e = NULL;
    size_t bl = strlen(begin), el = strlen(end);
    for (size_t i = 0; i + bl <= len; i++)
        if (memcmp(text + i, begin, bl) == 0) {
            s = text + i + bl;
            break;
        }
    if (!s)
        return NULL;
    for (const char *p = s; p + el <= text + len; p++)
        if (memcmp(p, end, el) == 0) {
            e = p;
            break;
        }
    if (!e)
        return NULL;
    char *b64 = malloc((size_t)(e - s) + 1);
    size_t t = 0;
    for (const char *p = s; p < e; p++)
        if (*p != '\n' && *p != '\r' && *p != ' ' && *p != '\t')
            b64[t++] = *p;
    uint8_t *out = malloc(t + 1);
    long got = base64_decode(b64, t, out, t + 1, BASE64_PAD);
    free(b64);
    if (got < 0) {
        free(out);
        return NULL;
    }
    *n = (size_t)got;
    return out;
}

/* ---- keys ---- */

int ssh_parse_public(const char *line, struct ssh_key *k, char err[SSHSIG_ERR_MAX])
{
    memset(k, 0, sizeof *k);
    while (*line == ' ' || *line == '\t')
        line++;
    size_t tl = strcspn(line, " \t");
    if (tl != strlen(KEY_TYPE) || memcmp(line, KEY_TYPE, tl) != 0)
        return fail(err, "not an ssh-ed25519 public key (only Ed25519 keys are supported)");
    const char *b = line + tl + strspn(line + tl, " \t");
    size_t bl = strcspn(b, " \t\r\n");
    uint8_t blob[128];
    long n = bl < 200 ? base64_decode(b, bl, blob, sizeof blob, BASE64_PAD) : -1;
    if (n < 0 || read_pub_blob(blob, (size_t)n, k->pk) != 0)
        return fail(err, "malformed ssh-ed25519 public key");
    const char *c = b + bl + strspn(b + bl, " \t");
    snprintf(k->comment, sizeof k->comment, "%.*s", (int)strcspn(c, "\r\n"), c);
    return 0;
}

int ssh_parse_private(const char *text, size_t len, struct ssh_key *k, char err[SSHSIG_ERR_MAX])
{
    memset(k, 0, sizeof *k);
    size_t n;
    uint8_t *raw = dearmor(text, len, KEY_BEGIN, KEY_END, &n);
    if (!raw)
        return fail(err, "not an OpenSSH private key (-----BEGIN OPENSSH PRIVATE KEY-----)");
    static const char magic[] = "openssh-key-v1";
    struct reader r = { raw, n, 0 };
    int ret = -1;
    size_t len1, len2;
    if (n < sizeof magic || memcmp(raw, magic, sizeof magic) != 0) {
        fail(err, "not an openssh-key-v1 private key");
        goto out;
    }
    r.p += sizeof magic;
    r.n -= sizeof magic;
    const uint8_t *cipher = get_string(&r, &len1);
    if (!cipher || len1 != 4 || memcmp(cipher, "none", 4) != 0) {
        fail(err, "the key is protected with a passphrase, which is not supported here "
                  "(ssh-keygen -p -N \"\" -f <key> removes it)");
        goto out;
    }
    if (!get_is(&r, "none") || !get_string(&r, &len1) || get_u32(&r) != 1) {
        fail(err, "malformed private key (or more than one key)");
        goto out;
    }
    const uint8_t *pub = get_string(&r, &len1);
    const uint8_t *priv = get_string(&r, &len2);
    uint8_t pk[32];
    if (r.bad || !pub || !priv) {
        fail(err, "malformed private key");
        goto out;
    }
    if (read_pub_blob(pub, len1, pk) != 0) {
        fail(err, "not an Ed25519 key (only Ed25519 keys are supported)");
        goto out;
    }
    struct reader q = { priv, len2, 0 };
    uint32_t c1 = get_u32(&q), c2 = get_u32(&q);
    size_t pl, sl, cl;
    if (!get_is(&q, KEY_TYPE)) {
        fail(err, "not an Ed25519 key");
        goto out;
    }
    const uint8_t *p2 = get_string(&q, &pl), *sk = get_string(&q, &sl), *cm = get_string(&q, &cl);
    if (q.bad || c1 != c2 || pl != 32 || sl != 64 || memcmp(p2, pk, 32) != 0 || memcmp(sk + 32, pk, 32) != 0) {
        fail(err, "malformed or damaged private key");
        goto out;
    }
    /* What is left is padding: 1, 2, 3, ... */
    for (size_t i = 0; i < q.n; i++)
        if (q.p[i] != (uint8_t)(i + 1)) {
            fail(err, "malformed private key (padding)");
            goto out;
        }
    memcpy(k->pk, pk, 32);
    memcpy(k->sk, sk, 64);
    k->has_secret = 1;
    snprintf(k->comment, sizeof k->comment, "%.*s", (int)cl, (const char *)cm);
    ret = 0;
out:
    crypto_wipe(raw, n);
    free(raw);
    return ret;
}

char *ssh_format_public(const struct ssh_key *k)
{
    struct buf b = { 0 };
    pub_blob(&b, k->pk);
    char b64[128];
    base64_encode(b.p, b.n, b64, BASE64_PAD);
    buf_free(&b);
    char *out = malloc(strlen(b64) + strlen(k->comment) + 32);
    if (out)
        sprintf(out, KEY_TYPE " %s%s%s\n", b64, k->comment[0] ? " " : "", k->comment);
    return out;
}

char *ssh_format_private(const struct ssh_key *k)
{
    struct buf priv = { 0 }, all = { 0 }, pub = { 0 };
    uint32_t check;
    if (getrandom(&check, sizeof check, 0) != (ssize_t)sizeof check)
        return NULL;
    put_u32(&priv, check);
    put_u32(&priv, check);
    put_cstring(&priv, KEY_TYPE);
    put_string(&priv, k->pk, 32);
    put_string(&priv, k->sk, 64);
    put_cstring(&priv, k->comment);
    for (uint8_t i = 1; priv.n % 8; i++)
        put(&priv, &i, 1);
    pub_blob(&pub, k->pk);
    put(&all, "openssh-key-v1", 15);
    put_cstring(&all, "none");
    put_cstring(&all, "none");
    put_cstring(&all, "");
    put_u32(&all, 1);
    put_string(&all, pub.p, pub.n);
    put_string(&all, priv.p, priv.n);
    char *out = armor(KEY_BEGIN, KEY_END, all.p, all.n);
    buf_free(&priv);
    buf_free(&all);
    buf_free(&pub);
    return out;
}

void ssh_fingerprint(const uint8_t pk[32], char out[64])
{
    struct buf b = { 0 };
    pub_blob(&b, pk);
    uint8_t h[SHA256_SIZE];
    sha256(b.p, b.n, h);
    buf_free(&b);
    memcpy(out, "SHA256:", 7);
    base64_encode(h, sizeof h, out + 7, BASE64_NOPAD);
}

/* ---- signatures ---- */

/* What is signed: "SSHSIG", namespace, reserved, "sha512", SHA-512(msg). */
static void signed_data(struct buf *b, const char *ns, const void *msg, size_t len)
{
    uint8_t h[64];
    crypto_sha512(h, msg, len);
    put(b, "SSHSIG", 6);
    put_cstring(b, ns);
    put_cstring(b, "");
    put_cstring(b, "sha512");
    put_string(b, h, sizeof h);
}

char *sshsig_sign(const struct ssh_key *k, const char *ns, const void *msg, size_t len)
{
    struct buf data = { 0 }, sigblob = { 0 }, all = { 0 }, pub = { 0 };
    uint8_t sig[64];
    signed_data(&data, ns, msg, len);
    crypto_ed25519_sign(sig, k->sk, data.p, data.n);
    put_cstring(&sigblob, KEY_TYPE);
    put_string(&sigblob, sig, sizeof sig);
    pub_blob(&pub, k->pk);
    put(&all, "SSHSIG", 6);
    put_u32(&all, 1);
    put_string(&all, pub.p, pub.n);
    put_cstring(&all, ns);
    put_cstring(&all, "");
    put_cstring(&all, "sha512");
    put_string(&all, sigblob.p, sigblob.n);
    char *out = armor(SIG_BEGIN, SIG_END, all.p, all.n);
    buf_free(&data);
    buf_free(&sigblob);
    buf_free(&all);
    buf_free(&pub);
    return out;
}

/* The parts of an armored signature. */
struct parsed_sig {
    uint8_t pk[32];
    char ns[128];
    char hash[16];
    uint8_t sig[64];
};

static int parse_sig(const char *text, size_t len, struct parsed_sig *s, char *err)
{
    size_t n;
    uint8_t *raw = dearmor(text, len, SIG_BEGIN, SIG_END, &n);
    if (!raw)
        return fail(err, "not an SSH signature (-----BEGIN SSH SIGNATURE-----)");
    int ret = -1;
    struct reader r = { raw, n, 0 };
    size_t l, nl, hl, sl;
    if (n < 6 || memcmp(raw, "SSHSIG", 6) != 0) {
        fail(err, "not an SSH signature");
        goto out;
    }
    r.p += 6;
    r.n -= 6;
    if (get_u32(&r) != 1) {
        fail(err, "unsupported SSH signature version");
        goto out;
    }
    const uint8_t *pub = get_string(&r, &l);
    if (!pub || read_pub_blob(pub, l, s->pk) != 0) {
        fail(err, "the signature is not from an Ed25519 key (only Ed25519 is supported)");
        goto out;
    }
    const uint8_t *ns = get_string(&r, &nl);
    get_string(&r, &l);                 /* reserved */
    const uint8_t *hash = get_string(&r, &hl);
    const uint8_t *blob = get_string(&r, &sl);
    if (r.bad || r.n != 0 || nl >= sizeof s->ns || hl >= sizeof s->hash) {
        fail(err, "malformed SSH signature");
        goto out;
    }
    memcpy(s->ns, ns, nl);
    s->ns[nl] = 0;
    memcpy(s->hash, hash, hl);
    s->hash[hl] = 0;
    struct reader b = { blob, sl, 0 };
    size_t gl;
    const uint8_t *g;
    if (!get_is(&b, KEY_TYPE) || !(g = get_string(&b, &gl)) || gl != 64 || b.n != 0) {
        fail(err, "malformed SSH signature");
        goto out;
    }
    memcpy(s->sig, g, 64);
    ret = 0;
out:
    free(raw);
    return ret;
}

int sshsig_signer(const char *sig, size_t sig_len, uint8_t pk[32], char err[SSHSIG_ERR_MAX])
{
    struct parsed_sig s;
    if (parse_sig(sig, sig_len, &s, err) != 0)
        return -1;
    memcpy(pk, s.pk, 32);
    return 0;
}

int sshsig_verify(const char *sig, size_t sig_len, const char *ns, const void *msg, size_t len, uint8_t pk[32],
                  char err[SSHSIG_ERR_MAX])
{
    struct parsed_sig s;
    if (parse_sig(sig, sig_len, &s, err) != 0)
        return -1;
    if (strcmp(s.ns, ns) != 0)
        return fail(err, "the signature's namespace is \"%s\", not \"%s\"", s.ns, ns);
    if (strcmp(s.hash, "sha512") != 0 && strcmp(s.hash, "sha256") != 0)
        return fail(err, "unsupported hash in the signature: %s", s.hash);
    /* ssh-keygen signs with sha512; sha256 is allowed by the format. */
    struct buf data = { 0 };
    if (strcmp(s.hash, "sha512") == 0) {
        signed_data(&data, ns, msg, len);
    } else {
        uint8_t h[SHA256_SIZE];
        sha256(msg, len, h);
        put(&data, "SSHSIG", 6);
        put_cstring(&data, ns);
        put_cstring(&data, "");
        put_cstring(&data, "sha256");
        put_string(&data, h, sizeof h);
    }
    int ok = crypto_ed25519_check(s.sig, s.pk, data.p, data.n) == 0;
    buf_free(&data);
    if (!ok)
        return fail(err, "Signature verification failed: incorrect signature");
    memcpy(pk, s.pk, 32);
    return 0;
}

/* ---- allowed signers ---- */

/* Shell-style * and ? (as ssh's match_pattern). */
static int glob(const char *p, const char *s)
{
    for (; *p; p++, s++) {
        if (*p == '*') {
            for (p++; *s; s++)
                if (glob(p, s))
                    return 1;
            return glob(p, s);
        }
        if (!*s || (*p != '?' && *p != *s))
            return 0;
    }
    return *s == 0;
}

int ssh_principal_match(const char *patterns, const char *principal)
{
    int matched = 0;
    char pat[256];
    while (*patterns) {
        size_t n = strcspn(patterns, ",");
        snprintf(pat, sizeof pat, "%.*s", (int)n, patterns);
        patterns += n + (patterns[n] == ',');
        if (pat[0] == '!') {
            if (glob(pat + 1, principal))
                return 0;           /* a negated match wins */
        } else if (glob(pat, principal)) {
            matched = 1;
        }
    }
    return matched;
}

/* Is ns in a namespaces="a,b" option list? (No option: any namespace.) */
static int namespace_ok(const char *options, const char *ns)
{
    const char *o = ns ? strstr(options, "namespaces=\"") : NULL;
    if (!o)
        return 1;
    o += 12;
    size_t n = strcspn(o, "\"");
    char list[256];
    snprintf(list, sizeof list, "%.*s", (int)n, o);
    return ssh_principal_match(list, ns);
}

int ssh_allowed_principals(const char *path, const uint8_t pk[32], const char *ns, char *out, size_t cap)
{
    FILE *f = fopen(path, "r");
    if (!f)
        return -1;
    char line[4096], err[SSHSIG_ERR_MAX];
    int found = 0;
    size_t o = 0;
    out[0] = 0;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        char *p = line + strspn(line, " \t");
        if (!*p || *p == '#')
            continue;
        /* principals [options] keytype base64 [comment] */
        size_t pn = strcspn(p, " \t");
        char principals[1024];
        snprintf(principals, sizeof principals, "%.*s", (int)pn, p);
        char *rest = p + pn + strspn(p + pn, " \t");
        char options[1024] = "";
        if (strncmp(rest, KEY_TYPE " ", strlen(KEY_TYPE) + 1) != 0 &&
            strncmp(rest, "ssh-", 4) != 0 && strncmp(rest, "ecdsa-", 6) != 0 && strncmp(rest, "sk-", 3) != 0) {
            /* An option list: up to the next space outside quotes. */
            size_t i = 0;
            int q = 0;
            for (; rest[i] && (q || (rest[i] != ' ' && rest[i] != '\t')); i++)
                if (rest[i] == '"')
                    q = !q;
            snprintf(options, sizeof options, "%.*s", (int)i, rest);
            rest += i + strspn(rest + i, " \t");
        }
        if (strstr(options, "cert-authority"))
            continue;               /* certificates: not supported */
        struct ssh_key k;
        if (ssh_parse_public(rest, &k, err) != 0 || memcmp(k.pk, pk, 32) != 0 || !namespace_ok(options, ns))
            continue;
        size_t l = strlen(principals);
        if (o + l + 2 < cap) {
            if (o)
                out[o++] = ',';
            memcpy(out + o, principals, l + 1);
            o += l;
        }
        found++;
    }
    fclose(f);
    return found;
}
