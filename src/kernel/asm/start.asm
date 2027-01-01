; start.asm - Multiboot2 entry point for the lept kernel.
;
; GRUB loads us in 32-bit protected mode with paging off:
;   eax = Multiboot2 magic (0x36D76289)
;   ebx = physical address of the Multiboot2 information structure
;
; The kernel is linked to run in the higher half, at KERNEL_VMA + its
; link address (2 MiB, so it runs at 0xFFFFFFFF80200000). It is
; relocatable: the header below lets GRUB load it at any 2 MiB boundary
; from 2 MiB to 3 GiB, where the firmware left room. How far it was moved
; (the "delta", a multiple of 2 MiB, 0 when it was not) is kept in ebp
; here and in kernel_phys_offset for the C code. This file:
;   1. runs at physical addresses (section .boot, linked at 2 MiB, run at
;      2 MiB + delta): finds the delta, checks the CPU, builds page tables
;      that map physical memory twice, identity (so this code keeps running
;      after paging is turned on) and at KERNEL_VMA (where the rest of the
;      kernel is linked; it maps KERNEL_VMA + x to delta + x),
;   2. enables long mode,
;   3. jumps to the higher half and calls kernel_main(magic, mbi).
;
; Every address this code uses is a link address, so it adds ebp: the
; code itself is position independent.

MB2_MAGIC        equ 0xE85250D6
MB2_ARCH_I386    equ 0
MB2_BOOT_MAGIC   equ 0x36D76289

KERNEL_VMA       equ 0xFFFFFFFF80000000
LINK_BASE        equ 0x200000           ; linker.ld: where .boot is linked

MB2_TAG_LOAD_BASE equ 21                ; boot information: where GRUB put us

; Where GRUB should put the image (relocatable header tag): 1 = as low as
; it can (the 2 MiB it is linked at, on most machines), 2 = as high as it
; can. `make KERNEL_LOAD=high` builds the second, to test the relocation.
%ifndef RELOC_PREFERENCE
%define RELOC_PREFERENCE 1
%endif

; Physical address of a higher-half symbol, for code that runs before
; paging (or before the jump to the higher half).
%define V2P(addr) ((addr) - KERNEL_VMA)

PAGE_PRESENT     equ 1 << 0
PAGE_WRITE       equ 1 << 1
PAGE_HUGE        equ 1 << 7

KERNEL_STACK_SIZE equ 16 * 1024

CODE_SEL         equ 0x08
DATA_SEL         equ 0x10

