; ---------------------------------------------------------------------------
; crt0 - the first code of every user program ("C runtime zero")
;
; The kernel starts the program here (the ELF entry point) in ring 3 with
;   rsp = top of the user stack (16-byte aligned)
;   rdi, rsi = two arguments from whoever started the program
; Those happen to be exactly where the C calling convention expects the
; first two arguments, so main(arg0, arg1) receives them directly.
; ---------------------------------------------------------------------------

SYS_EXIT equ 0

section .text.start
bits 64

global _start
extern main

_start:
    xor ebp, ebp                ; marks the outermost stack frame for debuggers
    ; Keep argc/argv so rat_getenv can find the environment, which the kernel
    ; lays out just past argv's NULL (envp = argv + argc + 1). rdi/rsi are left
    ; untouched for main.
    mov [rel __rat_argc], rdi
    mov [rel __rat_argv], rsi
    call main                   ; rsp is 16-byte aligned here, as the ABI wants

    ; main returned: its return value becomes the exit code.
    mov rdi, rax
    mov eax, SYS_EXIT
    int 0x80
.hang:
    jmp .hang                   ; exit does not return

section .bss
global __rat_argc
global __rat_argv
__rat_argc: resq 1              ; argc, as main was called with
__rat_argv: resq 1             ; argv (NULL if started without an argument vector)
