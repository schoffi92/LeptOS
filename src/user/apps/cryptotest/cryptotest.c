/*
 * cryptotest - boot checks of the signing tools' cryptography against
 * published test vectors (the inputs from the RFCs; the expected values
 * also checked with OpenSSL and libsodium on the build machine):
 *
 *   Monocypher (libmonocypher.so)
 *     ed25519   RFC 8032 section 7.1, tests 1-3: public keys, signatures,
 *               a changed message and a changed signature refused
 *     sha512    "abc" (FIPS 180-2)
 *     blake2b   "abc", BLAKE2b-512 (RFC 7693 appendix A); BLAKE2b-256 of ""
 *     x25519    RFC 7748 section 6.1: both public keys, the shared secret
 *     chacha    ChaCha20-Poly1305, RFC 8439 section 2.8.2: ciphertext, tag,
 *               decryption, a changed byte refused
 *   ours (lib/kdf.c, lib/sha256.c, lib/base64.c, lib/bech32.c)
 *     hmac      RFC 4231 tests 1, 2 and 6 (a key longer than a block)
 *     hkdf      RFC 5869 tests 1 and 3 (no salt)
 *     pbkdf2    PBKDF2-HMAC-SHA-256, 1 and 4096 rounds
 *     scrypt    RFC 7914 section 12: N=16 and N=1024 r=8 p=16
 *     base64    RFC 4648 section 10, padded and not; malformed input refused
 *     bech32    BIP 173 valid and invalid strings; age's key texts
 *
 * Prints PASS/FAIL lines.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <monocypher.h>
#include <monocypher-ed25519.h>
#include "kdf.h"
#include "base64.h"
#include "bech32.h"

static int failures;

static void check(int ok, const char *what)
{
    printf("cryptotest: %s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) failures++;
}

/* Hex to bytes; returns the count. */
static size_t unhex(const char *hex, uint8_t *out)
{
    size_t n = 0;
    for (; hex[0] && hex[1]; hex += 2) {
        unsigned v;
        sscanf(hex, "%2x", &v);
        out[n++] = (uint8_t)v;
    }
    return n;
}

static int same(const uint8_t *got, const char *want_hex)
{
    uint8_t want[512];
    size_t n = unhex(want_hex, want);
    return memcmp(got, want, n) == 0;
}

static void ed25519_tests(void)
{
    static const struct { const char *seed, *msg, *pk, *sig; } t[3] = {
        { "9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60", "",
          "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a",
          "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e065224901555fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b" },
        { "4ccd089b28ff96da9db6c346ec114e0f5b8a319f35aba624da8cf6ed4fb8a6fb", "72",
          "3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c",
          "92a009a9f0d4cab8720e820b5f642540a2b27b5416503f8fb3762223ebdb69da085ac1e43e15996e458f3613d0f11d8c387b2eaeb4302aeeb00d291612bb0c00" },
        { "c5aa8df43f9f837bedb7442f31dcb7b166d38535076f094b85ce3a2e0b4458f7", "af82",
          "fc51cd8e6218a1a38da47ed00230f0580816ed13ba3303ac5deb911548908025",
          "6291d657deec24024827e69c3abe01a30ce548a284743a445e3680d7db5ac3ac18ff9b538d16f290ae67f760984dc6594a7c15e9716ed28dc027beceea1ec40a" },
    };
    int keys = 1, sigs = 1, good = 1, bad = 1;
    for (int i = 0; i < 3; i++) {
        uint8_t seed[32], sk[64], pk[32], sig[64], msg[8];
        size_t mlen = unhex(t[i].msg, msg);
        unhex(t[i].seed, seed);
        crypto_ed25519_key_pair(sk, pk, seed);      /* wipes seed */
        crypto_ed25519_sign(sig, sk, msg, mlen);
        keys &= same(pk, t[i].pk);
        sigs &= same(sig, t[i].sig);
        good &= crypto_ed25519_check(sig, pk, msg, mlen) == 0;
        uint8_t other[9] = { 1 };
        bad &= crypto_ed25519_check(sig, pk, other, mlen + 1) != 0;
        sig[10] ^= 1;
        bad &= crypto_ed25519_check(sig, pk, msg, mlen) != 0;
    }
    check(keys, "ed25519: RFC 8032 tests 1-3, public keys");
    check(sigs, "ed25519: RFC 8032 tests 1-3, signatures");
    check(good && bad, "ed25519: signatures check; a changed message or signature does not");
}

