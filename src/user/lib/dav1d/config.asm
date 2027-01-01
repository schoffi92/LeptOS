; config.asm for dav1d 1.5.5's x86 code (NASM), written by hand: what
; dav1d's meson.build would write for x86-64 ELF (see config.h here).
; Position-independent (the code goes into libdav1d.so), global names
; start with dav1d_, no leading underscore. FORCE_VEX_ENCODING is 0: the C
; code is not built with -mavx, so the SSE functions stay SSE. The stack
; is 16-byte aligned at calls (the x86-64 ABI; LeptOS's program and thread
; stacks keep it).
%define STACK_ALIGNMENT 16
%define ARCH_X86_32 0
%define ARCH_X86_64 1
%define PIC 1
%define private_prefix dav1d
%define FORCE_VEX_ENCODING 0
