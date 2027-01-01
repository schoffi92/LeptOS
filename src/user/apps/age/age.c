/*
 * age - encrypt and decrypt files, compatible with age and rage
 * (https://age-encryption.org) for X25519 keys and passphrases. The
 * options are age's:
 *
 *   age [-e] (-r RECIPIENT | -R FILE)... [-a] [-o OUTPUT] [INPUT]
 *   age [-e] -p [-a] [-o OUTPUT] [INPUT]
 *   age -d [-i FILE]... [-o OUTPUT] [INPUT]
 *
 * Keys come from age-keygen. A passphrase is asked for (twice when
 * encrypting) with getpass(): from the terminal, or a line from the input
 * when that is not one. Encrypting with one uses scrypt with 64 MiB
 * (work factor 16; age's own default is 18, 256 MiB); decrypting takes up
 * to what memory allows. The format is in lib/age.h; docs/signing.md.
 */
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <monocypher.h>
#include "age.h"

#define VERSION "v1.4.0-leptos (X25519, scrypt)"
#define MAX_KEYS 64
#define MAX_SCRYPT_MEMORY (260ul << 20)    /* work factor 18 (age's default): 256 MiB and a little */

static uint8_t recipients[MAX_KEYS][AGE_KEY_SIZE];
static int n_recipients;
static uint8_t identities[MAX_KEYS][AGE_KEY_SIZE];
static int n_identities;

static void die(const char *fmt, const char *a)
{
    fprintf(stderr, "age: error: ");
    fprintf(stderr, fmt, a);
    fputc('\n', stderr);
    exit(1);
}

static void usage(void)
{
    fprintf(stderr,
            "Usage:\n"
            "    age [--encrypt] (-r RECIPIENT | -R PATH)... [--armor] [-o OUTPUT] [INPUT]\n"
            "    age [--encrypt] --passphrase [--armor] [-o OUTPUT] [INPUT]\n"
            "    age --decrypt [-i PATH]... [-o OUTPUT] [INPUT]\n"
            "\n"
            "Options:\n"
            "    -e, --encrypt               Encrypt the input to the output. Default if omitted.\n"
            "    -d, --decrypt               Decrypt the input to the output.\n"
            "    -o, --output OUTPUT         Write the result to the file at path OUTPUT.\n"
            "    -a, --armor                 Encrypt to a PEM encoded format.\n"
            "    -p, --passphrase            Encrypt with a passphrase.\n"
            "    -r, --recipient RECIPIENT   Encrypt to the specified RECIPIENT. Can be repeated.\n"
            "    -R, --recipients-file PATH  Encrypt to recipients listed at PATH. Can be repeated.\n"
            "    -i, --identity PATH         Use the identity file at PATH. Can be repeated.\n"
            "    --version                   Print the version.\n"
            "\n"
            "INPUT defaults to standard input, and OUTPUT defaults to standard output.\n"
            "RECIPIENT is an age public key from age-keygen (\"age1...\"). Recipient files hold\n"
            "one per line; identity files hold secret keys (\"AGE-SECRET-KEY-1...\"), one per\n"
            "line. Empty lines and lines starting with \"#\" are ignored.\n");
    exit(1);
}

static void add_recipient(const char *text)
{
    if (n_recipients == MAX_KEYS)
        die("too many recipients%s", "");
    if (strncmp(text, "age1pq1", 7) == 0)
        die("\"%.20s...\" is a post-quantum key (age 1.4's default), which this age does not support;\n"
            "age: make an X25519 one with age-keygen here, or \"age-keygen -pq=false\" elsewhere", text);
    if (strncmp(text, "ssh-", 4) == 0)
        die("SSH keys as recipients are not supported: %.30s", text);
    if (age_recipient_parse(text, recipients[n_recipients]) != 0)
        die("unknown recipient type: \"%s\"", text);
    n_recipients++;
}

/* Each line of a keys file that is not empty or a comment, to fn. */
static void each_line(const char *path, void (*fn)(const char *line, const char *path))
{
    FILE *f = strcmp(path, "-") == 0 ? stdin : fopen(path, "r");
    if (!f)
        die("cannot open %s", path);
    char line[512];
    int any = 0;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (!line[0] || line[0] == '#')
            continue;
        fn(line, path);
        any = 1;
    }
    crypto_wipe(line, sizeof line);
    if (f != stdin)
        fclose(f);
    if (!any)
        die("no keys found in %s", path);
}

static void recipient_line(const char *line, const char *path)
{
    (void)path;
    add_recipient(line);
}

static void identity_line(const char *line, const char *path)
{
    if (n_identities == MAX_KEYS)
        die("too many identities%s", "");
    if (strncmp(line, "AGE-SECRET-KEY-PQ-", 18) == 0)
        die("%s holds a post-quantum key (age 1.4's default), which this age does not support", path);
    if (strncmp(line, "age-encryption.org/", 19) == 0)
        die("%s is an encrypted identity file, which this age does not support", path);
    if (strncmp(line, "-----BEGIN", 10) == 0)
        die("%s: SSH keys as identities are not supported", path);
    if (age_identity_parse(line, identities[n_identities]) != 0)
        die("%s: not an age identity (AGE-SECRET-KEY-1...)", path);
    n_identities++;
}

static const char *ask_passphrase(void *ctx)
{
    (void)ctx;
    return getpass("Enter passphrase: ");
}

/* -o's file: written beside its place and renamed when all of it is good,
   so a wrong key or a bad input costs nobody the file that was there. */
