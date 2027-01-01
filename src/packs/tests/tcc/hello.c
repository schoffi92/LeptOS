/*
 * hello.c - compiled on LeptOS by /bin/tcc, at boot (launch.list), twice:
 *
 *   tcc -o /tmp/tcchello hello.c; /tmp/tcchello compiled
 *       a program file: TinyCC's linker, crt1.o (our start code), ld.so
 *   tcc -run hello.c run
 *       compiled to memory and run inside tcc: dlsym finds libc for it,
 *       mprotect makes its code executable
 *
 * Each check is something a compiler and a C library must agree on:
 * the predefined macros (not Linux), FILE and errno as libc.so has them,
 * constructors, long double and 64-bit conversions (libtcc1.a), a
 * callback from libc into the program, the environment (programs started
 * at boot have no PATH: the test sets a variable of its own). Prints PASS/FAIL
 * lines, then "all checks passed".
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const char *mode = "?";
static int failures;
static int constructed;

__attribute__((constructor)) static void init(void)
{
    constructed = 42;
}

static void check(int ok, const char *what)
{
    printf("tcchello: %s %s (%s)\n", ok ? "PASS" : "FAIL", what, mode);
    if (!ok)
        failures++;
}

static int by_value(const void *a, const void *b)
{
    return *(const int *)a - *(const int *)b;
}

int main(int argc, char **argv)
{
    char line[128], path[64];
    mode = argc > 1 ? argv[1] : "no argument";

#if defined __TINYC__ && defined __LeptOS__ && !defined __linux__ && defined __x86_64__
    check(1, "macros: __TINYC__, __LeptOS__, __x86_64__, no __linux__");
#else
    check(0, "macros: __TINYC__, __LeptOS__, __x86_64__, no __linux__");
#endif
    check(constructed == 42, "a constructor ran before main");

    /* FILE as libc.so lays it out: write, read back. */
    snprintf(path, sizeof path, "/tmp/tcchello-%s.txt", mode);
    FILE *f = fopen(path, "w");
    int wrote = f && fprintf(f, "%s %d %.3f\n", "LeptOS", 2027, 3.14159) > 0;
    if (f)
        fclose(f);
    f = fopen(path, "r");
    int read = f && fgets(line, sizeof line, f) && !strcmp(line, "LeptOS 2027 3.142\n");
    if (f)
        fclose(f);
    unlink(path);
    check(wrote && read, "stdio: fprintf to a file, fgets it back");

    errno = 0;
    f = fopen("/no/such/file", "r");
    check(!f && errno == ENOENT, "errno: ENOENT from a failed fopen");

    /* libtcc1.a: long double, 64-bit to and from floating point. */
    long double third = 1.0L / 3;
    unsigned long long big = 18000000000000000000ull;
    double d = (double)big;
    unsigned long long back = (unsigned long long)d;
    check((int)(third * 3000) == 999 || (int)(third * 3000) == 1000, "long double arithmetic");
    check(back / 1000000000000ull == 18000000ull, "unsigned 64-bit <-> double");

    /* A callback: libc's qsort calls back into the program. */
    int v[] = { 5, 3, 9, 1, 7 };
    qsort(v, 5, sizeof v[0], by_value);
    check(v[0] == 1 && v[2] == 5 && v[4] == 9, "qsort with a callback");

    char *m = malloc(1 << 20);
    check(m != NULL && (memset(m, 7, 1 << 20), m[12345] == 7), "malloc a megabyte");
    free(m);
    setenv("TCCHELLO", mode, 1);
    check(getenv("TCCHELLO") && !strcmp(getenv("TCCHELLO"), mode), "the environment: setenv, getenv");

    if (!failures)
        printf("tcchello: all checks passed (%s)\n", mode);
    return failures ? 1 : 0;
}
