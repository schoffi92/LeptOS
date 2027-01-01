/* lib/minisig.c - minisign keys and signatures (Ed25519). See minisig.h. */
#include "minisig.h"
#include "base64.h"
#include "kdf.h"
#include <monocypher.h>
#include <monocypher-ed25519.h>

/* No C library: small helpers of our own. */
static void copy(void *dst, const void *src, size_t n)
{
    for (size_t i = 0; i < n; i++)
        ((uint8_t *)dst)[i] = ((const uint8_t *)src)[i];
}

static int equal(const void *a, const void *b, size_t n)
{
    for (size_t i = 0; i < n; i++)
        if (((const uint8_t *)a)[i] != ((const uint8_t *)b)[i])
            return 0;
    return 1;
}

static size_t length(const char *s)
{
    size_t n = 0;
    while (s[n])
        n++;
    return n;
}

static int starts(const char *s, size_t n, const char *prefix)
{
    size_t p = length(prefix);
    return n >= p && equal(s, prefix, p);
}

static uint64_t le64(const uint8_t *p)
{
    uint64_t v = 0;
    for (int i = 7; i >= 0; i--)
        v = v << 8 | p[i];
    return v;
}

static void put_le64(uint8_t *p, uint64_t v)
{
    for (int i = 0; i < 8; i++)
        p[i] = (uint8_t)(v >> (8 * i));
}

const char *minisig_error(int err)
{
    switch (err) {
    case MINISIG_OK:           return "ok";
    case MINISIG_ERR_FORMAT:   return "not a minisign file";
    case MINISIG_ERR_ALG:      return "not an Ed25519 key or signature (only Ed25519 is supported)";
    case MINISIG_ERR_KEYID:    return "signed with a different key";
    case MINISIG_ERR_SIG:      return "Signature verification failed";
    case MINISIG_ERR_COMMENT:  return "Comment signature verification failed";
    case MINISIG_ERR_LEGACY:   return "Legacy (non-prehashed) signature found";
    case MINISIG_ERR_PASSWORD: return "Wrong password for that key";
    case MINISIG_ERR_KDF:      return "the key's password hashing needs more memory than allowed";
    }
    return "error";
}

void minisig_keyid_hex(const uint8_t keyid[MINISIG_KEYID_SIZE], char out[17])
{
    static const char hex[] = "0123456789ABCDEF";
    for (int i = 0; i < 8; i++) {           /* a little-endian number, most significant first */
        out[2 * i] = hex[keyid[7 - i] >> 4];
        out[2 * i + 1] = hex[keyid[7 - i] & 15];
    }
    out[16] = 0;
}

/* ---- reading ---- */

/* The next line of text from *pos: start and length, without \r\n. */
static int next_line(const char *text, size_t len, size_t *pos, const char **line, size_t *n)
{
    if (*pos >= len)
        return 0;
    size_t s = *pos, e = s;
    while (e < len && text[e] != '\n')
        e++;
    *pos = e < len ? e + 1 : e;
    while (e > s && (text[e - 1] == '\r' || text[e - 1] == ' ' || text[e - 1] == '\t'))
        e--;
    *line = text + s;
    *n = e - s;
    return 1;
}

static int decode_line(const char *line, size_t n, uint8_t *out, size_t want)
{
    uint8_t buf[200];
    if (want > sizeof buf)
        return 0;
    long got = base64_decode(line, n, buf, sizeof buf, BASE64_PAD);
    if (got != (long)want)
        return 0;
    copy(out, buf, want);
    return 1;
}

int minisig_parse_pub(const char *text, size_t len, struct minisig_pub *pub)
{
    size_t pos = 0, n;
    const char *line;
    if (!next_line(text, len, &pos, &line, &n))
        return MINISIG_ERR_FORMAT;
    if (starts(line, n, "untrusted comment:") && !next_line(text, len, &pos, &line, &n))
        return MINISIG_ERR_FORMAT;
    while (n > 0 && (*line == ' ' || *line == '\t')) {
        line++;
        n--;
    }
    uint8_t raw[2 + MINISIG_KEYID_SIZE + MINISIG_PK_SIZE];
    if (!decode_line(line, n, raw, sizeof raw))
        return MINISIG_ERR_FORMAT;
    if (raw[0] != 'E' || raw[1] != 'd')
        return MINISIG_ERR_ALG;
    copy(pub->keyid, raw + 2, MINISIG_KEYID_SIZE);
    copy(pub->pk, raw + 2 + MINISIG_KEYID_SIZE, MINISIG_PK_SIZE);
    return MINISIG_OK;
}

