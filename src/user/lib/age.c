/* lib/age.c - age v1 file encryption (X25519, scrypt, armor). See age.h. */
#include "age.h"
#include "base64.h"
#include "bech32.h"
#include "kdf.h"
#include <monocypher.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>

#define VERSION_LINE "age-encryption.org/v1"
#define X25519_LABEL "age-encryption.org/v1/X25519"
#define SCRYPT_LABEL "age-encryption.org/v1/scrypt"
#define ARMOR_BEGIN "-----BEGIN AGE ENCRYPTED FILE-----"
#define ARMOR_END "-----END AGE ENCRYPTED FILE-----"
#define CHUNK 65536
#define TAG 16
#define FILE_KEY 16
#define LINE_MAX 4096               /* a header line */
#define STANZAS_MAX 64

static int fail(char *err, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err, AGE_ERR_MAX, fmt, ap);
    va_end(ap);
    return -1;
}

static int random_bytes(void *buf, size_t n)
{
    return getrandom(buf, n, 0) == (ssize_t)n ? 0 : -1;
}

/* ---- keys ---- */

int age_recipient_parse(const char *text, uint8_t pk[AGE_KEY_SIZE])
{
    char hrp[32];
    uint8_t buf[64];
    for (const char *c = text; *c; c++)
        if (*c >= 'A' && *c <= 'Z')
            return -1;                  /* recipients are lower case */
    if (bech32_decode(text, hrp, sizeof hrp, buf, sizeof buf) != AGE_KEY_SIZE || strcmp(hrp, "age") != 0)
        return -1;
    memcpy(pk, buf, AGE_KEY_SIZE);
    return 0;
}

int age_identity_parse(const char *text, uint8_t sk[AGE_KEY_SIZE])
{
    char hrp[32];
    uint8_t buf[64];
    for (const char *c = text; *c; c++)
        if (*c >= 'a' && *c <= 'z')
            return -1;                  /* identities are upper case */
    long n = bech32_decode(text, hrp, sizeof hrp, buf, sizeof buf);
    int ok = n == AGE_KEY_SIZE && strcmp(hrp, "age-secret-key-") == 0;
    if (ok)
        memcpy(sk, buf, AGE_KEY_SIZE);
    crypto_wipe(buf, sizeof buf);
    return ok ? 0 : -1;
}

void age_recipient_format(const uint8_t pk[AGE_KEY_SIZE], char out[100])
{
    bech32_encode(out, 100, "age", pk, AGE_KEY_SIZE);
}

void age_identity_format(const uint8_t sk[AGE_KEY_SIZE], char out[100])
{
    bech32_encode(out, 100, "age-secret-key-", sk, AGE_KEY_SIZE);
    for (char *c = out; *c; c++)
        if (*c >= 'a' && *c <= 'z')
            *c = (char)(*c - 32);
}

void age_identity_to_recipient(const uint8_t sk[AGE_KEY_SIZE], uint8_t pk[AGE_KEY_SIZE])
{
    crypto_x25519_public_key(pk, sk);
}

/* ChaCha20-Poly1305 (RFC 8439) with a 12-byte nonce; the tag follows the
   ciphertext, as age lays it out. */
static void seal(const uint8_t key[32], const uint8_t nonce[12], const uint8_t *in, size_t n, uint8_t *out)
{
    crypto_aead_ctx ctx;
    crypto_aead_init_ietf(&ctx, key, nonce);
    crypto_aead_write(&ctx, out, out + n, NULL, 0, in, n);
    crypto_wipe(&ctx, sizeof ctx);
}

static int open_(const uint8_t key[32], const uint8_t nonce[12], const uint8_t *in, size_t n, uint8_t *out)
{
    crypto_aead_ctx ctx;
    crypto_aead_init_ietf(&ctx, key, nonce);
    int r = crypto_aead_read(&ctx, out, in + n, NULL, 0, in, n);
    crypto_wipe(&ctx, sizeof ctx);
    return r;
}

