; ---------------------------------------------------------------------------
; Interrupt stubs: CPU exceptions (vectors 0..31), PIC IRQs (32..47), MSIs
; (48..63)
;
; Each stub makes the stack look the same for every vector:
;   [error code or dummy 0] [vector]
; and jumps to isr_common, which saves the general-purpose registers and
; calls isr_handler(frame) in C with a pointer to the saved state.
; ---------------------------------------------------------------------------

section .text
bits 64

extern isr_handler              ; C: void isr_handler(struct interrupt_frame *frame)

%macro GEN_ISR_NOERR 1
global isr_%1
isr_%1:
    push 0
    push %1
    jmp isr_common
%endmacro

%macro GEN_ISR_ERR 1
global isr_%1
isr_%1:
    push %1
    jmp isr_common
%endmacro

; NMI, double fault and machine check can come at any instruction, also
; between an entry from user mode and its swapgs: they find out from the
; GS base itself which one is loaded (isr_paranoid).
%macro GEN_ISR_PARANOID 2
global isr_%1
isr_%1:
%if %2 == 0
    push 0
%endif
    push %1
    jmp isr_paranoid
%endmacro

GEN_ISR_NOERR 0
GEN_ISR_NOERR 1
GEN_ISR_PARANOID 2, 0
GEN_ISR_NOERR 3
GEN_ISR_NOERR 4
GEN_ISR_NOERR 5
GEN_ISR_NOERR 6
GEN_ISR_NOERR 7
GEN_ISR_NOERR 9
GEN_ISR_NOERR 15
GEN_ISR_NOERR 16
GEN_ISR_PARANOID 18, 0
GEN_ISR_NOERR 19
GEN_ISR_NOERR 20
GEN_ISR_NOERR 22
GEN_ISR_NOERR 23
GEN_ISR_NOERR 24
GEN_ISR_NOERR 25
GEN_ISR_NOERR 26
GEN_ISR_NOERR 27
GEN_ISR_NOERR 28
GEN_ISR_NOERR 31

GEN_ISR_PARANOID 8, 1
GEN_ISR_ERR 10
GEN_ISR_ERR 11
GEN_ISR_ERR 12
GEN_ISR_ERR 13
GEN_ISR_ERR 14
GEN_ISR_ERR 17
GEN_ISR_ERR 21
GEN_ISR_ERR 29
GEN_ISR_ERR 30

; Hardware IRQs 0..15, remapped by the PIC to vectors 32..47.
; The CPU never pushes an error code for external interrupts.
GEN_ISR_NOERR 32
GEN_ISR_NOERR 33
GEN_ISR_NOERR 34
GEN_ISR_NOERR 35
GEN_ISR_NOERR 36
GEN_ISR_NOERR 37
GEN_ISR_NOERR 38
GEN_ISR_NOERR 39
GEN_ISR_NOERR 40
GEN_ISR_NOERR 41
GEN_ISR_NOERR 42
GEN_ISR_NOERR 43
GEN_ISR_NOERR 44
GEN_ISR_NOERR 45
GEN_ISR_NOERR 46
GEN_ISR_NOERR 47

; MSI interrupts 16..31 (hardware/irq.h), delivered by the local APIC on
; vectors 48..63. No error code either.
%assign v 48
%rep 16
GEN_ISR_NOERR v
%assign v v+1
%endrep

; Vectors 64..254 (but the syscall's) that nothing uses: a stray interrupt
; (a device sending a vector we never gave it). It comes as vector 64, which
; stands for all of them: isr_handler notes it and returns. (It used to halt
; the machine.)
global isr_unexpected
isr_unexpected:
    push 0
    push 64
    jmp isr_common

; The local APIC's spurious vector (0xFF): an interrupt that went away before
; the CPU took it. Nothing to do, and no EOI: just return.
global isr_spurious
isr_spurious:
    iretq

; System call vector (int 0x80). Not in isr_stub_table: idt_init installs
; it separately, with a gate that ring 3 is allowed to use.
GEN_ISR_NOERR 128

; Between the cores (hardware/smp.h): reschedule, TLB shootdown, and an
; application processor's own tick. idt_init installs them.
GEN_ISR_NOERR 240
GEN_ISR_NOERR 241
GEN_ISR_NOERR 242

%macro PUSH_REGS 0
    push rax
    push rbx
    push rcx
    push rdx
    push rsi
    push rdi
    push rbp
    push r8
    push r9
    push r10
    push r11
    push r12
    push r13
    push r14
    push r15
%endmacro

%macro POP_REGS 0
    pop r15
    pop r14
    pop r13
    pop r12
    pop r11
    pop r10
    pop r9
    pop r8
    pop rbp
    pop rdi
    pop rsi
    pop rdx
    pop rcx
    pop rbx
    pop rax
%endmacro

; Stack on entry (8 bytes each, top = highest address):
;   SS, RSP, RFLAGS, CS, RIP   pushed by the CPU (RSP was 16-aligned first)
;   error code, vector         pushed by the stub
; 7 pushes = 56 bytes, so RSP is 8 mod 16 here. 15 more pushes (120 bytes)
; make it 176 bytes in total: 16-byte aligned for the call, as the ABI wants.
;
; From user mode (the saved CS's low bits are 3), GS holds the program's
; base: swapgs brings in this core's struct cpu (smp.h), and on the way back
; swapgs puts the program's back.
isr_common:
    test qword [rsp + 24], 3    ; the saved CS, above vector, error code, RIP
    jz .from_kernel
    swapgs
.from_kernel:
    PUSH_REGS

    mov rdi, rsp                ; 1st argument: pointer to the saved state
    cld                         ; the C ABI expects DF = 0
    call isr_handler

isr_restore:
    POP_REGS

    add rsp, 16                 ; drop vector and error code
    test qword [rsp + 8], 3     ; back to user mode?
    jz .to_kernel
    swapgs
.to_kernel:
    iretq                       ; RSP now points at the CPU-pushed RIP

; The paranoid way in: the kernel's GS base is a kernel address (its top
; bit set), a program's is not. rbx (kept by the call) says whether to swap
; back.
isr_paranoid:
    PUSH_REGS
    xor ebx, ebx
    mov ecx, 0xC0000101         ; MSR_GS_BASE
    rdmsr
    test edx, edx
    js .gs_kernel
    swapgs
    mov ebx, 1
.gs_kernel:
    mov rdi, rsp
    cld
    call isr_handler
    test ebx, ebx
    jz .no_swap
    swapgs
.no_swap:
    POP_REGS
    add rsp, 16
    iretq

; void isr_return_to_user(struct interrupt_frame *frame)
; A forked child's way into user mode (process.c, fork_entry): the frame
; the parent's system call saved, copied onto the child's kernel stack, is
; popped as if the child had made that call itself. Interrupts stay off
; until iretq loads the saved RFLAGS (with IF set).
global isr_return_to_user
isr_return_to_user:
    cli
    mov ax, 0x18 | 3            ; GDT_USER_DATA with RPL 3, as enter_user_mode
    mov ds, ax
    mov es, ax
    mov rsp, rdi
    jmp isr_restore

; Addresses of the 64 stubs (32 exceptions, 16 PIC IRQs, 16 MSIs), used by
; idt_init().
section .rodata
align 8
global isr_stub_table
isr_stub_table:
%assign i 0
%rep 64
    dq isr_%+i
%assign i i+1
%endrep
