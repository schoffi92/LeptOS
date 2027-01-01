#pragma once

/*
 * age v1 (https://age-encryption.org/v1): file encryption to public keys or
 * a passphrase, compatible with age and rage. Used by /bin/age and
 * /bin/age-keygen (docs/signing.md).
 *
 * Supported: X25519 recipients ("age1..." / "AGE-SECRET-KEY-1..."), scrypt
 * passphrases, the PEM armor. Not supported: post-quantum hybrid keys
 * ("age1pq1...", age 1.4's default), SSH keys as recipients, plugins.
 * Stanzas of other kinds in a file are skipped, as the spec says.
 *
 * A file is a text header, then the payload in 64 KiB chunks:
 *
 *   age-encryption.org/v1
 *   -> X25519 <ephemeral share>         one stanza per recipient: the file
 *   <body: the file key, sealed>        key, sealed to that recipient
 *   --- <HMAC-SHA-256 of the header>
 *   <16-byte nonce><chunk>...<last chunk>
 *
 * POSIX only (stdio): src/user/lib, POSIX_ONLY_LIB.
 */

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#define AGE_KEY_SIZE 32
#define AGE_WORK_FACTOR 16          /* passphrases: scrypt N = 2^16, 64 MiB */
#define AGE_MAX_WORK_FACTOR 22      /* as age: refuse slower files */
#define AGE_ERR_MAX 256

/* Keys as text. Return 0, or -1 if the text is not that kind of key.
   recipient: "age1..." (lowercase); identity "AGE-SECRET-KEY-1..." (upper). */
int age_recipient_parse(const char *text, uint8_t pk[AGE_KEY_SIZE]);
int age_identity_parse(const char *text, uint8_t sk[AGE_KEY_SIZE]);
void age_recipient_format(const uint8_t pk[AGE_KEY_SIZE], char out[100]);
void age_identity_format(const uint8_t sk[AGE_KEY_SIZE], char out[100]);
/* The recipient for an identity. */
void age_identity_to_recipient(const uint8_t sk[AGE_KEY_SIZE], uint8_t pk[AGE_KEY_SIZE]);

/* What to encrypt to: n X25519 recipients, or (n == 0) a passphrase with
   scrypt work factor work_factor (N = 2^work_factor). */
struct age_encrypt_opts {
    const uint8_t (*recipients)[AGE_KEY_SIZE];
    int n_recipients;
    const char *passphrase;
    int work_factor;
    int armor;
};

/* Encrypt in to out. 0, or -1 with err filled. */
int age_encrypt(FILE *in, FILE *out, const struct age_encrypt_opts *o, char err[AGE_ERR_MAX]);

/* What to decrypt with: X25519 identities, and/or a passphrase asked for
   only when the file was encrypted with one (ask_passphrase returns it,
   or NULL to give up). max_memory caps scrypt's memory (bytes). */
struct age_decrypt_opts {
    const uint8_t (*identities)[AGE_KEY_SIZE];
    int n_identities;
    const char *(*ask_passphrase)(void *ctx);
    void *ctx;
    size_t max_memory;
};

/* Decrypt in (binary or armored: told apart by its first bytes) to out.
   Nothing is written until the header has been opened and its MAC checked;
   a chunk that fails its tag stops it, with what came before written.
   0, or -1 with err filled. */
int age_decrypt(FILE *in, FILE *out, const struct age_decrypt_opts *o, char err[AGE_ERR_MAX]);