int minisig_parse_sig(const char *text, size_t len, struct minisig_sig *sig)
{
    size_t pos = 0, n;
    const char *line;
    if (!next_line(text, len, &pos, &line, &n) || !starts(line, n, "untrusted comment:"))
        return MINISIG_ERR_FORMAT;

    uint8_t raw[2 + MINISIG_KEYID_SIZE + MINISIG_SIG_SIZE];
    if (!next_line(text, len, &pos, &line, &n) || !decode_line(line, n, raw, sizeof raw))
        return MINISIG_ERR_FORMAT;
    if (raw[0] == 'E' && raw[1] == 'D')
        sig->prehashed = 1;
    else if (raw[0] == 'E' && raw[1] == 'd')
        sig->prehashed = 0;
    else
        return MINISIG_ERR_ALG;
    copy(sig->keyid, raw + 2, MINISIG_KEYID_SIZE);
    copy(sig->sig, raw + 2 + MINISIG_KEYID_SIZE, MINISIG_SIG_SIZE);

    static const char tc[] = "trusted comment: ";
    if (!next_line(text, len, &pos, &line, &n) || !starts(line, n, tc))
        return MINISIG_ERR_FORMAT;
    sig->trusted = line + sizeof tc - 1;
    sig->trusted_len = n - (sizeof tc - 1);
    if (sig->trusted_len > MINISIG_TRUSTED_MAX)
        return MINISIG_ERR_FORMAT;

    if (!next_line(text, len, &pos, &line, &n) || !decode_line(line, n, sig->global, MINISIG_SIG_SIZE))
        return MINISIG_ERR_FORMAT;
    return MINISIG_OK;
}

int minisig_parse_seckey(const char *text, size_t len, struct minisig_seckey *sk)
{
    size_t pos = 0, n;
    const char *line;
    if (!next_line(text, len, &pos, &line, &n) || !starts(line, n, "untrusted comment:"))
        return MINISIG_ERR_FORMAT;
    uint8_t raw[2 + 2 + 2 + 32 + 8 + 8 + 104];
    if (!next_line(text, len, &pos, &line, &n) || !decode_line(line, n, raw, sizeof raw))
        return MINISIG_ERR_FORMAT;
    if (raw[0] != 'E' || raw[1] != 'd')
        return MINISIG_ERR_ALG;
    if (raw[2] == 'S' && raw[3] == 'c')
        sk->encrypted = 1;
    else if (raw[2] == 0 && raw[3] == 0)
        sk->encrypted = 0;
    else
        return MINISIG_ERR_FORMAT;
    if (raw[4] != 'B' || raw[5] != '2')
        return MINISIG_ERR_FORMAT;
    copy(sk->salt, raw + 6, 32);
    sk->opslimit = le64(raw + 38);
    sk->memlimit = le64(raw + 46);
    copy(sk->keynum, raw + 54, 104);
    crypto_wipe(raw, sizeof raw);
    return MINISIG_OK;
}

/* ---- verifying and signing ---- */

/* signature || trusted comment: what the global signature covers. Static:
   too big for a small stack, and the library is not re-entrant anyway. */
static uint8_t global_msg[MINISIG_SIG_SIZE + MINISIG_TRUSTED_MAX];

int minisig_verify(const struct minisig_pub *pub, const struct minisig_sig *sig,
                   const uint8_t *data, size_t len, int allow_legacy)
{
    if (!equal(pub->keyid, sig->keyid, MINISIG_KEYID_SIZE))
        return MINISIG_ERR_KEYID;
    if (!sig->prehashed && !allow_legacy)
        return MINISIG_ERR_LEGACY;
    if (crypto_ed25519_check(sig->sig, pub->pk, data, len) != 0)
        return MINISIG_ERR_SIG;
    if (sig->trusted_len > MINISIG_TRUSTED_MAX)
        return MINISIG_ERR_FORMAT;
    copy(global_msg, sig->sig, MINISIG_SIG_SIZE);
    copy(global_msg + MINISIG_SIG_SIZE, sig->trusted, sig->trusted_len);
    if (crypto_ed25519_check(sig->global, pub->pk, global_msg, MINISIG_SIG_SIZE + sig->trusted_len) != 0)
        return MINISIG_ERR_COMMENT;
    return MINISIG_OK;
}

static char trusted_copy[MINISIG_TRUSTED_MAX + 1];

