/*
 * random - the kernel's random number generator (SYS_GETRANDOM).
 *
 * Cryptography (TLS, keys, nonces) needs numbers nobody can guess, not
 * merely numbers that look random. Two halves:
 *
 *   input pool:  everything unpredictable we can find is hashed together
 *                with BLAKE2s: at boot the CPU's own random generator
 *                (RDSEED, or RDRAND) if it has one, and the time stamp
 *                counter; then, for ever, the exact moment (TSC) of every
 *                interrupt -- the network card, the disk, the keyboard,
 *                the timer, whose ticks wander against the TSC.
 *
 *   generator:   ChaCha20, keyed from the pool, with "fast key erasure"
 *                (D. J. Bernstein): each request runs ChaCha20 under the
 *                current key; the first 32 bytes of the output become the
 *                next key and the rest is handed out. The key that made
 *                some output is gone once the output is, so whoever reads
 *                the kernel's memory later still cannot work backwards.
 *
 * Every so often (at most once a second, when new interrupts have come)
 * the pool's hash is folded into the key: a reseed. Even if the key ever
 * leaked, the output soon becomes unknown again.
 *
 * Without RDSEED/RDRAND the first numbers rest on the TSC and the few
 * interrupts of early boot only: weaker, though in practice hard to
 * guess. The boot log says which it was. We never block.
 *
 * Both algorithms check themselves at boot against their published test
 * vectors (RFC 8439 for ChaCha20, RFC 7693 for BLAKE2s): an error here
 * would not show anywhere else, the output would merely be weak.
 */

#include "random.h"
#include "cpu.h"
#include "timer.h"
#include "../kernel.h"

/* ---- ChaCha20 (RFC 8439) ---------------------------------------------------- */

#define ROTL32(v, n) (((v) << (n)) | ((v) >> (32 - (n))))
#define QR(a, b, c, d) \
    (a += b, d ^= a, d = ROTL32(d, 16), c += d, b ^= c, b = ROTL32(b, 12), \
     a += b, d ^= a, d = ROTL32(d, 8),  c += d, b ^= c, b = ROTL32(b, 7))

static uint32_t load32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void store32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

/* One 64-byte block of keystream. */
static void chacha20_block(const uint8_t key[32], uint32_t counter, const uint8_t nonce[12],
                           uint8_t out[64])
{
    uint32_t s[16], x[16];
    s[0] = 0x61707865;                  /* "expand 32-byte k" */
    s[1] = 0x3320646e;
    s[2] = 0x79622d32;
    s[3] = 0x6b206574;
    for (int i = 0; i < 8; i++) s[4 + i] = load32(key + 4 * i);
    s[12] = counter;
    for (int i = 0; i < 3; i++) s[13 + i] = load32(nonce + 4 * i);
    for (int i = 0; i < 16; i++) x[i] = s[i];
    for (int i = 0; i < 10; i++) {      /* 20 rounds: columns, then diagonals */
        QR(x[0], x[4], x[8],  x[12]);
        QR(x[1], x[5], x[9],  x[13]);
        QR(x[2], x[6], x[10], x[14]);
        QR(x[3], x[7], x[11], x[15]);
        QR(x[0], x[5], x[10], x[15]);
        QR(x[1], x[6], x[11], x[12]);
        QR(x[2], x[7], x[8],  x[13]);
        QR(x[3], x[4], x[9],  x[14]);
    }
    for (int i = 0; i < 16; i++) store32(out + 4 * i, x[i] + s[i]);
}

/* ---- BLAKE2s-256 (RFC 7693) ------------------------------------------------- */

struct blake2s {
    uint32_t h[8];
    uint32_t t[2];                      /* bytes compressed so far */
    uint8_t  buf[64];
    uint32_t len;                       /* bytes waiting in buf */
};

static const uint32_t blake2s_iv[8] = {
    0x6A09E667, 0xBB67AE85, 0x3C6EF372, 0xA54FF53A,
    0x510E527F, 0x9B05688C, 0x1F83D9AB, 0x5BE0CD19,
};

