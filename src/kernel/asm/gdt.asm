; ---------------------------------------------------------------------------
; GDT loading
; ---------------------------------------------------------------------------

section .text
bits 64

; void gdt_load(const struct gdt_ptr *ptr, uint16_t code_sel, uint16_t data_sel)
;   rdi = ptr, si = code selector, dx = data selector
;
; After lgdt the CPU still uses the old segment values it cached; each
; segment register must be reloaded. Data segments take a plain mov.
; CS cannot be loaded with mov: a far return pops RIP and then CS.
global gdt_load
gdt_load:
    lgdt [rdi]

    mov ds, dx
    mov es, dx
    mov ss, dx
    xor eax, eax
    mov fs, ax
    mov gs, ax

    pop rax                 ; our return address
    movzx rsi, si
    push rsi                ; new CS
    push rax                ; RIP to "return" to
    o64 retf                ; pops RIP, then CS