static void hash_tests(void)
{
    uint8_t h[64];
    crypto_sha512(h, (const uint8_t *)"abc", 3);
    check(same(h, "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a"
                  "2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f"), "sha512: \"abc\"");
    crypto_blake2b(h, 64, (const uint8_t *)"abc", 3);
    int b512 = same(h, "ba80a53f981c4d0d6a2797b69f12f6e94c212f14685ac4b74b12bb6fdbffa2d1"
                       "7d87c5392aab792dc252d5de4533cc9518d38aa8dbf1925ab92386edd4009923");
    crypto_blake2b(h, 32, NULL, 0);
    check(b512 && same(h, "0e5751c026e543b2e8ab2eb06099daa1d1e5df47778f7787faab45cdf12fe3a8"),
          "blake2b: BLAKE2b-512 of \"abc\" (RFC 7693), BLAKE2b-256 of \"\"");
}

static void x25519_tests(void)
{
    uint8_t a[32], b[32], apub[32], bpub[32], s1[32], s2[32];
    unhex("77076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a", a);
    unhex("5dab087e624a8a4b79e17f8b83800ee66f3bb1292618b6fd1c2f8b27ff88e0eb", b);
    crypto_x25519_public_key(apub, a);
    crypto_x25519_public_key(bpub, b);
    crypto_x25519(s1, a, bpub);
    crypto_x25519(s2, b, apub);
    check(same(apub, "8520f0098930a754748b7ddcb43ef75a0dbf3a0d26381af4eba4a98eaa9b4e6a") &&
          same(bpub, "de9edb7d7b7dc1b4d35b61c2ece435373f8343c85b78674dadfc7e146f882b4f") &&
          same(s1, "4a5d9d5ba4ce2de1728e3bf480350f25e07e21c947d19e3376f09b3c1e161742") &&
          memcmp(s1, s2, 32) == 0,
          "x25519: RFC 7748 6.1, both public keys and the shared secret, both ways");
}

static void chacha_tests(void)
{
    static const char pt[] = "Ladies and Gentlemen of the class of '99: If I could offer you only one tip "
                             "for the future, sunscreen would be it.";
    size_t n = sizeof pt - 1;
    uint8_t key[32], nonce[12], aad[12], ct[128], mac[16], back[128];
    for (int i = 0; i < 32; i++)
        key[i] = (uint8_t)(0x80 + i);
    unhex("070000004041424344454647", nonce);
    unhex("50515253c0c1c2c3c4c5c6c7", aad);

    crypto_aead_ctx ctx;
    crypto_aead_init_ietf(&ctx, key, nonce);
    crypto_aead_write(&ctx, ct, mac, aad, 12, (const uint8_t *)pt, n);
    int enc = same(ct, "d31a8d34648e60db7b86afbc53ef7ec2a4aded51296e08fea9e2b5a736ee62d63dbea45e8ca9671282fafb69da92728b"
                       "1a71de0a9e060b2905d6a5b67ecd3b3692ddbd7f2d778b8c9803aee328091b58fab324e4fad675945585808b4831d7bc"
                       "3ff4def08e4b7a9de576d26586cec64b6116") &&
              same(mac, "1ae10b594f09e26a7e902ecbd0600691");
    crypto_aead_init_ietf(&ctx, key, nonce);
    int dec = crypto_aead_read(&ctx, back, mac, aad, 12, ct, n) == 0 && memcmp(back, pt, n) == 0;
    ct[5] ^= 1;
    crypto_aead_init_ietf(&ctx, key, nonce);
    int refused = crypto_aead_read(&ctx, back, mac, aad, 12, ct, n) != 0;
    check(enc && dec && refused, "chacha20-poly1305: RFC 8439 2.8.2, sealed, opened, a changed byte refused");
}

