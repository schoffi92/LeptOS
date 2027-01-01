; ---------------------------------------------------------------------------
; Interrupt Descriptor Table - assembly helpers
; ---------------------------------------------------------------------------

section .text
bits 64

; void idt_load(const struct idt_ptr *ptr)
; System V ABI: the first argument arrives in rdi.
global idt_load
idt_load:
    lidt [rdi]
    ret