static const uint8_t zero_nonce[12];

/* ---- output: plain or armored ---- */

struct sink {
    FILE *f;
    int armor;
    uint8_t pend[48];               /* armor: bytes waiting for a full line */
    size_t npend;
    int failed;
};

static void sink_line(struct sink *s, const uint8_t *data, size_t n)
{
    char text[72];
    size_t t = base64_encode(data, n, text, BASE64_PAD);
    text[t++] = '\n';
    if (fwrite(text, 1, t, s->f) != t)
        s->failed = 1;
}

static void sink_write(struct sink *s, const void *data, size_t n)
{
    const uint8_t *p = data;
    if (!s->armor) {
        if (fwrite(p, 1, n, s->f) != n)
            s->failed = 1;
        return;
    }
    while (n > 0) {
        size_t c = sizeof s->pend - s->npend < n ? sizeof s->pend - s->npend : n;
        memcpy(s->pend + s->npend, p, c);
        s->npend += c;
        p += c;
        n -= c;
        if (s->npend == sizeof s->pend) {
            sink_line(s, s->pend, s->npend);
            s->npend = 0;
        }
    }
}

static int sink_finish(struct sink *s)
{
    if (s->armor) {
        if (s->npend)
            sink_line(s, s->pend, s->npend);
        if (fputs(ARMOR_END "\n", s->f) < 0)
            s->failed = 1;
    }
    if (fflush(s->f) != 0)
        s->failed = 1;
    return s->failed ? -1 : 0;
}

/* ---- input: plain or armored ---- */

struct source {
    FILE *f;
    int armor, ended;
    uint8_t buf[64];                /* armor: one decoded line */
    size_t pos, len;
    int bad;                        /* armor malformed */
};

/* Armor: the next line of base64 decoded into buf. Lines are 64 columns,
   the last shorter; then the end marker, and nothing after but space. */
static int source_fill(struct source *s)
{
    char line[128];
    if (s->ended)
        return 0;
    if (!fgets(line, sizeof line, s->f)) {
        s->bad = 1;                 /* no end marker */
        return 0;
    }
    size_t n = strcspn(line, "\r\n");
    line[n] = 0;
    if (strcmp(line, ARMOR_END) == 0) {
        s->ended = 1;
        int c;
        while ((c = fgetc(s->f)) != EOF)
            if (c != ' ' && c != '\t' && c != '\r' && c != '\n')
                s->bad = 1;
        return 0;
    }
    long got = n > 64 ? -1 : base64_decode(line, n, s->buf, sizeof s->buf, BASE64_PAD);
    if (got <= 0) {
        s->bad = 1;
        return 0;
    }
    s->pos = 0;
    s->len = (size_t)got;
    return 1;
}

static size_t source_read(struct source *s, void *out, size_t n)
{
    if (!s->armor)
        return fread(out, 1, n, s->f);
    uint8_t *o = out;
    size_t done = 0;
    while (done < n) {
        if (s->pos == s->len && !source_fill(s))
            break;
        size_t c = s->len - s->pos < n - done ? s->len - s->pos : n - done;
        memcpy(o + done, s->buf + s->pos, c);
        s->pos += c;
        done += c;
    }
    return done;
}

static int source_getc(struct source *s)
{
    uint8_t c;
    return source_read(s, &c, 1) == 1 ? c : EOF;
}

/* ---- the header ---- */

struct stanza {
    char type[32];
    char args[3][96];
    int nargs;
    uint8_t body[96];
    size_t body_len;
};

/* Collected header text, for its MAC. */
struct header_text {
    char *p;
    size_t n, cap;
};

static int text_add(struct header_text *h, const char *s, size_t n)
{
    if (h->n + n + 1 > h->cap) {
        size_t cap = (h->n + n + 1) * 2;
        char *p = realloc(h->p, cap);
        if (!p)
            return -1;
        h->p = p;
        h->cap = cap;
    }
    memcpy(h->p + h->n, s, n);
    h->n += n;
    h->p[h->n] = 0;
    return 0;
}

