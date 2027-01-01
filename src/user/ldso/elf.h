/* ldso/elf.h - the parts of ELF64 the dynamic loader reads (System V ABI,
   and its x86-64 supplement for the relocation types). */

#pragma once

#include <stdint.h>

#define ET_EXEC 2               /* a program, at fixed addresses */
#define ET_DYN  3               /* a shared library: anywhere */
#define EM_X86_64 62

#define PT_LOAD      1
#define PT_DYNAMIC   2
#define PT_TLS       7          /* the thread-local storage template */
#define PT_GNU_RELRO 0x6474e552 /* read-only once relocated */

#define PF_X 1
#define PF_W 2

struct elf_header {
    uint8_t  ident[16];
    uint16_t type, machine;
    uint32_t version;
    uint64_t entry, phoff, shoff;
    uint32_t flags;
    uint16_t ehsize, phentsize, phnum, shentsize, shnum, shstrndx;
};

struct elf_phdr {
    uint32_t type, flags;
    uint64_t offset, vaddr, paddr, filesz, memsz, align;
};

/* The dynamic table: (tag, value) pairs up to DT_NULL. */
struct elf_dyn {
    int64_t  tag;
    uint64_t val;
};

#define DT_NULL         0
#define DT_NEEDED       1       /* a library this file needs (a strtab offset) */
#define DT_PLTRELSZ     2
#define DT_HASH         4
#define DT_STRTAB       5
#define DT_SYMTAB       6
#define DT_RELA         7
#define DT_RELASZ       8
#define DT_RELAENT      9
#define DT_SONAME       14      /* the name programs need it by (a strtab offset) */
#define DT_RPATH        15      /* library folders (old form; a strtab offset) */
#define DT_TEXTREL      22      /* relocations in the code: refused */
#define DT_JMPREL       23
#define DT_INIT_ARRAY   25
#define DT_INIT_ARRAYSZ 27
#define DT_RUNPATH      29      /* library folders: $ORIGIN/... (a strtab offset) */

struct elf_sym {
    uint32_t name;              /* strtab offset */
    uint8_t  info;              /* binding << 4 | type */
    uint8_t  other;
    uint16_t shndx;             /* 0 (SHN_UNDEF): not defined in this file */
    uint64_t value, size;
};

#define SHN_UNDEF  0
#define STB_GLOBAL 1
#define STB_WEAK   2
#define STB_LOCAL  0
#define STT_TLS    6            /* (info & 0xF): a thread-local variable */

struct elf_rela {
    uint64_t offset;            /* where to write (a vaddr of the file) */
    uint64_t info;              /* symbol index << 32 | type */
    int64_t  addend;
};

#define R_X86_64_NONE      0
#define R_X86_64_64        1    /* S + A: a pointer to a symbol */
#define R_X86_64_COPY      5    /* the program's copy of a library's variable */
#define R_X86_64_GLOB_DAT  6    /* S: a GOT entry */
#define R_X86_64_JUMP_SLOT 7    /* S: a PLT's GOT entry (bound now, not lazily) */
#define R_X86_64_RELATIVE  8    /* B + A: an address inside the file itself */
#define R_X86_64_DTPMOD64  16   /* the module (TLS block) a thread-local is in */
#define R_X86_64_DTPOFF64  17   /* its offset in that block */
#define R_X86_64_TPOFF64   18   /* its offset from the thread pointer */
