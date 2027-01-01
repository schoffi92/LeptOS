/*
 * greet - a tiny packaged app, used to test the runner (applaunch).
 *
 * It uses the argc/argv calling convention (arg0 = argc, arg1 = argv), prints
 * a line and echoes its arguments, so a test can see that applaunch resolved
 * the manifest's exec and args (including ${pack}) and launched it.
 */

#include "rat.h"

int main(uint64_t arg0, uint64_t arg1)
{
    uint64_t argc = arg0;
    char **argv = (char **)arg1;
    rat_printf("greet: packaged app running (argc=%lu)\n", argc);
    for (uint64_t i = 0; i < argc && argv; i++)
        rat_printf("  argv[%lu] = %s\n", i, argv[i]);
    return 0;
}
