/*
 * age-keygen - make an age key pair (X25519), or show an identity's
 * recipient. As age's:
 *
 *   age-keygen [-o OUTPUT]
 *   age-keygen -y [-o OUTPUT] [INPUT]
 *
 * A new key is written as age-keygen writes it:
 *   # created: 2026-12-14T18:30:00Z
 *   # public key: age1...
 *   AGE-SECRET-KEY-1...
 * to OUTPUT (made 0600, never overwritten) or the standard output; when
 * that is not a terminal, the public key is also printed to stderr.
 * age 1.4 makes post-quantum keys by default; this one makes X25519 keys,
 * which age 1.4 still reads and writes (its -pq=false). docs/signing.md.
 */
#include <fcntl.h>
#include <getopt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <monocypher.h>
#include "age.h"

static void die(const char *msg, const char *a)
{
    fprintf(stderr, "age-keygen: error: ");
    fprintf(stderr, msg, a);
    fputc('\n', stderr);
    exit(1);
}

static void usage(void)
{
    fprintf(stderr,
            "Usage:\n"
            "    age-keygen [-o OUTPUT]\n"
            "    age-keygen -y [-o OUTPUT] [INPUT]\n"
            "\n"
            "Options:\n"
            "    -o, --output OUTPUT       Write the result to the file at path OUTPUT.\n"
            "    -y                        Convert an identity file to a recipients file.\n"
            "\n"
            "age-keygen generates a new X25519 key pair, and outputs it to standard output\n"
            "or to the OUTPUT file. If the output is not going to a terminal, the public key\n"
            "is printed to standard error. If OUTPUT already exists, it is not overwritten.\n"
            "\n"
            "In -y mode, age-keygen reads an identity file from INPUT or from standard input\n"
            "and writes the corresponding recipient(s) to OUTPUT or to standard output, one\n"
            "per line, with no comments.\n");
    exit(1);
}

static int generate(const char *output)
{
    FILE *out = stdout;
    if (output) {
        int fd = open(output, O_WRONLY | O_CREAT | O_EXCL, 0600);
        if (fd < 0)
            die("failed to create output file %s (it may exist already: it is never overwritten)", output);
        out = fdopen(fd, "w");
    }
    uint8_t sk[AGE_KEY_SIZE], pk[AGE_KEY_SIZE];
    if (getrandom(sk, sizeof sk, 0) != (ssize_t)sizeof sk)
        die("no random numbers%s", "");
    age_identity_to_recipient(sk, pk);
    char id[100], rec[100], when[32];
    age_identity_format(sk, id);
    age_recipient_format(pk, rec);
    crypto_wipe(sk, sizeof sk);
    time_t now = time(NULL);
    strftime(when, sizeof when, "%Y-%m-%dT%H:%M:%SZ", gmtime(&now));
    if (!isatty(fileno(out)))
        fprintf(stderr, "Public key: %s\n", rec);
    fprintf(out, "# created: %s\n# public key: %s\n%s\n", when, rec, id);
    crypto_wipe(id, sizeof id);
    if ((out != stdout && fclose(out) != 0) || (out == stdout && fflush(out) != 0))
        die("failed to write the key%s", "");
    return 0;
}

static int convert(const char *input, const char *output)
{
    FILE *in = input ? fopen(input, "r") : stdin;
    if (!in)
        die("failed to open input file %s", input);
    FILE *out = output ? fopen(output, "w") : stdout;
    if (!out)
        die("failed to open output file %s", output);
    char line[512];
    int n = 0;
    while (fgets(line, sizeof line, in)) {
        line[strcspn(line, "\r\n")] = 0;
        if (!line[0] || line[0] == '#')
            continue;
        uint8_t sk[AGE_KEY_SIZE], pk[AGE_KEY_SIZE];
        if (strncmp(line, "AGE-SECRET-KEY-PQ-", 18) == 0)
            die("post-quantum identities are not supported here%s", "");
        if (age_identity_parse(line, sk) != 0)
            die("not an age identity: \"%.20s...\"", line);
        age_identity_to_recipient(sk, pk);
        crypto_wipe(sk, sizeof sk);
        char rec[100];
        age_recipient_format(pk, rec);
        fprintf(out, "%s\n", rec);
        n++;
    }
    crypto_wipe(line, sizeof line);
    if (!n)
        die("no identities found in the input%s", "");
    if (out != stdout)
        fclose(out);
    return 0;
}

int main(int argc, char **argv)
{
    static const struct option longs[] = {
        { "output", required_argument, 0, 'o' }, { "help", no_argument, 0, 'h' }, { 0, 0, 0, 0 },
    };
    int to_recipient = 0, opt;
    const char *output = NULL;
    while ((opt = getopt_long(argc, argv, "o:yh", longs, NULL)) != -1) {
        switch (opt) {
        case 'o': output = optarg; break;
        case 'y': to_recipient = 1; break;
        default: usage();
        }
    }
    if (to_recipient)
        return convert(optind < argc ? argv[optind] : NULL, output);
    if (optind < argc)
        usage();
    return generate(output);
}
