/*
 * printf - the shell's printf built-in as a program of its own, for what
 * runs commands without a shell: xargs, find -exec, env (POSIX has both).
 *
 *   printf FORMAT [ARG...]      (see apps/sh/printf_impl.h)
 */

#include "../sh/printf_impl.h"

int main(int argc, char **argv)
{
    return b_printf(argc, argv);
}
