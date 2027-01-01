/*
 * ffi.c - libffi from C that TinyCC compiles on LeptOS, at boot
 * (launch.list):
 *
 *   tcc -run -lffi ffi.c
 *
 * /usr/include/ffi.h and /lib/libffi.so as any program would use them:
 * a call made from a description (strtol, found with dlsym), and a
 * closure whose function TinyCC compiled into memory, handed to qsort in
 * libc.so. Prints PASS/FAIL lines, then "all checks passed".
 */
#include <dlfcn.h>
#include <ffi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;

static void check(int ok, const char *what)
{
    printf("tccffi: %s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok)
        failures++;
}

/* Called by the closure: compare two ints, ascending. */
static void ascending(ffi_cif *cif, void *ret, void **args, void *user)
{
    const int *a = *(const int **)args[0], *b = *(const int **)args[1];
    (*(int *)user)++;
    *(ffi_arg *)ret = (*a > *b) - (*a < *b);
}

int main(void)
{
    char what[128];
    ffi_cif cif;

    /* long strtol(const char *, char **, int), by name. */
    void *fn = dlsym(RTLD_DEFAULT, "strtol");
    ffi_type *args[] = { &ffi_type_pointer, &ffi_type_pointer, &ffi_type_sint };
    const char *text = "ff";
    char **end = NULL;
    int base = 16;
    void *vals[] = { &text, &end, &base };
    ffi_arg r = 0;
    int ok = fn && ffi_prep_cif(&cif, FFI_DEFAULT_ABI, 3, &ffi_type_slong, args) == FFI_OK;
    if (ok)
        ffi_call(&cif, FFI_FN(fn), &r, vals);
    snprintf(what, sizeof what, "call: strtol(\"ff\", NULL, 16) = %ld", (long)r);
    check(ok && (long)r == 255, what);

    /* qsort with a closure. */
    ffi_type *cargs[] = { &ffi_type_pointer, &ffi_type_pointer };
    int calls = 0, v[] = { 4, 2, 5, 1, 3 };
    void *code = NULL;
    ffi_closure *c = ffi_closure_alloc(sizeof(ffi_closure), &code);
    ok = c && ffi_prep_cif(&cif, FFI_DEFAULT_ABI, 2, &ffi_type_sint, cargs) == FFI_OK &&
         ffi_prep_closure_loc(c, &cif, ascending, &calls, code) == FFI_OK;
    if (ok)
        qsort(v, 5, sizeof(int), (int (*)(const void *, const void *))code);
    snprintf(what, sizeof what, "closure: qsort gave %d %d %d %d %d (%d calls)", v[0], v[1], v[2], v[3], v[4],
             calls);
    check(ok && v[0] == 1 && v[1] == 2 && v[2] == 3 && v[3] == 4 && v[4] == 5 && calls > 0, what);
    ffi_closure_free(c);

    if (!failures)
        printf("tccffi: all checks passed\n");
    return failures ? 1 : 0;
}
