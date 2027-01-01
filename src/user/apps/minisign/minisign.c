/*
 * minisign - sign files and verify signatures, compatible with minisign
 * (https://jedisct1.github.io/minisign/) for Ed25519 keys: a signature
 * made here verifies with minisign elsewhere, and the other way round.
 * The options are minisign's, so its documentation applies:
 *
 *   minisign -G [-f] [-W] [-p pubkey] [-s seckey] [-c comment]
 *   minisign -R [-s seckey] [-p pubkey]
 *   minisign -C [-s seckey] [-W]
 *   minisign -S [-l] [-s seckey] [-x sigfile] [-c comment] [-t comment] -m file [file...]
 *   minisign -V [-H] [-x sigfile] [-p pubkey | -P pubkey] [-o] [-q | -Q] -m file
 *
 * Keys: ~/.minisign/minisign.key ($MINISIGN_CONFIG_DIR overrides the
 * directory) and ./minisign.pub. A new key's password is turned into its
 * encryption key with scrypt using 64 MiB (minisign elsewhere uses 1 GiB;
 * the amount is stored in the key, so both read both). Keys needing more
 * than SCRYPT_MAX_MEMORY are refused with the amount they need.
 *
 * The file formats are in lib/minisig.h; docs/signing.md has the rest.
 */
#include <errno.h>
#include <getopt.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <monocypher.h>
#include <monocypher-ed25519.h>
#include "kdf.h"
#include "minisig.h"

#define VERSION "2.0.1-leptos (Ed25519)"

/* scrypt for new keys: libsodium's limits that give N=2^16, r=8, p=1. */
#define KEY_OPSLIMIT (1ull << 21)
#define KEY_MEMLIMIT (1ull << 26)
#define SCRYPT_MAX_MEMORY (256ul << 20)

#define FILE_MAX (64 * 1024)        /* keys and signature files */

static void die(const char *fmt, ...) __attribute__((noreturn, format(printf, 1, 2)));
static void die(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    exit(2);
}

static void usage(void)
{
    fprintf(stderr,
            "Usage:\n"
            "minisign -G [-f] [-W] [-p pubkey_file] [-s seckey_file] [-c comment]\n"
            "minisign -R [-s seckey_file] [-p pubkey_file]\n"
            "minisign -C [-s seckey_file] [-W]\n"
            "minisign -S [-l] [-x sig_file] [-s seckey_file] [-c untrusted_comment] [-t trusted_comment] -m file [file ...]\n"
            "minisign -V [-H] [-x sig_file] [-p pubkey_file | -P pubkey] [-o] [-q | -Q] -m file\n"
            "\n"
            "-G                generate a new key pair\n"
            "-R                recreate a public key file from a secret key file\n"
            "-C                change/remove the password of the secret key\n"
            "-S                sign files\n"
            "-V                verify that a signature is valid for a given file\n"
            "-H                require input to be prehashed\n"
            "-l                sign using the legacy format\n"
            "-m <file>         file to sign/verify\n"
            "-o                combined with -V, output the file content after verification\n"
            "-p <pubkey_file>  public key file (default: ./minisign.pub)\n"
            "-P <pubkey>       public key, as a base64 string\n"
            "-s <seckey_file>  secret key file (default: ~/.minisign/minisign.key)\n"
            "-W                do not encrypt/decrypt the secret key with a password\n"
            "-x <sigfile>      signature file (default: <file>.minisig)\n"
            "-c <comment>      add a one-line untrusted comment\n"
            "-t <comment>      add a one-line trusted comment\n"
            "-q                quiet mode, suppress output\n"
            "-Q                pretty quiet mode, only print the trusted comment\n"
            "-f                force: combined with -G, overwrite a previous key pair\n"
            "-v                display version number\n");
    exit(2);
}

/* ---- files ---- */

static char *read_text(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        die("%s: %s", path, strerror(errno));
    char *buf = malloc(FILE_MAX + 1);
    if (!buf)
        die("out of memory");
    size_t n = fread(buf, 1, FILE_MAX + 1, f);
    fclose(f);
    if (n > FILE_MAX)
        die("%s: too large for a key or signature file", path);
    buf[n] = 0;
    *len = n;
    return buf;
}

