/* src/user/lib/ffi/fficonfig.h - libffi's configuration for LeptOS.
 *
 * What upstream's configure writes for x86_64 Linux with GCC (checked
 * against libffi 3.8.3's), less what LeptOS does not have: no memfd,
 * mkostemp, /proc/self/maps or symbol versioning. Those only serve
 * upstream's closures.c and tramp.c, which LeptOS replaces with
 * leptos_closures.c (see there and docs/libffi.md).
 *
 * FFI_EXEC_STATIC_TRAMP stays on: closures jump through static
 * trampolines, code that never changes, so no page is ever writable and
 * executable at once (LeptOS refuses that). */
#ifndef LEPTOS_FFICONFIG_H
#define LEPTOS_FFICONFIG_H

#define PACKAGE "libffi"
#define PACKAGE_BUGREPORT "http://github.com/libffi/libffi/issues"
#define PACKAGE_NAME "libffi"
#define PACKAGE_STRING "libffi 3.8.3"
#define PACKAGE_TARNAME "libffi"
#define PACKAGE_URL ""
#define PACKAGE_VERSION "3.8.3"
#define VERSION "3.8.3"

#define FFI_EXEC_STATIC_TRAMP 1
#define EH_FRAME_FLAGS "a"
#define HAVE_AS_CFI_PSEUDO_OP 1
#define HAVE_AS_X86_64_UNWIND_SECTION_TYPE 1
#define HAVE_AS_X86_PCREL 1
#define HAVE_RO_EH_FRAME 1
#define HAVE_HIDDEN_VISIBILITY_ATTRIBUTE 1

#define HAVE_ALLOCA_H 1
#define HAVE_INT128 1
#define HAVE_LONG_DOUBLE 1
#define HAVE_MEMCPY 1
#define HAVE_INTTYPES_H 1
#define HAVE_STDINT_H 1
#define HAVE_STDIO_H 1
#define HAVE_STDLIB_H 1
#define HAVE_STRINGS_H 1
#define HAVE_STRING_H 1
#define HAVE_SYS_STAT_H 1
#define HAVE_SYS_TYPES_H 1
#define HAVE_UNISTD_H 1
#define STDC_HEADERS 1

#define SIZEOF_DOUBLE 8
#define SIZEOF_LONG_DOUBLE 16
#define SIZEOF_SIZE_T 8

/* As configure's template ends. */
#ifdef HAVE_HIDDEN_VISIBILITY_ATTRIBUTE
#ifdef LIBFFI_ASM
#define FFI_HIDDEN(name) .hidden name
#else
#define FFI_HIDDEN __attribute__ ((visibility ("hidden")))
#endif
#else
#ifdef LIBFFI_ASM
#define FFI_HIDDEN(name)
#else
#define FFI_HIDDEN
#endif
#endif

#endif