static void put_stanza(struct header_text *h, const char *type, const char *arg1, const char *arg2,
                       const uint8_t *body, size_t body_len)
{
    char b64[200];
    text_add(h, "-> ", 3);
    text_add(h, type, strlen(type));
    for (const char *a = arg1; a; a = a == arg1 ? arg2 : NULL) {
        text_add(h, " ", 1);
        text_add(h, a, strlen(a));
    }
    text_add(h, "\n", 1);
    /* The body in lines of 64 columns, the last one shorter (maybe empty). */
    size_t t = base64_encode(body, body_len, b64, BASE64_NOPAD);
    size_t i = 0;
    do {
        size_t c = t - i < 64 ? t - i : 64;
        text_add(h, b64 + i, c);
        text_add(h, "\n", 1);
        i += c;
        if (c < 64)
            break;
    } while (1);
}

/* The keys the file key makes (HKDF-SHA-256). */
static void hkdf(const uint8_t *ikm, size_t ikm_len, const uint8_t *salt, size_t salt_len, const char *info,
                 uint8_t out[32])
{
    hkdf_sha256(ikm, ikm_len, salt, salt_len, info, strlen(info), out, 32);
}

static void header_mac(const uint8_t file_key[FILE_KEY], const char *text, size_t n, uint8_t mac[32])
{
    uint8_t key[32];
    hkdf(file_key, FILE_KEY, NULL, 0, "header", key);
    hmac_sha256(key, 32, text, n, mac);
    crypto_wipe(key, sizeof key);
}

/* ---- the payload ---- */

static void chunk_nonce(uint64_t counter, int last, uint8_t nonce[12])
{
    memset(nonce, 0, 12);
    for (int i = 0; i < 8; i++)
        nonce[10 - i] = (uint8_t)(counter >> (8 * i));
    nonce[11] = last ? 1 : 0;
}

/* ---- encrypting ---- */