static void write_text(const char *path, const char *text, size_t len, int secret)
{
    FILE *f = fopen(path, "wb");
    if (!f)
        die("%s: %s", path, strerror(errno));
    if (secret)
        chmod(path, 0600);
    if (fwrite(text, 1, len, f) != len || fclose(f) != 0)
        die("%s: write failed", path);
}

static int exists(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0;
}

/* BLAKE2b-512 of a file, read in pieces: "ED" signatures sign this. */
static void hash_file(const char *path, uint8_t hash[64])
{
    FILE *f = fopen(path, "rb");
    if (!f)
        die("%s: %s", path, strerror(errno));
    static uint8_t buf[65536];
    crypto_blake2b_ctx ctx;
    crypto_blake2b_init(&ctx, 64);
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0)
        crypto_blake2b_update(&ctx, buf, n);
    if (ferror(f))
        die("%s: read error", path);
    fclose(f);
    crypto_blake2b_final(&ctx, hash);
}

/* The whole file: legacy "Ed" signatures sign it as it is. */
static uint8_t *load_file(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        die("%s: %s", path, strerror(errno));
    size_t cap = 65536, n = 0;
    uint8_t *buf = malloc(cap);
    for (;;) {
        if (!buf)
            die("%s: too large to load (sign it in the prehashed format)", path);
        size_t r = fread(buf + n, 1, cap - n, f);
        n += r;
        if (n < cap)
            break;
        cap *= 2;
        buf = realloc(buf, cap);
    }
    fclose(f);
    *len = n;
    return buf;
}

static void copy_to_stdout(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        die("%s: %s", path, strerror(errno));
    static uint8_t buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0)
        fwrite(buf, 1, n, stdout);
    fclose(f);
    fflush(stdout);
}

static const char *base_name(const char *path)
{
    const char *s = strrchr(path, '/');
    return s ? s + 1 : path;
}

static char *default_seckey(void)
{
    static char path[512];
    const char *dir = getenv("MINISIGN_CONFIG_DIR");
    if (dir)
        snprintf(path, sizeof path, "%s/minisign.key", dir);
    else
        snprintf(path, sizeof path, "%s/.minisign/minisign.key", getenv("HOME") ? getenv("HOME") : "");
    return path;
}

static void random_bytes(void *buf, size_t n)
{
    if (getrandom(buf, n, 0) != (ssize_t)n)
        die("getrandom failed");
}

/* ---- secret keys ---- */

static void *scrypt_memory(size_t need)
{
    if (need > SCRYPT_MAX_MEMORY)
        die("This key's password hashing needs %zu MiB of memory; minisign on LeptOS allows %lu MiB.\n"
            "Make the key elsewhere with a smaller limit, or use an unencrypted key (-W).",
            need >> 20, SCRYPT_MAX_MEMORY >> 20);
    void *work = malloc(need);
    if (!work)
        die("This key's password hashing needs %zu MiB of memory, which is not free", need >> 20);
    return work;
}

/* Read and open the secret key; asks for its password if it has one. */
static void open_seckey(const char *path, int unencrypted, uint8_t keyid[8], uint8_t secret[64])
{
    size_t len;
    char *text = read_text(path, &len);
    struct minisig_seckey sk;
    int e = minisig_parse_seckey(text, len, &sk);
    crypto_wipe(text, len);
    free(text);
    if (e)
        die("%s: %s", path, minisig_error(e));
    if (sk.encrypted && unencrypted)
        die("%s: this key is encrypted; leave out -W", path);

    char *password = NULL;
    void *work = NULL;
    size_t need = minisig_seckey_work_size(&sk);
    if (sk.encrypted) {
        if (need == 0)
            die("%s: unusable key derivation parameters", path);
        char prompt[600];
        snprintf(prompt, sizeof prompt, "Password (%s): ", path);
        password = getpass(prompt);
        if (!password)
            die("No password given");
        work = scrypt_memory(need);
        printf("Deriving a key from the password and decrypting the secret key... ");
        fflush(stdout);
    }
    e = minisig_seckey_open(&sk, password, password ? strlen(password) : 0, work, need, keyid, secret);
    if (password)
        crypto_wipe(password, strlen(password));
    free(work);
    int encrypted = sk.encrypted;
    crypto_wipe(&sk, sizeof sk);
    if (encrypted)
        printf(e ? "\n" : "done\n");
    if (e)
        die("%s", minisig_error(e));
}