static const uint8_t sigma[10][16] = {
    { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 },
    { 14, 10, 4, 8, 9, 15, 13, 6, 1, 12, 0, 2, 11, 7, 5, 3 },
    { 11, 8, 12, 0, 5, 2, 15, 13, 10, 14, 3, 6, 7, 1, 9, 4 },
    { 7, 9, 3, 1, 13, 12, 11, 14, 2, 6, 5, 10, 4, 0, 15, 8 },
    { 9, 0, 5, 7, 2, 4, 10, 15, 14, 1, 11, 12, 6, 8, 3, 13 },
    { 2, 12, 6, 10, 0, 11, 8, 3, 4, 13, 7, 5, 15, 14, 1, 9 },
    { 12, 5, 1, 15, 14, 13, 4, 10, 0, 7, 6, 3, 9, 2, 8, 11 },
    { 13, 11, 7, 14, 12, 1, 3, 9, 5, 0, 15, 4, 8, 6, 2, 10 },
    { 6, 15, 14, 9, 11, 3, 0, 8, 12, 2, 13, 7, 1, 4, 10, 5 },
    { 10, 2, 8, 4, 7, 6, 1, 5, 15, 11, 9, 14, 3, 12, 13, 0 },
};

#define ROTR32(v, n) (((v) >> (n)) | ((v) << (32 - (n))))
#define G(a, b, c, d, x, y) \
    (a += b + x, d = ROTR32(d ^ a, 16), c += d, b = ROTR32(b ^ c, 12), \
     a += b + y, d = ROTR32(d ^ a, 8),  c += d, b = ROTR32(b ^ c, 7))

static void blake2s_compress(struct blake2s *s, const uint8_t block[64], int last)
{
    uint32_t m[16], v[16];
    for (int i = 0; i < 16; i++) m[i] = load32(block + 4 * i);
    for (int i = 0; i < 8; i++) {
        v[i] = s->h[i];
        v[8 + i] = blake2s_iv[i];
    }
    v[12] ^= s->t[0];
    v[13] ^= s->t[1];
    if (last) v[14] = ~v[14];
    for (int r = 0; r < 10; r++) {
        const uint8_t *z = sigma[r];
        G(v[0], v[4], v[8],  v[12], m[z[0]],  m[z[1]]);
        G(v[1], v[5], v[9],  v[13], m[z[2]],  m[z[3]]);
        G(v[2], v[6], v[10], v[14], m[z[4]],  m[z[5]]);
        G(v[3], v[7], v[11], v[15], m[z[6]],  m[z[7]]);
        G(v[0], v[5], v[10], v[15], m[z[8]],  m[z[9]]);
        G(v[1], v[6], v[11], v[12], m[z[10]], m[z[11]]);
        G(v[2], v[7], v[8],  v[13], m[z[12]], m[z[13]]);
        G(v[3], v[4], v[9],  v[14], m[z[14]], m[z[15]]);
    }
    for (int i = 0; i < 8; i++) s->h[i] ^= v[i] ^ v[8 + i];
}

static void blake2s_init(struct blake2s *s)
{
    for (int i = 0; i < 8; i++) s->h[i] = blake2s_iv[i];
    s->h[0] ^= 0x01010000 | 32;         /* no key, 32-byte digest */
    s->t[0] = s->t[1] = 0;
    s->len = 0;
}

static void blake2s_update(struct blake2s *s, const void *data, uint64_t n)
{
    const uint8_t *p = data;
    while (n) {
        if (s->len == 64) {             /* a full block, and more follows: not the last */
            s->t[0] += 64;
            if (s->t[0] < 64) s->t[1]++;
            blake2s_compress(s, s->buf, 0);
            s->len = 0;
        }
        uint32_t k = 64 - s->len;
        if (k > n) k = (uint32_t)n;
        memcpy(s->buf + s->len, p, k);
        s->len += k;
        p += k;
        n -= k;
    }
}

