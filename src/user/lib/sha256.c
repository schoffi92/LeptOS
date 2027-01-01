/*
 * SHA-256 and PBKDF2-HMAC-SHA256: see sha256.h. No library calls (not even
 * memcpy): this file also builds on the build machine.
 */

#include "sha256.h"

static const uint32_t K[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};

static uint32_t rotr(uint32_t x, int n)
{
    return (x >> n) | (x << (32 - n));
}

/* One 64-byte block into the state. */
static void compress(uint32_t h[8], const uint8_t *p)
{
    uint32_t w[64];
    for (int i = 0; i < 16; i++)        /* the block, as big-endian words */
        w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 |
               (uint32_t)p[4 * i + 2] << 8 | p[4 * i + 3];
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
    for (int i = 0; i < 64; i++) {
        uint32_t t1 = hh + (rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25)) + ((e & f) ^ (~e & g)) +
                      K[i] + w[i];
        uint32_t t2 = (rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
        hh = g;
        g = f;
        f = e;
        e = d + t1;
        d = c;
        c = b;
        b = a;
        a = t1 + t2;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d;
    h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
}

void sha256_init(struct sha256 *s)
{
    static const uint32_t start[8] = { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                                       0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };
    for (int i = 0; i < 8; i++)
        s->h[i] = start[i];
    s->length = 0;
    s->used = 0;
}

void sha256_update(struct sha256 *s, const void *data, size_t len)
{
    const uint8_t *p = data;
    s->length += len;
    while (len--) {
        s->block[s->used++] = *p++;
        if (s->used == SHA256_BLOCK) {
            compress(s->h, s->block);
            s->used = 0;
        }
    }
}

void sha256_final(struct sha256 *s, uint8_t out[SHA256_SIZE])
{
    /* Padding: a 1 bit, zeros, then the length in bits (64-bit big-endian)
       at the very end of a block. */
    uint64_t bits = s->length * 8;
    uint8_t one = 0x80, zero = 0;
    sha256_update(s, &one, 1);
    while (s->used != SHA256_BLOCK - 8)
        sha256_update(s, &zero, 1);
    uint8_t len[8];
    for (int i = 0; i < 8; i++)
        len[i] = (uint8_t)(bits >> (56 - 8 * i));
    sha256_update(s, len, 8);
    for (int i = 0; i < 8; i++)
        for (int j = 0; j < 4; j++)
            out[4 * i + j] = (uint8_t)(s->h[i] >> (24 - 8 * j));
    sha256_wipe(s, sizeof(*s));
}

void sha256(const void *data, size_t len, uint8_t out[SHA256_SIZE])
{
    struct sha256 s;
    sha256_init(&s);
    sha256_update(&s, data, len);
    sha256_final(&s, out);
}

/*
 * HMAC(key, m) = H((key ^ opad) || H((key ^ ipad) || m)). PBKDF2 computes
 * it 100000 times with the same key (the password), so the two keyed
 * starting states are computed once and copied: each HMAC then costs two
 * compressions instead of four.
 */
struct hmac {
    struct sha256 inner, outer;
};

static void hmac_init(struct hmac *m, const void *key, size_t key_len)
{
    uint8_t k[SHA256_BLOCK] = { 0 };
    if (key_len > SHA256_BLOCK) {
        sha256(key, key_len, k);            /* long keys are hashed first */
    } else {
        for (size_t i = 0; i < key_len; i++)
            k[i] = ((const uint8_t *)key)[i];
    }
    uint8_t pad[SHA256_BLOCK];
    for (int i = 0; i < SHA256_BLOCK; i++)
        pad[i] = k[i] ^ 0x36;
    sha256_init(&m->inner);
    sha256_update(&m->inner, pad, SHA256_BLOCK);
    for (int i = 0; i < SHA256_BLOCK; i++)
        pad[i] = k[i] ^ 0x5c;
    sha256_init(&m->outer);
    sha256_update(&m->outer, pad, SHA256_BLOCK);
    sha256_wipe(k, sizeof(k));
    sha256_wipe(pad, sizeof(pad));
}

/* HMAC of (a || b) with the keyed states of m. */
static void hmac(const struct hmac *m, const void *a, size_t a_len, const void *b, size_t b_len,
                 uint8_t out[SHA256_SIZE])
{
    struct sha256 s = m->inner;
    uint8_t inner[SHA256_SIZE];
    sha256_update(&s, a, a_len);
    sha256_update(&s, b, b_len);
    sha256_final(&s, inner);
    s = m->outer;
    sha256_update(&s, inner, SHA256_SIZE);
    sha256_final(&s, out);
}

void pbkdf2_sha256(const void *password, size_t password_len, const void *salt,
                   size_t salt_len, uint32_t iterations, uint8_t *out, size_t out_len)
{
    struct hmac m;
    hmac_init(&m, password, password_len);
    for (uint32_t block = 1; out_len > 0; block++) {
        /* T = U1 ^ U2 ^ ... ^ Uc, with U1 = HMAC(salt || block number),
           U(n+1) = HMAC(Un). */
        uint8_t counter[4] = { (uint8_t)(block >> 24), (uint8_t)(block >> 16),
                               (uint8_t)(block >> 8), (uint8_t)block };
        uint8_t u[SHA256_SIZE], t[SHA256_SIZE];
        hmac(&m, salt, salt_len, counter, 4, u);
        for (int i = 0; i < SHA256_SIZE; i++)
            t[i] = u[i];
        for (uint32_t n = 1; n < iterations; n++) {
            hmac(&m, u, SHA256_SIZE, u, 0, u);
            for (int i = 0; i < SHA256_SIZE; i++)
                t[i] ^= u[i];
        }
        size_t take = out_len < SHA256_SIZE ? out_len : SHA256_SIZE;
        for (size_t i = 0; i < take; i++)
            *out++ = t[i];
        out_len -= take;
        sha256_wipe(u, sizeof(u));
        sha256_wipe(t, sizeof(t));
    }
    sha256_wipe(&m, sizeof(m));
}

int sha256_equal(const uint8_t *a, const uint8_t *b, size_t len)
{
    uint8_t diff = 0;
    for (size_t i = 0; i < len; i++)
        diff |= a[i] ^ b[i];
    return diff == 0;
}

void sha256_wipe(void *p, size_t len)
{
    /* volatile: the compiler may not drop the stores as "never read". */
    volatile uint8_t *v = p;
    while (len--)
        *v++ = 0;
}
