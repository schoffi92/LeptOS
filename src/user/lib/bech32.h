#pragma once

/*
 * Bech32 (BIP 173), the key text of age: "age1..." for a public key,
 * "AGE-SECRET-KEY-1..." for a secret one. A human-readable part, the
 * separator '1', the data in a 32-letter alphabet chosen to avoid
 * look-alikes, and a 6-letter checksum that catches any mistyping of up to
 * four letters. As age uses it: no 90-character limit; all lower or all
 * upper case. Plain C, no library calls.
 */

#include <stddef.h>
#include <stdint.h>

/* Encode len bytes under hrp (lower case) into out (cap bytes, with NUL).
   Returns the length, or -1 if it does not fit. Lower case. */
long bech32_encode(char *out, size_t cap, const char *hrp, const uint8_t *data, size_t len);

/* Decode text (all lower or all upper case). The human-readable part goes
   to hrp (lower-cased, hrp_cap bytes with NUL), the data to out. Returns
   the byte count, or -1 if malformed or the checksum is wrong. */
long bech32_decode(const char *text, char *hrp, size_t hrp_cap, uint8_t *out, size_t cap);
