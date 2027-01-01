/*
 * privlib / privescape - programs that need libpriv.so, a library of the
 * tests pack's own (lib/libpriv.so), not one in /lib. privtest runs them.
 *
 * privlib's RUNPATH is $ORIGIN/../lib: from /apps/tests/bin, the pack's
 * lib/. It also dlopens libpriv2.so by its bare name (found the same way,
 * here already loaded). privescape's RUNPATH climbs out of the pack, to
 * /tmp/privlib: ld.so must not look there, so it cannot start.
 */
#include <dlfcn.h>
#include <stdio.h>

int priv_answer(void);

int main(void)
{
    void *h = dlopen("libpriv2.so", RTLD_NOW);
    int (*value)(void) = h ? (int (*)(void))dlsym(h, "priv2_value") : NULL;
    printf("privlib: answer %d, dlopen %d\n", priv_answer(), value ? value() : -1);
    return priv_answer() == 42 && value && value() == 40 ? 0 : 1;
}