/* Write the secret key: with a password asked for twice, or not (-W). */
static void save_seckey(const char *path, const uint8_t keyid[8], const uint8_t secret[64], int unencrypted)
{
    struct minisig_seckey sk;
    uint8_t salt[32];
    random_bytes(salt, sizeof salt);
    void *work = NULL;
    size_t need = 0;
    char *password = NULL, first[256];

    if (!unencrypted) {
        printf("Please enter a password to protect %s.\n\n", path);
        fflush(stdout);
        char *p = getpass("Password: ");
        if (!p)
            die("No password given");
        snprintf(first, sizeof first, "%s", p);
        crypto_wipe(p, strlen(p));
        p = getpass("Password (one more time): ");
        if (!p || strcmp(p, first) != 0)
            die("Passwords don't match");
        password = p;
        uint64_t N;
        uint32_t r, pp;
        minisig_scrypt_params(KEY_OPSLIMIT, KEY_MEMLIMIT, &N, &r, &pp);
        need = scrypt_work_size(N, r, pp);
        work = scrypt_memory(need);
        printf("Deriving a key from the password in order to encrypt the secret key... ");
        fflush(stdout);
    }
    int e = minisig_seckey_seal(&sk, keyid, secret, password, password ? strlen(password) : 0, salt,
                                KEY_OPSLIMIT, KEY_MEMLIMIT, work, need);
    if (password) {
        crypto_wipe(password, strlen(password));
        crypto_wipe(first, sizeof first);
        printf("done\n");
    }
    free(work);
    if (e)
        die("%s", minisig_error(e));

    char text[512];
    size_t n = minisig_format_seckey(&sk, "minisign encrypted secret key", text, sizeof text);
    crypto_wipe(&sk, sizeof sk);
    write_text(path, text, n, 1);
    crypto_wipe(text, sizeof text);
}

static void save_pubkey(const char *path, const uint8_t keyid[8], const uint8_t pk[32])
{
    struct minisig_pub pub;
    memcpy(pub.keyid, keyid, 8);
    memcpy(pub.pk, pk, 32);
    char hex[17], comment[64], text[256];
    minisig_keyid_hex(keyid, hex);
    snprintf(comment, sizeof comment, "minisign public key %s", hex);
    size_t n = minisig_format_pub(&pub, comment, text, sizeof text);
    write_text(path, text, n, 0);
}

static void load_pubkey(const char *file, const char *b64, struct minisig_pub *pub)
{
    int e;
    if (b64) {
        e = minisig_parse_pub(b64, strlen(b64), pub);
        if (e)
            die("Invalid public key: %s", minisig_error(e));
        return;
    }
    size_t len;
    char *text = read_text(file, &len);
    e = minisig_parse_pub(text, len, pub);
    free(text);
    if (e)
        die("%s: %s", file, minisig_error(e));
}

/* ---- the actions ---- */