int age_encrypt(FILE *in, FILE *out, const struct age_encrypt_opts *o, char err[AGE_ERR_MAX])
{
    uint8_t file_key[FILE_KEY], nonce[16], key[32];
    struct header_text h = { 0 };
    int ret = -1;
    uint8_t *plain = NULL, *sealed = NULL;
    void *work = NULL;

    if (o->n_recipients == 0 && !o->passphrase)
        return fail(err, "no recipients and no passphrase");
    if (random_bytes(file_key, sizeof file_key) != 0 || random_bytes(nonce, sizeof nonce) != 0)
        return fail(err, "no random numbers");

    text_add(&h, VERSION_LINE "\n", sizeof VERSION_LINE);
    if (o->n_recipients > 0) {
        for (int i = 0; i < o->n_recipients; i++) {
            uint8_t eph[32], share[32], shared[32], salt[64], body[FILE_KEY + TAG];
            char share_b64[64];
            if (random_bytes(eph, sizeof eph) != 0) {
                fail(err, "no random numbers");
                goto out;
            }
            crypto_x25519_public_key(share, eph);
            crypto_x25519(shared, eph, o->recipients[i]);
            crypto_wipe(eph, sizeof eph);
            memcpy(salt, share, 32);
            memcpy(salt + 32, o->recipients[i], 32);
            hkdf(shared, 32, salt, 64, X25519_LABEL, key);
            crypto_wipe(shared, sizeof shared);
            seal(key, zero_nonce, file_key, FILE_KEY, body);
            base64_encode(share, 32, share_b64, BASE64_NOPAD);
            put_stanza(&h, "X25519", share_b64, NULL, body, sizeof body);
        }
    } else {
        /* A passphrase: the only stanza. */
        int wf = o->work_factor ? o->work_factor : AGE_WORK_FACTOR;
        uint8_t salt[16], label_salt[sizeof SCRYPT_LABEL - 1 + 16], body[FILE_KEY + TAG];
        char salt_b64[32], wf_text[8];
        if (wf < 1 || wf > 30) {
            fail(err, "work factor %d out of range (1-30)", wf);
            goto out;
        }
        if (random_bytes(salt, sizeof salt) != 0) {
            fail(err, "no random numbers");
            goto out;
        }
        memcpy(label_salt, SCRYPT_LABEL, sizeof SCRYPT_LABEL - 1);
        memcpy(label_salt + sizeof SCRYPT_LABEL - 1, salt, 16);
        size_t need = scrypt_work_size((uint64_t)1 << wf, 8, 1);
        work = need ? malloc(need) : NULL;
        if (!work) {
            fail(err, "work factor %d needs %zu MiB of memory, which is not free", wf, need >> 20);
            goto out;
        }
        scrypt(o->passphrase, strlen(o->passphrase), label_salt, sizeof label_salt, (uint64_t)1 << wf, 8, 1, work,
               need, key, 32);
        seal(key, zero_nonce, file_key, FILE_KEY, body);
        base64_encode(salt, 16, salt_b64, BASE64_NOPAD);
        snprintf(wf_text, sizeof wf_text, "%d", wf);
        put_stanza(&h, "scrypt", salt_b64, wf_text, body, sizeof body);
    }
    text_add(&h, "---", 3);
    uint8_t mac[32];
    char mac_b64[64];
    header_mac(file_key, h.p, h.n, mac);
    base64_encode(mac, 32, mac_b64, BASE64_NOPAD);
    text_add(&h, " ", 1);
    text_add(&h, mac_b64, strlen(mac_b64));
    text_add(&h, "\n", 1);
    if (!h.p) {
        fail(err, "out of memory");
        goto out;
    }

    struct sink s = { out, o->armor, { 0 }, 0, 0 };
    if (o->armor && fputs(ARMOR_BEGIN "\n", out) < 0)
        s.failed = 1;
    sink_write(&s, h.p, h.n);
    sink_write(&s, nonce, sizeof nonce);

    /* The payload: full chunks, then a last one (maybe short, or empty
       when the input is). A chunk is known to be last when no byte
       follows it, so one byte is read ahead. */
    hkdf(file_key, FILE_KEY, nonce, sizeof nonce, "payload", key);
    plain = malloc(CHUNK + 1);
    sealed = malloc(CHUNK + TAG);
    if (!plain || !sealed) {
        fail(err, "out of memory");
        goto out;
    }
    size_t have = fread(plain, 1, CHUNK + 1, in);
    for (uint64_t counter = 0;; counter++) {
        int last = have <= CHUNK;
        size_t n = last ? have : CHUNK;
        uint8_t cn[12];
        chunk_nonce(counter, last, cn);
        seal(key, cn, plain, n, sealed);
        sink_write(&s, sealed, n + TAG);
        if (last)
            break;
        plain[0] = plain[CHUNK];
        have = 1 + fread(plain + 1, 1, CHUNK, in);
    }
    if (ferror(in)) {
        fail(err, "read error");
        goto out;
    }
    if (sink_finish(&s) != 0) {
        fail(err, "write error");
        goto out;
    }
    ret = 0;
out:
    crypto_wipe(file_key, sizeof file_key);
    crypto_wipe(key, sizeof key);
    if (plain) {
        crypto_wipe(plain, CHUNK + 1);
        free(plain);
    }
    free(sealed);
    free(work);
    free(h.p);
    return ret;
}

/* ---- decrypting ---- */

/* A header line from the source, without its \n; also added to h. */
static int read_line(struct source *s, struct header_text *h, char *line, size_t cap)
{
    size_t n = 0;
    int c;
    while ((c = source_getc(s)) != EOF && c != '\n') {
        if (n + 1 >= cap || c < 0x20 || c > 0x7e)
            return -1;
        line[n++] = (char)c;
    }
    if (c == EOF)
        return -1;
    line[n] = 0;
    if (text_add(h, line, n) != 0 || text_add(h, "\n", 1) != 0)
        return -1;
    return (int)n;
}

