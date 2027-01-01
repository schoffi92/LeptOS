/*
 * tls_get_addr.c - __tls_get_addr, for the linker's sake.
 *
 * Library code compiled with -fPIC finds a thread-local by calling
 * __tls_get_addr, so the linker wants the name defined when it links a
 * program against such a library (on other systems ld.so defines it).
 * At run time ld.so binds every reference to its own (ldso.c), which
 * knows where each thread's block is: this one is never called. It is
 * in native programs and in libc.so (src/user/Makefile: LIBC_SRC).
 */

void *__tls_get_addr(void *index);

void *__tls_get_addr(void *index)
{
    (void)index;
    __builtin_trap();                   /* only reached without ld.so: a bug */
}
