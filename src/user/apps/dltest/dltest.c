/*
 * dltest - boot checks of dlopen, dlsym, dlerror (<dlfcn.h>): the
 * dynamic loader loading libraries into a running program.
 *
 *   default   dlsym(RTLD_DEFAULT, "printf") is the program's own printf
 *   deps      libdyn1.so: loaded with libdyn2.so, which it needs; their
 *             constructors ran, libdyn2's first; calls into both; a symbol
 *             of libdyn2 found through libdyn1's handle
 *   again     opening it again: the same handle, no second constructor run
 *   soname    /lib/libz.so (a path) and libz.so.1 (its soname): one library
 *   chain     libimage.so.1, with the three WebP libraries it needs:
 *             image_version()
 *   tls       libdyn3.so, a library with thread-locals, dlopened while
 *             another thread waits: the main thread, that thread and one
 *             made afterwards each have their own copy, starting from the
 *             library's initial values; dlsym of a thread-local gives this
 *             thread's copy
 *   errors    a missing library, a file that is not one, a missing
 *             symbol: the reason in dlerror (once); the program goes on,
 *             and the next dlopen works
 *
 * Prints PASS/FAIL lines.
 */
#include <dlfcn.h>
#include <pthread.h>
#include <semaphore.h>
#include <stdio.h>
#include <string.h>

static int failures;