static void blake2s_final(struct blake2s *s, uint8_t out[32])
{
    s->t[0] += s->len;
    if (s->t[0] < s->len) s->t[1]++;
    memset(s->buf + s->len, 0, 64 - s->len);
    blake2s_compress(s, s->buf, 1);
    for (int i = 0; i < 8; i++) store32(out + 4 * i, s->h[i]);
}

/* ---- The generator ------------------------------------------------------------ */

static uint8_t key[32];                 /* ChaCha20's key: the generator's whole state */
static struct blake2s pool;             /* the input pool, hashed as it comes */
static uint8_t irq_buf[64];             /* interrupt timings, hashed 16 at a time */
static uint32_t irq_len;
static uint64_t events;                 /* interrupts since the last reseed */
static uint64_t reseeded_at;            /* in timer ticks */
static const char *source = "not seeded";

static int ready;

static void wipe(void *p, uint64_t n)
{
    volatile uint8_t *v = p;            /* volatile: the compiler must not drop it */
    while (n--) *v++ = 0;
}

/* key = BLAKE2s(key || the pool's hash so far). The pool goes on hashing. */
static void reseed(void)
{
    struct blake2s copy = pool, k;
    uint8_t digest[32];
    blake2s_final(&copy, digest);
    blake2s_init(&k);
    blake2s_update(&k, key, 32);
    blake2s_update(&k, digest, 32);
    blake2s_final(&k, key);
    wipe(&copy, sizeof copy);
    wipe(&k, sizeof k);
    wipe(digest, sizeof digest);
    events = 0;
    reseeded_at = timer_ticks();
}

void random_add(const void *data, uint64_t len)
{
    uint64_t flags = irq_save();
    blake2s_update(&pool, data, len);
    irq_restore(flags);
}

/* Called for every hardware interrupt, with interrupts off. Cheap: a TSC
   read and 4 bytes; the hashing happens once per 16 interrupts. */
void random_irq(uint8_t irq)
{
    if (!ready) return;
    uint32_t sample = (uint32_t)rdtsc() ^ ((uint32_t)irq << 27);
    store32(irq_buf + irq_len, sample);
    irq_len += 4;
    if (irq_len == sizeof irq_buf) {
        blake2s_update(&pool, irq_buf, sizeof irq_buf);
        irq_len = 0;
    }
    events++;
}

void random_get(void *out, uint64_t len)
{
    static const uint8_t nonce[12];     /* a fresh key every call: the nonce can stay 0 */
    uint8_t block[64];
    uint8_t *o = out;
    while (len) {
        /* A piece at a time, with interrupts off: nothing else may use the
           key in between, and an interrupt waits at most a few microseconds. */
        uint64_t flags = irq_save();
        if (events >= 64 && timer_ticks() - reseeded_at >= timer_hz())
            reseed();
        uint8_t next_key[32];
        chacha20_block(key, 0, nonce, block);
        memcpy(next_key, block, 32);            /* the first half: the next key */
        uint64_t n = len < 32 ? len : 32;
        memcpy(o, block + 32, n);               /* the second half: for the caller */
        uint32_t counter = 1;
        o += n;
        len -= n;
        while (len && counter < 4) {            /* up to 224 bytes per key */
            chacha20_block(key, counter++, nonce, block);
            n = len < 64 ? len : 64;
            memcpy(o, block, n);
            o += n;
            len -= n;
        }
        memcpy(key, next_key, 32);              /* the old key is gone */
        irq_restore(flags);
        wipe(next_key, sizeof next_key);
    }
    wipe(block, sizeof block);
}

const char *random_source(void)
{
    return source;
}

/* ---- Seeding and self-test ------------------------------------------------------ */

/* RDSEED / RDRAND: the CPU's own generator. Either may fail now and then
   (no fresh value yet): try again a few times. */
static int rdseed64(uint64_t *v)
{
    for (int i = 0; i < 100; i++) {
        uint8_t ok;
        __asm__ volatile("rdseed %0; setc %1" : "=r"(*v), "=qm"(ok));
        if (ok) return 1;
        __asm__ volatile("pause");
    }
    return 0;
}

