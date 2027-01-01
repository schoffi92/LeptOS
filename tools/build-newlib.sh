#!/bin/sh
#
# build-newlib.sh - build newlib for RatKernel user programs.
#
#   tools/build-newlib.sh <output sysroot>
#
# Installs headers and libraries into <sysroot>/x86_64-elf/{include,lib}.
#
# newlib expects a cross compiler called x86_64-elf-gcc. We make one from
# the host gcc: -nostdinc makes it forget the host's C library (glibc), so
# it only sees gcc's own headers (stddef.h, stdarg.h, ...) and newlib's.
# The binutils (ar, ld, ...) work for any x86-64 ELF, so they are just
# linked under their cross names. The host gcc's own defaults that do not
# belong in a different operating system are switched off: stack
# protector, Ubuntu's _FORTIFY_SOURCE.
#
# The code is position-independent (-fPIC): the same objects make the
# static libc.a that static programs link and the shared libc.so in /lib
# (docs/shared_libraries.md). In a static program PIC costs next to
# nothing; a shared library must be PIC, since it runs wherever the
# dynamic loader puts it.
#
# Every function and variable gets its own section, so the programs'
# linker (--gc-sections) can leave out the parts of newlib they never use.
#
# Only newlib itself is built, not libgloss: the system call layer
# underneath (read, write, sbrk, ...) is RatKernel's own (src/user/libc).
#
# Threads (docs/threads.md): newlib keeps its per-thread state (errno, the
# strtok and rand state, ...) in a struct _reent per thread, found through
# __getreent() (__DYNAMIC_REENT__; the POSIX layer has it, posix/thread.c),
# and takes its locks (malloc, stdio, atexit, ...) through functions the
# POSIX layer supplies (retargetable locking, posix/lock.c). stdin, stdout
# and stderr are the same streams in every thread (newlib 4.6 always has
# global stdio streams).
# __DYNAMIC_REENT__ also goes into the installed newlib.h, so every program
# compiled against these headers agrees.
#
# The maths (libm): __OBSOLETE_MATH=0 takes newlib's newer exp, exp2, log,
# log2, pow, sin and cos (float and double: ARM's optimized routines, the
# ones glibc has too) instead of the old fdlibm ones, which on x86-64 are
# the default. They are more accurate (exp2f was powf(2, x), off by one
# in the last bit for about 0.7% of numbers) and faster, and they give
# the same results as on Linux: FFmpeg's Opus decoder decodes the test
# clips exactly as it does there (docs/video.md).

#
# read and write return a ssize_t, as POSIX has it; newlib declares them
# with its old int. A program in a language that does not read these headers
# (Rust) takes the whole register, and a failed read's -1 for 4294967295
# bytes. sys/unistd.h is changed, and ssp/unistd.h, which declares read again
# for -D_FORTIFY_SOURCE, in the copy that is built: the same type in stdio.h
# (funopen's functions) stays, so programs already compiled go on working.
#
# mbstowcs and wcstombs without a place to write to tell the length, as POSIX
# has it. newlib does that only when built for several character sets; else it
# answered 0, and a program that asks first (Python) wrote past the end of its
# memory. The rest is made to agree with mbrtowc and wcrtomb: a byte above 127
# is a character from 128 to 255, not a negative one, and a character above
# 255 is an error, not another character. Also changed in the copy.
#
# Device and inode numbers (dev_t, ino_t) have 64 bits, not newlib's 16: two
# files whose numbers differed by 65536 looked like the same one, and cp and
# mv then refused. struct flock's l_pid is a whole pid for the same reason
# (in the place of a short and an unused short, so its size stays). Programs
# compiled before that have another struct stat: they must be built again
# (our Makefile does).
#
# Standard output is line by line on a terminal only, and in blocks into a
# file or a pipe. newlib looks at what it is only if HAVE_FCNTL is set for the
# system (for us it is not, though we have fcntl); else every line was a write,
# and "seq 60000 | sort" took seven seconds.
#
# log2 is the function in libm (one of the newer ones, above): math.h also had
# a macro of that name, log(x) / ln 2, by which log2 of 2^1023 was not 1023.

set -e

SYSROOT=$(realpath -m "$1")
ROOT=$(cd "$(dirname "$0")/.." && pwd)
SRC="$ROOT/third_party/newlib"
WORK="${TMPDIR:-/tmp}/ratkernel-newlib"     # Linux filesystem: fast
TOOLS="$WORK/tools"

rm -rf "$WORK"
mkdir -p "$TOOLS" "$WORK/build"

# 1. The "cross compiler".
GCC_INCLUDE=$(gcc -print-file-name=include)
cat > "$TOOLS/x86_64-elf-gcc" <<EOF
#!/bin/sh
exec gcc -nostdinc -isystem "$GCC_INCLUDE" -fPIC -fno-stack-protector -U_FORTIFY_SOURCE "\$@"
EOF
chmod +x "$TOOLS/x86_64-elf-gcc"
for tool in ar as ld nm ranlib objdump objcopy strip readelf; do
    ln -s "$(command -v $tool)" "$TOOLS/x86_64-elf-$tool"
done
PATH="$TOOLS:$PATH"
export PATH

