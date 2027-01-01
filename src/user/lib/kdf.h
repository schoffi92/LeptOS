#pragma once

/*
 * Keys from keys and passwords, on SHA-256 (lib/sha256.c):
 *
 *   HMAC-SHA-256   (RFC 2104)  a keyed hash: only someone with the key can
 *                              make or check the tag
 *   HKDF-SHA-256   (RFC 5869)  stretches one good secret into as many
 *                              separate keys as needed, one per "info" label
 *   scrypt         (RFC 7914)  a password hash that is slow AND needs a lot
 *                              of memory, so guessing with many cheap chips
 *                              does not pay
 *
 * (PBKDF2-HMAC-SHA-256 is in sha256.h.) Plain C with no library calls, like
 * sha256.c: native programs, POSIX apps and the build machine's tools all
 * use the same file. Used by minisign keys (scrypt), age (HKDF, HMAC,
 * scrypt).
 */

#include <stddef.h>
#include <stdint.h>
#include "sha256.h"

struct hmac_sha256 {
    struct sha256 inner;
    struct sha256 outer;
};

void hmac_sha256_init(struct hmac_sha256 *m, const void *key, size_t key_len);
void hmac_sha256_update(struct hmac_sha256 *m, const void *data, size_t len);
void hmac_sha256_final(struct hmac_sha256 *m, uint8_t out[SHA256_SIZE]);
void hmac_sha256(const void *key, size_t key_len, const void *data, size_t len, uint8_t out[SHA256_SIZE]);

/* HKDF: out_len bytes (at most 255 * 32) from ikm, a salt (may be empty)
   and an info label. Returns 0, or -1 if out_len is too long. */
int hkdf_sha256(const void *ikm, size_t ikm_len, const void *salt, size_t salt_len,
                const void *info, size_t info_len, uint8_t *out, size_t out_len);

/* scrypt's working memory for (N, r, p): about 128 * r * N bytes. The
   caller provides it (native programs have no malloc). 0 if the
   parameters are invalid or too big. */
size_t scrypt_work_size(uint64_t N, uint32_t r, uint32_t p);

/* scrypt(P, S, N, r, p) to out_len bytes. N must be a power of two above 1.
   work must be at least scrypt_work_size(N, r, p) bytes, 16-byte aligned
   (malloc's is). Returns 0, or -1 for bad parameters or too little work
   memory. The work memory is wiped afterwards. */
int scrypt(const void *password, size_t password_len, const void *salt, size_t salt_len,
           uint64_t N, uint32_t r, uint32_t p, void *work, size_t work_size,
           uint8_t *out, size_t out_len);
