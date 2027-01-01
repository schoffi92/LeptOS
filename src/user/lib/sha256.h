#pragma once

/*
 * SHA-256 (FIPS 180-4) and PBKDF2-HMAC-SHA256 (RFC 8018), for password
 * hashes. Plain C with no library calls, so the same file also builds on
 * the build machine (tools/mkshadow writes /etc/shadow with it).
 *
 * Why PBKDF2 and not SHA-256 alone: a password hash must be SLOW. One
 * SHA-256 takes well under a microsecond, so someone holding the hash
 * could try billions of guesses. PBKDF2 repeats the hash `iterations`
 * times (100000 here): one login check costs a fraction of a second, a
 * billion guesses cost years. The random salt makes the same password
 * give a different hash for every user and every drive, so a table of
 * precomputed hashes is useless.
 */

#include <stddef.h>
#include <stdint.h>

#define SHA256_SIZE  32             /* bytes in a hash */
#define SHA256_BLOCK 64             /* bytes the compression works on */

struct sha256 {
    uint32_t h[8];                  /* the state */
    uint64_t length;                /* bytes hashed so far */
    uint8_t block[SHA256_BLOCK];    /* bytes waiting for a full block */
    size_t used;
};

void sha256_init(struct sha256 *s);
void sha256_update(struct sha256 *s, const void *data, size_t len);
void sha256_final(struct sha256 *s, uint8_t out[SHA256_SIZE]);
void sha256(const void *data, size_t len, uint8_t out[SHA256_SIZE]);

/* PBKDF2 with HMAC-SHA256: out_len bytes derived from the password. */
void pbkdf2_sha256(const void *password, size_t password_len, const void *salt,
                   size_t salt_len, uint32_t iterations, uint8_t *out, size_t out_len);

/* Compare without stopping at the first difference: how long a check
   takes must not tell how many bytes were right. Returns 1 if equal. */
int sha256_equal(const uint8_t *a, const uint8_t *b, size_t len);

/* Overwrite secrets so they do not linger in memory. */
void sha256_wipe(void *p, size_t len);
