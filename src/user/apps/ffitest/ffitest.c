/*
 * ffitest - boot checks of libffi.so: calling functions described at run
 * time, and closures (function pointers made at run time).
 *
 *   version   ffi_get_version() is the vendored release
 *   call      int(int, int, int)
 *   many      ten doubles and eight longs, mixed: more than the registers
 *             hold, so some go on the stack
 *   float     float and long double (x87) arguments and results
 *   struct    a small struct (one integer and one SSE register) in and
 *             out by value, and a large one (in memory) returned
 *   variadic  snprintf through ffi_prep_cif_var
 *   dlsym     strlen found with dlsym in libc.so, called through libffi
 *   closure   a closure called as a plain C function pointer, with its
 *             user data; and qsort calling one as its comparator
 *   memory    the closure's code is executable and not writable (W^X);
 *             mprotect asking for write+execute there is refused
 *   tables    300 closures at once (more than one page of trampolines),
 *             each called; freed, and made again
 *
 * Prints PASS/FAIL lines.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dlfcn.h>
#include <sys/mman.h>
#include <ffi.h>

static int failures;

static void check(int ok, const char *what)
{
    printf("ffitest: %s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) failures++;
}

/* ---- functions to call ---- */

static int add3(int a, int b, int c)
{
    return a + 10 * b + 100 * c;
}

static double many(double d0, long l0, double d1, long l1, double d2, long l2, double d3, long l3,
                   double d4, long l4, double d5, long l5, double d6, long l6, double d7, long l7,
                   double d8, double d9)
{
    return d0 + d1 + d2 + d3 + d4 + d5 + d6 + d7 + d8 + d9 +
           1000.0 * (double)(l0 + l1 + l2 + l3 + l4 + l5 + l6 + l7);
}

static float fmul(float a, float b)
{
    return a * b;
}

static long double ldadd(long double a, long double b)
{
    return a + b;
}

struct small { int n; double x; };
struct big { long a, b, c; };

static struct small scale(struct small s, int k)
{
    struct small r = { s.n * k, s.x * k };
    return r;
}

static struct big make_big(long a)
{
    struct big r = { a, a * 2, a * 3 };
    return r;
}

/* ---- closures ---- */

/* int f(int a, int b): a * b plus the closure's user data. */
static void mul_plus(ffi_cif *cif, void *ret, void **args, void *user)
{
    (void)cif;
    int a = *(int *)args[0], b = *(int *)args[1];
    *(ffi_arg *)ret = a * b + *(int *)user;
}

/* qsort's comparator, descending. */
static void compare_desc(ffi_cif *cif, void *ret, void **args, void *user)
{
    (void)cif; (void)user;
    const int *a = *(const int **)args[0], *b = *(const int **)args[1];
    *(ffi_arg *)ret = (*a < *b) - (*a > *b);
}

/* int f(void): its user data, an index. */
static void give_index(ffi_cif *cif, void *ret, void **args, void *user)
{
    (void)cif; (void)args;
    *(ffi_arg *)ret = (int)(long)user;
}

#define NCLOSURES 300

static int closures_round(ffi_cif *cif, int round)
{
    static ffi_closure *c[NCLOSURES];
    static int (*fn[NCLOSURES])(void);
    int made = 0, right = 0;
    for (int i = 0; i < NCLOSURES; i++) {
        void *code;
        c[i] = ffi_closure_alloc(sizeof(ffi_closure), &code);
        if (c[i] && ffi_prep_closure_loc(c[i], cif, give_index, (void *)(long)(i + round), code) == FFI_OK) {
            fn[i] = (int (*)(void))code;
            made++;
        } else {
            fn[i] = NULL;
        }
    }
    for (int i = 0; i < NCLOSURES; i++)
        if (fn[i] && fn[i]() == i + round)
            right++;
    for (int i = 0; i < NCLOSURES; i++)
        ffi_closure_free(c[i]);
    return made == NCLOSURES && right == NCLOSURES;
}

