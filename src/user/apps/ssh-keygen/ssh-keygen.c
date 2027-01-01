/*
 * ssh-keygen - the parts of OpenSSH's ssh-keygen that signing needs, for
 * Ed25519 keys, with its options and messages:
 *
 *   ssh-keygen [-q] [-t ed25519] [-f file] [-C comment] [-N ""]   a new key pair
 *   ssh-keygen -y [-f file]                    the public key of a private key
 *   ssh-keygen -l [-f file]                    the fingerprint (SHA256:...)
 *   ssh-keygen -Y sign -f key -n namespace [file ...]
 *   ssh-keygen -Y verify -f allowed_signers -I principal -n namespace -s sig < data
 *   ssh-keygen -Y check-novalidate -n namespace -s sig < data
 *   ssh-keygen -Y find-principals -f allowed_signers -s sig
 *
 * Keys and signatures are OpenSSH's own files (lib/sshsig.h): made here,
 * they work with OpenSSH, git and GitHub; theirs work here. Not supported:
 * other key types, passphrase-protected keys (-N with a passphrase),
 * certificates, an agent. git signs in-process with the same code, so it
 * does not run this; docs/signing.md.
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <unistd.h>
#include <monocypher.h>
#include <monocypher-ed25519.h>
#include "sshsig.h"

static int quiet;

static void usage(void)
{
    fprintf(stderr,
            "usage: ssh-keygen [-q] [-t ed25519] [-C comment] [-f output_keyfile] [-N \"\"]\n"
            "       ssh-keygen -y [-f input_keyfile]\n"
            "       ssh-keygen -l [-f input_keyfile]\n"
            "       ssh-keygen -Y find-principals -s signature_file -f allowed_signers_file\n"
            "       ssh-keygen -Y check-novalidate -n namespace -s signature_file\n"
            "       ssh-keygen -Y sign -f key_file -n namespace file ...\n"
            "       ssh-keygen -Y verify -f allowed_signers_file -I signer_identity\n"
            "                  -n namespace -s signature_file\n"
            "(Ed25519 keys only, without a passphrase.)\n");
    exit(1);
}

static void die(const char *fmt, const char *a)
{
    fprintf(stderr, fmt, a);
    fputc('\n', stderr);
    exit(255);
}

static char *read_all(FILE *f, size_t *len)
{
    size_t cap = 65536, n = 0;
    char *b = malloc(cap + 1);
    size_t r;
    while (b && (r = fread(b + n, 1, cap - n, f)) > 0) {
        n += r;
        if (n == cap)
            b = realloc(b, (cap *= 2) + 1);
    }
    if (!b)
        die("out of memory%s", "");
    b[n] = 0;
    *len = n;
    return b;
}

static char *read_file(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        die("%s: No such file or directory", path);
    char *b = read_all(f, len);
    fclose(f);
    return b;
}

static void default_key(char *out, size_t cap)
{
    snprintf(out, cap, "%s/.ssh/id_ed25519", getenv("HOME") ? getenv("HOME") : "");
}

/* A key file: the private key, or (for -l, -y on a .pub) the public one.
   A .pub path given for signing means its private key beside it. */
static void load_key(const char *path, struct ssh_key *k, int need_secret)
{
    char err[SSHSIG_ERR_MAX], priv[1024];
    size_t len;
    struct stat st;
    snprintf(priv, sizeof priv, "%s", path);
    size_t pl = strlen(priv);
    if (need_secret && pl > 4 && strcmp(priv + pl - 4, ".pub") == 0) {
        priv[pl - 4] = 0;           /* git's user.signingkey is often the .pub */
        if (stat(priv, &st) != 0)
            die("%s: a public key; signing needs its private key, and there is no agent here", path);
    }
    char *text = read_file(priv, &len);
    int r = strstr(text, "-----BEGIN") ? ssh_parse_private(text, len, k, err) : ssh_parse_public(text, k, err);
    crypto_wipe(text, len);
    free(text);
    if (r != 0) {
        fprintf(stderr, "%s: %s\n", priv, err);
        exit(255);
    }
    if (need_secret && !k->has_secret)
        die("%s: not a private key", priv);
}

