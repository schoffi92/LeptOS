; ---------------------------------------------------------------------------
; Task switching
; ---------------------------------------------------------------------------

section .text
bits 64

extern task_exit

; void switch_context(uint64_t *save_rsp, uint64_t load_rsp)
;
; Saves the current task's state on its own stack, stores the stack pointer
; in *save_rsp, then switches to the stack load_rsp and restores the state
; saved there. The final ret returns into whatever the *other* task was
; doing when it last called switch_context.
;
; Only the callee-saved registers need saving: switch_context is called
; like any C function, so the compiler already assumes rax, rcx, rdx, rsi,
; rdi and r8-r11 may change across the call. RIP is saved by the call
; instruction itself (the return address on the stack).
global switch_context
switch_context:
    push rbx
    push rbp
    push r12
    push r13
    push r14
    push r15
    mov [rdi], rsp

    mov rsp, rsi
    pop r15
    pop r14
    pop r13
    pop r12
    pop rbp
    pop rbx
    ret

; First code a new task runs. task_create prepares the new stack so that
; switch_context's ret lands here, with r12 = function and r13 = argument.
; Interrupts are off at that point (the switch happened inside schedule),
; so turn them on before running the task.
global task_start
task_start:
    sti
    mov rdi, r13
    call r12
    call task_exit                  ; the function returned: end the task
.hang:
    hlt
    jmp .hang