static int rdrand64(uint64_t *v)
{
    for (int i = 0; i < 10; i++) {
        uint8_t ok;
        __asm__ volatile("rdrand %0; setc %1" : "=r"(*v), "=qm"(ok));
        if (ok) return 1;
    }
    return 0;
}

static int self_test(void)
{
    /* RFC 8439, 2.3.2: key 00 01 .. 1f, nonce 00 00 00 09 00 00 00 4a 00 00 00 00,
       counter 1. */
    static const uint8_t chacha_expect[64] = {
        0x10, 0xf1, 0xe7, 0xe4, 0xd1, 0x3b, 0x59, 0x15, 0x50, 0x0f, 0xdd, 0x1f, 0xa3, 0x20, 0x71, 0xc4,
        0xc7, 0xd1, 0xf4, 0xc7, 0x33, 0xc0, 0x68, 0x03, 0x04, 0x22, 0xaa, 0x9a, 0xc3, 0xd4, 0x6c, 0x4e,
        0xd2, 0x82, 0x64, 0x46, 0x07, 0x9f, 0xaa, 0x09, 0x14, 0xc2, 0xd7, 0x05, 0xd9, 0x8b, 0x02, 0xa2,
        0xb5, 0x12, 0x9c, 0xd1, 0xde, 0x16, 0x4e, 0xb9, 0xcb, 0xd0, 0x83, 0xe8, 0xa2, 0x50, 0x3c, 0x4e,
    };
    uint8_t k[32], nonce[12] = { 0, 0, 0, 9, 0, 0, 0, 0x4a, 0, 0, 0, 0 }, out[64];
    for (int i = 0; i < 32; i++) k[i] = (uint8_t)i;
    chacha20_block(k, 1, nonce, out);
    if (memcmp(out, chacha_expect, 64) != 0) return 0;

    /* RFC 7693, appendix B: BLAKE2s-256("abc"). */
    static const uint8_t blake_expect[32] = {
        0x50, 0x8C, 0x5E, 0x8C, 0x32, 0x7C, 0x14, 0xE2, 0xE1, 0xA7, 0x2B, 0xA3, 0x4E, 0xEB, 0x45, 0x2F,
        0x37, 0x45, 0x8B, 0x20, 0x9E, 0xD6, 0x3A, 0x29, 0x4D, 0x99, 0x9B, 0x4C, 0x86, 0x67, 0x59, 0x82,
    };
    struct blake2s s;
    blake2s_init(&s);
    blake2s_update(&s, "abc", 3);
    blake2s_final(&s, out);
    return memcmp(out, blake_expect, 32) == 0;
}

void random_init(void)
{
    if (!self_test())
        panic("random: ChaCha20/BLAKE2s self-test failed");

    blake2s_init(&pool);
    uint32_t a, b, c, d;
    cpuid(0, &a, &b, &c, &d);
    uint32_t max_leaf = a;
    cpuid(1, &a, &b, &c, &d);
    int has_rdrand = (c >> 30) & 1;
    int has_rdseed = 0;
    if (max_leaf >= 7) {
        cpuid(7, &a, &b, &c, &d);
        has_rdseed = (b >> 18) & 1;
    }

    /* 64 bytes from the CPU's generator: more than the key's 32, in case
       it is weaker than it claims. */
    int got = 0;
    for (int i = 0; i < 8; i++) {
        uint64_t v;
        if ((has_rdseed && rdseed64(&v)) || (has_rdrand && rdrand64(&v))) {
            blake2s_update(&pool, &v, sizeof v);
            got++;
        }
        v = rdtsc();                    /* the time it took, too */
        blake2s_update(&pool, &v, sizeof v);
    }
    source = got == 8 ? (has_rdseed ? "RDSEED + interrupt timing" : "RDRAND + interrupt timing")
                      : "TSC and interrupt timing only (no RDSEED/RDRAND): weaker at first";

    reseed();
    ready = 1;
}