static void write_file(const char *path, const char *text, int mode)
{
    FILE *f = fopen(path, "w");
    if (!f)
        die("Saving key \"%s\" failed", path);
    chmod(path, (mode_t)mode);
    if (fputs(text, f) < 0 || fclose(f) != 0)
        die("Saving key \"%s\" failed", path);
}

/* ---- a new key ---- */

static int generate(const char *file, const char *comment, const char *passphrase)
{
    char path[1024], pubpath[1100], defc[256];
    if (passphrase && *passphrase)
        die("Keys with a passphrase are not supported here: use -N \"\"%s", "");
    if (file)
        snprintf(path, sizeof path, "%s", file);
    else {
        default_key(path, sizeof path);
        char dir[1024];
        snprintf(dir, sizeof dir, "%.*s", (int)(strrchr(path, '/') - path), path);
        if (mkdir(dir, 0700) == 0 && !quiet)
            printf("Created directory '%s'.\n", dir);
    }
    snprintf(pubpath, sizeof pubpath, "%s.pub", path);
    struct stat st;
    if (stat(path, &st) == 0)
        die("%s already exists; not overwriting it (delete it first)", path);
    if (!comment) {
        char host[128];                     /* user@host, as ssh-keygen */
        if (gethostname(host, sizeof host) < 0)
            strcpy(host, "leptos");
        snprintf(defc, sizeof defc, "%s@%s", getenv("USER") ? getenv("USER") : "user", host);
        comment = defc;
    }
    if (!quiet)
        printf("Generating public/private ed25519 key pair.\n");
    struct ssh_key k = { 0 };
    uint8_t seed[32];
    if (getrandom(seed, sizeof seed, 0) != (ssize_t)sizeof seed)
        die("no random numbers%s", "");
    crypto_ed25519_key_pair(k.sk, k.pk, seed);
    k.has_secret = 1;
    snprintf(k.comment, sizeof k.comment, "%s", comment);
    char *priv = ssh_format_private(&k), *pub = ssh_format_public(&k);
    if (!priv || !pub)
        die("out of memory%s", "");
    write_file(path, priv, 0600);
    write_file(pubpath, pub, 0644);
    crypto_wipe(priv, strlen(priv));
    free(priv);
    free(pub);
    crypto_wipe(&k, sizeof k);
    if (!quiet) {
        char fp[64];
        printf("Your identification has been saved in %s\nYour public key has been saved in %s\n"
               "The key fingerprint is:\n",
               path, pubpath);
        struct ssh_key again;
        load_key(pubpath, &again, 0);
        ssh_fingerprint(again.pk, fp);
        printf("%s %s\n", fp, again.comment);
    }
    return 0;
}

/* ---- -Y ---- */

static int sign_files(const char *keyfile, const char *ns, char **files, int n)
{
    struct ssh_key k;
    load_key(keyfile, &k, 1);
    if (n == 0) {                       /* standard input to standard output */
        size_t len;
        char *data = read_all(stdin, &len);
        char *sig = sshsig_sign(&k, ns, data, len);
        fputs(sig, stdout);
        free(sig);
        free(data);
    }
    for (int i = 0; i < n; i++) {
        size_t len;
        char *data = read_file(files[i], &len), path[1100];
        char *sig = sshsig_sign(&k, ns, data, len);
        snprintf(path, sizeof path, "%s.sig", files[i]);
        fprintf(stderr, "Signing file %s\n", files[i]);
        FILE *f = fopen(path, "w");
        if (!f || fputs(sig, f) < 0 || fclose(f) != 0)
            die("Couldn't write signature to %s", path);
        fprintf(stderr, "Write signature to %s\n", path);
        free(sig);
        free(data);
    }
    crypto_wipe(&k, sizeof k);
    return 0;
}

