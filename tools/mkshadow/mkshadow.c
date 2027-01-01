/*
 * mkshadow - write /etc/shadow for the drive image.
 *
 *   mkshadow <output> user:password ...
 *
 * One line per user:  name:pbkdf2-sha256$<iterations>$<salt hex>$<hash hex>
 * A password of "!" locks the account: no password can match it.
 *
 * The salt comes from /dev/urandom, so every build gives different hashes
 * for the same passwords. Runs on the build machine, with the same
 * sha256.c that the RatKernel programs use; it checks that code against
 * published test vectors first.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sha256.h"

#define ITERATIONS 100000
#define SALT_SIZE  16

static void die(const char *msg, const char *arg)
{
    fprintf(stderr, "mkshadow: %s%s%s\n", msg, arg ? ": " : "", arg ? arg : "");
    exit(1);
}

static void hex(char *out, const uint8_t *in, size_t len)
{
    for (size_t i = 0; i < len; i++)
        sprintf(out + 2 * i, "%02x", in[i]);
}

/* The hash code must agree with the standards, or nobody could log in. */
static void self_test(void)
{
    char got[2 * 64 + 1];
    uint8_t h[64];
    sha256("abc", 3, h);
    hex(got, h, 32);
    if (strcmp(got, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"))
        die("SHA-256 self-test failed", got);
    /* RFC 7914, section 11: PBKDF2-HMAC-SHA256("passwd", "salt", 1, 64). */
    pbkdf2_sha256("passwd", 6, "salt", 4, 1, h, 64);
    hex(got, h, 64);
    if (strcmp(got, "55ac046e56e3089fec1691c22544b605f94185216dde0465e68b9d57c20dacbc"
                    "49ca9cccf179b645991664b39d77ef317c71b845b1e30bd509112041d3a19783"))
        die("PBKDF2 self-test failed", got);
}

int main(int argc, char **argv)
{
    if (argc < 3)
        die("usage: mkshadow <output> user:password ...", NULL);
    self_test();

    FILE *rnd = fopen("/dev/urandom", "rb");
    FILE *out = fopen(argv[1], "w");
    if (!rnd || !out)
        die("cannot open /dev/urandom or the output", argv[1]);

    for (int i = 2; i < argc; i++) {
        const char *colon = strchr(argv[i], ':');
        if (!colon || colon == argv[i])
            die("expected user:password", argv[i]);
        int name_len = (int)(colon - argv[i]);
        const char *password = colon + 1;
        if (!strcmp(password, "!")) {
            fprintf(out, "%.*s:!\n", name_len, argv[i]);
            printf("mkshadow: %.*s: locked\n", name_len, argv[i]);
            continue;
        }
        uint8_t salt[SALT_SIZE], hash[SHA256_SIZE];
        if (fread(salt, 1, sizeof(salt), rnd) != sizeof(salt))
            die("cannot read /dev/urandom", NULL);
        pbkdf2_sha256(password, strlen(password), salt, sizeof(salt), ITERATIONS, hash,
                      sizeof(hash));
        char salt_hex[2 * SALT_SIZE + 1], hash_hex[2 * SHA256_SIZE + 1];
        hex(salt_hex, salt, sizeof(salt));
        hex(hash_hex, hash, sizeof(hash));
        fprintf(out, "%.*s:pbkdf2-sha256$%d$%s$%s\n", name_len, argv[i], ITERATIONS,
                salt_hex, hash_hex);
        printf("mkshadow: %.*s: password set (PBKDF2-HMAC-SHA256, %d iterations)\n",
               name_len, argv[i], ITERATIONS);
    }
    fclose(rnd);
    if (fclose(out) != 0)
        die("cannot write", argv[1]);
    return 0;
}