static char out_tmp[1100], out_path[1024];

static FILE *out_open(const char *output, FILE *in)
{
    struct stat a, b;
    int there = stat(output, &a) == 0;
    if (there && fstat(fileno(in), &b) == 0 && a.st_dev == b.st_dev && a.st_ino == b.st_ino)
        die("input and output file are the same: %s", output);
    if (there && !S_ISREG(a.st_mode)) {         /* a pipe, a device: as it is */
        FILE *f = fopen(output, "wb");
        if (!f)
            die("failed to open output file %s", output);
        return f;
    }
    if (!there || !realpath(output, out_path))  /* (a link: the file it names) */
        snprintf(out_path, sizeof out_path, "%s", output);
    snprintf(out_tmp, sizeof out_tmp, "%s.%ld.new", out_path, (long)getpid());
    int fd = open(out_tmp, O_WRONLY | O_CREAT | O_EXCL, there ? 0600 : 0666);
    FILE *f = fd < 0 ? NULL : fdopen(fd, "wb");
    if (!f) {
        out_tmp[0] = '\0';
        die("failed to open output file %s", output);
    }
    if (there)
        chmod(out_tmp, a.st_mode & 0777);
    return f;
}

/* The end of the output: 0, or -1 with why in err. */
static int out_close(FILE *out, int ok, char err[AGE_ERR_MAX])
{
    int bad = fflush(out) != 0 || ferror(out);
    if (out != stdout)
        bad |= fclose(out) != 0;
    if (out_tmp[0] && (!ok || bad || rename(out_tmp, out_path) != 0)) {
        bad = 1;
        unlink(out_tmp);
    }
    if (ok && bad)
        snprintf(err, AGE_ERR_MAX, "failed to write the output");
    return ok && !bad ? 0 : -1;
}

int main(int argc, char **argv)
{
    static const struct option longs[] = {
        { "encrypt", no_argument, 0, 'e' },          { "decrypt", no_argument, 0, 'd' },
        { "output", required_argument, 0, 'o' },     { "armor", no_argument, 0, 'a' },
        { "passphrase", no_argument, 0, 'p' },       { "recipient", required_argument, 0, 'r' },
        { "recipients-file", required_argument, 0, 'R' }, { "identity", required_argument, 0, 'i' },
        { "version", no_argument, 0, 'V' },          { "help", no_argument, 0, 'h' },
        { 0, 0, 0, 0 },
    };
    int encrypt = 0, decrypt = 0, armor = 0, passphrase = 0, opt;
    const char *output = NULL;
    while ((opt = getopt_long(argc, argv, "edo:apr:R:i:h", longs, NULL)) != -1) {
        switch (opt) {
        case 'e': encrypt = 1; break;
        case 'd': decrypt = 1; break;
        case 'o': output = optarg; break;
        case 'a': armor = 1; break;
        case 'p': passphrase = 1; break;
        case 'r': add_recipient(optarg); break;
        case 'R': each_line(optarg, recipient_line); break;
        case 'i': each_line(optarg, identity_line); break;
        case 'V': puts(VERSION); return 0;
        default: usage();
        }
    }
    if (argc - optind > 1)
        die("too many arguments: \"%s\" (only one INPUT)", argv[optind + 1]);
    const char *input = optind < argc ? argv[optind] : NULL;
    if (encrypt && decrypt)
        die("-e/--encrypt can't be used with -d/--decrypt%s", "");

    FILE *in = stdin;
    if (input && strcmp(input, "-") != 0 && !(in = fopen(input, "rb")))
        die("failed to open input file %s", input);

    char err[AGE_ERR_MAX];
    int r;
    if (decrypt) {
        if (n_recipients || passphrase || armor)
            die("-r, -R, -p and -a can't be used with -d/--decrypt%s", "");
        FILE *out = output ? out_open(output, in) : stdout;
        struct age_decrypt_opts o = { identities, n_identities, ask_passphrase, NULL, MAX_SCRYPT_MEMORY };
        r = age_decrypt(in, out, &o, err);
        r = out_close(out, r == 0, err);
    } else {
        if (n_identities)
            die("-i can't be used when encrypting (here)%s", "");
        if (!n_recipients && !passphrase)
            die("missing recipients: use -r, -R or -p%s", "");
        if (n_recipients && passphrase)
            die("-p/--passphrase can't be combined with -r/-R%s", "");
        if (!armor && !output && isatty(STDOUT_FILENO))
            die("refusing to output binary to the terminal: use -a/--armor or -o%s", "");
        static char pass[256];
        if (passphrase) {
            char *p = getpass("Enter passphrase: ");
            if (!p || !*p)
                die("no passphrase given%s", "");
            snprintf(pass, sizeof pass, "%s", p);
            crypto_wipe(p, strlen(p));
            p = getpass("Confirm passphrase: ");
            if (!p || strcmp(p, pass) != 0)
                die("passphrases didn't match%s", "");
            crypto_wipe(p, strlen(p));
        }
        FILE *out = output ? out_open(output, in) : stdout;
        struct age_encrypt_opts o = { (const uint8_t(*)[AGE_KEY_SIZE])recipients, n_recipients,
                                      passphrase ? pass : NULL, AGE_WORK_FACTOR, armor };
        r = age_encrypt(in, out, &o, err);
        crypto_wipe(pass, sizeof pass);
        r = out_close(out, r == 0, err);
    }
    crypto_wipe(identities, sizeof identities);
    if (r != 0)
        die("%s", err);
    return 0;
}
