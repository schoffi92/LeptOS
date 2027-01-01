; ---------------------------------------------------------------------------
; void svm_enter(uint64_t vmcb, uint64_t *regs, uint64_t host)
;
; Run a guest until it stops (hardware/svm.c). vmcb and host are physical
; addresses of a VMCB: the guest's, and a page where this processor keeps the
; host's half of what VMSAVE saves. regs: the guest's general registers in
; the processor's order (rax and rsp, slots 0 and 4, are in the VMCB).
; Called with interrupts off; returns so.
;
; VMRUN swaps rax, rsp, rip, rflags, the control registers and CS, SS, DS, ES
; itself. FS, GS (this processor's struct cpu!), TR, LDTR and the system call
; MSRs are ours to swap, with VMSAVE and VMLOAD. Until the host's are back
; nothing may interrupt, not even an NMI: the global interrupt flag is off.
; The sti only says that an interrupt for the host is to stop the guest
; (V_INTR_MASKING): with the flag off none comes here.
; ---------------------------------------------------------------------------

section .text
bits 64

global svm_enter
svm_enter:
    push rbx
    push rbp
    push r12
    push r13
    push r14
    push r15
    push rdx                    ; [rsp + 8]  host
    push rsi                    ; [rsp]      regs

    clgi
    mov rax, rdx
    vmsave
    mov rax, rdi
    vmload

    mov rcx, [rsi + 1*8]
    mov rdx, [rsi + 2*8]
    mov rbx, [rsi + 3*8]
    mov rbp, [rsi + 5*8]
    mov rdi, [rsi + 7*8]
    mov r8,  [rsi + 8*8]
    mov r9,  [rsi + 9*8]
    mov r10, [rsi + 10*8]
    mov r11, [rsi + 11*8]
    mov r12, [rsi + 12*8]
    mov r13, [rsi + 13*8]
    mov r14, [rsi + 14*8]
    mov r15, [rsi + 15*8]
    mov rsi, [rsi + 6*8]

    sti
    vmrun                       ; rax: the VMCB, before and after
    cli

    vmsave
    mov rax, [rsp + 8]
    vmload

    mov rax, [rsp]
    mov [rax + 1*8], rcx
    mov [rax + 2*8], rdx
    mov [rax + 3*8], rbx
    mov [rax + 5*8], rbp
    mov [rax + 6*8], rsi
    mov [rax + 7*8], rdi
    mov [rax + 8*8], r8
    mov [rax + 9*8], r9
    mov [rax + 10*8], r10
    mov [rax + 11*8], r11
    mov [rax + 12*8], r12
    mov [rax + 13*8], r13
    mov [rax + 14*8], r14
    mov [rax + 15*8], r15

    ; Nothing the guest chose stays in a register the kernel might use
    ; before setting it.
    xor ecx, ecx
    xor edx, edx
    xor esi, esi
    xor edi, edi
    xor r8d, r8d
    xor r9d, r9d
    xor r10d, r10d
    xor r11d, r11d

    pop rsi
    pop rdx
    pop r15
    pop r14
    pop r13
    pop r12
    pop rbp
    pop rbx
    cld
    stgi
    ret