/* The header: version, stanzas, MAC line (its text up to "---" in h, the
   MAC in mac). Strict, as age: one spelling per header. */
static int parse_header(struct source *s, struct header_text *h, struct stanza *st, int *nst, uint8_t mac[32],
                        char *err)
{
    static char line[LINE_MAX];
    if (read_line(s, h, line, sizeof line) < 0 || strcmp(line, VERSION_LINE) != 0)
        return fail(err, "not an age file (or an unsupported version)");
    *nst = 0;
    if (read_line(s, h, line, sizeof line) < 0)
        return fail(err, "the header is cut short");
    while (strncmp(line, "-> ", 3) == 0) {
        if (*nst == STANZAS_MAX)
            return fail(err, "too many recipients in the header");
        struct stanza *t = &st[(*nst)++];
        memset(t, 0, sizeof *t);
        /* "-> type arg...": words of visible characters, single spaces. */
        char *p = line + 3;
        int word = 0;
        while (*p) {
            char *e = strchr(p, ' ');
            size_t n = e ? (size_t)(e - p) : strlen(p);
            if (n == 0)
                return fail(err, "malformed stanza line");
            if (word == 0) {
                if (n >= sizeof t->type)
                    return fail(err, "malformed stanza line");
                memcpy(t->type, p, n);
            } else if (t->nargs < 3 && n < sizeof t->args[0]) {
                memcpy(t->args[t->nargs], p, n);
                t->nargs++;
            } else {
                t->nargs = 4;           /* more than any stanza we read: marked unusable */
            }
            word++;
            p += n;
            if (*p == ' ') {
                p++;
                if (!*p)
                    return fail(err, "malformed stanza line");
            }
        }
        if (word == 0)
            return fail(err, "malformed stanza line");
        /* The body: full lines of 64 columns, ended by a shorter one. */
        static char b64[1 << 14];
        size_t bn = 0;
        for (;;) {
            int n = read_line(s, h, line, sizeof line);
            if (n < 0 || n > 64)
                return fail(err, "malformed stanza body");
            if (bn + (size_t)n >= sizeof b64)
                return fail(err, "stanza body too long");
            memcpy(b64 + bn, line, (size_t)n);
            bn += (size_t)n;
            if (n < 64)
                break;
        }
        long got = base64_decode(b64, bn, t->body, sizeof t->body, BASE64_NOPAD);
        if (got < 0)
            t->body_len = (size_t)-1;   /* too long for us, or bad: unusable */
        else
            t->body_len = (size_t)got;
        if (read_line(s, h, line, sizeof line) < 0)
            return fail(err, "the header is cut short");
    }
    if (strncmp(line, "--- ", 4) != 0 || strlen(line) != 4 + 43 ||
        base64_decode(line + 4, 43, mac, 32, BASE64_NOPAD) != 32)
        return fail(err, "malformed header (MAC line)");
    /* The MAC covers the header up to and including "---". */
    h->n -= strlen(line) + 1 - 3;
    return 0;
}

static int x25519_unwrap(const struct stanza *t, const uint8_t sk[32], uint8_t file_key[FILE_KEY])
{
    uint8_t share[32], pk[32], shared[32], salt[64], key[32];
    if (t->nargs != 1 || t->body_len != FILE_KEY + TAG ||
        base64_decode(t->args[0], strlen(t->args[0]), share, sizeof share, BASE64_NOPAD) != 32)
        return -1;
    crypto_x25519(shared, sk, share);
    static const uint8_t zero[32];
    if (crypto_verify32(shared, zero) == 0)
        return -1;
    crypto_x25519_public_key(pk, sk);
    memcpy(salt, share, 32);
    memcpy(salt + 32, pk, 32);
    hkdf(shared, 32, salt, 64, X25519_LABEL, key);
    int r = open_(key, zero_nonce, t->body, FILE_KEY, file_key);
    crypto_wipe(shared, sizeof shared);
    crypto_wipe(key, sizeof key);
    return r;
}

