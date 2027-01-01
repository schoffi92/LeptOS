; trampoline.asm - where the other cores start (hardware/smp.c).
;
; A core that gets a Startup IPI (SIPI) with vector V starts in 16-bit real
; mode at physical address V * 4096 (CS = V * 256, IP = 0), with no stack
; and paging off. smp.c copies the bytes between trampoline_start and
; trampoline_end to such a page below 1 MiB, fills in the slots at the end
; (tr_* below: addresses that are known only at run time), and starts the
; cores one at a time. This code takes a core
;   1. from real mode to 32-bit protected mode (its own small GDT),
;   2. to long mode: PAE, CR3 = smp.c's trampoline page tables (the kernel
;      half of the kernel's PML4, and the first 1 GiB mapped at its own
;      address, so this page keeps running when paging goes on), EFER.LME
;      (and NXE: the kernel's pages use the NX bit),
;   3. to the kernel: RSP = its own stack, RDI = its CPU number, a jump to
;      ap_main (smp.c), which loads the kernel's own tables.
;
; It runs at whatever page smp.c chose, so it uses no absolute address: in
; real mode everything is relative to CS; from 32-bit mode on, EBX holds
; the page's physical address; in 64-bit mode, RIP-relative addressing.
; The bytes sit in .rodata: the kernel never runs them where they are.

section .rodata
align 16
bits 16

global trampoline_start, trampoline_end
global tr_gdtr, tr_far32, tr_far64, tr_cr3, tr_efer, tr_stack, tr_cpu, tr_entry
global tr_gdt, tr_32, tr_64

%define OFF(x) ((x) - trampoline_start)

trampoline_start:
    cli
    cld
    mov ax, cs
    mov ds, ax
    xor ebx, ebx
    mov bx, ax
    shl ebx, 4                          ; ebx: this page's physical address

    lgdt [OFF(tr_gdtr)]
    mov eax, cr0
    or eax, 1                           ; CR0.PE
    mov cr0, eax
    o32 jmp far [OFF(tr_far32)]         ; to tr_32, CS = 0x08 (a 16:32 pointer)

bits 32
tr_32:
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov ss, ax
    xor ax, ax
    mov fs, ax
    mov gs, ax

    mov eax, cr4
    or eax, 1 << 5                      ; CR4.PAE
    mov cr4, eax
    mov eax, [ebx + OFF(tr_cr3)]
    mov cr3, eax

    mov ecx, 0xC0000080                 ; IA32_EFER
    rdmsr
    or eax, [ebx + OFF(tr_efer)]        ; LME, and NXE when the kernel uses it
    wrmsr

    mov eax, cr0
    and eax, 0x9FFFFFFF                 ; CD, NW off: an INIT leaves the cache as it was
    or eax, (1 << 31) | (1 << 16) | 1   ; PG, WP, PE
    mov cr0, eax
    jmp far [ebx + OFF(tr_far64)]       ; to tr_64, CS = 0x18 (64-bit)

bits 64
tr_64:
    mov rsp, [rel tr_stack]
    mov rdi, [rel tr_cpu]
    mov rax, [rel tr_entry]
    jmp rax                             ; ap_main(cpu): never returns

; ---- the trampoline's GDT: 32-bit code, data, 64-bit code -------------------
align 8
tr_gdt:
    dq 0
    dq 0x00CF9B000000FFFF               ; 0x08: 32-bit code (accessed preset)
    dq 0x00CF93000000FFFF               ; 0x10: data
    dq 0x00AF9B000000FFFF               ; 0x18: 64-bit code
tr_gdt_end:

; ---- slots smp.c fills in ---------------------------------------------------
tr_gdtr:
    dw tr_gdt_end - tr_gdt - 1
    dd 0                                ; the GDT's physical address
tr_far32:
    dd 0                                ; tr_32's physical address
    dw 0x08
tr_far64:
    dd 0                                ; tr_64's physical address
    dw 0x18
tr_cr3:
    dd 0                                ; the trampoline PML4 (below 4 GiB)
tr_efer:
    dd 0                                ; EFER bits to set
align 8
tr_stack:
    dq 0                                ; the core's stack top
tr_cpu:
    dq 0                                ; its CPU number
tr_entry:
    dq 0                                ; ap_main
trampoline_end:
