; posix/stack.asm - running main on a stack of the app's choosing.
;
; Apart from crt0 so that it can live in the C library: in a static
; program it is linked in with the rest of the POSIX layer, in a dynamic
; one it is part of libc.so. (It uses no absolute addresses, so it works
; in a shared library as it is.)

bits 64

; ---------------------------------------------------------------------------
; long posix_call_on_stack(void *top, long (*fn)(void *), void *arg)
;
; Calls fn(arg) with rsp moved to `top` (16-byte aligned), then comes back
; to the stack we were on. posix_start uses it to run main on a larger
; stack an app asked for (posix_stack_size). rbp keeps our old rsp: fn
; must preserve it (it is callee-saved in the System V ABI).
; ---------------------------------------------------------------------------

section .text
global posix_call_on_stack

posix_call_on_stack:
    push rbp
    mov rbp, rsp                    ; the stack to come back to
    mov rsp, rdi                    ; the new stack; call pushes the return
    mov rax, rsi                    ;   address, so fn starts with rsp = 8
    mov rdi, rdx                    ;   mod 16, as the ABI wants
    call rax
    mov rsp, rbp
    pop rbp
    ret