/* scrypt: 0 opened, -1 wrong passphrase, -2 an error (err filled). The
   passphrase is asked for once the memory for it is there. */
static int scrypt_unwrap(const struct stanza *t, const struct age_decrypt_opts *o, uint8_t file_key[FILE_KEY],
                         char *err)
{
    size_t max_memory = o->max_memory;
    uint8_t salt[16], label_salt[sizeof SCRYPT_LABEL - 1 + 16], key[32];
    const char *wf_text = t->args[1];
    if (t->nargs != 2 || t->body_len != FILE_KEY + TAG ||
        base64_decode(t->args[0], strlen(t->args[0]), salt, sizeof salt, BASE64_NOPAD) != 16)
        return fail(err, "malformed scrypt stanza"), -2;
    int wf = 0;
    for (const char *c = wf_text; *c; c++) {
        if (*c < '0' || *c > '9' || (c == wf_text && *c == '0') || wf > 100)
            return fail(err, "malformed scrypt stanza"), -2;
        wf = wf * 10 + (*c - '0');
    }
    if (wf < 1 || wf > AGE_MAX_WORK_FACTOR)
        return fail(err, "the passphrase's work factor is %d; at most %d is accepted (as age does)", wf,
                    AGE_MAX_WORK_FACTOR), -2;
    size_t need = scrypt_work_size((uint64_t)1 << wf, 8, 1);
    void *work = need && need <= max_memory ? malloc(need) : NULL;
    if (!work)
        return fail(err, "the passphrase's work factor is %d: scrypt needs %zu MiB of memory, more than %s", wf,
                    need >> 20, need <= max_memory ? "is free" : "allowed"), -2;
    const char *pass = o->ask_passphrase ? o->ask_passphrase(o->ctx) : NULL;
    if (!pass) {
        free(work);
        return fail(err, "no passphrase given"), -2;
    }
    memcpy(label_salt, SCRYPT_LABEL, sizeof SCRYPT_LABEL - 1);
    memcpy(label_salt + sizeof SCRYPT_LABEL - 1, salt, 16);
    scrypt(pass, strlen(pass), label_salt, sizeof label_salt, (uint64_t)1 << wf, 8, 1, work, need, key, 32);
    free(work);
    int r = open_(key, zero_nonce, t->body, FILE_KEY, file_key);
    crypto_wipe(key, sizeof key);
    return r == 0 ? 0 : -1;
}

