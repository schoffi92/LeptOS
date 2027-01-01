/*
 * leptos_tcc.c - libtcc's tcc_new(), for LeptOS.
 *
 * TinyCC predefines __linux__ (and __linux) for every ELF target that is
 * not a BSD (tccpp.c: target_os_defs). LeptOS is not Linux, and newlib's
 * headers notice: <sys/config.h> turns on __DYNAMIC_REENT__ and
 * __LARGE64_FILES for Linux, which change how errno is reached and the
 * layout of FILE: a program compiled so would disagree with /lib/libc.so.
 *
 * TinyCC stays unmodified (third_party/tinycc); mk/tcc.mk compiles it with
 * -Dtcc_new=tcc_new_upstream, and this is the real tcc_new(): upstream's,
 * then "#undef __linux__", "#undef __linux" and "#define __LeptOS__ 1",
 * which TinyCC applies right after its own predefined macros (as it does
 * -U and -D from the command line), before the first line of a program.
 * __unix__ stays: LeptOS is a Unix-like system, and newlib's headers only
 * look at it for 32-bit x86.
 *
 * It also defines the integer type macros GCC predefines (__INT8_TYPE__,
 * __UINT_FAST16_MAX__, ...) and TinyCC does not, with GCC's values for
 * x86-64 (gcc -dM -E). newlib's <machine/_default_types.h> builds
 * __int8_t and friends from them; without them it falls back to
 * comparing SCHAR_MAX and the like from <limits.h>, which fails when
 * <limits.h> is the first header a program includes (it is then only
 * half read): <ffi.h> does that, and <stdio.h> after it would not compile.
 *
 * And __ASMNAME, which newlib's <sys/cdefs.h> defines for GCC only:
 * <libgen.h> does not compile without it, and <string.h> gives
 * strerror_r() by the wrong one of its two names. (__USER_LABEL_PREFIX__,
 * empty on ELF, is what it is made of with GCC.)
 */
#include "libtcc.h"

TCCState *tcc_new_upstream(void);

/* GCC's, for x86-64, that TinyCC lacks (it has __INT32_TYPE__,
 * __INT64_TYPE__, __INTPTR_TYPE__, __UINTPTR_TYPE__, __PTRDIFF_TYPE__). */
static const char *const gcc_types[][2] = {
    { "__INT8_TYPE__", "signed char" },              { "__INT8_MAX__", "0x7f" },
    { "__UINT8_TYPE__", "unsigned char" },           { "__UINT8_MAX__", "0xff" },
    { "__INT16_TYPE__", "short int" },               { "__INT16_MAX__", "0x7fff" },
    { "__UINT16_TYPE__", "short unsigned int" },     { "__UINT16_MAX__", "0xffff" },
                                                     { "__INT32_MAX__", "0x7fffffff" },
    { "__UINT32_TYPE__", "unsigned int" },           { "__UINT32_MAX__", "0xffffffffU" },
                                                     { "__INT64_MAX__", "0x7fffffffffffffffL" },
    { "__UINT64_TYPE__", "long unsigned int" },      { "__UINT64_MAX__", "0xffffffffffffffffUL" },
    { "__INT_LEAST8_TYPE__", "signed char" },        { "__INT_LEAST8_MAX__", "0x7f" },
    { "__UINT_LEAST8_TYPE__", "unsigned char" },     { "__UINT_LEAST8_MAX__", "0xff" },
    { "__INT_LEAST16_TYPE__", "short int" },         { "__INT_LEAST16_MAX__", "0x7fff" },
    { "__UINT_LEAST16_TYPE__", "short unsigned int" }, { "__UINT_LEAST16_MAX__", "0xffff" },
    { "__INT_LEAST32_TYPE__", "int" },               { "__INT_LEAST32_MAX__", "0x7fffffff" },
    { "__UINT_LEAST32_TYPE__", "unsigned int" },     { "__UINT_LEAST32_MAX__", "0xffffffffU" },
    { "__INT_LEAST64_TYPE__", "long int" },          { "__INT_LEAST64_MAX__", "0x7fffffffffffffffL" },
    { "__UINT_LEAST64_TYPE__", "long unsigned int" }, { "__UINT_LEAST64_MAX__", "0xffffffffffffffffUL" },
    { "__INT_FAST8_TYPE__", "signed char" },         { "__INT_FAST8_MAX__", "0x7f" },
    { "__UINT_FAST8_TYPE__", "unsigned char" },      { "__UINT_FAST8_MAX__", "0xff" },
    { "__INT_FAST16_TYPE__", "long int" },           { "__INT_FAST16_MAX__", "0x7fffffffffffffffL" },
    { "__UINT_FAST16_TYPE__", "long unsigned int" }, { "__UINT_FAST16_MAX__", "0xffffffffffffffffUL" },
    { "__INT_FAST32_TYPE__", "long int" },           { "__INT_FAST32_MAX__", "0x7fffffffffffffffL" },
    { "__UINT_FAST32_TYPE__", "long unsigned int" }, { "__UINT_FAST32_MAX__", "0xffffffffffffffffUL" },
    { "__INT_FAST64_TYPE__", "long int" },           { "__INT_FAST64_MAX__", "0x7fffffffffffffffL" },
    { "__UINT_FAST64_TYPE__", "long unsigned int" }, { "__UINT_FAST64_MAX__", "0xffffffffffffffffUL" },
    { "__INTMAX_TYPE__", "long int" },               { "__INTMAX_MAX__", "0x7fffffffffffffffL" },
    { "__UINTMAX_TYPE__", "long unsigned int" },     { "__UINTMAX_MAX__", "0xffffffffffffffffUL" },
                                                     { "__INTPTR_MAX__", "0x7fffffffffffffffL" },
                                                     { "__UINTPTR_MAX__", "0xffffffffffffffffUL" },
                                                     { "__PTRDIFF_MAX__", "0x7fffffffffffffffL" },
                                                     { "__SIZE_MAX__", "0xffffffffffffffffUL" },
    { "__WCHAR_MAX__", "0x7fffffff" },               { "__WCHAR_MIN__", "(-__WCHAR_MAX__ - 1)" },
    { "__WINT_MAX__", "0xffffffffU" },
};

LIBTCCAPI TCCState *tcc_new(void)
{
    TCCState *s = tcc_new_upstream();
    if (s) {
        tcc_undefine_symbol(s, "__linux__");
        tcc_undefine_symbol(s, "__linux");
        tcc_define_symbol(s, "__LeptOS__", "1");
        tcc_define_symbol(s, "__USER_LABEL_PREFIX__", "");
        tcc_define_symbol(s, "__ASMNAME(cname)", "cname");
        for (unsigned i = 0; i < sizeof gcc_types / sizeof gcc_types[0]; i++)
            tcc_define_symbol(s, gcc_types[i][0], gcc_types[i][1]);
    }
    return s;
}
