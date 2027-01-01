/*
 * patchsign - signs a system patch's SHA256SUMS, and checks a signature.
 * Runs on the build machine; tools/mkpatch.py calls it.
 *
 *   patchsign <secret-key> <file> <trusted comment>
 *        writes <file>.minisig: a minisign signature (prehashed, BLAKE2b)
 *        with that trusted comment, by the key (unencrypted: the build
 *        cannot stop to ask for a password)
 *   patchsign -V <public-key> <file> [<trusted comment>]
 *        checks <file>.minisig: by that key, and with that trusted comment
 *        if one is given. Exit 0 good, 1 not.
 *
 * The same code as mkpack and LeptOS's own minisign (lib/minisig.c), so a
 * signature made here is checked on LeptOS by the same rules.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "minisig.h"
#include "monocypher.h"

static void die(const char *what, const char *arg)
{
    fprintf(stderr, "patchsign: %s%s%s\n", what, arg ? ": " : "", arg ? arg : "");
    exit(1);
}

static char *read_file(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        die("cannot read", path);
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *b = malloc((size_t)n + 1);
    if (!b || fread(b, 1, (size_t)n, f) != (size_t)n)
        die("cannot read", path);
    fclose(f);
    b[n] = 0;
    *len = (size_t)n;
    return b;
}

static void hash_file(const char *path, uint8_t hash[64])
{
    size_t n;
    char *data = read_file(path, &n);
    crypto_blake2b(hash, 64, (const uint8_t *)data, n);
    free(data);
}

static int verify(const char *pub_path, const char *file, const char *want)
{
    size_t pl, sl;
    char *ptext = read_file(pub_path, &pl);
    char sig_path[1100];
    snprintf(sig_path, sizeof sig_path, "%s.minisig", file);
    char *stext = read_file(sig_path, &sl);
    struct minisig_pub pub;
    struct minisig_sig sig;
    if (minisig_parse_pub(ptext, pl, &pub) != MINISIG_OK)
        die("not a minisign public key", pub_path);
    if (minisig_parse_sig(stext, sl, &sig) != MINISIG_OK)
        die("not a minisign signature", sig_path);
    uint8_t hash[64];
    hash_file(file, hash);
    int r = minisig_verify(&pub, &sig, hash, sizeof hash, 0);
    if (r != MINISIG_OK) {
        fprintf(stderr, "patchsign: %s: %s\n", sig_path, minisig_error(r));
        return 1;
    }
    if (want && (strlen(want) != sig.trusted_len || memcmp(want, sig.trusted, sig.trusted_len) != 0)) {
        fprintf(stderr, "patchsign: %s: the trusted comment is '%.*s', not '%s'\n", sig_path,
                (int)sig.trusted_len, sig.trusted, want);
        return 1;
    }
    printf("patchsign: good signature: %.*s\n", (int)sig.trusted_len, sig.trusted);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc >= 4 && argc <= 5 && !strcmp(argv[1], "-V"))
        return verify(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if (argc != 4) {
        fprintf(stderr, "usage: patchsign <secret-key> <file> <trusted comment>\n"
                        "       patchsign -V <public-key> <file> [<trusted comment>]\n");
        return 2;
    }
    const char *key_path = argv[1], *file = argv[2], *trusted = argv[3];
    if (strchr(trusted, '\n'))
        die("the trusted comment is one line", NULL);
    size_t kl;
    char *ktext = read_file(key_path, &kl);
    struct minisig_seckey sk;
    uint8_t keyid[MINISIG_KEYID_SIZE], secret[MINISIG_SK_SIZE];
    if (minisig_parse_seckey(ktext, kl, &sk) != MINISIG_OK)
        die("not a minisign secret key", key_path);
    if (sk.encrypted)
        die("the key has a password; it must have none (minisign -C -W)", key_path);
    if (minisig_seckey_open(&sk, NULL, 0, NULL, 0, keyid, secret) != MINISIG_OK)
        die("cannot open", key_path);
    crypto_wipe(ktext, kl);
    free(ktext);

    uint8_t hash[64];
    hash_file(file, hash);
    struct minisig_sig sig;
    if (minisig_sign(keyid, secret, hash, sizeof hash, 1, trusted, strlen(trusted), &sig) != MINISIG_OK)
        die("signing failed", NULL);
    crypto_wipe(secret, sizeof secret);
    char untrusted[64], hex[17];
    minisig_keyid_hex(keyid, hex);
    snprintf(untrusted, sizeof untrusted, "LeptOS patch signed by key %s", hex);
    static char out[2048];
    size_t n = minisig_format_sig(&sig, untrusted, out, sizeof out);
    if (n == 0)
        die("signature too long", NULL);
    char sig_path[1100];
    snprintf(sig_path, sizeof sig_path, "%s.minisig", file);
    FILE *f = fopen(sig_path, "wb");
    if (!f || fwrite(out, 1, n, f) != n || fclose(f) != 0)
        die("cannot write", sig_path);
    return 0;
}