static void kdf_tests(void)
{
    uint8_t out[64], k[131];
    memset(k, 0x0b, 20);
    hmac_sha256(k, 20, "Hi There", 8, out);
    int h1 = same(out, "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7");
    hmac_sha256("Jefe", 4, "what do ya want for nothing?", 28, out);
    int h2 = same(out, "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");
    memset(k, 0xaa, 131);
    hmac_sha256(k, 131, "Test Using Larger Than Block-Size Key - Hash Key First", 54, out);
    int h6 = same(out, "60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54");
    check(h1 && h2 && h6, "hmac-sha256: RFC 4231 tests 1, 2, 6");

    uint8_t salt[13], info[10];
    memset(k, 0x0b, 22);
    unhex("000102030405060708090a0b0c", salt);
    unhex("f0f1f2f3f4f5f6f7f8f9", info);
    hkdf_sha256(k, 22, salt, 13, info, 10, out, 42);
    int k1 = same(out, "3cb25f25faacd57a90434f64d0362f2a2d2d0a90cf1a5a4c5db02d56ecc4c5bf34007208d5b887185865");
    hkdf_sha256(k, 22, NULL, 0, NULL, 0, out, 42);
    int k3 = same(out, "8da4e775a563c18f715f802a063c5a31b8a11f5c5ee1879ec3454e5f3c738d2d9d201395faa4b61a96c8");
    check(k1 && k3, "hkdf-sha256: RFC 5869 tests 1 and 3");

    pbkdf2_sha256("password", 8, "salt", 4, 1, out, 32);
    int p1 = same(out, "120fb6cffcf8b32c43e7225256c4f837a86548c92ccc35480805987cb70be17b");
    pbkdf2_sha256("password", 8, "salt", 4, 4096, out, 32);
    int p2 = same(out, "c5e478d59288c841aa530db6845c4c8d962893a001ce4e11a4963873aa98134a");
    check(p1 && p2, "pbkdf2-sha256: 1 and 4096 rounds");

    size_t need = scrypt_work_size(1024, 8, 16);
    void *work = malloc(need);
    int s1 = 0, s2 = 0, s3 = 0;
    if (work) {
        s1 = scrypt("", 0, "", 0, 16, 1, 1, work, need, out, 64) == 0 &&
             same(out, "77d6576238657b203b19ca42c18a0497f16b4844e3074ae8dfdffa3fede21442"
                       "fcd0069ded0948f8326a753a0fc81f17e8d3e0fb2e0d3628cf35e20c38d18906");
        s2 = scrypt("password", 8, "NaCl", 4, 1024, 8, 16, work, need, out, 64) == 0 &&
             same(out, "fdbabe1c9d3472007856e7190d01e9fe7c6ad7cbc8237830e77376634b373162"
                       "2eaf30d92e22a3886ff109279d9830dac727afb94a83ee6d8360cbdfa2cc0640");
        s3 = scrypt("x", 1, "y", 1, 1000, 8, 1, work, need, out, 32) == -1 &&     /* not a power of 2 */
             scrypt("x", 1, "y", 1, 1024, 8, 16, work, need - 1, out, 32) == -1;  /* too little memory */
        free(work);
    }
    char what[128];
    snprintf(what, sizeof what, "scrypt: RFC 7914 N=16 and N=1024 r=8 p=16 (%zu KiB); bad parameters refused",
             need / 1024);
    check(s1 && s2 && s3, what);
}

