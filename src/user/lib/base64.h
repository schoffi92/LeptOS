#pragma once

/*
 * Base64 (RFC 4648, the standard alphabet), for keys and signatures in
 * text files: minisign pads it, age does not, PEM-style armor wraps it in
 * lines. Decoding is strict: one canonical spelling per byte string (no
 * stray characters, no unused bits set), so a signature or key cannot be
 * changed without changing its bytes. Plain C, no library calls.
 */

#include <stddef.h>
#include <stdint.h>

#define BASE64_PAD    0     /* '=' padding to a multiple of 4: required */
#define BASE64_NOPAD  1     /* no padding: refused if present */

/* Characters for len bytes, without the terminating NUL. */
size_t base64_length(size_t len, int mode);

/* Encode; out needs base64_length(len, mode) + 1 bytes. Returns the length. */
size_t base64_encode(const void *in, size_t len, char *out, int mode);

/* Decode text[0..text_len) into out (cap bytes). Returns the byte count, or
   -1 if it is not canonical base64 in that mode, or does not fit. */
long base64_decode(const char *text, size_t text_len, void *out, size_t cap, int mode);
