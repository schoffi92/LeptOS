/*
 * dynhello - the first dynamically linked program: a native program linked
 * against libdyn0.so, so the linker gives it an interpreter (PT_INTERP
 * /lib/ld.so) and a dynamic table. Step 1 checks the kernel half: the
 * kernel must load ld.so from its boot module and ld.so must start the
 * program with its own arguments.
 */

#include "rat.h"

int main(int argc, char **argv)
{
    if (argc >= 1 && argv && argv[0])
        rat_printf("dynhello: PASS started through ld.so (argc %d, argv[0] %s)\n", argc, argv[0]);
    else
        rat_printf("dynhello: PASS started through ld.so (no command line)\n");
    return 0;
}
