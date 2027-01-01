; ---------------------------------------------------------------------------
; Entering ring 3
; ---------------------------------------------------------------------------

USER_CODE_SEL   equ 0x20 | 3        ; GDT_USER_CODE with RPL 3
USER_DATA_SEL   equ 0x18 | 3        ; GDT_USER_DATA with RPL 3
RFLAGS_IF       equ 1 << 9          ; interrupts enabled
RFLAGS_FIXED    equ 1 << 1          ; bit 1 is always 1

section .text
bits 64

; void enter_user_mode(uint64_t rip, uint64_t rsp, uint64_t arg0, uint64_t arg1,
;                      uint64_t arg2, uint64_t arg3, uint64_t arg4, uint64_t arg5)
;   (does not return)
;
; The program gets arg0..arg5 in rdi, rsi, rdx, rcx, r8, r9: the first six
; arguments of a C function. arg2..arg5 are 0 except for a dynamically
; linked program, where the dynamic loader runs first and learns from them
; where the program starts, where its _DYNAMIC is, and where its program
; headers are and how many (for its thread-local storage).
;
; The only way from ring 0 down to ring 3 is a "return": iretq pops RIP, CS,
; RFLAGS, RSP and SS, and if the new CS has privilege level 3 the CPU drops
; to ring 3. So we push a frame that looks like an interrupt happened in
; user code, and "return" to it.
;
; The kernel stack we are on is abandoned: the next interrupt from ring 3
; starts again at the top of this task's kernel stack (TSS.RSP0).
; The caller has turned interrupts off and let go of the big kernel lock
; (process.c, leave_kernel); swapgs gives GS the program's base, as on any
; way back to user mode (asm/isr.asm).
global enter_user_mode
enter_user_mode:
    mov r10, [rsp + 8]              ; arg4 and arg5: the C caller's stack
    mov r11, [rsp + 16]             ; arguments, above the return address
    push USER_DATA_SEL              ; SS
    push rsi                        ; RSP (user stack)
    push RFLAGS_IF | RFLAGS_FIXED   ; RFLAGS: the program runs with interrupts on
    push USER_CODE_SEL              ; CS
    push rdi                        ; RIP (program entry)

    mov ax, USER_DATA_SEL
    mov ds, ax
    mov es, ax

    ; Pass the four arguments, and clear everything else: kernel values
    ; left in registers would leak kernel addresses to the program.
    mov rdi, rdx
    mov rsi, rcx
    mov rdx, r8
    mov rcx, r9
    mov r8, r10
    mov r9, r11
    xor eax, eax
    xor ebx, ebx
    xor ebp, ebp
    xor r10d, r10d
    xor r11d, r11d
    xor r12d, r12d
    xor r13d, r13d
    xor r14d, r14d
    xor r15d, r15d

    swapgs
    iretq