static int verify(const char *allowed, const char *principal, const char *ns, const char *sigfile, int validate)
{
    size_t sl, dl;
    char err[SSHSIG_ERR_MAX], fp[64];
    char *sig = read_file(sigfile, &sl), *data = read_all(stdin, &dl);
    uint8_t pk[32];
    if (sshsig_verify(sig, sl, ns, data, dl, pk, err) != 0) {
        fprintf(stderr, "%s\nCould not verify signature.\n", err);
        return 255;
    }
    ssh_fingerprint(pk, fp);
    if (!validate) {
        printf("Good \"%s\" signature with ED25519 key %s\n", ns, fp);
        return 0;
    }
    char principals[2048];
    int found = ssh_allowed_principals(allowed, pk, ns, principals, sizeof principals);
    if (found < 0)
        die("%s: No such file or directory", allowed);
    if (found == 0 || !ssh_principal_match(principals, principal)) {
        fprintf(stderr, "Could not verify signature.\n");
        return 255;
    }
    printf("Good \"%s\" signature for %s with ED25519 key %s\n", ns, principal, fp);
    return 0;
}

static int find_principals(const char *allowed, const char *sigfile)
{
    size_t sl;
    char err[SSHSIG_ERR_MAX], principals[2048];
    char *sig = read_file(sigfile, &sl);
    uint8_t pk[32];
    if (sshsig_signer(sig, sl, pk, err) != 0)
        die("%s", err);
    /* Any namespace (NULL): it is checked by verify. */
    int found = ssh_allowed_principals(allowed, pk, NULL, principals, sizeof principals);
    if (found < 0)
        die("%s: No such file or directory", allowed);
    if (found == 0) {
        fprintf(stderr, "No principal matched.\n");
        return 1;
    }
    for (char *p = strtok(principals, ","); p; p = strtok(NULL, ","))
        printf("%s\n", p);
    return 0;
}

int main(int argc, char **argv)
{
    const char *file = NULL, *comment = NULL, *passphrase = NULL, *type = "ed25519", *op = NULL;
    const char *ns = NULL, *principal = NULL, *sigfile = NULL;
    int show_pub = 0, fingerprint = 0, opt;
    while ((opt = getopt(argc, argv, "t:f:C:N:qylE:Y:n:I:s:O:b:")) != -1) {
        switch (opt) {
        case 't': type = optarg; break;
        case 'f': file = optarg; break;
        case 'C': comment = optarg; break;
        case 'N': passphrase = optarg; break;
        case 'q': quiet = 1; break;
        case 'y': show_pub = 1; break;
        case 'l': fingerprint = 1; break;
        case 'E':
            if (strcmp(optarg, "sha256") != 0)
                die("only SHA256 fingerprints are supported (-E sha256)%s", "");
            break;
        case 'Y': op = optarg; break;
        case 'n': ns = optarg; break;
        case 'I': principal = optarg; break;
        case 's': sigfile = optarg; break;
        case 'O': break;                /* signing options: none supported, ignored */
        case 'b': break;                /* bits: Ed25519 has one size */
        default: usage();
        }
    }
    if (strcmp(type, "ed25519") != 0)
        die("unknown or unsupported key type \"%s\": only ed25519 is supported here", type);
    char def[1024];
    default_key(def, sizeof def);

    if (op) {
        if (!strcmp(op, "sign")) {
            if (!file || !ns)
                usage();
            return sign_files(file, ns, argv + optind, argc - optind);
        }
        if (!strcmp(op, "verify")) {
            if (!file || !principal || !ns || !sigfile)
                usage();
            return verify(file, principal, ns, sigfile, 1);
        }
        if (!strcmp(op, "check-novalidate")) {
            if (!ns || !sigfile)
                usage();
            return verify(NULL, NULL, ns, sigfile, 0);
        }
        if (!strcmp(op, "find-principals")) {
            if (!file || !sigfile)
                usage();
            return find_principals(file, sigfile);
        }
        die("unsupported operation -Y %s", op);
    }
    if (show_pub || fingerprint) {
        struct ssh_key k;
        load_key(file ? file : def, &k, 0);
        if (show_pub) {
            char *pub = ssh_format_public(&k);
            fputs(pub, stdout);
            free(pub);
        } else {
            char fp[64];
            ssh_fingerprint(k.pk, fp);
            printf("256 %s %s (ED25519)\n", fp, k.comment[0] ? k.comment : "no comment");
        }
        crypto_wipe(&k, sizeof k);
        return 0;
    }
    if (optind < argc)
        usage();
    return generate(file, comment, passphrase);
}
