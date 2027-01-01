/* libdyn1.so - a library that needs another (libdyn2.so). */

int dyn2_twice(int x);
void dyn_note(int who);

/* A pointer in the library's data: the loader must add the library's base
   to it (R_X86_64_RELATIVE), since only then is the address known. */
static const char *const greeting = "hello from libdyn1";

int dyn1_add(int a, int b)
{
    return dyn2_twice(a + b) / 2;       /* a call into the next library */
}

const char *dyn1_greeting(void)
{
    return greeting;
}

/* The address of a function in another library, as this library sees it. */
void *dyn1_twice_ptr(void)
{
    return (void *)dyn2_twice;
}

__attribute__((constructor)) static void dyn1_init(void)
{
    dyn_note(1);
}