int minisig_sign(const uint8_t keyid[MINISIG_KEYID_SIZE], const uint8_t secret[MINISIG_SK_SIZE],
                 const uint8_t *data, size_t len, int prehashed, const char *trusted, size_t trusted_len,
                 struct minisig_sig *sig)
{
    if (trusted_len > MINISIG_TRUSTED_MAX)
        return MINISIG_ERR_FORMAT;
    for (size_t i = 0; i < trusted_len; i++)
        if (trusted[i] == '\n' || trusted[i] == '\r')
            return MINISIG_ERR_FORMAT;
    sig->prehashed = prehashed;
    copy(sig->keyid, keyid, MINISIG_KEYID_SIZE);
    crypto_ed25519_sign(sig->sig, secret, data, len);
    copy(trusted_copy, trusted, trusted_len);
    trusted_copy[trusted_len] = 0;
    sig->trusted = trusted_copy;
    sig->trusted_len = trusted_len;
    copy(global_msg, sig->sig, MINISIG_SIG_SIZE);
    copy(global_msg + MINISIG_SIG_SIZE, trusted, trusted_len);
    crypto_ed25519_sign(sig->global, secret, global_msg, MINISIG_SIG_SIZE + trusted_len);
    return MINISIG_OK;
}

/* ---- secret keys ---- */

/* libsodium's pickparams() (crypto_pwhash/scryptsalsa208sha256), so a key
   made here opens in minisign elsewhere and the other way round. */
void minisig_scrypt_params(uint64_t opslimit, uint64_t memlimit, uint64_t *N, uint32_t *r, uint32_t *p)
{
    uint32_t n_log2;
    uint64_t maxN;
    if (opslimit < 32768)
        opslimit = 32768;
    *r = 8;
    if (opslimit < memlimit / 32) {
        *p = 1;
        maxN = opslimit / (*r * 4);
    } else {
        maxN = memlimit / ((uint64_t)*r * 128);
    }
    for (n_log2 = 1; n_log2 < 63; n_log2++)
        if ((uint64_t)1 << n_log2 > maxN / 2)
            break;
    if (!(opslimit < memlimit / 32)) {
        uint64_t maxrp = (opslimit / 4) / ((uint64_t)1 << n_log2);
        if (maxrp > 0x3fffffff)
            maxrp = 0x3fffffff;
        *p = (uint32_t)maxrp / *r;
    }
    *N = (uint64_t)1 << n_log2;
}

size_t minisig_seckey_work_size(const struct minisig_seckey *sk)
{
    if (!sk->encrypted)
        return 0;
    uint64_t N;
    uint32_t r, p;
    minisig_scrypt_params(sk->opslimit, sk->memlimit, &N, &r, &p);
    return scrypt_work_size(N, r, p);
}

static void checksum(const uint8_t keyid[MINISIG_KEYID_SIZE], const uint8_t secret[MINISIG_SK_SIZE], uint8_t out[32])
{
    crypto_blake2b_ctx ctx;
    crypto_blake2b_init(&ctx, 32);
    crypto_blake2b_update(&ctx, (const uint8_t *)"Ed", 2);
    crypto_blake2b_update(&ctx, keyid, MINISIG_KEYID_SIZE);
    crypto_blake2b_update(&ctx, secret, MINISIG_SK_SIZE);
    crypto_blake2b_final(&ctx, out);
}

/* XOR keynum with scrypt(password, salt): both encrypts and decrypts. */
static int keynum_xor(uint8_t keynum[104], const char *password, size_t password_len, const uint8_t salt[32],
                      uint64_t opslimit, uint64_t memlimit, void *work, size_t work_size)
{
    uint64_t N;
    uint32_t r, p;
    uint8_t stream[104];
    minisig_scrypt_params(opslimit, memlimit, &N, &r, &p);
    size_t need = scrypt_work_size(N, r, p);
    if (need == 0 || work_size < need)
        return MINISIG_ERR_KDF;
    if (scrypt(password, password_len, salt, 32, N, r, p, work, work_size, stream, sizeof stream) != 0)
        return MINISIG_ERR_KDF;
    for (int i = 0; i < 104; i++)
        keynum[i] ^= stream[i];
    crypto_wipe(stream, sizeof stream);
    return MINISIG_OK;
}

int minisig_seckey_open(const struct minisig_seckey *sk, const char *password, size_t password_len,
                        void *work, size_t work_size,
                        uint8_t keyid[MINISIG_KEYID_SIZE], uint8_t secret[MINISIG_SK_SIZE])
{
    uint8_t k[104], sum[32];
    copy(k, sk->keynum, 104);
    if (sk->encrypted) {
        int e = keynum_xor(k, password, password_len, sk->salt, sk->opslimit, sk->memlimit, work, work_size);
        if (e) {
            crypto_wipe(k, sizeof k);
            return e;
        }
    }
    /* The checksum is how a wrong password shows. An unencrypted key's is
       not checked, as minisign does not: old keys have none. */
    checksum(k, k + 8, sum);
    int ok = !sk->encrypted || crypto_verify32(sum, k + 72) == 0;
    if (ok) {
        copy(keyid, k, MINISIG_KEYID_SIZE);
        copy(secret, k + 8, MINISIG_SK_SIZE);
    }
    crypto_wipe(k, sizeof k);
    return ok ? MINISIG_OK : MINISIG_ERR_PASSWORD;
}

