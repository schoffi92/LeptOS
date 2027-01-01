/* lib/kdf.c - HMAC-SHA-256, HKDF-SHA-256 and scrypt. See kdf.h. */
#include "kdf.h"

/* ---- HMAC (RFC 2104) ------------------------------------------------------
 *
 * HMAC(K, m) = H((K ^ opad) || H((K ^ ipad) || m)): the key, padded to a
 * block, is mixed into two hashes, one around the other. A key longer
 * than a block is hashed first. */

void hmac_sha256_init(struct hmac_sha256 *m, const void *key, size_t key_len)
{
    uint8_t k[SHA256_BLOCK] = { 0 }, pad[SHA256_BLOCK];
    if (key_len > SHA256_BLOCK)
        sha256(key, key_len, k);
    else
        for (size_t i = 0; i < key_len; i++)
            k[i] = ((const uint8_t *)key)[i];

    for (int i = 0; i < SHA256_BLOCK; i++)
        pad[i] = k[i] ^ 0x36;
    sha256_init(&m->inner);
    sha256_update(&m->inner, pad, SHA256_BLOCK);
    for (int i = 0; i < SHA256_BLOCK; i++)
        pad[i] = k[i] ^ 0x5c;
    sha256_init(&m->outer);
    sha256_update(&m->outer, pad, SHA256_BLOCK);
    sha256_wipe(k, sizeof k);
    sha256_wipe(pad, sizeof pad);
}

void hmac_sha256_update(struct hmac_sha256 *m, const void *data, size_t len)
{
    sha256_update(&m->inner, data, len);
}

void hmac_sha256_final(struct hmac_sha256 *m, uint8_t out[SHA256_SIZE])
{
    uint8_t h[SHA256_SIZE];
    sha256_final(&m->inner, h);
    sha256_update(&m->outer, h, SHA256_SIZE);
    sha256_final(&m->outer, out);
    sha256_wipe(h, sizeof h);
    sha256_wipe(m, sizeof *m);
}

void hmac_sha256(const void *key, size_t key_len, const void *data, size_t len, uint8_t out[SHA256_SIZE])
{
    struct hmac_sha256 m;
    hmac_sha256_init(&m, key, key_len);
    hmac_sha256_update(&m, data, len);
    hmac_sha256_final(&m, out);
}

/* ---- HKDF (RFC 5869) ------------------------------------------------------
 *
 * Extract: PRK = HMAC(salt, ikm) concentrates the input's randomness into
 * one key. Expand: T(i) = HMAC(PRK, T(i-1) || info || i), as many blocks as
 * wanted. Different info labels give unrelated keys from the same input. */

int hkdf_sha256(const void *ikm, size_t ikm_len, const void *salt, size_t salt_len,
                const void *info, size_t info_len, uint8_t *out, size_t out_len)
{
    if (out_len > 255 * SHA256_SIZE)
        return -1;
    uint8_t prk[SHA256_SIZE], t[SHA256_SIZE];
    static const uint8_t zeros[SHA256_SIZE];
    if (salt_len == 0) {        /* no salt: a block of zeros, as the RFC says */
        salt = zeros;
        salt_len = SHA256_SIZE;
    }
    hmac_sha256(salt, salt_len, ikm, ikm_len, prk);

    size_t done = 0;
    for (uint8_t i = 1; done < out_len; i++) {
        struct hmac_sha256 m;
        hmac_sha256_init(&m, prk, sizeof prk);
        if (i > 1)
            hmac_sha256_update(&m, t, sizeof t);
        hmac_sha256_update(&m, info, info_len);
        hmac_sha256_update(&m, &i, 1);
        hmac_sha256_final(&m, t);
        for (size_t k = 0; k < SHA256_SIZE && done < out_len; k++)
            out[done++] = t[k];
    }
    sha256_wipe(prk, sizeof prk);
    sha256_wipe(t, sizeof t);
    return 0;
}

/* ---- scrypt (RFC 7914) ----------------------------------------------------
 *
 *   B = PBKDF2(P, S, 1, p * 128 * r)       spread the password into p blocks
 *   each block: ROMix                       the memory-hard part
 *   out = PBKDF2(P, B, 1, out_len)
 *
 * ROMix fills a table V of N entries, each the previous one mixed
 * (BlockMix, built on the Salsa20/8 core), then makes N more steps, each
 * reading the entry the current value points at. Skipping the table means
 * recomputing entries over and over, so an attacker must pay for the
 * memory: 128 * r * N bytes. */

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

#define R(a, b) (((a) << (b)) | ((a) >> (32 - (b))))

