/*
 * tcctest - boot checks of libtcc.so: TinyCC as a library, compiling C to
 * memory inside this program (the way a program can script itself in C).
 *
 *   compile   a function from a string, with a variable of ours added as
 *             a symbol (tcc_add_symbol): called, and it sees our value
 *   libc      a function using <math.h> and <string.h>: TinyCC resolves
 *             sqrt and strlen in libc.so with dlsym, and includes the
 *             headers from /usr/include
 *   callback  compiled code calling a function of ours back
 *   builtins  what GCC has built in and TinyCC gets from us (leptos_defs.h):
 *             htons and friends, 64-bit byte swaps, signbit
 *   run       a whole program with main(), through tcc_run
 *   error     a syntax error: tcc_compile_string fails, and the message
 *             (with the line number) comes to our error function
 *   memory    its code is executable and its data writable, never both:
 *             the page holding the function is read+execute (W^X)
 *
 * Prints PASS/FAIL lines.
 */
#include <stdio.h>
#include <string.h>
#include <libtcc.h>

static int failures;
static char errors[512];

static void check(int ok, const char *what)
{
    printf("tcctest: %s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) failures++;
}

static void on_error(void *opaque, const char *msg)
{
    (void)opaque;
    size_t n = strlen(errors);
    snprintf(errors + n, sizeof errors - n, "%s%s", n ? " | " : "", msg);
}

static int offset = 1000;

static int twice(int x)
{
    return 2 * x;
}

static TCCState *new_state(void)
{
    TCCState *s = tcc_new();
    if (s) {
        tcc_set_error_func(s, NULL, on_error);
        tcc_set_output_type(s, TCC_OUTPUT_MEMORY);
    }
    return s;
}

static const char program[] =
    "#include <math.h>\n"
    "#include <string.h>\n"
    "extern int offset;\n"
    "int twice(int);\n"
    "static int counter;\n"
    "int add(int a, int b) { return a + b + offset; }\n"
    "double hyp(double a, double b) { return sqrt(a * a + b * b); }\n"
    "int length(const char *s) { return (int)strlen(s); }\n"
    "int quad(int x) { counter++; return twice(twice(x)); }\n"
    "int count(void) { return counter; }\n";

int main(void)
{
    char what[600];

    TCCState *s = new_state();
    int ok = s && tcc_add_symbol(s, "offset", &offset) == 0 && tcc_add_symbol(s, "twice", twice) == 0 &&
             tcc_compile_string(s, program) == 0 && tcc_relocate(s) == 0;
    int (*add)(int, int) = ok ? (int (*)(int, int))tcc_get_symbol(s, "add") : NULL;
    snprintf(what, sizeof what, "compile: add(2, 3) with offset %d = %d%s%s", offset, add ? add(2, 3) : -1,
             errors[0] ? "; " : "", errors);
    check(add && add(2, 3) == 1005, what);

    double (*hyp)(double, double) = ok ? (double (*)(double, double))tcc_get_symbol(s, "hyp") : NULL;
    int (*length)(const char *) = ok ? (int (*)(const char *))tcc_get_symbol(s, "length") : NULL;
    snprintf(what, sizeof what, "libc: hyp(3, 4) = %g (sqrt), length(\"LeptOS\") = %d (strlen)",
             hyp ? hyp(3, 4) : -1.0, length ? length("LeptOS") : -1);
    check(hyp && hyp(3, 4) == 5.0 && length && length("LeptOS") == 6, what);

    int (*quad)(int) = ok ? (int (*)(int))tcc_get_symbol(s, "quad") : NULL;
    int (*count)(void) = ok ? (int (*)(void))tcc_get_symbol(s, "count") : NULL;
    int q = quad ? quad(5) + quad(1) : -1;
    snprintf(what, sizeof what, "callback: quad(5) + quad(1) = %d through our twice(); its own counter %d", q,
             count ? count() : -1);
    check(q == 24 && count && count() == 2, what);

    /* W^X: the compiled function's page is executable, so not writable. A
       write would kill us; mprotect asking for write+execute is refused. */
    extern int mprotect(void *, size_t, int);
    void *page = add ? (void *)((unsigned long)add & ~4095ul) : NULL;
    int wx = page ? mprotect(page, 4096, 7) : 0;
    snprintf(what, sizeof what, "memory: the code page %p is executable; write+execute refused (%d)", page, wx);
    check(page && wx == -1, what);
    tcc_delete(s);

    /* The functions GCC has built in. Each wrong answer is a bit. */
    s = new_state();
    errors[0] = 0;
    ok = s && tcc_compile_string(s,
        "#include <arpa/inet.h>\n"
        "#include <math.h>\n"
        "int wrong(unsigned short a, unsigned b, unsigned long c, double d, float f, long double l) {\n"
        "    return (htons(a) != 0x3412) | (ntohl(b) != 0x78563412) << 1 |\n"
        "           (__builtin_bswap64(c) != 0xefcdab8967452301) << 2 |\n"
        "           (__builtin_signbit(d) != 1 || __builtin_signbit(-d)) << 3 |\n"
        "           (__builtin_signbitf(f) != 1 || __builtin_signbitf(-f)) << 4 |\n"
        "           (__builtin_signbitl(l) != 1 || __builtin_signbitl(-l)) << 5 |\n"
        "           (!signbit(d) || !signbit(f) || !signbit(l)) << 6;\n"
        "}\n") == 0 && tcc_relocate(s) == 0;
    int (*wrong)(unsigned short, unsigned, unsigned long, double, float, long double) =
        ok ? (int (*)(unsigned short, unsigned, unsigned long, double, float, long double))tcc_get_symbol(s, "wrong") : NULL;
    int bits = wrong ? wrong(0x1234, 0x12345678, 0x0123456789abcdef, -0.0, -0.0f, -0.0L) : -1;
    snprintf(what, sizeof what, "builtins: byte swaps and signbit, wrong answers %d%s%s", bits, errors[0] ? "; " : "", errors);
    check(bits == 0, what);
    tcc_delete(s);

    /* Strings in parentheses as the first value of an array, as gcc takes
       them: once an error, and in a struct's member an empty string. And
       alloca(0), once NULL. */
    s = new_state();
    errors[0] = 0;
    ok = s && tcc_compile_string(s,
        "#include <alloca.h>\n"
        "#include <string.h>\n"
        "struct name { struct { int n; } head; unsigned char text[6]; };\n"
        "static struct { struct name a, b; } names = { .a = { .text = (\"hello\") }, .b = { { 1 }, ((\"wor\" \"ld\")) } };\n"
        "static char plain[] = (\"plain\"), braces[6] = {(\"brace\")};\n"
        "static char letters[2][2] = { ('a'), 'b', (\"xc\"[1]), (\"d\")[0] };\n"
        "int strings(void) {\n"
        "    char local[] = (\"local\");\n"
        "    return !!memcmp(names.a.text, \"hello\", 6) | !!memcmp(names.b.text, \"world\", 6) << 1 |\n"
        "           (sizeof plain != 6 || strcmp(plain, \"plain\")) << 2 | !!strcmp(braces, \"brace\") << 3 |\n"
        "           !!memcmp(letters, \"abcd\", 4) << 4 | (sizeof local != 6 || strcmp(local, \"local\")) << 5 |\n"
        "           !alloca(0) << 6;\n"
        "}\n") == 0 && tcc_relocate(s) == 0;
    int (*strings)(void) = ok ? (int (*)(void))tcc_get_symbol(s, "strings") : NULL;
    bits = strings ? strings() : -1;
    snprintf(what, sizeof what, "arrays: strings in parentheses, alloca(0), wrong answers %d%s%s", bits, errors[0] ? "; " : "", errors);
    check(bits == 0, what);
    tcc_delete(s);

    /* A program, through tcc_run. */
    s = new_state();
    char *argv[] = { "inner", "41", NULL };
    errors[0] = 0;
    int rc = s && tcc_compile_string(s, "#include <stdlib.h>\n"
                                        "int main(int argc, char **argv) { return argc == 2 ? atoi(argv[1]) + 1 : 0; }\n") == 0
             ? tcc_run(s, 2, argv) : -1;
    snprintf(what, sizeof what, "run: main(\"41\") returned %d%s%s", rc, errors[0] ? "; " : "", errors);
    check(rc == 42, what);
    tcc_delete(s);

    /* An error, reported to us. */
    s = new_state();
    errors[0] = 0;
    rc = s ? tcc_compile_string(s, "#line 1 \"broken.c\"\nint main(void)\n{\n    return 1 +;\n}\n") : 0;
    snprintf(what, sizeof what, "error: compile failed (%d): \"%s\"", rc, errors);
    check(rc == -1 && strstr(errors, "broken.c:3") != NULL, what);
    tcc_delete(s);

    if (!failures) printf("tcctest: all checks passed\n");
    return failures ? 1 : 0;
}
