; ---------------------------------------------------------------------------
; int vmx_enter(uint64_t *regs)
;
; Run the guest of the current VMCS until it stops (hardware/vmx.c). regs:
; its general registers in the processor's order (rsp, slot 4, is in the
; VMCS). 0: it ran and stopped. 1: the processor refused the VMCS itself.
; Called with interrupts off; returns so.
;
; VMLAUNCH takes the guest's rsp, rip, rflags, segments and control registers
; from the VMCS; at a stop the processor puts the host's back, and goes on at
; the address in HOST_RIP. GS (this processor's struct cpu!) is right at once,
; so an NMI there does no harm.
; ---------------------------------------------------------------------------

HOST_RSP equ 0x6C14
HOST_RIP equ 0x6C16

section .text
bits 64

global vmx_enter
vmx_enter:
    push rbx
    push rbp
    push r12
    push r13
    push r14
    push r15
    push rdi                    ; [rsp] regs, at the stop too

    mov eax, HOST_RSP
    vmwrite rax, rsp
    mov eax, HOST_RIP
    lea rcx, [rel .stopped]
    vmwrite rax, rcx

    mov rax, [rdi + 0*8]
    mov rcx, [rdi + 1*8]
    mov rdx, [rdi + 2*8]
    mov rbx, [rdi + 3*8]
    mov rbp, [rdi + 5*8]
    mov rsi, [rdi + 6*8]
    mov r8,  [rdi + 8*8]
    mov r9,  [rdi + 9*8]
    mov r10, [rdi + 10*8]
    mov r11, [rdi + 11*8]
    mov r12, [rdi + 12*8]
    mov r13, [rdi + 13*8]
    mov r14, [rdi + 14*8]
    mov r15, [rdi + 15*8]
    mov rdi, [rdi + 7*8]

    vmlaunch
    mov eax, 1                  ; still here: it did not start
    jmp .out

.stopped:
    push rax
    mov rax, [rsp + 8]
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
    pop rcx
    mov [rax + 0*8], rcx
    xor eax, eax

.out:
    ; Nothing the guest chose stays in a register the kernel might use
    ; before setting it.
    pop rdi
    xor ecx, ecx
    xor edx, edx
    xor esi, esi
    xor edi, edi
    xor r8d, r8d
    xor r9d, r9d
    xor r10d, r10d
    xor r11d, r11d
    pop r15
    pop r14
    pop r13
    pop r12
    pop rbp
    pop rbx
    cld
    ret
