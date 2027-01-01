/*
 * minisigntest - boot checks of minisign: lib/minisig.c and /bin/minisign,
 * against files made on the build machine by minisign 2.0.1 itself
 * (src/packs/tests/minisign/, in /apps/tests/share/minisign/):
 *
 *   ref.pub, ref.key          a key pair minisign made (unencrypted)
 *   message.txt.minisig       minisign's signature of message.txt
 *   message.txt.legacy.minisig  the same in the legacy format (-l)
 *   message.txt.det.minisig   the signature any RFC 8032 Ed25519 signer
 *                             makes with ref.key and the trusted comment
 *                             "minisigntest: deterministic" (made with
 *                             python's cryptography: minisign 2.0.1's own
 *                             signatures are randomized, still valid)
 *   enc.pub, enc.key          a key our minisign made, password "leptos"
 *   message.txt.enc.minisig   minisign's signature with enc.key: it opened
 *                             our encrypted key
 *
 * Library: parsing, verifying (and refusing a changed file, a changed
 * trusted comment, another key, legacy under -H), signing byte for byte,
 * opening an encrypted key (and refusing a wrong password), sealing one
 * again. The program: -G, -S, -V, -C, -R and the password read from
 * stdin, the way a person would run it (output into a file: there are
 * no pipes). Prints PASS/FAIL lines.
 */
#include <fcntl.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <monocypher.h>
#include "kdf.h"
#include "minisig.h"

#define FIX "/apps/tests/share/minisign"
#define DIR "/tmp/minisigntest"

extern char **environ;

static int failures;
static char out[4096];                  /* the last command's output */

