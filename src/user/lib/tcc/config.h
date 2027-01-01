/*
 * config.h - TinyCC's configuration for LeptOS: what upstream's configure
 * script writes, written by hand (tcc.h includes it; mk/tcc.mk puts this
 * directory on the include path, and third_party/tinycc has none).
 *
 * TinyCC on LeptOS compiles for LeptOS: x86-64 ELF programs, dynamically
 * linked against /lib/libc.so, started by /lib/ld.so. Its files:
 *
 *   /usr/lib/tcc/include  its own headers (stdarg.h, stddef.h, ...)
 *   /usr/lib/tcc/libtcc1.a  its runtime helpers, linked into programs
 *   /usr/include/leptos   our POSIX headers (before newlib's: some wrap them
 *                         with #include_next)
 *   /usr/include          newlib's C library headers, LeptOS's (gfx.h, rat/)
 *   /usr/lib/crt1.o       a program's start code (crt0_dyn), crti.o, crtn.o
 *   /lib, /usr/lib        the libraries it links against (-lc, -lgfx, ...)
 */
#define TCC_VERSION "0.9.28rc"

#define TCC_TARGET_X86_64 1
#define CONFIG_TCCDIR "/usr/lib/tcc"
#define CONFIG_TCC_SYSINCLUDEPATHS "{B}/include:/usr/include/leptos:/usr/include"
#define CONFIG_TCC_LIBPATHS "{B}:/usr/lib:/lib"
#define CONFIG_TCC_CRTPREFIX "/usr/lib"
#define CONFIG_TCC_ELFINTERP "/lib/ld.so"

/* The predefined macros (include/tccdefs.h) compiled in, as tccdefs_.h
   (mk/tcc.mk makes it with upstream's c2str). */
#define CONFIG_TCC_PREDEFS 1

/* Off: stack backtraces and bounds checking (they need signals and
   ucontext), and the lock that lets threads share libtcc (no pthreads). */
#define CONFIG_TCC_BACKTRACE 0
#define CONFIG_TCC_BCHECK 0
#define CONFIG_TCC_SEMLOCK 0

/* tcc -run: the kernel never lets memory be writable and executable at
   once (W^X). 2: code read+execute, constant data read-only, the rest
   read/write; never all three. */
#define CONFIG_RUNMEM_RO 2