# 2. A copy of the source on the fast filesystem.
echo "newlib: copying the source"
cp -r "$SRC" "$WORK/src"
UNISTD=$WORK/src/newlib/libc/include/sys/unistd.h
sed -i 's/^_READ_WRITE_RETURN_TYPE \(_\{0,1\}\(read\|write\) (\)/_ssize_t \1/' "$UNISTD"
[ "$(grep -cE '^_ssize_t _?(read|write) \(' "$UNISTD")" = 4 ] ||
    { echo "newlib: read and write are not where they were in $UNISTD" >&2; exit 1; }
SSP=$WORK/src/newlib/libc/include/ssp/unistd.h
sed -i 's/(_READ_WRITE_RETURN_TYPE, read,/(ssize_t, read,/' "$SSP"
grep -q '(ssize_t, read,' "$SSP" || { echo "newlib: read is not where it was in $SSP" >&2; exit 1; }
STDLIB=$WORK/src/newlib/libc/stdlib
sed -i -e 's/^#include <stdlib.h>/&\n#include <string.h>/' \
    -e 's/^  int count = 0;/&\n\n  if (pwcs == NULL)\n    return strlen (s);/' \
    -e 's/(wchar_t) \*s++/(wchar_t) (unsigned char) *s++/' "$STDLIB/mbstowcs.c"
sed -i -e 's/^#include <stdlib.h>/&\n#include <errno.h>/' \
    -e 's/^  int count = 0;/&\n  size_t len = 0;\n\n  for (; (s == NULL || len < n) \&\& pwcs[len] != 0; len++)\n    if ((unsigned int) pwcs[len] > 0xff) {\n      errno = EILSEQ;\n      return (size_t) -1;\n    }\n  if (s == NULL)\n    return len;/' "$STDLIB/wcstombs.c"
grep -q 'return strlen (s)' "$STDLIB/mbstowcs.c" && grep -q '(unsigned char) \*s++' "$STDLIB/mbstowcs.c" &&
    grep -q 'return len;' "$STDLIB/wcstombs.c" ||
    { echo "newlib: mbstowcs or wcstombs is not as it was in $STDLIB" >&2; exit 1; }
TYPES=$WORK/src/newlib/libc/include/sys/_types.h
sed -i -e 's/^typedef short __dev_t;/typedef unsigned long __dev_t;/' \
    -e 's/^typedef unsigned short __ino_t;/typedef unsigned long __ino_t;/' "$TYPES"
[ "$(grep -cE '^typedef unsigned long __(dev|ino)_t;' "$TYPES")" = 3 ] ||
    { echo "newlib: dev_t and ino_t are not as they were in $TYPES" >&2; exit 1; }
FCNTL=$WORK/src/newlib/libc/include/sys/_default_fcntl.h
sed -i -e '/^struct flock {/,/^}/{s/^\tshort\tl_pid;/\tint\tl_pid;/;/^\tshort\tl_xxx;/d}' "$FCNTL"
grep -q "^	int	l_pid;" "$FCNTL" || { echo "newlib: l_pid is not as it was in $FCNTL" >&2; exit 1; }
FINDFP=$WORK/src/newlib/libc/stdio/findfp.c
sed -i 's/^#ifdef HAVE_FCNTL$/#if 1/' "$FINDFP"
[ "$(grep -A1 '^#if 1$' "$FINDFP" | grep -c 'std (ptr, __SWR, 1);')" = 1 ] ||
    { echo "newlib: stdout is not set up as it was in $FINDFP" >&2; exit 1; }
MATH=$WORK/src/newlib/libc/include/math.h
sed -i '/^#define log2(x) (log (x) \/ _M_LN2)$/d' "$MATH"
! grep -q 'define log2(' "$MATH" || { echo "newlib: log2 is not as it was in $MATH" >&2; exit 1; }

# 3. Configure and build only newlib.
cd "$WORK/build"
echo "newlib: configuring (log: $WORK/build/configure.log)"
sh ../src/configure \
    --target=x86_64-elf \
    --prefix="$SYSROOT" \
    --disable-multilib \
    --disable-newlib-supplied-syscalls \
    --enable-newlib-retargetable-locking \
    --enable-newlib-io-long-long \
    --enable-newlib-io-c99-formats \
    MAKEINFO=true \
    CFLAGS_FOR_TARGET="-g -O2 -ffunction-sections -fdata-sections -D__DYNAMIC_REENT__ -D__OBSOLETE_MATH=0" \
    > configure.log 2>&1

echo "newlib: building (a few minutes; log: $WORK/build/build.log)"
make -j"$(nproc)" all-target-newlib > build.log 2>&1
make install-target-newlib > install.log 2>&1

cat >> "$SYSROOT/x86_64-elf/include/newlib.h" <<'EOF'

/* LeptOS: per-thread state through __getreent() (tools/build-newlib.sh). */
#ifndef __DYNAMIC_REENT__
#define __DYNAMIC_REENT__ 1
#endif
EOF

ls -la "$SYSROOT/x86_64-elf/lib/libc.a" "$SYSROOT/x86_64-elf/lib/libm.a"
echo "newlib: installed into $SYSROOT"