int age_decrypt(FILE *in, FILE *out, const struct age_decrypt_opts *o, char err[AGE_ERR_MAX])
{
    struct source s = { in, 0, 0, { 0 }, 0, 0, 0 };
    struct header_text h = { 0 };
    static struct stanza st[STANZAS_MAX];
    uint8_t file_key[FILE_KEY], mac[32], want[32], key[32], nonce[16];
    uint8_t *sealed = NULL, *plain = NULL;
    int nst = 0, ret = -1;

    /* Armored? It starts with the marker (after any whitespace). */
    int c;
    while ((c = fgetc(in)) == ' ' || c == '\t' || c == '\r' || c == '\n')
        ;
    if (c == '-') {
        char line[64];
        line[0] = '-';
        if (!fgets(line + 1, sizeof line - 1, in) || strncmp(line, ARMOR_BEGIN, sizeof ARMOR_BEGIN - 1) != 0 ||
            strspn(line + sizeof ARMOR_BEGIN - 1, "\r\n") != strlen(line + sizeof ARMOR_BEGIN - 1))
            return fail(err, "not an age file");
        s.armor = 1;
    } else if (c != EOF) {
        ungetc(c, in);
    }

    if (parse_header(&s, &h, st, &nst, mac, err) != 0)
        goto out;

    /* Find a stanza we can open. */
    int opened = 0, has_scrypt = 0, pq = 0;
    for (int i = 0; i < nst; i++) {
        if (strcmp(st[i].type, "scrypt") == 0)
            has_scrypt = 1;
        if (strcmp(st[i].type, "mlkem768x25519") == 0)
            pq = 1;
    }
    if (has_scrypt) {
        if (nst != 1) {
            fail(err, "a passphrase-encrypted file must have no other recipients");
            goto out;
        }
        if (!o->ask_passphrase) {
            fail(err, "this file is encrypted with a passphrase");
            goto out;
        }
        int r = scrypt_unwrap(&st[0], o, file_key, err);
        if (r == -2)
            goto out;
        if (r != 0) {
            fail(err, "incorrect passphrase");
            goto out;
        }
        opened = 1;
    } else {
        for (int i = 0; i < nst && !opened; i++)
            if (strcmp(st[i].type, "X25519") == 0)
                for (int k = 0; k < o->n_identities && !opened; k++)
                    opened = x25519_unwrap(&st[i], o->identities[k], file_key) == 0;
    }
    if (!opened) {
        if (o->n_identities == 0)
            fail(err, "no identity given (-i), and the file is not encrypted with a passphrase");
        else if (pq)
            fail(err, "no identity matched; the file is (also) encrypted to post-quantum keys (age1pq1...), "
                      "which are not supported here");
        else
            fail(err, "no identity matched any of the recipients");
        goto out;
    }

    header_mac(file_key, h.p, h.n, want);
    if (crypto_verify32(mac, want) != 0) {
        fail(err, "the header's MAC does not match: the file was changed");
        goto out;
    }

    /* The payload. Read one chunk and a byte more: a chunk followed by
       nothing is the last; it must say so, and only it may be short. */
    if (source_read(&s, nonce, sizeof nonce) != sizeof nonce) {
        fail(err, "the file is cut short (no payload)");
        goto out;
    }
    hkdf(file_key, FILE_KEY, nonce, sizeof nonce, "payload", key);
    sealed = malloc(CHUNK + TAG + 1);
    plain = malloc(CHUNK);
    if (!sealed || !plain) {
        fail(err, "out of memory");
        goto out;
    }
    size_t have = source_read(&s, sealed, CHUNK + TAG + 1);
    for (uint64_t counter = 0;; counter++) {
        int last = have <= CHUNK + TAG;
        size_t n = last ? have : CHUNK + TAG;
        if (n < TAG) {
            fail(err, "the file is cut short");
            goto out;
        }
        uint8_t cn[12];
        chunk_nonce(counter, last, cn);
        if (open_(key, cn, sealed, n - TAG, plain) != 0) {
            /* Maybe a full chunk marked last, followed by junk; either way: */
            fail(err, last ? "the last chunk does not decrypt: the file was cut short or changed"
                           : "a chunk does not decrypt: the file was changed");
            goto out;
        }
        if (last && n == TAG && counter > 0) {
            fail(err, "an empty last chunk after others (not allowed)");
            goto out;
        }
        if (fwrite(plain, 1, n - TAG, out) != n - TAG) {
            fail(err, "write error");
            goto out;
        }
        if (last)
            break;
        sealed[0] = sealed[CHUNK + TAG];
        have = 1 + source_read(&s, sealed + 1, CHUNK + TAG);
    }
    if (s.armor && (s.bad || !s.ended)) {
        source_fill(&s);            /* reach the end marker */
        if (s.bad || !s.ended) {
            fail(err, "malformed armor");
            goto out;
        }
    }
    if (ferror(in)) {
        fail(err, "read error");
        goto out;
    }
    if (fflush(out) != 0) {
        fail(err, "write error");
        goto out;
    }
    ret = 0;
out:
    crypto_wipe(file_key, sizeof file_key);
    crypto_wipe(key, sizeof key);
    if (plain) {
        crypto_wipe(plain, CHUNK);
        free(plain);
    }
    free(sealed);
    free(h.p);
    return ret;
}
