; ---------------------------------------------------------------------------
; crt0 for POSIX programs (apps/, linked with newlib)
;
; The kernel starts us with
;   rdi = argc, rsi = argv     when started with a command line (spawn);
;                              the environment follows argv's NULL
;   rdi = rsi = 0              when started by the kernel at boot
; and rsp 16-byte aligned. posix_start (posix.c) sets up the environment,
; the inherited descriptors and the working directory, calls
; main(argc, argv, environ) and hands its return value to exit().
; ---------------------------------------------------------------------------

section .text.start
bits 64

global _start
extern posix_start

_start:
    xor ebp, ebp                    ; outermost frame
    call posix_start                ; (argc, argv): never returns
.hang:
    jmp .hang
