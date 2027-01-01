/* lib/bech32.c - Bech32 (BIP 173). See bech32.h. */
#include "bech32.h"

static const char charset[] = "qpzry9x8gf2tvdw0s3jn54khce6mua7l";

/* The checksum: a BCH code over GF(32), computed as BIP 173 gives it. */
static uint32_t polymod_step(uint32_t chk, uint8_t v)
{
    static const uint32_t gen[5] = { 0x3b6a57b2, 0x26508e6d, 0x1ea119fa, 0x3d4233dd, 0x2a1462b3 };
    uint32_t top = chk >> 25;
    chk = (chk & 0x1ffffff) << 5 ^ v;
    for (int i = 0; i < 5; i++)
        if (top >> i & 1)
            chk ^= gen[i];
    return chk;
}

/* The hrp's contribution: its high bits, a zero, its low bits. */
static uint32_t hrp_polymod(const char *hrp, size_t n)
{
    uint32_t chk = 1;
    for (size_t i = 0; i < n; i++)
        chk = polymod_step(chk, (uint8_t)hrp[i] >> 5);
    chk = polymod_step(chk, 0);
    for (size_t i = 0; i < n; i++)
        chk = polymod_step(chk, (uint8_t)hrp[i] & 31);
    return chk;
}

long bech32_encode(char *out, size_t cap, const char *hrp, const uint8_t *data, size_t len)
{
    size_t hn = 0;
    while (hrp[hn])
        hn++;
    size_t groups = (len * 8 + 4) / 5;
    if (hn + 1 + groups + 6 + 1 > cap)
        return -1;

    size_t w = 0;
    for (size_t i = 0; i < hn; i++)
        out[w++] = hrp[i];
    out[w++] = '1';

    uint32_t chk = hrp_polymod(hrp, hn), acc = 0;
    int bits = 0;
    for (size_t i = 0; i < len; i++) {
        acc = acc << 8 | data[i];
        bits += 8;
        while (bits >= 5) {
            bits -= 5;
            uint8_t v = acc >> bits & 31;
            chk = polymod_step(chk, v);
            out[w++] = charset[v];
        }
    }
    if (bits) {                     /* the last group, padded with zeros */
        uint8_t v = acc << (5 - bits) & 31;
        chk = polymod_step(chk, v);
        out[w++] = charset[v];
    }
    for (int i = 0; i < 6; i++)
        chk = polymod_step(chk, 0);
    chk ^= 1;
    for (int i = 0; i < 6; i++)
        out[w++] = charset[chk >> (5 * (5 - i)) & 31];
    out[w] = 0;
    return (long)w;
}

long bech32_decode(const char *text, char *hrp, size_t hrp_cap, uint8_t *out, size_t cap)
{
    size_t n = 0, sep = 0;
    int lower = 0, upper = 0;
    for (; text[n]; n++) {
        char c = text[n];
        if (c < 33 || c > 126)
            return -1;
        if (c >= 'a' && c <= 'z') lower = 1;
        if (c >= 'A' && c <= 'Z') upper = 1;
        if (c == '1')
            sep = n;                /* the last '1' separates */
    }
    if ((lower && upper) || sep == 0 || n - sep - 1 < 6 || sep + 1 > hrp_cap)
        return -1;

    for (size_t i = 0; i < sep; i++) {
        char c = text[i];
        hrp[i] = (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
    }
    hrp[sep] = 0;

    uint32_t chk = hrp_polymod(hrp, sep), acc = 0;
    int bits = 0;
    size_t w = 0, groups = n - sep - 1 - 6;
    for (size_t i = sep + 1; i < n; i++) {
        char c = text[i];
        if (c >= 'A' && c <= 'Z')
            c = (char)(c + 32);
        int v = -1;
        for (int k = 0; k < 32; k++)
            if (charset[k] == c)
                v = k;
        if (v < 0)
            return -1;
        chk = polymod_step(chk, (uint8_t)v);
        if (i - sep - 1 < groups) {     /* data, not the checksum */
            acc = acc << 5 | (uint32_t)v;
            bits += 5;
            if (bits >= 8) {
                bits -= 8;
                if (w >= cap)
                    return -1;
                out[w++] = (uint8_t)(acc >> bits);
            }
        }
    }
    /* Padding: under 5 bits, all zero. */
    if (chk != 1 || bits >= 5 || (acc & ((1u << bits) - 1)))
        return -1;
    return (long)w;
}
