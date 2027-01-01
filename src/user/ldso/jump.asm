; ldso/jump.asm - the dynamic loader's last act: start the program; and
; the catch/throw pair dlopen's errors use.

section .text
bits 64

; void ldso_jump(uint64_t entry, uint64_t arg0, uint64_t arg1,
;                const struct ldso_api *api)                    (no return)
;
; The program's _start gets arg0, arg1 in rdi, rsi, as if the kernel had
; started it, on a 16-byte aligned stack (the loader's own stack: what is
; left of it, the loader is done with), and the loader's services in rdx
; (lib/ldso_api.h; a static program finds 0 there). rcx is cleared.
global ldso_jump
ldso_jump:
    mov rax, rdi
    mov rdi, rsi
    mov rsi, rdx
    mov rdx, rcx
    and rsp, -16
    xor ebp, ebp                ; the outermost frame, for debuggers
    xor ecx, ecx
    jmp rax

; int ldso_catch(uint64_t ctx[8])
; void ldso_throw(uint64_t ctx[8])                              (no return)
;
; setjmp and longjmp, as small as they come: ldso_catch saves the
; registers a call must preserve, the stack pointer and where it returns
; to, and returns 0; ldso_throw puts them back, so that ldso_catch returns
; again, with 1. While dlopen works, fail() throws (to dlopen, which then
; reports the error) instead of ending the program.
global ldso_catch
ldso_catch:
    mov [rdi], rbx
    mov [rdi + 8], rbp
    mov [rdi + 16], r12
    mov [rdi + 24], r13
    mov [rdi + 32], r14
    mov [rdi + 40], r15
    lea rax, [rsp + 8]          ; the stack as the caller had it
    mov [rdi + 48], rax
    mov rax, [rsp]              ; where to return to
    mov [rdi + 56], rax
    xor eax, eax
    ret

global ldso_throw
ldso_throw:
    mov rbx, [rdi]
    mov rbp, [rdi + 8]
    mov r12, [rdi + 16]
    mov r13, [rdi + 24]
    mov r14, [rdi + 32]
    mov r15, [rdi + 40]
    mov rsp, [rdi + 48]
    mov eax, 1
    jmp [rdi + 56]
