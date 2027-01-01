; ---------------------------------------------------------------------------
; crt0 for dynamically linked POSIX programs (docs/shared_libraries.md)
;
; As crt0.asm, but the POSIX layer is in libc.so, which cannot see this
; program's constructor and destructor lists: the linker's
; __init_array_start and friends in libc.so are libc's own (the dynamic
; loader has already run those). So this start code, linked into the
; program, passes the program's own lists along:
;
;   posix_start_dyn(argc, argv, init_start, init_end, fini_start, fini_end,
;                   ldso_api)
;
; rdi and rsi are what the kernel (through ld.so) gave, untouched; rdx is
; the dynamic loader's services (lib/ldso_api.h), for dlopen: the seventh
; argument, on the stack.
; ---------------------------------------------------------------------------

; "exec": NASM makes a section with a name of its own non-executable data
; unless told. GNU ld puts .text.start with the code anyway (by its name, in
; user.ld); TinyCC, which links this file as crt1.o, goes by the flags.
section .text.start progbits alloc exec nowrite align=16
bits 64

global _start
extern posix_start_dyn
extern __init_array_start, __init_array_end, __fini_array_start, __fini_array_end

_start:
    xor ebp, ebp                    ; outermost frame
    sub rsp, 8                      ; keep the stack 16-byte aligned at the call
    push rdx                        ; the 7th argument: ldso_api
    lea rdx, [rel __init_array_start]
    lea rcx, [rel __init_array_end]
    lea r8, [rel __fini_array_start]
    lea r9, [rel __fini_array_end]
    call posix_start_dyn wrt ..plt  ; never returns
.hang:
    jmp .hang
