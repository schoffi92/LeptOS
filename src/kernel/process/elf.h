#pragma once

#include <stdint.h>

/* ELF64 structures (System V ABI, "ELF-64 Object File Format"). */

#define EI_NIDENT 16
#define ELFCLASS64  2
#define ELFDATA2LSB 1           /* little endian */
#define ET_EXEC     2           /* executable at fixed addresses */
#define EM_X86_64   62
#define PT_LOAD     1
#define PT_DYNAMIC  2           /* the dynamic linking table (_DYNAMIC) */
#define PT_INTERP   3           /* the path of the program's dynamic loader */
#define PT_PHDR     6           /* the program headers themselves, in memory */
#define PT_TLS      7           /* the thread-local storage template */

#define ELF_TLS_MAX ((uint64_t)1 << 20)     /* 1 MiB of thread-locals at most */

#define PF_X 1
#define PF_W 2
#define PF_R 4

struct elf64_header {
    uint8_t  ident[EI_NIDENT];  /* 0x7F 'E' 'L' 'F', class, data, version, ... */
    uint16_t type;
    uint16_t machine;
    uint32_t version;
    uint64_t entry;             /* address of the first instruction */
    uint64_t phoff;             /* file offset of the program header table */
    uint64_t shoff;             /* section headers: only for linkers/debuggers */
    uint32_t flags;
    uint16_t ehsize;
    uint16_t phentsize;         /* size of one program header */
    uint16_t phnum;             /* number of program headers */
    uint16_t shentsize;
    uint16_t shnum;
    uint16_t shstrndx;
};

/* A program header describes a segment: what the loader must do. */
struct elf64_phdr {
    uint32_t type;              /* PT_LOAD: map this into memory */
    uint32_t flags;             /* PF_R / PF_W / PF_X */
    uint64_t offset;            /* where the bytes are in the file */
    uint64_t vaddr;             /* where they go in memory */
    uint64_t paddr;
    uint64_t filesz;            /* bytes taken from the file */
    uint64_t memsz;             /* bytes in memory; the rest is zero (.bss) */
    uint64_t align;
};

_Static_assert(sizeof(struct elf64_header) == 64, "ELF header must be 64 bytes");
_Static_assert(sizeof(struct elf64_phdr) == 56, "program header must be 56 bytes");

/* The dynamic loader: the one interpreter a program may name, and the GRUB
   module that holds it (the kernel reads no files, but it has its boot
   modules). */
#define ELF_INTERP_PATH   "/lib/ld.so"
#define ELF_INTERP_MODULE "ldso"

struct elf_loaded {
    uint64_t entry;             /* where the process starts */
    uint64_t prog_entry;        /* dynamically linked: the program's own */
    uint64_t prog_dynamic;      /*   entry and _DYNAMIC; else both 0 */
    uint64_t prog_phdr;         /*   and its program headers in memory */
    uint64_t prog_phnum;        /*   (ld.so finds its PT_TLS there) */

    /* Statically linked, with thread-local storage (PT_TLS): the template
       (tls_filesz bytes at tls_offset in the file, then zeros up to
       tls_memsz), for the process to set the main thread's block up.
       tls_memsz 0: none. ld.so does this for a dynamic program. */
    uint64_t tls_offset, tls_filesz, tls_memsz, tls_align;
};

/* Load an ELF executable into the (lower half of) address space pml4. A
   program that names an interpreter (PT_INTERP) gets ld.so loaded beside
   it, and starts there. Returns NULL on success and fills *out, or an
   error message. Pages mapped before a failure stay mapped: the caller
   destroys the address space. */
const char *elf_load(uint64_t pml4, const uint8_t *image, uint64_t size,
                     struct elf_loaded *out);