static void base64_tests(void)
{
    static const char *plain[] = { "", "f", "fo", "foo", "foob", "fooba", "foobar" };
    static const char *padded[] = { "", "Zg==", "Zm8=", "Zm9v", "Zm9vYg==", "Zm9vYmE=", "Zm9vYmFy" };
    int ok = 1;
    for (int i = 0; i < 7; i++) {
        char text[16];
        uint8_t back[16];
        size_t n = strlen(plain[i]);
        base64_encode(plain[i], n, text, BASE64_PAD);
        ok &= strcmp(text, padded[i]) == 0;
        ok &= base64_decode(text, strlen(text), back, sizeof back, BASE64_PAD) == (long)n && !memcmp(back, plain[i], n);
        base64_encode(plain[i], n, text, BASE64_NOPAD);
        ok &= strncmp(text, padded[i], strlen(text)) == 0 && !strchr(text, '=');
        ok &= base64_decode(text, strlen(text), back, sizeof back, BASE64_NOPAD) == (long)n;
    }
    uint8_t b[16];
    int bad = base64_decode("Zg=", 3, b, 16, BASE64_PAD) < 0 &&          /* short padding */
              base64_decode("Zg==", 4, b, 16, BASE64_NOPAD) < 0 &&       /* padding where none belongs */
              base64_decode("Zh==", 4, b, 16, BASE64_PAD) < 0 &&         /* unused bits set */
              base64_decode("Zm9v!", 5, b, 16, BASE64_NOPAD) < 0 &&      /* not the alphabet */
              base64_decode("Zm9vYmFy", 8, b, 5, BASE64_PAD) < 0;        /* does not fit */
    check(ok && bad, "base64: RFC 4648 vectors both ways, padded and unpadded; malformed text refused");
}

static void bech32_tests(void)
{
    char hrp[32], text[128];
    uint8_t d[64];
    int valid = bech32_decode("A12UEL5L", hrp, sizeof hrp, d, sizeof d) == 0 && !strcmp(hrp, "a") &&
                bech32_decode("a12uel5l", hrp, sizeof hrp, d, sizeof d) == 0 &&
                bech32_decode("abcdef1qpzry9x8gf2tvdw0s3jn54khce6mua7lmqqqxw", hrp, sizeof hrp, d, sizeof d) >= 0 &&
                !strcmp(hrp, "abcdef");
    int invalid = bech32_decode("a12uel5L", hrp, sizeof hrp, d, sizeof d) < 0 &&     /* mixed case */
                  bech32_decode("A1G7SGD8", hrp, sizeof hrp, d, sizeof d) < 0 &&     /* bad checksum */
                  bech32_decode("pzry9x0s0muk", hrp, sizeof hrp, d, sizeof d) < 0 && /* no separator */
                  bech32_decode("a12uel5m", hrp, sizeof hrp, d, sizeof d) < 0;       /* one letter changed */

    uint8_t key[32];
    for (int i = 0; i < 32; i++)
        key[i] = (uint8_t)i;
    int age = bech32_encode(text, sizeof text, "age", key, 32) > 0 &&
              !strcmp(text, "age1qqqsyqcyq5rqwzqfpg9scrgwpugpzysnzs23v9ccrydpk8qarc0savhh7m") &&
              bech32_decode(text, hrp, sizeof hrp, d, sizeof d) == 32 && !memcmp(d, key, 32);
    const char *secret = "AGE-SECRET-KEY-1V3JKVEMGD94XKMRDDEHHQUTJWD682ANH0PUH57MU04L8LQYPS2PSGQPNYW";
    int sec = bech32_decode(secret, hrp, sizeof hrp, d, sizeof d) == 32 && !strcmp(hrp, "age-secret-key-") &&
              d[0] == 100 && d[31] == 131;
    check(valid && invalid && age && sec, "bech32: BIP 173 valid and invalid strings; age's key texts both ways");
}

int main(void)
{
    ed25519_tests();
    hash_tests();
    x25519_tests();
    chacha_tests();
    kdf_tests();
    base64_tests();
    bech32_tests();
    if (failures == 0)
        printf("cryptotest: all checks passed\n");
    else
        printf("cryptotest: %d check(s) FAILED\n", failures);
    return failures != 0;
}
