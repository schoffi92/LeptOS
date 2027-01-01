/*
 * leptos_defs.h - functions GCC has built in and TinyCC lacks, declared in
 * every C program: mk/tcc.mk appends this to TinyCC's own predefined text
 * (third_party/tinycc/include/tccdefs.h). leptos_rt.c has them, in libtcc1.a.
 *
 * LeptOS's headers use them (htons and the like in <netinet/in.h>), as do
 * programs that take TinyCC for a GCC because it defines __GNUC__. Without
 * a declaration a 64-bit result would be cut to an int. Unlike with GCC a
 * call is no constant: it cannot initialise a static variable.
 *
 * TinyCC's converter (conftest.c, C2STR) wants one directive or declaration
 * a line, and works out a directive itself unless it is indented.
 * __TCC_PP__ is set when only preprocessing, or assembling.
 */
    #ifndef __TCC_PP__
    unsigned short __builtin_bswap16(unsigned short);
    unsigned int __builtin_bswap32(unsigned int);
    unsigned long long __builtin_bswap64(unsigned long long);
    int __builtin_signbit(double);
    int __builtin_signbitf(float);
    int __builtin_signbitl(long double);
    #endif
