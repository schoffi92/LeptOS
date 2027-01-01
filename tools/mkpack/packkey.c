/*
 * packkey - the key the build signs packs with. Runs on the build machine.
 *
 *   packkey <secret-key> <public-key-out> [pack|patch]
 *
 * The last word says what the key signs, for its comments: packs (the
 * default) or system patches (the patch key, PATCH_KEY in mk/tools.mk,
 * trusted from /etc/patch/keys: a pack signer cannot sign patches).
 *
 * Makes the secret key if it is not there yet: a minisign Ed25519 key with
 * no password (the build cannot stop to ask for one), mode 0600, in a
 * directory made for it. Then writes its public key, which the build puts
 * on the drive as /etc/pkg/keys/build.pub, so LeptOS trusts the packs this
 * machine signs.
 *
 * The default place, ~/.config/leptos/pack.key (PACK_KEY in mk/tools.mk),
 * is outside the repository: a secret key is never committed. Each build
 * machine has its own; keep it to keep signing packs that systems built
 * earlier on this machine accept. minisign reads it: `minisign -S -s ...`.
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <sys/stat.h>

#include "minisig.h"
#include "monocypher.h"
#include "monocypher-ed25519.h"

static void die(const char *what, const char *path)
{
    fprintf(stderr, "packkey: %s%s%s\n", what, path ? ": " : "", path ? path : "");
    exit(1);
}

static void random_bytes(void *buf, size_t n)
{
    if (getrandom(buf, n, 0) != (ssize_t)n)
        die("no random numbers", NULL);
}

/* mkdir -p for the key's directory. */
static void make_dirs(const char *file)
{
    char dir[1024];
    snprintf(dir, sizeof dir, "%s", file);
    for (char *p = dir + 1; *p; p++) {
        if (*p != '/')
            continue;
        *p = 0;
        if (mkdir(dir, 0700) != 0 && errno != EEXIST)
            die("cannot make the directory", dir);
        *p = '/';
    }
}

static void write_file(const char *path, const char *text, size_t len, int mode)
{
    char tmp[1100];
    snprintf(tmp, sizeof tmp, "%s.new", path);
    FILE *f = fopen(tmp, "wb");
    if (!f)
        die("cannot write", tmp);
    chmod(tmp, (mode_t)mode);
    if (fwrite(text, 1, len, f) != len || fclose(f) != 0)
        die("cannot write", tmp);
    if (rename(tmp, path) != 0)
        die("cannot write", path);
}

int main(int argc, char **argv)
{
    if (argc != 3 && argc != 4) {
        fprintf(stderr, "usage: packkey <secret-key> <public-key-out> [pack|patch]\n");
        return 2;
    }
    const char *sk_path = argv[1], *pk_path = argv[2];
    const char *kind = argc == 4 ? argv[3] : "pack";
    if (strcmp(kind, "pack") != 0 && strcmp(kind, "patch") != 0)
        die("the kind is pack or patch", kind);
    static char text[4096];
    struct minisig_seckey sk;
    uint8_t keyid[MINISIG_KEYID_SIZE], secret[MINISIG_SK_SIZE];

    FILE *f = fopen(sk_path, "rb");
    if (!f) {
        if (errno != ENOENT)
            die("cannot read", sk_path);
        uint8_t seed[32], pk[32];
        random_bytes(keyid, sizeof keyid);
        random_bytes(seed, sizeof seed);
        crypto_ed25519_key_pair(secret, pk, seed);
        uint8_t salt[32] = { 0 };
        minisig_seckey_seal(&sk, keyid, secret, NULL, 0, salt, 0, 0, NULL, 0);
        char what[96];
        snprintf(what, sizeof what, "LeptOS %s signing key (secret: never commit or share it)", kind);
        size_t n = minisig_format_seckey(&sk, what, text, sizeof text);
        make_dirs(sk_path);
        write_file(sk_path, text, n, 0600);
        char hex[17];
        minisig_keyid_hex(keyid, hex);
        fprintf(stderr, "packkey: made a new %s signing key %s in %s\n", kind, hex, sk_path);
    } else {
        size_t n = fread(text, 1, sizeof text - 1, f);
        fclose(f);
        if (minisig_parse_seckey(text, n, &sk) != MINISIG_OK)
            die("not a minisign secret key", sk_path);
        if (sk.encrypted)
            die("the key has a password; it must have none (minisign -C -W -s)", sk_path);
        if (minisig_seckey_open(&sk, NULL, 0, NULL, 0, keyid, secret) != MINISIG_OK)
            die("cannot open", sk_path);
    }
    crypto_wipe(text, sizeof text);
    crypto_wipe(&sk, sizeof sk);

    struct minisig_pub pub;
    memcpy(pub.keyid, keyid, sizeof keyid);
    memcpy(pub.pk, secret + 32, 32);
    crypto_wipe(secret, sizeof secret);
    char hex[17], comment[64];
    minisig_keyid_hex(keyid, hex);
    snprintf(comment, sizeof comment, "LeptOS %s signing key %s", kind, hex);
    size_t n = minisig_format_pub(&pub, comment, text, sizeof text);

    /* Written only when it changes: make runs this every build (the key
       may have been replaced), and the packs and the drive follow its date. */
    static char old[4096];
    size_t on = 0;
    if ((f = fopen(pk_path, "rb")) != NULL) {
        on = fread(old, 1, sizeof old, f);
        fclose(f);
    }
    if (on != n || memcmp(old, text, n) != 0) {
        make_dirs(pk_path);
        write_file(pk_path, text, n, 0644);
    }
    return 0;
}
