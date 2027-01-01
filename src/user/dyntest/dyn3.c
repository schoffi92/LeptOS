/* libdyn3.so - a library with thread-local variables (docs/threads.md).
   dyntest needs it from the start; dltest dlopens it later, while other
   threads run (ld.so places it in each thread's spare room). */

/* One the program uses directly (its code finds it through a GOT entry
   ld.so fills, R_X86_64_TPOFF64), and the address this library finds for
   it (-fPIC, "general dynamic": __tls_get_addr with DTPMOD64/DTPOFF64). */
__thread int dyn3_tls = 7;
__thread int dyn3_tls_zero;

/* One only this library sees ("local dynamic"). */
static __thread int dyn3_local = 11;

int *dyn3_tls_ptr(void)
{
    return &dyn3_tls;
}

int dyn3_tls_zero_get(void)
{
    return dyn3_tls_zero;
}

int dyn3_local_bump(void)
{
    return ++dyn3_local;
}
