/*
 * leptos_rt.c - the functions leptos_defs.h declares, for libtcc1.a, which
 * TinyCC links into the programs it makes. Compiled by our gcc: C cannot
 * define a __builtin_ function there, so the symbols are named with asm.
 */
#define NAMED(ret, name, params) \
    ret lept_##name params __asm__("__builtin_" #name); \
    ret lept_##name params

NAMED(unsigned short, bswap16, (unsigned short x)) { return __builtin_bswap16(x); }
NAMED(unsigned int, bswap32, (unsigned int x)) { return __builtin_bswap32(x); }
NAMED(unsigned long long, bswap64, (unsigned long long x)) { return __builtin_bswap64(x); }

/* 1 or 0, where GCC promises only "not 0". */
NAMED(int, signbit, (double x)) { return !!__builtin_signbit(x); }
NAMED(int, signbitf, (float x)) { return !!__builtin_signbitf(x); }
NAMED(int, signbitl, (long double x)) { return !!__builtin_signbitl(x); }