int main(void)
{
    char what[256];
    ffi_cif cif;

    snprintf(what, sizeof what, "version: %s (%lu)", ffi_get_version(), ffi_get_version_number());
    check(strcmp(ffi_get_version(), "3.8.3") == 0, what);

    /* int add3(int, int, int) */
    {
        ffi_type *args[] = { &ffi_type_sint, &ffi_type_sint, &ffi_type_sint };
        int a = 1, b = 2, c = 3;
        void *vals[] = { &a, &b, &c };
        ffi_arg r = 0;
        int ok = ffi_prep_cif(&cif, FFI_DEFAULT_ABI, 3, &ffi_type_sint, args) == FFI_OK;
        if (ok) ffi_call(&cif, FFI_FN(add3), &r, vals);
        snprintf(what, sizeof what, "call: add3(1, 2, 3) = %d", (int)r);
        check(ok && (int)r == 321, what);
    }

    /* Ten doubles and eight longs. */
    {
        ffi_type *args[18];
        void *vals[18];
        double d[10];
        long l[8];
        for (int i = 0; i < 8; i++) {
            d[i] = i + 0.5;
            l[i] = i + 1;
            args[2 * i] = &ffi_type_double; vals[2 * i] = &d[i];
            args[2 * i + 1] = &ffi_type_slong; vals[2 * i + 1] = &l[i];
        }
        d[8] = 8.5; d[9] = 9.5;
        args[16] = args[17] = &ffi_type_double;
        vals[16] = &d[8]; vals[17] = &d[9];
        double r = 0;
        int ok = ffi_prep_cif(&cif, FFI_DEFAULT_ABI, 18, &ffi_type_double, args) == FFI_OK;
        if (ok) ffi_call(&cif, FFI_FN(many), &r, vals);
        snprintf(what, sizeof what, "many: 10 doubles + 8 longs = %.1f", r);
        check(ok && r == 36050.0, what);
    }

    /* float and long double */
    {
        ffi_type *fargs[] = { &ffi_type_float, &ffi_type_float };
        float fa = 1.5f, fb = 4.0f, fr = 0;
        void *fvals[] = { &fa, &fb };
        int ok = ffi_prep_cif(&cif, FFI_DEFAULT_ABI, 2, &ffi_type_float, fargs) == FFI_OK;
        if (ok) ffi_call(&cif, FFI_FN(fmul), &fr, fvals);

        ffi_type *largs[] = { &ffi_type_longdouble, &ffi_type_longdouble };
        long double la = 1.25L, lb = 1e-18L, lr = 0;
        void *lvals[] = { &la, &lb };
        int ok2 = ffi_prep_cif(&cif, FFI_DEFAULT_ABI, 2, &ffi_type_longdouble, largs) == FFI_OK;
        if (ok2) ffi_call(&cif, FFI_FN(ldadd), &lr, lvals);
        snprintf(what, sizeof what, "float: 1.5f * 4.0f = %g; 1.25L + 1e-18L keeps the 1e-18: %d", (double)fr,
                 lr - 1.25L > 0);
        check(ok && ok2 && fr == 6.0f && lr == la + lb && lr != 1.25L, what);
    }

    /* Structs by value. */
    {
        ffi_type *small_elems[] = { &ffi_type_sint, &ffi_type_double, NULL };
        ffi_type small_type = { 0, 0, FFI_TYPE_STRUCT, small_elems };
        ffi_type *args[] = { &small_type, &ffi_type_sint };
        struct small s = { 7, 0.25 }, r = { 0, 0 };
        int k = 4;
        void *vals[] = { &s, &k };
        int ok = ffi_prep_cif(&cif, FFI_DEFAULT_ABI, 2, &small_type, args) == FFI_OK;
        if (ok) ffi_call(&cif, FFI_FN(scale), &r, vals);

        ffi_type *big_elems[] = { &ffi_type_slong, &ffi_type_slong, &ffi_type_slong, NULL };
        ffi_type big_type = { 0, 0, FFI_TYPE_STRUCT, big_elems };
        ffi_type *bargs[] = { &ffi_type_slong };
        long a = 11;
        void *bvals[] = { &a };
        struct big b = { 0, 0, 0 };
        int ok2 = ffi_prep_cif(&cif, FFI_DEFAULT_ABI, 1, &big_type, bargs) == FFI_OK;
        if (ok2) ffi_call(&cif, FFI_FN(make_big), &b, bvals);
        snprintf(what, sizeof what, "struct: scale({7, 0.25}, 4) = {%d, %g}; make_big(11) = {%ld, %ld, %ld}",
                 r.n, r.x, b.a, b.b, b.c);
        check(ok && ok2 && r.n == 28 && r.x == 1.0 && b.a == 11 && b.b == 22 && b.c == 33, what);
    }

    /* int snprintf(char *, size_t, const char *, ...) */
    {
        ffi_type *args[] = { &ffi_type_pointer, &ffi_type_ulong, &ffi_type_pointer,
                             &ffi_type_sint, &ffi_type_pointer, &ffi_type_double };
        char buf[64] = "";
        char *bp = buf;
        unsigned long size = sizeof buf;
        const char *fmt = "%d %s %.2f", *word = "rabbits";
        int n = 42;
        double x = 2.5;
        void *vals[] = { &bp, &size, &fmt, &n, &word, &x };
        ffi_arg r = 0;
        int ok = ffi_prep_cif_var(&cif, FFI_DEFAULT_ABI, 3, 6, &ffi_type_sint, args) == FFI_OK;
        if (ok) ffi_call(&cif, FFI_FN(snprintf), &r, vals);
        snprintf(what, sizeof what, "variadic: snprintf gave \"%s\" (%d)", buf, (int)r);
        check(ok && strcmp(buf, "42 rabbits 2.50") == 0 && (int)r == 15, what);
    }

    /* strlen, from libc.so by name. */
    {
        void *libc = dlopen("libc.so.2", RTLD_NOW);
        void *fn = libc ? dlsym(libc, "strlen") : NULL;
        ffi_type *args[] = { &ffi_type_pointer };
        const char *s = "LeptOS";
        void *vals[] = { &s };
        ffi_arg r = 0;
        int ok = fn && ffi_prep_cif(&cif, FFI_DEFAULT_ABI, 1, &ffi_type_ulong, args) == FFI_OK;
        if (ok) ffi_call(&cif, FFI_FN(fn), &r, vals);
        snprintf(what, sizeof what, "dlsym: strlen(\"LeptOS\") through dlsym and libffi = %lu", (unsigned long)r);
        check(ok && r == 6, what);
    }

    /* A closure as a function pointer; qsort with one. */
    {
        ffi_cif ccif;
        ffi_type *args[] = { &ffi_type_sint, &ffi_type_sint };
        static int extra = 5;
        void *code = NULL;
        ffi_closure *c = ffi_closure_alloc(sizeof(ffi_closure), &code);
        int ok = c && ffi_prep_cif(&ccif, FFI_DEFAULT_ABI, 2, &ffi_type_sint, args) == FFI_OK &&
                 ffi_prep_closure_loc(c, &ccif, mul_plus, &extra, code) == FFI_OK;
        int (*f)(int, int) = (int (*)(int, int))code;
        int r = ok ? f(6, 7) : -1;
        snprintf(what, sizeof what, "closure: f(6, 7) = %d (6 * 7 + its data 5)", r);
        check(ok && r == 47, what);

        /* W^X: the code page is read+execute; the closure data is ours to write. */
        void *page = (void *)((unsigned long)code & ~4095ul);
        int wx = ok ? mprotect(page, 4096, PROT_READ | PROT_WRITE | PROT_EXEC) : 0;
        snprintf(what, sizeof what, "memory: closure code %p is apart from its data %p; write+execute refused (%d)",
                 code, (void *)c, wx);
        check(ok && code != (void *)c && wx == -1, what);
        ffi_closure_free(c);

        ffi_type *qargs[] = { &ffi_type_pointer, &ffi_type_pointer };
        int nums[] = { 3, 9, 1, 7, 5, 8, 2 };
        c = ffi_closure_alloc(sizeof(ffi_closure), &code);
        ok = c && ffi_prep_cif(&ccif, FFI_DEFAULT_ABI, 2, &ffi_type_sint, qargs) == FFI_OK &&
             ffi_prep_closure_loc(c, &ccif, compare_desc, NULL, code) == FFI_OK;
        if (ok) qsort(nums, 7, sizeof(int), (int (*)(const void *, const void *))code);
        snprintf(what, sizeof what, "closure: qsort with a closure comparator: %d %d %d %d %d %d %d",
                 nums[0], nums[1], nums[2], nums[3], nums[4], nums[5], nums[6]);
        check(ok && nums[0] == 9 && nums[1] == 8 && nums[3] == 5 && nums[6] == 1, what);
        ffi_closure_free(c);
    }

    /* Many closures at once: several pages of trampolines. */
    {
        ffi_cif ccif;
        int ok = ffi_prep_cif(&ccif, FFI_DEFAULT_ABI, 0, &ffi_type_sint, NULL) == FFI_OK;
        int first = ok && closures_round(&ccif, 0);
        int second = ok && closures_round(&ccif, 1000);
        snprintf(what, sizeof what, "tables: %d closures made, called, freed: %s; again: %s", NCLOSURES,
                 first ? "right" : "wrong", second ? "right" : "wrong");
        check(first && second, what);
    }

    if (failures == 0)
        printf("ffitest: all checks passed\n");
    else
        printf("ffitest: %d check(s) FAILED\n", failures);
    return failures != 0;
}
