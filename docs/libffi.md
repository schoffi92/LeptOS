# libffi on LeptOS

`/lib/libffi.so` is [libffi](https://sourceware.org/libffi/) 3.8.3
(`third_party/libffi`, unmodified): it calls a C function whose signature
is only known while the program runs, and makes closures, C function
pointers created at run time that hand their arguments to a function of
yours. Interpreters use it to call into C libraries (Python's `ctypes`,
Ruby's `fiddle`), and to give C code callbacks that land in the
interpreter.

    #include <ffi.h>

    ffi_cif cif;
    ffi_type *args[] = { &ffi_type_pointer };
    ffi_prep_cif(&cif, FFI_DEFAULT_ABI, 1, &ffi_type_ulong, args);

    void *strlen_fn = dlsym(RTLD_DEFAULT, "strlen");
    const char *s = "LeptOS";
    void *values[] = { &s };
    ffi_arg n;
    ffi_call(&cif, FFI_FN(strlen_fn), &n, values);     /* n == 6 */

A program built here links it with `APP_LIBS_<app> := $(FFI_LIB)` and
`$(FFI_CFLAGS)` (`src/user/apps/ffitest/app.mk`); on LeptOS, TinyCC finds
the headers in `/usr/include` and the library with `-lffi`:

    tcc -run -lffi /apps/tests/share/tcc/ffi.c

## The build

`src/user/mk/ffi.mk` does what upstream's configure and Makefile do for
x86_64 Linux, with two files of ours:

| File | What |
|---|---|
| `src/user/lib/ffi/fficonfig.h` | the configuration, as configure writes it, less what only upstream's `closures.c` and `tramp.c` use (memfd, `mkostemp`, `/proc/self/maps`) |
| `ffi.h` (generated) | from `include/ffi.h.in` by the substitutions configure makes (`X86_64`, the version, long double on, no Apple trampoline table) |
| `src/user/lib/ffi/leptos_closures.c` | closure memory, in place of upstream's `closures.c` and `tramp.c` (below) |

The sources are upstream's list for the target: `prep_cif.c`, `types.c`,
`raw_api.c`, `java_raw_api.c`, `x86/ffi64.c` with `unix64.S` (the System V
calling convention) and `x86/ffiw64.c` with `win64.S` (Microsoft's x64
convention, `FFI_WIN64`, which x86-64 Linux builds offer too).

## Closures and W^X

A closure's entry point must be code, and its target and data change for
each closure. The old way writes a few instructions into the closure
itself, so the memory must be writable and executable. LeptOS never
allows that: `mmap` and `mprotect` refuse write and execute together.

Upstream's answer, which LeptOS keeps, is **static trampolines**
(`FFI_EXEC_STATIC_TRAMP`). `unix64.S` holds one page of identical
trampolines, `trampoline_code_table`. Each one loads two words from the
same offset one page further on, the closure and its target, and jumps.
So the code never changes; only a page of plain data does:

    page 1 (read+execute)        page 2 (read+write)
    trampoline 0  ------------>  { closure 0, target }
    trampoline 1  ------------>  { closure 1, target }
    ...  (128 of 32 bytes)       ...

On Linux, upstream maps page 1 from libffi's own file, found through
`/proc/self/maps`, above an anonymous page 2. LeptOS has no
`/proc/self/maps`, and its `mmap` of a file is a copy in any case.
`leptos_closures.c` builds the same pair from anonymous memory:

1. `mmap` two pages, read+write.
2. Copy the code table into the first from libffi's own text
   (`ffi_tramp_arch()` in `ffi64.c` says where it is and how big).
3. `mprotect` the first page read+execute. It is never written again.

The copy comes from libffi's read-only code, so it is as trustworthy as
upstream's mapping, and no page is ever writable and executable. A new
pair is made when the 128 trampolines of the others are all in use, and
an empty one is unmapped unless it is the last.

The closure itself (`ffi_closure`: the cif, your function, your data) is
ordinary `malloc` memory. Its `ftramp` field names its trampoline slot.
`ffi_closure_alloc` gives you both pointers: the closure, which you fill
with `ffi_prep_closure_loc`, and the code address you call or hand to C.
`ffi64.c` asks `ffi_tramp_is_present` whether a closure has a slot, and
then sets the slot's parameters instead of writing code. The answer is
yes only when the closure's `ftramp` is one of our slots and that slot
records this closure as its owner. `ftramp` is compared with the slot
arrays before it is ever followed, so a closure whose memory the program
manages itself is told no. It then gets upstream's dynamic trampoline
written into it, and must make that memory executable itself, as on any
W^X system.

The functions are upstream's, with upstream's contracts
(`include/tramp.h`, `include/ffi_common.h`): `ffi_closure_alloc`,
`ffi_closure_free`, `ffi_data_to_code_pointer`, `ffi_tramp_is_present`,
and `ffi_tramp_is_supported`, `_alloc`, `_set_parms`, `_get_addr` and
`_free`.

A spin lock around the tables lets several threads make and free closures.

## Versions

`libffi.so.8` is the soname, as on Linux: libtool's `13:3:5` from
`libtool-version`, so the file is `libffi.so.8.5.3` (`mk/libversions.mk`).

## Tests

In the boot tests (`tests.list`), `ffitest` checks:
- the version;
- a call with three ints;
- ten doubles and eight longs mixed, so some go on the stack;
- `float` and `long double` (x87);
- a small struct in and out by value, in an integer and an SSE register;
- a large struct returned in memory;
- `snprintf` through `ffi_prep_cif_var`;
- `strlen` found with `dlsym` in `libc.so`;
- a closure called as a function pointer, with its user data;
- the closure's code page refusing write+execute, away from its data;
- `qsort` with a closure as the comparator;
- 300 closures at once (three trampoline pages), each called, all freed,
  and made again.

`tcc -run -lffi ffi.c` then does a call and a closure from C that TinyCC
compiled on LeptOS (`docs/tinycc.md`).
