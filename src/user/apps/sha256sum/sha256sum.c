/*
 * sha256sum - the SHA-256 of files, and checking them against a list.
 *
 *   sha256sum file...          <hash>  <name>, a line each (no file or "-":
 *                              standard input)
 *   sha256sum -c list...       each line's file checked: "name: OK" or
 *                              "name: FAILED"; status 1 if any failed
 *
 * As GNU's: also --quiet (-c says only what failed), --status (nothing at
 * all), --strict (a line that is not in the format fails too), -b and -t
 * (accepted: there is no text mode here).
 */

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>

#include "sha256.h"
#include "tool.h"

static int hash_file(const char *path, uint8_t out[SHA256_SIZE])
{
    static uint8_t buf[65536];
    struct sha256 s;
    size_t n;
    FILE *f = tool_open(path);
    if (!f)
        return -1;
    sha256_init(&s);
    errno = 0;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0)
        sha256_update(&s, buf, n);
    int bad = ferror(f);
    if (bad)
        fprintf(stderr, "sha256sum: %s: %s\n", path, strerror(errno));
    tool_close(f);
    sha256_final(&s, out);
    return bad ? -1 : 0;
}

/* "<64 hex digits>  <name>" ('*' before the name: binary); the name, or
   NULL when the line is not one. */
static char *parse(char *line, uint8_t hash[SHA256_SIZE])
{
    for (int i = 0; i < SHA256_SIZE * 2; i++) {
        int c = tolower((unsigned char)line[i]);
        if (!isxdigit(c))
            return NULL;            /* the line's end too */
        int v = c <= '9' ? c - '0' : c - 'a' + 10;
        hash[i / 2] = (uint8_t)(i % 2 ? hash[i / 2] | v : v << 4);
    }
    line += SHA256_SIZE * 2;
    if (line[0] != ' ' || (line[1] != ' ' && line[1] != '*') || !line[2])
        return NULL;
    return line + 2;
}

static int check(const char *list, int quiet, int silent, int strict)
{
    FILE *f = tool_open(list);
    if (!f)
        return 1;
    char *line = NULL;
    size_t cap = 0;
    ssize_t n;
    long good = 0, failed = 0, unread = 0, odd = 0;
    while ((n = tool_getline(&line, &cap, f)) > 0) {
        while (n && (line[n - 1] == '\n' || line[n - 1] == '\r'))
            line[--n] = '\0';
        if (!n || line[0] == '#')
            continue;
        uint8_t want[SHA256_SIZE], got[SHA256_SIZE];
        char *name = parse(line, want);
        if (!name) {
            odd++;
            continue;
        }
        const char *result = "OK";
        if (hash_file(name, got) != 0) {
            unread++;
            result = "FAILED open or read";
        } else if (memcmp(want, got, SHA256_SIZE) != 0) {
            failed++;
            result = "FAILED";
        } else {
            good++;
            if (quiet)
                continue;
        }
        if (!silent)
            printf("%s: %s\n", name, result);
    }
    free(line);
    tool_close(f);
    fflush(stdout);
    if (!good && !failed && !unread) {
        fprintf(stderr, "sha256sum: %s: no properly formatted SHA256 checksum lines found\n", list);
        return 1;
    }
    if (!silent) {
        if (odd)
            fprintf(stderr, "sha256sum: WARNING: %ld line%s improperly formatted\n", odd, odd == 1 ? " is" : "s are");
        if (unread)
            fprintf(stderr, "sha256sum: WARNING: %ld listed file%s could not be read\n", unread, unread == 1 ? "" : "s");
        if (failed)
            fprintf(stderr, "sha256sum: WARNING: %ld computed checksum%s did NOT match\n", failed, failed == 1 ? "" : "s");
    }
    return failed || unread || (strict && odd);
}

int main(int argc, char **argv)
{
    int checking = 0, quiet = 0, silent = 0, strict = 0, nfiles = 0, status = 0, options = 1;
    tool_name = "sha256sum";
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!options || a[0] != '-' || !a[1])
            argv[nfiles++] = argv[i];
        else if (!strcmp(a, "--"))
            options = 0;
        else if (!strcmp(a, "-c") || !strcmp(a, "--check"))
            checking = 1;
        else if (!strcmp(a, "--quiet"))
            quiet = 1;
        else if (!strcmp(a, "--status"))
            silent = 1;
        else if (!strcmp(a, "--strict"))
            strict = 1;
        else if (strcmp(a, "-b") && strcmp(a, "-t") && strcmp(a, "--binary") && strcmp(a, "--text")) {
            fprintf(stderr, "sha256sum: no option '%s' here\n"
                            "usage: sha256sum [-c [--quiet] [--status] [--strict]] [file...]\n", a);
            return 1;
        }
    }
    static char *standard[] = { "-" };
    if (!nfiles) {
        argv = standard;
        nfiles = 1;
    }
    for (int i = 0; i < nfiles; i++) {
        uint8_t h[SHA256_SIZE];
        if (checking) {
            status |= check(argv[i], quiet, silent, strict);
        } else if (hash_file(argv[i], h) != 0) {
            status = 1;
        } else {
            for (int k = 0; k < SHA256_SIZE; k++)
                printf("%02x", h[k]);
            printf("  %s\n", argv[i]);
        }
    }
    if (fflush(stdout) != 0 || ferror(stdout)) {
        fprintf(stderr, "sha256sum: %s\n", strerror(errno));
        return 1;
    }
    return status;
}