static int generate(const char *pk_file, const char *sk_file, int force, int unencrypted)
{
    if (!force && exists(sk_file))
        die("Key generation aborted:\n%s already exists.\n\n"
            "If you really want to overwrite the existing key pair, add the -f switch to\n"
            "force this operation.", sk_file);
    /* The default key's directory, ~/.minisign, made if it is not there. */
    char dir[512];
    snprintf(dir, sizeof dir, "%s", sk_file);
    char *slash = strrchr(dir, '/');
    if (slash && slash != dir) {
        *slash = 0;
        if (!exists(dir) && mkdir(dir, 0700) != 0)
            die("%s: %s", dir, strerror(errno));
    }

    uint8_t keyid[8], seed[32], secret[64], pk[32];
    random_bytes(keyid, sizeof keyid);
    random_bytes(seed, sizeof seed);
    crypto_ed25519_key_pair(secret, pk, seed);      /* wipes seed */
    save_seckey(sk_file, keyid, secret, unencrypted);
    crypto_wipe(secret, sizeof secret);
    save_pubkey(pk_file, keyid, pk);

    struct minisig_pub pub;
    memcpy(pub.keyid, keyid, 8);
    memcpy(pub.pk, pk, 32);
    char text[256];
    minisig_format_pub(&pub, "", text, sizeof text);
    char *b64 = strchr(text, '\n') + 1;
    b64[strcspn(b64, "\n")] = 0;
    printf("\nThe secret key was saved as %s - Keep it secret!\n"
           "The public key was saved as %s - That one can be public.\n\n"
           "Files signed using this key pair can be verified with the following command:\n\n"
           "minisign -Vm <file> -P %s\n", sk_file, pk_file, b64);
    return 0;
}

static int recreate_pk(const char *pk_file, const char *sk_file, int unencrypted)
{
    uint8_t keyid[8], secret[64];
    open_seckey(sk_file, unencrypted, keyid, secret);
    save_pubkey(pk_file, keyid, secret + 32);
    crypto_wipe(secret, sizeof secret);
    return 0;
}

static int change_password(const char *sk_file, int unencrypted)
{
    uint8_t keyid[8], secret[64];
    open_seckey(sk_file, 0, keyid, secret);
    save_seckey(sk_file, keyid, secret, unencrypted);
    crypto_wipe(secret, sizeof secret);
    puts(unencrypted ? "Password removed." : "Password updated.");
    return 0;
}

static int sign(const char *sk_file, int unencrypted, char **files, int nfiles, const char *sig_file,
                const char *untrusted, const char *trusted, int legacy)
{
    if (sig_file && nfiles > 1)
        die("-x can only be used with a single file");
    uint8_t keyid[8], secret[64];
    open_seckey(sk_file, unencrypted, keyid, secret);

    for (int i = 0; i < nfiles; i++) {
        const char *file = files[i];
        static char tc[MINISIG_TRUSTED_MAX + 1];   /* 8 KiB: not on a 16 KiB stack */
        if (trusted)
            snprintf(tc, sizeof tc, "%s", trusted);
        else
            snprintf(tc, sizeof tc, "timestamp:%lu\tfile:%s%s", (unsigned long)time(NULL), base_name(file),
                     legacy ? "" : "\thashed");

        struct minisig_sig sig;
        int e;
        if (legacy) {
            size_t len;
            uint8_t *data = load_file(file, &len);
            e = minisig_sign(keyid, secret, data, len, 0, tc, strlen(tc), &sig);
            free(data);
        } else {
            uint8_t hash[64];
            hash_file(file, hash);
            e = minisig_sign(keyid, secret, hash, sizeof hash, 1, tc, strlen(tc), &sig);
        }
        if (e)
            die("%s: %s", file, e == MINISIG_ERR_FORMAT ? "Trusted comment too long" : minisig_error(e));

        char path[1024];
        if (sig_file)
            snprintf(path, sizeof path, "%s", sig_file);
        else
            snprintf(path, sizeof path, "%s.minisig", file);
        static char text[MINISIG_TRUSTED_MAX + 1024];
        size_t n = minisig_format_sig(&sig, untrusted ? untrusted : "signature from minisign secret key",
                                      text, sizeof text);
        if (n == 0)
            die("Comment too long");
        write_text(path, text, n, 0);
    }
    crypto_wipe(secret, sizeof secret);
    return 0;
}

