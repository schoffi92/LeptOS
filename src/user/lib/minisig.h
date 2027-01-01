#pragma once

/*
 * minisign's file formats (https://jedisct1.github.io/minisign/), for
 * Ed25519 keys: read, write, sign, verify. Plain C with no library calls,
 * so the same file serves /bin/minisign, pkg (a native program: it checks
 * package signatures) and mkpack on the build machine. Text comes in and
 * goes out as buffers; reading files is the caller's job.
 *
 * Public key, two lines:
 *     untrusted comment: <anything>
 *     base64("Ed" || key id (8) || Ed25519 public key (32))
 *
 * Signature (.minisig), four lines:
 *     untrusted comment: <anything>
 *     base64(alg (2) || key id (8) || signature (64))
 *     trusted comment: <text>
 *     base64(Ed25519 signature of (signature || text))
 *   alg "ED": the signature is of BLAKE2b-512(file) (the default);
 *   alg "Ed": of the file itself (legacy). The second signature, the
 *   "global" one, covers the trusted comment, so it cannot be changed.
 *
 * Secret key, two lines:
 *     untrusted comment: <anything>
 *     base64("Ed" || kdf "Sc" or 0 0 || "B2" || salt (32) ||
 *            opslimit (8, LE) || memlimit (8, LE) || keynum_sk (104))
 *   keynum_sk = key id (8) || secret key (64: seed || public key) ||
 *               checksum (32: BLAKE2b-256(alg || key id || secret key)),
 *   XORed with 104 bytes of scrypt(password, salt) when kdf is "Sc".
 *   opslimit and memlimit are libsodium's: minisig_scrypt_params turns
 *   them into scrypt's N, r, p as libsodium does.
 *
 * The key id is printed as 16 upper-case hex digits, the bytes read as a
 * little-endian number (minisig_keyid_hex).
 */

#include <stddef.h>
#include <stdint.h>

#define MINISIG_KEYID_SIZE 8
#define MINISIG_PK_SIZE    32
#define MINISIG_SK_SIZE    64
#define MINISIG_SIG_SIZE   64
#define MINISIG_TRUSTED_MAX 8192    /* as minisign */

enum {
    MINISIG_OK = 0,
    MINISIG_ERR_FORMAT = -1,        /* not this file format */
    MINISIG_ERR_ALG = -2,           /* not an Ed25519 key or signature (e.g. minisign 2's SLH-DSA) */
    MINISIG_ERR_KEYID = -3,         /* signed by another key */
    MINISIG_ERR_SIG = -4,           /* the signature does not match the file */
    MINISIG_ERR_COMMENT = -5,       /* the trusted comment was changed */
    MINISIG_ERR_LEGACY = -6,        /* "Ed" (not prehashed) refused */
    MINISIG_ERR_PASSWORD = -7,      /* wrong password (or a damaged key): checksum mismatch */
    MINISIG_ERR_KDF = -8,           /* scrypt parameters unusable or too much memory */
};

const char *minisig_error(int err);

struct minisig_pub {
    uint8_t keyid[MINISIG_KEYID_SIZE];
    uint8_t pk[MINISIG_PK_SIZE];
};

struct minisig_sig {
    int prehashed;                  /* "ED" */
    uint8_t keyid[MINISIG_KEYID_SIZE];
    uint8_t sig[MINISIG_SIG_SIZE];
    const char *trusted;            /* points into the parsed text; not NUL-terminated */
    size_t trusted_len;
    uint8_t global[MINISIG_SIG_SIZE];
};

struct minisig_seckey {
    int encrypted;                  /* kdf "Sc" */
    uint8_t salt[32];
    uint64_t opslimit, memlimit;
    uint8_t keynum[104];            /* key id || secret key || checksum, XORed if encrypted */
};

/* The 16 hex digits of a key id, with NUL. */
void minisig_keyid_hex(const uint8_t keyid[MINISIG_KEYID_SIZE], char out[17]);

/* Read a public key file, or a bare base64 key (minisign -P). */
int minisig_parse_pub(const char *text, size_t len, struct minisig_pub *pub);
/* Read a signature file. sig->trusted points into text. */
int minisig_parse_sig(const char *text, size_t len, struct minisig_sig *sig);
int minisig_parse_seckey(const char *text, size_t len, struct minisig_seckey *sk);

/* Check SIG against PUB. data is BLAKE2b-512 of the file (64 bytes) for a
   prehashed signature, the file itself for a legacy one (sig->prehashed
   says which). allow_legacy 0 refuses legacy signatures (minisign -H). */
int minisig_verify(const struct minisig_pub *pub, const struct minisig_sig *sig,
                   const uint8_t *data, size_t len, int allow_legacy);

/* scrypt's N, r, p from libsodium's opslimit and memlimit, as libsodium's
   crypto_pwhash_scryptsalsa208sha256 picks them. Memory: 128 * r * N. */
void minisig_scrypt_params(uint64_t opslimit, uint64_t memlimit, uint64_t *N, uint32_t *r, uint32_t *p);

/* Bytes of scrypt work memory this key needs (0 if not encrypted). */
size_t minisig_seckey_work_size(const struct minisig_seckey *sk);

/* Open the key: out gets key id and secret key (from which the public
   key, its last 32 bytes). work as for scrypt (lib/kdf.h). */
int minisig_seckey_open(const struct minisig_seckey *sk, const char *password, size_t password_len,
                        void *work, size_t work_size,
                        uint8_t keyid[MINISIG_KEYID_SIZE], uint8_t secret[MINISIG_SK_SIZE]);

/* Make a secret key record from a key id and secret key: encrypted with
   password (salt: 32 random bytes; opslimit/memlimit stored as given) or,
   when password is NULL, not encrypted. */
int minisig_seckey_seal(struct minisig_seckey *sk, const uint8_t keyid[MINISIG_KEYID_SIZE],
                        const uint8_t secret[MINISIG_SK_SIZE], const char *password, size_t password_len,
                        const uint8_t salt[32], uint64_t opslimit, uint64_t memlimit,
                        void *work, size_t work_size);

/* Sign. data: BLAKE2b-512 of the file (prehashed) or the file. trusted:
   the trusted comment (no newline). Fills sig (sig->trusted = trusted). */
int minisig_sign(const uint8_t keyid[MINISIG_KEYID_SIZE], const uint8_t secret[MINISIG_SK_SIZE],
                 const uint8_t *data, size_t len, int prehashed, const char *trusted, size_t trusted_len,
                 struct minisig_sig *sig);

/* The files as text, with NUL. Each returns the length, or 0 if cap is too
   small. untrusted: the comment after "untrusted comment: ". */
size_t minisig_format_pub(const struct minisig_pub *pub, const char *untrusted, char *out, size_t cap);
size_t minisig_format_sig(const struct minisig_sig *sig, const char *untrusted, char *out, size_t cap);
size_t minisig_format_seckey(const struct minisig_seckey *sk, const char *untrusted, char *out, size_t cap);
