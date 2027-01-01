/* lib/base64.c - base64, strict. See base64.h. */
#include "base64.h"

static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

size_t base64_length(size_t len, int mode)
{
    if (mode == BASE64_PAD)
        return (len + 2) / 3 * 4;
    return len / 3 * 4 + (len % 3 ? len % 3 + 1 : 0);
}

size_t base64_encode(const void *in, size_t len, char *out, int mode)
{
    const uint8_t *p = in;
    size_t n = 0;
    for (size_t i = 0; i < len; i += 3) {
        uint32_t v = (uint32_t)p[i] << 16;
        size_t left = len - i;
        if (left > 1) v |= (uint32_t)p[i + 1] << 8;
        if (left > 2) v |= p[i + 2];
        out[n++] = alphabet[v >> 18 & 63];
        out[n++] = alphabet[v >> 12 & 63];
        if (left > 1) out[n++] = alphabet[v >> 6 & 63];
        else if (mode == BASE64_PAD) out[n++] = '=';
        if (left > 2) out[n++] = alphabet[v & 63];
        else if (mode == BASE64_PAD) out[n++] = '=';
    }
    out[n] = 0;
    return n;
}

static int value(char c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

long base64_decode(const char *text, size_t text_len, void *out, size_t cap, int mode)
{
    uint8_t *o = out;
    size_t digits = text_len;
    if (mode == BASE64_PAD) {
        if (text_len % 4)
            return -1;
        /* Up to two '=' at the very end, nowhere else. */
        while (digits > 0 && text_len - digits < 2 && text[digits - 1] == '=')
            digits--;
    }
    if (digits % 4 == 1)            /* one leftover character is never valid */
        return -1;
    if (mode == BASE64_PAD && (digits + 3) / 4 * 4 != text_len)
        return -1;

    size_t n = digits / 4 * 3 + (digits % 4 ? digits % 4 - 1 : 0);
    if (n > cap)
        return -1;

    size_t w = 0;
    uint32_t acc = 0;
    int bits = 0;
    for (size_t i = 0; i < digits; i++) {
        int v = value(text[i]);
        if (v < 0)
            return -1;
        acc = acc << 6 | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            o[w++] = (uint8_t)(acc >> bits);
        }
    }
    /* The bits left over must be zero: otherwise two texts give the same bytes. */
    if (bits && (acc & ((1u << bits) - 1)))
        return -1;
    return (long)w;
}