; ---------------------------------------------------------------------------
; Multiboot2 header (must be in the first 32 KiB of the image, 8-byte aligned)
; ---------------------------------------------------------------------------
section .multiboot2
align 8
mb2_header_start:
    dd MB2_MAGIC
    dd MB2_ARCH_I386
    dd mb2_header_end - mb2_header_start
    dd 0x100000000 - (MB2_MAGIC + MB2_ARCH_I386 + (mb2_header_end - mb2_header_start))

    ; Framebuffer request: GRUB sets this graphics mode through VBE (or UEFI
    ; GOP) before starting us, and describes it in the boot information.
    ; Optional (flags bit 0): without a graphics mode we get VGA text mode.
    align 8
    dw 5            ; type: framebuffer
    dw 1            ; flags: optional
    dd 20           ; size
    dd 1024         ; width
    dd 768          ; height
    dd 32           ; bits per pixel

    ; Relocatable: any address from min to max (the image's end), aligned.
    ; Below 3 GiB the boot identity map covers it, and the direct map later.
    align 8
    dw 10           ; type: relocatable
    dw 0            ; flags
    dd 24           ; size
    dd LINK_BASE    ; min_addr
    dd 0xC0000000   ; max_addr
    dd 0x200000     ; align: 2 MiB, the page size of the higher-half map
    dd RELOC_PREFERENCE

    ; End tag
    align 8
    dw 0            ; type
    dw 0            ; flags
    dd 8            ; size
mb2_header_end:

; ---------------------------------------------------------------------------
; Boot code: linked and run at physical addresses
; ---------------------------------------------------------------------------
section .boot progbits alloc exec nowrite align=16
bits 32

global _start
extern kernel_main

_start:
    cli
    cld

    ; Keep the Multiboot2 values in registers that survive until long mode.
    mov edi, eax                ; magic -> 1st argument of kernel_main
    mov esi, ebx                ; mbi   -> 2nd argument of kernel_main

    cmp eax, MB2_BOOT_MAGIC
    jne .err_multiboot

    ; The delta: the load base tag holds the physical address of the image's
    ; start; there is no such tag when GRUB did not relocate it. No stack
    ; yet (Multiboot2 leaves esp undefined), so registers only.
    xor ebp, ebp
    mov edx, ebx
    add edx, [ebx]              ; total_size: the end of the tags
    lea ecx, [ebx + 8]          ; the first tag
.next_tag:
    cmp ecx, edx
    jae .tags_done
    mov eax, [ecx]              ; type
    test eax, eax
    jz .tags_done               ; the end tag
    cmp eax, MB2_TAG_LOAD_BASE
    jne .skip_tag
    mov ebp, [ecx + 8]          ; load_base_addr
    sub ebp, LINK_BASE
    jmp .tags_done
.skip_tag:
    mov eax, [ecx + 4]          ; size; the next tag starts 8-byte aligned
    add eax, 7
    and eax, ~7
    add ecx, eax
    jmp .next_tag
.tags_done:
    lea esp, [ebp + V2P(stack_top)]
    mov [ebp + V2P(kernel_phys_offset)], ebp    ; (the high half stays 0)

    call check_cpuid
    call check_long_mode
    call setup_page_tables
    call enable_paging

    ; The GDT pointer holds a link address: put the real one in.
    lea eax, [ebp + gdt64]
    mov [ebp + gdt64.pointer + 2], eax
    lgdt [ebp + gdt64.pointer]

    ; A far jump to the 64-bit code segment, to an address known only now.
    lea eax, [ebp + long_mode_entry]
    push dword CODE_SEL
    push eax
    retf

.err_multiboot:
    mov al, 'M'
    jmp boot_error

; Check that CPUID exists by trying to flip the ID bit (21) in EFLAGS.
check_cpuid:
    pushfd
    pop eax
    mov ecx, eax
    xor eax, 1 << 21
    push eax
    popfd
    pushfd
    pop eax
    push ecx
    popfd
    cmp eax, ecx
    je .no_cpuid
    ret
.no_cpuid:
    mov al, 'C'
    jmp boot_error

; Check for extended CPUID functions and the long mode (LM) bit.
check_long_mode:
    mov eax, 0x80000000
    cpuid
    cmp eax, 0x80000001
    jb .no_long_mode
    mov eax, 0x80000001
    cpuid
    test edx, 1 << 29
    jz .no_long_mode
    ret
.no_long_mode:
    mov al, 'L'
    jmp boot_error

; Map physical memory with 2 MiB pages, twice:
;   identity:     PML4[0]   -> PDPT,      PDPT[0..3] -> PD0..PD3   (0..4 GiB)
;   higher half:  PML4[511] -> PDPT_HIGH, PDPT_HIGH[510] -> PD_HIGH
;                 (0xFFFFFFFF80000000 + x -> delta + x, for 1 GiB)
; The tables' own physical addresses are their link addresses + ebp.
setup_page_tables:
    lea eax, [ebp + V2P(pdpt)]
    or eax, PAGE_PRESENT | PAGE_WRITE
    mov [ebp + V2P(pml4)], eax

    lea eax, [ebp + V2P(pdpt_high)]
    or eax, PAGE_PRESENT | PAGE_WRITE
    mov [ebp + V2P(pml4) + 511 * 8], eax

    lea eax, [ebp + V2P(pd_high)]
    or eax, PAGE_PRESENT | PAGE_WRITE
    mov [ebp + V2P(pdpt_high) + 510 * 8], eax

    ; PDPT[i] = pd_tables + i * 4096
    mov ecx, 0
.fill_pdpt:
    mov eax, ecx
    shl eax, 12
    lea eax, [eax + ebp + V2P(pd_tables)]
    or eax, PAGE_PRESENT | PAGE_WRITE
    mov [ebp + V2P(pdpt) + ecx * 8], eax
    inc ecx
    cmp ecx, 4
    jne .fill_pdpt

    ; 2048 PD entries, entry i maps physical i * 2 MiB.
    ; Entries are 64-bit; the high dword holds bits 32+ of the address.
    mov ecx, 0
.fill_pd:
    mov eax, ecx
    shl eax, 21                         ; low 32 bits of i * 2 MiB
    or eax, PAGE_PRESENT | PAGE_WRITE | PAGE_HUGE
    mov [ebp + V2P(pd_tables) + ecx * 8], eax
    mov eax, ecx
    shr eax, 11                         ; high bits of i * 2 MiB
    mov [ebp + V2P(pd_tables) + ecx * 8 + 4], eax
    inc ecx
    cmp ecx, 2048
    jne .fill_pd

    ; 512 PD_HIGH entries, entry i maps physical delta + i * 2 MiB (below
    ; 4 GiB: delta is below 3 GiB, so the high dword stays 0).
    mov ecx, 0
.fill_pd_high:
    mov eax, ecx
    shl eax, 21
    add eax, ebp
    or eax, PAGE_PRESENT | PAGE_WRITE | PAGE_HUGE
    mov [ebp + V2P(pd_high) + ecx * 8], eax
    inc ecx
    cmp ecx, 512
    jne .fill_pd_high
    ret

enable_paging:
    lea eax, [ebp + V2P(pml4)]
    mov cr3, eax

    mov eax, cr4
    or eax, 1 << 5                      ; CR4.PAE
    mov cr4, eax

    mov ecx, 0xC0000080                 ; IA32_EFER
    rdmsr
    or eax, 1 << 8                      ; EFER.LME
    wrmsr

    mov eax, cr0
    or eax, (1 << 31) | (1 << 0)        ; CR0.PG | CR0.PE
    mov cr0, eax
    ret

; Print "BOOT ERROR: <al>" in red on the VGA text screen and halt.
boot_error:
    mov dword [0xB8000], 0x4F4F4F42     ; "BO"
    mov dword [0xB8004], 0x4F544F4F     ; "OT"
    mov dword [0xB8008], 0x4F454F20     ; " E"
    mov dword [0xB800C], 0x4F524F52     ; "RR"
    mov dword [0xB8010], 0x4F204F3A     ; ": "
    mov byte  [0xB8014], al             ; error code letter
    mov byte  [0xB8015], 0x4F
.halt:
    cli
    hlt
    jmp .halt

; 64-bit mode, but still running at the physical (identity-mapped) address.
bits 64
long_mode_entry:
    mov ax, DATA_SEL
    mov ds, ax
    mov es, ax
    mov ss, ax
    xor ax, ax
    mov fs, ax
    mov gs, ax

    ; The jump to the higher half: an absolute 64-bit address (a relative
    ; jmp would stay in the low half, since this code is linked there).
    mov rax, higher_half_entry
    jmp rax

; ---------------------------------------------------------------------------
; Boot GDT (used until gdt_init loads the real one)
; ---------------------------------------------------------------------------
align 8
gdt64:
    dq 0                                ; 0x00: null descriptor
    ; The "accessed" bit (bit 40) is preset: otherwise the CPU writes it the
    ; first time a selector is loaded, and this section is read-only.
    dq 0x00AF9B000000FFFF               ; 0x08: kernel code, ring 0, L=1
    dq 0x00CF93000000FFFF               ; 0x10: kernel data, ring 0, writable
.pointer:
    dw .pointer - gdt64 - 1
    dq gdt64                            ; _start writes the real address here

; ---------------------------------------------------------------------------
; Higher-half entry
; ---------------------------------------------------------------------------
section .text
bits 64

higher_half_entry:
    mov rsp, stack_top                  ; the stack's higher-half address
    xor rbp, rbp

    ; Upper halves are undefined after the mode switch; zero-extend.
    mov edi, edi                        ; magic
    mov esi, esi                        ; mbi physical address

    call kernel_main

.hang:
    cli
    hlt
    jmp .hang

; ---------------------------------------------------------------------------
; Boot page tables and boot stack (higher-half addresses; the code above
; uses V2P() to reach them before paging)
; ---------------------------------------------------------------------------
; How far GRUB moved the image from its link address (0: not at all).
section .data
align 8
global kernel_phys_offset
kernel_phys_offset: dq 0

section .bss
align 4096
pml4:       resb 4096
pdpt:       resb 4096
pdpt_high:  resb 4096
pd_high:    resb 4096
pd_tables:  resb 4096 * 4

; Guard page: vmm_init leaves it unmapped, so running off the bottom of the
; stack page-faults instead of silently overwriting whatever lies below.
align 4096
global boot_stack_guard
boot_stack_guard:
    resb 4096

global boot_stack_top
stack_bottom:
    resb KERNEL_STACK_SIZE
stack_top:
boot_stack_top:
