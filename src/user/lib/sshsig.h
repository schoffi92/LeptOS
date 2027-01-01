#pragma once

/*
 * OpenSSH's Ed25519 keys and signatures (SSHSIG), as ssh-keygen writes
 * them: what git signs commits and tags with under gpg.format=ssh. Used by
 * /bin/ssh-keygen and /bin/git (docs/signing.md).
 *
 * Public key, one line:  ssh-ed25519 <base64(string "ssh-ed25519", string pk)> [comment]
 * Private key: "-----BEGIN OPENSSH PRIVATE KEY-----", base64 of
 *   "openssh-key-v1\0", cipher "none", kdf "none", "", 1 key, its public
 *   blob, then (check, check, "ssh-ed25519", pk, seed||pk, comment, 1 2 3
 *   ... padding to 8). Encrypted keys (cipher not "none") are refused.
 * Signature: "-----BEGIN SSH SIGNATURE-----", base64 of
 *   "SSHSIG", version 1, public key blob, namespace, reserved "",
 *   "sha512", (string "ssh-ed25519", string Ed25519 signature)
 *   where what is signed is "SSHSIG", namespace, "", "sha512", SHA-512(message).
 * ("string" is SSH's: a 4-byte big-endian length, then the bytes.)
 * A fingerprint is "SHA256:" and the unpadded base64 of SHA-256(public blob).
 *
 * POSIX only (stdio, malloc): src/user/lib, POSIX_ONLY_LIB.
 */

#include <stddef.h>
#include <stdint.h>

#define SSHSIG_ERR_MAX 200

struct ssh_key {
    uint8_t pk[32];
    uint8_t sk[64];                 /* seed || pk; zero for a public key */
    int has_secret;
    char comment[256];
};

/* "ssh-ed25519 AAAA... comment": 0, or -1 (err says why). */
int ssh_parse_public(const char *line, struct ssh_key *k, char err[SSHSIG_ERR_MAX]);
/* An openssh-key-v1 private key file's text: 0, or -1 (err says why). */
int ssh_parse_private(const char *text, size_t len, struct ssh_key *k, char err[SSHSIG_ERR_MAX]);

/* The public key line ("ssh-ed25519 AAAA... comment\n"); malloc'd. */
char *ssh_format_public(const struct ssh_key *k);
/* The private key file; checkint random. malloc'd, NULL on failure. */
char *ssh_format_private(const struct ssh_key *k);
/* "SHA256:...". */
void ssh_fingerprint(const uint8_t pk[32], char out[64]);

/* Sign message under namespace (git signs with "git"): the armored
   signature, malloc'd. */
char *sshsig_sign(const struct ssh_key *k, const char *ns, const void *msg, size_t len);

/* Check an armored signature of msg under namespace. 0: good, and pk is
   the key that made it; -1: err says why. */
int sshsig_verify(const char *sig, size_t sig_len, const char *ns, const void *msg, size_t len, uint8_t pk[32],
                  char err[SSHSIG_ERR_MAX]);
/* The public key in an armored signature, without checking it. */
int sshsig_signer(const char *sig, size_t sig_len, uint8_t pk[32], char err[SSHSIG_ERR_MAX]);

/* An allowed-signers file (ssh-keygen(1), ALLOWED SIGNERS): the
   principals listed for key pk under namespace (NULL: any), comma-separated, into out.
   Returns how many lines matched, 0 if none, -1 if the file is unreadable. */
int ssh_allowed_principals(const char *path, const uint8_t pk[32], const char *ns, char *out, size_t cap);
/* Does principal match a line's pattern list ("a@x,*@y.org,!b@x")? */
int ssh_principal_match(const char *patterns, const char *principal);
