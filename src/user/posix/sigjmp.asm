; posix/sigjmp.asm - setjmp and longjmp (ISO C, 7.6), sigsetjmp and
; siglongjmp (POSIX.1-1990, 8.3.1).
;
; setjmp and longjmp replace newlib's x86-64 ones, which keep the same
; buffer but return 0 from setjmp when longjmp is given 0: ISO C says that
; return is 1. Defined here, they keep newlib's member out of both the
; static C library and libc.so (tools/shlib-archives.sh drops a member
; whose names the POSIX layer defines).
;
; sigsetjmp and siglongjmp are setjmp/longjmp that also save and restore
; the signal mask. They must be written in assembly, not C: sigsetjmp has
; to return twice, and the second return comes back through setjmp's saved
; stack pointer and return address. A C function that called setjmp would
; save *its own* frame, which is gone once it returns. The trick: do our
; extra work, then jump (not call) to setjmp, so setjmp sees our caller's
; return address on the stack, exactly as if the caller had called it.
;
; Like stack.asm it serves the static C library and libc.so with one
; object: its own labels it reaches with relative jumps, sigprocmask only
; through the PLT (`call sigprocmask wrt ..plt`), which the linker resolves
; directly in a static program.
;
; The buffer (posix/include/setjmp.h), 8-byte words:
;   [env +  0 .. 63]  jmp_buf: setjmp/longjmp (below) own these
;   [env + 64]        saved: nonzero if sigsetjmp saved the mask
;   [env + 72]        mask: the signal mask (a sigset_t, one word)
;
; System V calling convention reminders:
;   arguments in rdi, rsi, rdx, rcx; rdi, rsi, rdx, rcx, rax, r8-r11 may
;   be clobbered by a call; at a `call` instruction rsp must be a multiple
;   of 16 (so on entry to a function, rsp = 8 mod 16: the return address).
;   int sigprocmask(int how, const sigset_t *set, sigset_t *old);
;   SIG_SETMASK = 0 (newlib's value).

bits 64

%define SIGJMP_SAVED 64
%define SIGJMP_MASK  72
%define SIG_SETMASK  0

section .text
global setjmp
global longjmp
global sigsetjmp
global siglongjmp
extern sigprocmask

; ---------------------------------------------------------------------------
; int setjmp(jmp_buf env)                                       env in rdi
;
; Saves what a function call must keep (rbx, rbp, r12-r15), the stack
; pointer as it will be after our return (rsp + 8) and the return address.
; ---------------------------------------------------------------------------
setjmp:
    mov [rdi +  0], rbx
    mov [rdi +  8], rbp
    mov [rdi + 16], r12
    mov [rdi + 24], r13
    mov [rdi + 32], r14
    mov [rdi + 40], r15
    lea rax, [rsp + 8]
    mov [rdi + 48], rax
    mov rax, [rsp]
    mov [rdi + 56], rax
    xor eax, eax
    ret

; ---------------------------------------------------------------------------
; void longjmp(jmp_buf env, int val)                env in rdi, val in esi
;
; Back to where setjmp was called, which returns val there (1 for 0).
; ---------------------------------------------------------------------------
longjmp:
    mov eax, esi
    test eax, eax
    jnz .val
    mov eax, 1
.val:
    mov rbx, [rdi +  0]
    mov rbp, [rdi +  8]
    mov r12, [rdi + 16]
    mov r13, [rdi + 24]
    mov r14, [rdi + 32]
    mov r15, [rdi + 40]
    mov rsp, [rdi + 48]
    jmp [rdi + 56]

; ---------------------------------------------------------------------------
; int sigsetjmp(sigjmp_buf env, int savemask)      env in rdi, savemask in esi
;
; Records savemask; if it is nonzero, sigprocmask(SIG_SETMASK, NULL,
; &env->mask) copies the current mask into the buffer. Then on to setjmp
; with the stack as on entry, so it saves our caller's frame. Three pushes
; around the call: rsp is a multiple of 16 there.
; ---------------------------------------------------------------------------
sigsetjmp:
    movsxd rax, esi
    mov [rdi + SIGJMP_SAVED], rax
    test esi,esi
    jz .savemask_is_zero

    push rax
    mov rax,rdi
    push rdi
    push rsi

    lea rdx, [rax + SIGJMP_MASK]
    xor rsi,rsi
    xor rdi,rdi
    call sigprocmask  wrt ..plt

    pop rsi
    pop rdi
    pop rax

.savemask_is_zero:
    jmp setjmp

; ---------------------------------------------------------------------------
; void siglongjmp(sigjmp_buf env, int val)          env in rdi, val in esi
;
; If sigsetjmp saved the mask, sigprocmask(SIG_SETMASK, &env->mask, NULL)
; puts it back; then longjmp, which turns val 0 into 1. Three pushes
; around the call, as above.
; ---------------------------------------------------------------------------
siglongjmp:
    push rax
    mov rax, [rdi + SIGJMP_SAVED]
    test rax,rax
    jz .saved_is_zero

    mov rax,rdi
    push rdi
    push rsi

    xor rdx,rdx
    lea rsi, [rax + SIGJMP_MASK]
    xor rdi,rdi
    call sigprocmask  wrt ..plt

    pop rsi
    pop rdi

.saved_is_zero:
    pop rax
    jmp longjmp