static void check(int ok, const char *what)
{
    printf("minisigntest: %s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok)
        failures++;
}

static char *load(const char *path, size_t *len)
{
    static char bufs[8][4096];
    static int next;
    char *b = bufs[next++ % 8];
    FILE *f = fopen(path, "rb");
    size_t n = 0;
    if (f) {
        n = fread(b, 1, sizeof bufs[0] - 1, f);
        fclose(f);
    } else {
        printf("minisigntest: cannot read %s\n", path);
    }
    b[n] = 0;
    if (len)
        *len = n;
    return b;
}

static void save(const char *path, const char *text)
{
    FILE *f = fopen(path, "w");
    if (f) {
        fputs(text, f);
        fclose(f);
    }
}

static void blake2b_of(const char *text, size_t len, uint8_t hash[64])
{
    crypto_blake2b(hash, 64, (const uint8_t *)text, len);
}

/* Run /bin/minisign with these arguments (NULL-terminated), stdin from
   `input` (a file, or NULL for none); stdout and stderr end up in out[].
   Returns the exit code. */
static int minisign(const char *input, ...)
{
    char *args[24] = { "minisign" };
    int n = 1;
    va_list ap;
    va_start(ap, input);
    for (char *a; n < 23 && (a = va_arg(ap, char *));)
        args[n++] = a;
    va_end(ap);
    args[n] = NULL;

    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 0, input ? input : "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 1, DIR "/out", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    posix_spawn_file_actions_adddup2(&fa, 1, 2);
    pid_t pid;
    int st = -1;
    if (posix_spawn(&pid, "/bin/minisign", &fa, NULL, args, environ) != 0 || waitpid(pid, &st, 0) < 0)
        st = -1;
    posix_spawn_file_actions_destroy(&fa);
    snprintf(out, sizeof out, "%s", load(DIR "/out", NULL));
    return st >= 0 && WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static void library(void)
{
    size_t mlen, len;
    char *msg = load(FIX "/message.txt", &mlen);
    uint8_t hash[64];
    blake2b_of(msg, mlen, hash);

    struct minisig_pub pub;
    char *t = load(FIX "/ref.pub", &len);
    check(minisig_parse_pub(t, len, &pub) == MINISIG_OK, "parse minisign's public key");
    char hex[17];
    minisig_keyid_hex(pub.keyid, hex);
    check(strstr(t, hex) != NULL, "key id printed as minisign prints it");

    struct minisig_sig sig;
    t = load(FIX "/message.txt.minisig", &len);
    check(minisig_parse_sig(t, len, &sig) == MINISIG_OK && sig.prehashed, "parse minisign's signature (ED)");
    check(minisig_verify(&pub, &sig, hash, 64, 0) == MINISIG_OK, "verify minisign's signature");
    uint8_t bad[64];
    memcpy(bad, hash, 64);
    bad[0] ^= 1;
    check(minisig_verify(&pub, &sig, bad, 64, 0) == MINISIG_ERR_SIG, "a changed file is refused");

    /* The trusted comment changed: the signature still matches, the
       global signature does not. */
    char *tc = strstr(t, "minisign 2.0.1");
    if (tc) {
        tc[0] = 'M';
        check(minisig_parse_sig(t, len, &sig) == MINISIG_OK &&
                  minisig_verify(&pub, &sig, hash, 64, 0) == MINISIG_ERR_COMMENT,
              "a changed trusted comment is refused");
    }

    /* (load() first, then its length: C leaves the order of a call's
       arguments open.) */
    struct minisig_pub other;
    size_t olen, slen;
    char *ot = load(FIX "/enc.pub", &olen), *st = load(FIX "/message.txt.minisig", &slen);
    check(minisig_parse_pub(ot, olen, &other) == MINISIG_OK && minisig_parse_sig(st, slen, &sig) == MINISIG_OK &&
              minisig_verify(&other, &sig, hash, 64, 0) == MINISIG_ERR_KEYID,
          "a signature by another key is refused");

    t = load(FIX "/message.txt.legacy.minisig", &len);
    check(minisig_parse_sig(t, len, &sig) == MINISIG_OK && !sig.prehashed &&
              minisig_verify(&pub, &sig, (const uint8_t *)msg, mlen, 1) == MINISIG_OK,
          "verify minisign's legacy signature (Ed)");
    check(minisig_verify(&pub, &sig, (const uint8_t *)msg, mlen, 0) == MINISIG_ERR_LEGACY,
          "legacy refused when prehashing is required (-H)");

    /* Sign with minisign's key: the same bytes as RFC 8032 Ed25519. */
    struct minisig_seckey sk;
    uint8_t keyid[8], secret[64];
    t = load(FIX "/ref.key", &len);
    check(minisig_parse_seckey(t, len, &sk) == MINISIG_OK && !sk.encrypted &&
              minisig_seckey_open(&sk, NULL, 0, NULL, 0, keyid, secret) == MINISIG_OK &&
              memcmp(keyid, pub.keyid, 8) == 0 && memcmp(secret + 32, pub.pk, 32) == 0,
          "open minisign's unencrypted secret key");
    static const char det_tc[] = "minisigntest: deterministic";
    static char text[1024];
    size_t n = 0;
    if (minisig_sign(keyid, secret, hash, 64, 1, det_tc, sizeof det_tc - 1, &sig) == MINISIG_OK)
        n = minisig_format_sig(&sig, "signature from minisign secret key", text, sizeof text);
    t = load(FIX "/message.txt.det.minisig", &len);
    check(n == len && memcmp(text, t, len) == 0, "our signature is byte-identical to RFC 8032's");

    /* Our encrypted key: minisign signed with it on the build machine. */
    struct minisig_pub encpub;
    t = load(FIX "/enc.pub", &len);
    check(minisig_parse_pub(t, len, &encpub) == MINISIG_OK, "parse our public key");
    t = load(FIX "/enc.key", &len);
    check(minisig_parse_seckey(t, len, &sk) == MINISIG_OK && sk.encrypted, "parse an encrypted secret key");
    uint64_t N;
    uint32_t r, p;
    minisig_scrypt_params(sk.opslimit, sk.memlimit, &N, &r, &p);
    check(N == 1u << 16 && r == 8 && p == 1, "its limits give scrypt N=2^16 r=8 p=1 (64 MiB), as libsodium");
    size_t need = minisig_seckey_work_size(&sk);
    void *work = malloc(need);
    if (!work) {
        check(0, "64 MiB for scrypt");
        return;
    }
    check(minisig_seckey_open(&sk, "wrong", 5, work, need, keyid, secret) == MINISIG_ERR_PASSWORD,
          "a wrong password is refused");
    check(minisig_seckey_open(&sk, "leptos", 6, work, need, keyid, secret) == MINISIG_OK &&
              memcmp(keyid, encpub.keyid, 8) == 0 && memcmp(secret + 32, encpub.pk, 32) == 0,
          "the right password opens it");
    t = load(FIX "/message.txt.enc.minisig", &len);
    check(minisig_parse_sig(t, len, &sig) == MINISIG_OK && minisig_verify(&encpub, &sig, hash, 64, 0) == MINISIG_OK,
          "minisign's signature with our encrypted key verifies");

    /* Seal it again under another password and open it. */
    uint8_t salt[32] = { 7 };
    struct minisig_seckey again;
    uint8_t id2[8], sec2[64];
    check(minisig_seckey_seal(&again, keyid, secret, "rat", 3, salt, sk.opslimit, sk.memlimit, work, need) ==
                  MINISIG_OK &&
              minisig_format_seckey(&again, "minisign encrypted secret key", text, sizeof text) > 0 &&
              minisig_parse_seckey(text, strlen(text), &again) == MINISIG_OK &&
              minisig_seckey_open(&again, "rat", 3, work, need, id2, sec2) == MINISIG_OK &&
              memcmp(sec2, secret, 64) == 0,
          "an encrypted key round trip");
    crypto_wipe(secret, sizeof secret);
    crypto_wipe(sec2, sizeof sec2);
    free(work);
}

static void program(void)
{
    struct stat st;
    if (stat("/bin/minisign", &st) != 0) {
        printf("minisigntest: SKIP /bin/minisign (not there)\n");
        return;
    }
    check(minisign(NULL, "-V", "-p", FIX "/ref.pub", "-m", FIX "/message.txt", NULL) == 0 &&
              strstr(out, "Signature and comment signature verified") &&
              strstr(out, "Trusted comment: minisigntest: made by minisign 2.0.1"),
          "minisign -V: minisign's signature");
    check(minisign(NULL, "-V", "-Q", "-P", "RWRFqizApLGN7e26q9YvB/L/oxww24n5unP7hLIMkQou4mnwipz1ouJ6", "-m",
                   FIX "/message.txt", NULL) == 0 &&
              strcmp(out, "minisigntest: made by minisign 2.0.1\n") == 0,
          "minisign -V -Q -P: the trusted comment only");
    check(minisign(NULL, "-V", "-p", FIX "/enc.pub", "-m", FIX "/message.txt", NULL) == 1 &&
              strstr(out, "key id"),
          "minisign -V: another key is refused");

    /* A key pair of our own, with a password given on stdin. */
    save(DIR "/pw", "secret pw\nsecret pw\n");
    save(DIR "/pw1", "secret pw\n");
    save(DIR "/data", "some data to sign\n");
    check(minisign(DIR "/pw", "-G", "-p", DIR "/k.pub", "-s", DIR "/k.key", NULL) == 0 &&
              strstr(out, "minisign -Vm <file> -P RW"),
          "minisign -G: a key pair, encrypted");
    check(minisign(DIR "/pw1", "-S", "-s", DIR "/k.key", "-m", DIR "/data", "-t", "made at boot", NULL) == 0,
          "minisign -S: sign with it");
    check(minisign(NULL, "-V", "-p", DIR "/k.pub", "-m", DIR "/data", NULL) == 0 &&
              strstr(out, "Trusted comment: made at boot"),
          "minisign -V: our own signature");
    save(DIR "/data", "some data to sign!\n");
    check(minisign(NULL, "-V", "-p", DIR "/k.pub", "-m", DIR "/data", NULL) == 1 &&
              strstr(out, "Signature verification failed"),
          "minisign -V: a changed file is refused");
    save(DIR "/bad", "nope\n");
    check(minisign(DIR "/bad", "-S", "-s", DIR "/k.key", "-m", DIR "/data", NULL) != 0 &&
              strstr(out, "Wrong password"),
          "minisign -S: a wrong password is refused");
    save(DIR "/pw2", "secret pw\nnew pw\nnew pw\n");
    check(minisign(DIR "/pw2", "-C", "-s", DIR "/k.key", NULL) == 0 && strstr(out, "Password updated"),
          "minisign -C: change the password");
    save(DIR "/pw3", "new pw\n");
    unlink(DIR "/k2.pub");
    int r = minisign(DIR "/pw3", "-R", "-s", DIR "/k.key", "-p", DIR "/k2.pub", NULL);
    size_t a, b;
    char *pa = load(DIR "/k.pub", &a), *pb = load(DIR "/k2.pub", &b);
    check(r == 0 && a > 0 && a == b && memcmp(pa, pb, a) == 0,
          "minisign -R: the public key again, with the new password");
}

int main(void)
{
    mkdir(DIR, 0755);
    library();
    program();
    printf("minisigntest: %s (%d failure%s)\n", failures ? "FAILED" : "all passed", failures,
           failures == 1 ? "" : "s");
    return failures ? 1 : 0;
}