/* Salsa20/8 core: 8 rounds over 16 words, added back to the input. */
static void salsa20_8(uint32_t b[16])
{
    uint32_t x[16];
    for (int i = 0; i < 16; i++)
        x[i] = b[i];
    for (int i = 0; i < 8; i += 2) {
        /* columns */
        x[4] ^= R(x[0] + x[12], 7);   x[8] ^= R(x[4] + x[0], 9);
        x[12] ^= R(x[8] + x[4], 13);  x[0] ^= R(x[12] + x[8], 18);
        x[9] ^= R(x[5] + x[1], 7);    x[13] ^= R(x[9] + x[5], 9);
        x[1] ^= R(x[13] + x[9], 13);  x[5] ^= R(x[1] + x[13], 18);
        x[14] ^= R(x[10] + x[6], 7);  x[2] ^= R(x[14] + x[10], 9);
        x[6] ^= R(x[2] + x[14], 13);  x[10] ^= R(x[6] + x[2], 18);
        x[3] ^= R(x[15] + x[11], 7);  x[7] ^= R(x[3] + x[15], 9);
        x[11] ^= R(x[7] + x[3], 13);  x[15] ^= R(x[11] + x[7], 18);
        /* rows */
        x[1] ^= R(x[0] + x[3], 7);    x[2] ^= R(x[1] + x[0], 9);
        x[3] ^= R(x[2] + x[1], 13);   x[0] ^= R(x[3] + x[2], 18);
        x[6] ^= R(x[5] + x[4], 7);    x[7] ^= R(x[6] + x[5], 9);
        x[4] ^= R(x[7] + x[6], 13);   x[5] ^= R(x[4] + x[7], 18);
        x[11] ^= R(x[10] + x[9], 7);  x[8] ^= R(x[11] + x[10], 9);
        x[9] ^= R(x[8] + x[11], 13);  x[10] ^= R(x[9] + x[8], 18);
        x[12] ^= R(x[15] + x[14], 7); x[13] ^= R(x[12] + x[15], 9);
        x[14] ^= R(x[13] + x[12], 13); x[15] ^= R(x[14] + x[13], 18);
    }
    for (int i = 0; i < 16; i++)
        b[i] += x[i];
}

/* BlockMix: 2r blocks of 16 words in B; Y is scratch of the same size.
   X = last block; for each block: X = Salsa(X ^ B[i]); the even results go
   to the first half of the output, the odd ones to the second. */
static void blockmix(uint32_t *B, uint32_t *Y, uint32_t r)
{
    uint32_t X[16];
    for (int k = 0; k < 16; k++)
        X[k] = B[(2 * r - 1) * 16 + k];
    for (uint32_t i = 0; i < 2 * r; i++) {
        for (int k = 0; k < 16; k++)
            X[k] ^= B[i * 16 + k];
        salsa20_8(X);
        uint32_t *dst = Y + ((i & 1) ? (r + i / 2) : (i / 2)) * 16;
        for (int k = 0; k < 16; k++)
            dst[k] = X[k];
    }
    for (uint32_t k = 0; k < 32 * r; k++)
        B[k] = Y[k];
}

/* ROMix on one 128r-byte block, in place. V: N entries of 32r words. */
static void romix(uint8_t *block, uint64_t N, uint32_t r, uint32_t *V, uint32_t *X, uint32_t *Y)
{
    size_t words = 32 * (size_t)r;
    for (size_t k = 0; k < words; k++)
        X[k] = rd32(block + 4 * k);
    for (uint64_t i = 0; i < N; i++) {
        uint32_t *v = V + i * words;
        for (size_t k = 0; k < words; k++)
            v[k] = X[k];
        blockmix(X, Y, r);
    }
    for (uint64_t i = 0; i < N; i++) {
        /* Integerify: the first 64 bits of the last 64-byte block, mod N. */
        const uint32_t *last = X + (2 * r - 1) * 16;
        uint64_t j = ((uint64_t)last[1] << 32 | last[0]) & (N - 1);
        const uint32_t *v = V + j * words;
        for (size_t k = 0; k < words; k++)
            X[k] ^= v[k];
        blockmix(X, Y, r);
    }
    for (size_t k = 0; k < words; k++)
        wr32(block + 4 * k, X[k]);
}

size_t scrypt_work_size(uint64_t N, uint32_t r, uint32_t p)
{
    if (N < 2 || (N & (N - 1)) || r == 0 || p == 0 || r > (1u << 20) || p > (1u << 20))
        return 0;
    /* Keep every product well inside 64 bits (and a sane size). */
    if (N > ((uint64_t)1 << 40) / (128 * (uint64_t)r) || (uint64_t)r * p >= (1u << 30))
        return 0;
    return (size_t)(128 * (uint64_t)r * p        /* B */
                    + 128 * (uint64_t)r * N      /* V */
                    + 256 * (uint64_t)r);        /* X, Y */
}

int scrypt(const void *password, size_t password_len, const void *salt, size_t salt_len,
           uint64_t N, uint32_t r, uint32_t p, void *work, size_t work_size,
           uint8_t *out, size_t out_len)
{
    size_t need = scrypt_work_size(N, r, p);
    if (need == 0 || work_size < need || ((uintptr_t)work & 3))
        return -1;
    uint8_t *B = work;
    size_t blen = 128 * (size_t)r * p;
    uint32_t *V = (uint32_t *)(B + blen);
    uint32_t *X = V + 32 * (size_t)r * N;
    uint32_t *Y = X + 32 * (size_t)r;

    pbkdf2_sha256(password, password_len, salt, salt_len, 1, B, blen);
    for (uint32_t i = 0; i < p; i++)
        romix(B + 128 * (size_t)r * i, N, r, V, X, Y);
    pbkdf2_sha256(password, password_len, B, blen, 1, out, out_len);
    sha256_wipe(work, need);
    return 0;
}