static void check(int ok, const char *what)
{
    printf("dltest: %s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) failures++;
}

static const char *err(void)
{
    const char *e = dlerror();
    return e ? e : "(no error)";
}

/* ---- thread-locals in a dlopened library ---------------------------------- */

static int *(*tls_ptr)(void);
static int (*tls_zero)(void);
static int (*local_bump)(void);
static sem_t go;

struct seen {
    int *addr;
    int value, zero, bump;
};

/* What a thread finds in libdyn3's thread-locals: its own copies. */
static void look(struct seen *s)
{
    s->addr = tls_ptr();
    s->value = *s->addr;
    s->zero = tls_zero();
    s->bump = local_bump();
}

static void *early_thread(void *arg)     /* made before the dlopen */
{
    sem_wait(&go);
    look(arg);
    return NULL;
}

static void *late_thread(void *arg)      /* made after it */
{
    look(arg);
    return NULL;
}

static void test_tls(void)
{
    char what[256];
    struct seen early = { 0 }, late = { 0 }, mine = { 0 };
    pthread_t te, tl;
    sem_init(&go, 0, 0);
    int started = pthread_create(&te, NULL, early_thread, &early) == 0;

    void *h = dlopen("libdyn3.so", RTLD_NOW);
    snprintf(what, sizeof what, "tls: libdyn3.so (thread-locals) %s", h ? "dlopened" : err());
    check(h != NULL, what);
    if (!h) {
        sem_post(&go);
        if (started)
            pthread_join(te, NULL);
        return;
    }
    tls_ptr = (int *(*)(void))dlsym(h, "dyn3_tls_ptr");
    tls_zero = (int (*)(void))dlsym(h, "dyn3_tls_zero_get");
    local_bump = (int (*)(void))dlsym(h, "dyn3_local_bump");
    if (!tls_ptr || !tls_zero || !local_bump) {
        check(0, "tls: libdyn3's functions");
        sem_post(&go);
        if (started)
            pthread_join(te, NULL);
        return;
    }

    look(&mine);
    snprintf(what, sizeof what, "tls: this thread: dyn3_tls %d, dyn3_tls_zero %d, dyn3_local %d",
             mine.value, mine.zero, mine.bump);
    check(mine.value == 7 && mine.zero == 0 && mine.bump == 12, what);
    *mine.addr = 100;                   /* other threads must not see this */
    check(dlsym(h, "dyn3_tls") == (void *)mine.addr, "tls: dlsym(\"dyn3_tls\") is this thread's copy");

    sem_post(&go);
    if (started)
        pthread_join(te, NULL);
    snprintf(what, sizeof what, "tls: a thread made before the dlopen: %d, %d, %d, its own copy",
             early.value, early.zero, early.bump);
    check(started && early.value == 7 && early.zero == 0 && early.bump == 12 && early.addr &&
          early.addr != mine.addr, what);

    int ok = pthread_create(&tl, NULL, late_thread, &late) == 0;
    if (ok)
        pthread_join(tl, NULL);
    snprintf(what, sizeof what, "tls: a thread made after it: %d, %d, %d, its own copy",
             late.value, late.zero, late.bump);
    check(ok && late.value == 7 && late.zero == 0 && late.bump == 12 && late.addr &&
          late.addr != mine.addr && late.addr != early.addr, what);
    check(*tls_ptr() == 100 && local_bump() == 13, "tls: this thread's copies kept their values");
}

int main(void)
{
    char what[256];

    void *p = dlsym(RTLD_DEFAULT, "printf");
    snprintf(what, sizeof what, "default: dlsym(RTLD_DEFAULT, \"printf\") %s", p == (void *)printf ? "is printf" : "is not printf");
    check(p == (void *)printf, what);

    /* libdyn1.so needs libdyn2.so; their constructors note their order. */
    void *h1 = dlopen("libdyn1.so", RTLD_NOW);
    int (*add)(int, int) = h1 ? (int (*)(int, int))dlsym(h1, "dyn1_add") : NULL;
    const char *(*greet)(void) = h1 ? (const char *(*)(void))dlsym(h1, "dyn1_greeting") : NULL;
    int (*twice)(int) = h1 ? (int (*)(int))dlsym(h1, "dyn2_twice") : NULL;     /* through its dependency */
    int *order = (int *)dlsym(RTLD_DEFAULT, "dyn_init_order");
    int *count = (int *)dlsym(RTLD_DEFAULT, "dyn_init_count");
    int ok = add && greet && twice && order && count;
    snprintf(what, sizeof what, "deps: libdyn1.so %s; dyn1_add(2, 3) = %d, \"%s\", dyn2_twice(21) = %d, constructors %d: %d then %d",
             h1 ? "loaded" : err(), ok ? add(2, 3) : -1, ok ? greet() : "?", ok ? twice(21) : -1,
             ok ? *count : -1, ok ? order[0] : -1, ok ? order[1] : -1);
    check(ok && add(2, 3) == 5 && !strcmp(greet(), "hello from libdyn1") && twice(21) == 42 && *count == 2 &&
          order[0] == 2 && order[1] == 1, what);

    void *again = dlopen("libdyn1.so", RTLD_NOW);
    snprintf(what, sizeof what, "again: the same handle %s, constructors still %d", again == h1 ? "yes" : "no", count ? *count : -1);
    check(again == h1 && count && *count == 2, what);

    void *z1 = dlopen("/lib/libz.so", RTLD_NOW);
    void *z2 = dlopen("libz.so.1", RTLD_NOW);
    const char *(*zver)(void) = z1 ? (const char *(*)(void))dlsym(z1, "zlibVersion") : NULL;
    snprintf(what, sizeof what, "soname: /lib/libz.so %s, libz.so.1 %s, zlibVersion() = %s", z1 ? "loaded" : err(),
             z2 == z1 ? "the same" : "different", zver ? zver() : "?");
    check(z1 && z2 == z1 && zver && !strncmp(zver(), "1.", 2), what);

    void *im = dlopen("libimage.so.1", RTLD_NOW);
    const char *(*iver)(void) = im ? (const char *(*)(void))dlsym(im, "image_version") : NULL;
    void *webp = dlsym(RTLD_DEFAULT, "WebPGetDecoderVersion");
    snprintf(what, sizeof what, "chain: libimage.so.1 %s: \"%s\"; libwebp's symbols %s", im ? "loaded" : err(),
             iver ? iver() : "?", webp ? "found" : "missing");
    check(iver && !strncmp(iver(), "image 1.", 8) && webp, what);

    test_tls();

    void *bad = dlopen("libnosuch.so", RTLD_NOW);
    char e1[200];
    snprintf(e1, sizeof e1, "%s", err());
    const char *e2 = dlerror();
    snprintf(what, sizeof what, "errors: libnosuch.so: \"%s\", then dlerror() %s", e1, e2 ? "again" : "NULL");
    check(!bad && strstr(e1, "/lib/libnosuch.so") && !e2, what);

    bad = dlopen("/etc/os-release", RTLD_NOW);
    snprintf(what, sizeof what, "errors: /etc/os-release: \"%s\"", err());
    check(!bad && strstr(what, "not an x86-64 shared library"), what);

    void *nosym = h1 ? dlsym(h1, "no_such_function") : (void *)1;
    snprintf(what, sizeof what, "errors: dlsym(libdyn1, \"no_such_function\"): \"%s\"", err());
    check(!nosym && strstr(what, "undefined symbol no_such_function"), what);

    void *by_path = dlopen("/lib/libdyn1.so", RTLD_NOW);
    snprintf(what, sizeof what, "by its path: /lib/libdyn1.so is the one loaded by name (%s)",
             by_path ? "loaded" : err());
    check(h1 && by_path == h1, what);

    void *h0 = dlopen("libdyn0.so", RTLD_LAZY);
    int (*answer)(void) = h0 ? (int (*)(void))dlsym(h0, "dyn0_answer") : NULL;
    snprintf(what, sizeof what, "errors: afterwards libdyn0.so %s, dyn0_answer() = %d; dlclose %d", h0 ? "loads" : err(),
             answer ? answer() : -1, dlclose(h0));
    check(answer && answer() == 42, what);

    if (!failures) printf("dltest: all checks passed\n");
    return failures ? 1 : 0;
}
