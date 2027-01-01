/*
 * pkgsigtest - boot checks of signed packages: what pkg installs, what it
 * refuses, and why. It runs /bin/pkg the way a person would (as root, like
 * every boot check) and checks its exit code, which names the reason.
 *
 *   /hello.lapp          signed by the build's key (/etc/pkg/keys/build.pub)
 *   share/pkgsig/        packs the build made to be refused
 *     unsigned.lapp      no SHA256SUMS.minisig
 *     otherkey.lapp      signed by a key that is not in /etc/pkg/keys
 *     unlisted.lapp      an entry missing from SHA256SUMS
 *   made here, from /hello.lapp:
 *     tampered.lapp      a byte of the manifest changed
 *     rehashed.lapp      the same, and its line in SHA256SUMS changed to
 *                        match: only the signature can catch it
 *
 * Prints PASS/FAIL lines.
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
#include "sha256.h"

#define SHARE "/apps/tests/share/pkgsig"
#define DIR "/tmp/pkgsigtest"

extern char **environ;

/* pkg's exit codes (programs/pkg/pkg.c): why a pack was refused. */
enum { PKG_OK, PKG_ERROR, PKG_CONTENTS, PKG_UNSIGNED, PKG_UNTRUSTED_KEY, PKG_BAD_SIGNATURE, PKG_WRONG_PACK };

static int failures, last;

static void check(int ok, const char *what)
{
    printf("pkgsigtest: %s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) {
        printf("pkgsigtest:   pkg exited with %d\n", last);
        failures++;
    }
}

/* Run /bin/pkg with these arguments (NULL-terminated) and return its exit
   code. pkg is a native program: what it says goes to the system log (next
   to these lines), and the exit code says why. */
static int pkg(const char *first, ...)
{
    char *args[8] = { "pkg", (char *)first };
    int n = 2;
    va_list ap;
    va_start(ap, first);
    for (char *a; n < 7 && (a = va_arg(ap, char *));)
        args[n++] = a;
    va_end(ap);
    args[n] = NULL;

    pid_t pid;
    int st = -1;
    if (posix_spawn(&pid, "/bin/pkg", NULL, NULL, args, environ) != 0 || waitpid(pid, &st, 0) < 0)
        st = -1;
    last = st >= 0 && WIFEXITED(st) ? WEXITSTATUS(st) : -1;
    return last;
}

static unsigned char *load(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    unsigned char *b = malloc((size_t)n + 1);
    if (b && fread(b, 1, (size_t)n, f) != (size_t)n) {
        free(b);
        b = NULL;
    }
    fclose(f);
    *len = (size_t)n;
    return b;
}

static void save(const char *path, const unsigned char *b, size_t len)
{
    FILE *f = fopen(path, "wb");
    if (f) {
        fwrite(b, 1, len, f);
        fclose(f);
    }
}

static unsigned char *find(unsigned char *b, size_t len, const char *s)
{
    size_t n = strlen(s);
    for (size_t i = 0; i + n <= len; i++)
        if (memcmp(b + i, s, n) == 0)
            return b + i;
    return NULL;
}

static void hex_of(const unsigned char *data, size_t n, char hex[65])
{
    uint8_t d[SHA256_SIZE];
    sha256(data, n, d);
    for (int i = 0; i < SHA256_SIZE; i++)
        sprintf(hex + 2 * i, "%02x", d[i]);
}

/* tampered.lapp and rehashed.lapp from the signed /hello.lapp. The manifest
   is the first entry, stored: its data follows the 30-byte local header
   and the name "manifest.json". */
static int make_tampered(void)
{
    size_t len;
    unsigned char *b = load("/hello.lapp", &len);
    if (!b || len < 64)
        return 0;
    size_t mlen = (size_t)b[22] | (size_t)b[23] << 8 | (size_t)b[24] << 16 | (size_t)b[25] << 24;
    size_t moff = 30 + 13 + ((size_t)b[28] | (size_t)b[29] << 8);
    if (moff + mlen > len)
        return 0;
    char before[65], after[65];
    hex_of(b + moff, mlen, before);
    unsigned char *p = find(b + moff, mlen, "A minimal example pack.");
    if (!p)
        return 0;
    *p = 'a';
    save(DIR "/tampered.lapp", b, len);
    /* The forger's next step: fix the manifest's line in SHA256SUMS. */
    hex_of(b + moff, mlen, after);
    unsigned char *line = find(b, len, before);
    if (!line)
        return 0;
    memcpy(line, after, 64);
    save(DIR "/rehashed.lapp", b, len);
    free(b);
    return 1;
}

int main(void)
{
    mkdir(DIR, 0755);

    check(pkg("keys", NULL) == PKG_OK, "pkg keys: there is a trusted key (the build's)");
    check(pkg("verify", "/hello.lapp", NULL) == PKG_OK, "pkg verify: hello.lapp is signed by a trusted key");

    check(pkg("install", SHARE "/unsigned.lapp", NULL) == PKG_UNSIGNED, "an unsigned pack is refused");
    check(pkg("install", SHARE "/otherkey.lapp", NULL) == PKG_UNTRUSTED_KEY,
          "a pack signed by an unknown key is refused");
    check(pkg("install", SHARE "/unlisted.lapp", NULL) == PKG_CONTENTS,
          "a pack with an entry missing from SHA256SUMS is refused (though its signature is good)");

    if (!make_tampered()) {
        check(0, "make tampered packs from /hello.lapp");
    } else {
        check(pkg("install", DIR "/tampered.lapp", NULL) == PKG_CONTENTS, "a changed file is refused (checksum)");
        check(pkg("install", DIR "/rehashed.lapp", NULL) == PKG_BAD_SIGNATURE,
              "a changed file with SHA256SUMS changed to match is refused (signature)");
        check(pkg("verify", DIR "/rehashed.lapp", NULL) == PKG_BAD_SIGNATURE, "pkg verify says no to it too");
    }

    check(pkg("install", "--allow-untrusted", SHARE "/unsigned.lapp", NULL) == PKG_OK,
          "--allow-untrusted installs an unsigned pack (with a warning)");
    check(pkg("remove", "hello", NULL) == 0, "and it is removed again");

    printf("pkgsigtest: %s (%d failure%s)\n", failures ? "FAILED" : "all passed", failures,
           failures == 1 ? "" : "s");
    return failures ? 1 : 0;
}