int minisig_seckey_seal(struct minisig_seckey *sk, const uint8_t keyid[MINISIG_KEYID_SIZE],
                        const uint8_t secret[MINISIG_SK_SIZE], const char *password, size_t password_len,
                        const uint8_t salt[32], uint64_t opslimit, uint64_t memlimit,
                        void *work, size_t work_size)
{
    copy(sk->keynum, keyid, MINISIG_KEYID_SIZE);
    copy(sk->keynum + 8, secret, MINISIG_SK_SIZE);
    checksum(keyid, secret, sk->keynum + 72);
    copy(sk->salt, salt, 32);
    sk->opslimit = opslimit;
    sk->memlimit = memlimit;
    sk->encrypted = password != 0;
    if (password) {
        int e = keynum_xor(sk->keynum, password, password_len, salt, opslimit, memlimit, work, work_size);
        if (e) {
            crypto_wipe(sk->keynum, sizeof sk->keynum);
            return e;
        }
    }
    return MINISIG_OK;
}

/* ---- writing ---- */

struct out {
    char *p;
    size_t n, cap;
    int full;
};

static void put(struct out *o, const char *s, size_t n)
{
    if (o->n + n + 1 > o->cap) {
        o->full = 1;
        return;
    }
    copy(o->p + o->n, s, n);
    o->n += n;
    o->p[o->n] = 0;
}

static void puts_(struct out *o, const char *s)
{
    put(o, s, length(s));
}

static void put_b64(struct out *o, const uint8_t *data, size_t n)
{
    char text[256];
    if (base64_length(n, BASE64_PAD) >= sizeof text) {
        o->full = 1;
        return;
    }
    put(o, text, base64_encode(data, n, text, BASE64_PAD));
}

static size_t done(struct out *o)
{
    return o->full ? 0 : o->n;
}

size_t minisig_format_pub(const struct minisig_pub *pub, const char *untrusted, char *out, size_t cap)
{
    struct out o = { out, 0, cap, cap == 0 };
    uint8_t raw[2 + MINISIG_KEYID_SIZE + MINISIG_PK_SIZE] = { 'E', 'd' };
    copy(raw + 2, pub->keyid, MINISIG_KEYID_SIZE);
    copy(raw + 2 + MINISIG_KEYID_SIZE, pub->pk, MINISIG_PK_SIZE);
    puts_(&o, "untrusted comment: ");
    puts_(&o, untrusted);
    puts_(&o, "\n");
    put_b64(&o, raw, sizeof raw);
    puts_(&o, "\n");
    return done(&o);
}

size_t minisig_format_sig(const struct minisig_sig *sig, const char *untrusted, char *out, size_t cap)
{
    struct out o = { out, 0, cap, cap == 0 };
    uint8_t raw[2 + MINISIG_KEYID_SIZE + MINISIG_SIG_SIZE] = { 'E', (uint8_t)(sig->prehashed ? 'D' : 'd') };
    copy(raw + 2, sig->keyid, MINISIG_KEYID_SIZE);
    copy(raw + 2 + MINISIG_KEYID_SIZE, sig->sig, MINISIG_SIG_SIZE);
    puts_(&o, "untrusted comment: ");
    puts_(&o, untrusted);
    puts_(&o, "\n");
    put_b64(&o, raw, sizeof raw);
    puts_(&o, "\ntrusted comment: ");
    put(&o, sig->trusted, sig->trusted_len);
    puts_(&o, "\n");
    put_b64(&o, sig->global, MINISIG_SIG_SIZE);
    puts_(&o, "\n");
    return done(&o);
}

size_t minisig_format_seckey(const struct minisig_seckey *sk, const char *untrusted, char *out, size_t cap)
{
    struct out o = { out, 0, cap, cap == 0 };
    uint8_t raw[2 + 2 + 2 + 32 + 8 + 8 + 104] = { 'E', 'd' };
    raw[2] = sk->encrypted ? 'S' : 0;
    raw[3] = sk->encrypted ? 'c' : 0;
    raw[4] = 'B';
    raw[5] = '2';
    copy(raw + 6, sk->salt, 32);
    put_le64(raw + 38, sk->opslimit);
    put_le64(raw + 46, sk->memlimit);
    copy(raw + 54, sk->keynum, 104);
    puts_(&o, "untrusted comment: ");
    puts_(&o, untrusted);
    puts_(&o, "\n");
    put_b64(&o, raw, sizeof raw);
    puts_(&o, "\n");
    crypto_wipe(raw, sizeof raw);
    return done(&o);
}