static int verify(const char *pk_file, const char *pk_b64, const char *file, const char *sig_file,
                  int quiet, int output, int allow_legacy)
{
    struct minisig_pub pub;
    load_pubkey(pk_file, pk_b64, &pub);

    char path[1024];
    if (sig_file)
        snprintf(path, sizeof path, "%s", sig_file);
    else
        snprintf(path, sizeof path, "%s.minisig", file);
    size_t len;
    char *text = read_text(path, &len);
    struct minisig_sig sig;
    int e = minisig_parse_sig(text, len, &sig);
    if (e)
        die("%s: %s", path, minisig_error(e));

    if (!sig.prehashed && !allow_legacy) {
        if (!quiet)
            fprintf(stderr, "%s\n", minisig_error(MINISIG_ERR_LEGACY));
        return 1;
    }
    if (memcmp(sig.keyid, pub.keyid, 8) != 0) {
        if (!quiet) {
            char a[17], b[17];
            minisig_keyid_hex(sig.keyid, a);
            minisig_keyid_hex(pub.keyid, b);
            fprintf(stderr, "Signature key id in %s is %s\nbut the key id in the public key is %s\n", path, a, b);
        }
        return 1;
    }

    if (sig.prehashed) {
        uint8_t hash[64];
        hash_file(file, hash);
        e = minisig_verify(&pub, &sig, hash, sizeof hash, allow_legacy);
    } else {
        size_t dlen;
        uint8_t *data = load_file(file, &dlen);
        e = minisig_verify(&pub, &sig, data, dlen, allow_legacy);
        free(data);
    }
    if (e) {
        if (!quiet)
            fprintf(stderr, "%s\n", minisig_error(e));
        return 1;
    }
    FILE *info = output ? stderr : stdout;
    if (quiet == 0)
        fprintf(info, "Signature and comment signature verified\nTrusted comment: %.*s\n", (int)sig.trusted_len,
                sig.trusted);
    else if (quiet == 2)
        fprintf(info, "%.*s\n", (int)sig.trusted_len, sig.trusted);
    free(text);
    if (output)
        copy_to_stdout(file);
    return 0;
}

int main(int argc, char **argv)
{
    char action = 0;
    const char *pk_file = NULL, *pk_b64 = NULL, *sk_file = NULL, *sig_file = NULL;
    const char *untrusted = NULL, *trusted = NULL, *message = NULL;
    int force = 0, unencrypted = 0, legacy = 0, prehashed_only = 0, output = 0, quiet = 0;
    int opt;

    while ((opt = getopt(argc, argv, "GSVRCEHc:flm:op:P:qQs:t:vWx:h")) != -1) {
        switch (opt) {
        case 'G': case 'S': case 'V': case 'R': case 'C':
            if (action)
                usage();
            action = (char)opt;
            break;
        case 'E': break;                    /* Ed25519: the only kind here */
        case 'H': prehashed_only = 1; break;
        case 'c': untrusted = optarg; break;
        case 'f': force = 1; break;
        case 'l': legacy = 1; break;
        case 'm': message = optarg; break;
        case 'o': output = 1; break;
        case 'p': pk_file = optarg; break;
        case 'P': pk_b64 = optarg; break;
        case 'q': quiet = 1; break;
        case 'Q': quiet = 2; break;
        case 's': sk_file = optarg; break;
        case 't': trusted = optarg; break;
        case 'W': unencrypted = 1; break;
        case 'x': sig_file = optarg; break;
        case 'v': puts(VERSION); return 0;
        default: usage();
        }
    }
    if (!pk_file)
        pk_file = "minisign.pub";
    if (!sk_file)
        sk_file = default_seckey();

    switch (action) {
    case 'G':
        return generate(pk_file, sk_file, force, unencrypted);
    case 'R':
        return recreate_pk(pk_file, sk_file, unencrypted);
    case 'C':
        return change_password(sk_file, unencrypted);
    case 'S': {
        if (!message)
            usage();
        /* -m file [file ...]: the files after the options are more of them. */
        int n = 1 + (argc - optind);
        char **files = malloc(sizeof(char *) * (size_t)n);
        files[0] = (char *)message;
        for (int i = optind; i < argc; i++)
            files[1 + i - optind] = argv[i];
        return sign(sk_file, unencrypted, files, n, sig_file, untrusted, trusted, legacy);
    }
    case 'V':
        if (!message)
            usage();
        return verify(pk_file, pk_b64, message, sig_file, quiet, output, !prehashed_only);
    }
    usage();
}
