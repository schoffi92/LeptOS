#include "elf.h"
#include "../kernel.h"
#include "../memory/heap.h"
#include "../memory/pmm.h"
#include "../memory/vmm.h"
#include "../boot_modules.h"
#include "process.h"

/*
 * The file is untrusted input: it may come from a disk, a download, or an
 * attacker. Every offset and size is checked before it is used, with
 * overflow-safe comparisons (offset + size could wrap around to a small
 * number and pass a naive check).
 *
 * It is also still in the caller's memory, where another thread may write to
 * it on another processor while we read. So the headers are copied first
 * (struct headers), and only the copy is checked and used. The segments'
 * bytes may change under us: that harms nobody but the new program.
 */

#define PHDRS_MAX 64    /* our linkers make about ten */

struct headers {
    struct elf64_header h;
    struct elf64_phdr ph[PHDRS_MAX];
};

/* Is [offset, offset + len) inside a buffer of `size` bytes? */
static int in_bounds(uint64_t offset, uint64_t len, uint64_t size)
{
    return offset <= size && len <= size - offset;
}

static const char *check_header(const struct elf64_header *h, uint64_t size)
{
    if (h->ident[0] != 0x7F || h->ident[1] != 'E' || h->ident[2] != 'L' || h->ident[3] != 'F')
        return "not an ELF file (bad magic number)";
    if (h->ident[4] != ELFCLASS64 || h->ident[5] != ELFDATA2LSB)
        return "not a 64-bit little-endian ELF file";
    if (h->type != ET_EXEC)
        return "not an executable (ET_EXEC)";
    if (h->machine != EM_X86_64)
        return "not an x86-64 program";
    if (h->phentsize != sizeof(struct elf64_phdr))
        return "unexpected program header size";
    if (h->phnum > PHDRS_MAX)
        return "too many program headers";
    if (!in_bounds(h->phoff, (uint64_t)h->phnum * sizeof(struct elf64_phdr), size))
        return "program headers lie outside the file";
    if (h->entry >= USER_SPACE_END)
        return "entry point is not in user space";
    return NULL;
}

static const char *load_segment(uint64_t pml4, const struct elf64_phdr *ph,
                                const uint8_t *image, uint64_t size)
{
    if (ph->filesz > ph->memsz)
        return "segment has more file bytes than memory bytes";
    if (!in_bounds(ph->offset, ph->filesz, size))
        return "segment data lies outside the file";
    uint64_t end = ph->vaddr + ph->memsz;
    /* Below the area the stack may grow into (and its guard page): the
       stack is mapped after the segments, and must not land on them. */
    if (end < ph->vaddr || end > USER_STACK_TOP - USER_STACK_MAX - PAGE_SIZE ||
        ph->vaddr < PAGE_SIZE)
        return "segment is not inside user space (or covers page 0 or the stack)";

    /* Permissions straight from the segment flags. Always readable; x86
       has no "execute but not read" anyway. */
    uint64_t flags = PTE_USER;
    if (ph->flags & PF_W)
        flags |= PTE_WRITABLE;
    if (!(ph->flags & PF_X))
        flags |= PTE_NX;

    uint64_t file_end = ph->vaddr + ph->filesz;

    for (uint64_t page = ph->vaddr & ~(PAGE_SIZE - 1); page < end; page += PAGE_SIZE) {
        if (vmm_translate_in(pml4, page) != VMM_NOT_MAPPED)
            return "two segments share a page";

        uint64_t phys = pmm_alloc_page();
        if (!phys)
            return "out of memory";
        uint8_t *dst = phys_to_virt(phys);
        memset(dst, 0, PAGE_SIZE);      /* covers .bss and the segment's edges */

        /* The part of this page that has bytes in the file. */
        uint64_t from = page > ph->vaddr ? page : ph->vaddr;
        uint64_t to = page + PAGE_SIZE < file_end ? page + PAGE_SIZE : file_end;
        if (from < to)
            memcpy(dst + (from - page), image + ph->offset + (from - ph->vaddr), to - from);

        if (vmm_map_page_in(pml4, page, phys, flags)) {
            pmm_free_page(phys);
            return "out of memory";     /* the caller frees the address space */
        }
    }
    return NULL;
}

/* Map every PT_LOAD of one file. Also reports its PT_INTERP, PT_DYNAMIC,
   PT_TLS and PT_PHDR (NULL / 0 when it has none). */
static const char *load_file(uint64_t pml4, const uint8_t *image, uint64_t size,
                             struct headers *copy, const struct elf64_phdr **interp, uint64_t *dynamic,
                             const struct elf64_phdr **tls, uint64_t *phdr)
{
    const struct elf64_header *h = &copy->h;
    const struct elf64_phdr *phdrs = copy->ph;
    if (size < sizeof(copy->h))
        return "file is smaller than an ELF header";
    memcpy(&copy->h, image, sizeof(copy->h));
    const char *err = check_header(h, size);
    if (err)
        return err;
    memcpy(copy->ph, image + h->phoff, h->phnum * sizeof(copy->ph[0]));

    /* Room for all of it? Known before the first page is zeroed: a tiny
       file may ask for terabytes, and the machine stands still meanwhile. */
    uint64_t pages = 0, room = pmm_free_page_count();
    for (uint16_t i = 0; i < h->phnum; i++) {
        if (phdrs[i].type != PT_LOAD)
            continue;
        if (phdrs[i].memsz / PAGE_SIZE >= room - pages)
            return "out of memory";
        pages += phdrs[i].memsz / PAGE_SIZE + 1;
    }

    int loaded = 0;
    *interp = NULL;
    *dynamic = 0;
    *tls = NULL;
    *phdr = 0;
    for (uint16_t i = 0; i < h->phnum; i++) {
        if (phdrs[i].type == PT_INTERP)
            *interp = &phdrs[i];
        else if (phdrs[i].type == PT_DYNAMIC)
            *dynamic = phdrs[i].vaddr;
        else if (phdrs[i].type == PT_TLS && phdrs[i].memsz)
            *tls = &phdrs[i];
        else if (phdrs[i].type == PT_PHDR)
            *phdr = phdrs[i].vaddr;
        if (phdrs[i].type != PT_LOAD || phdrs[i].memsz == 0)
            continue;               /* other types are for linkers and debuggers */
        err = load_segment(pml4, &phdrs[i], image, size);
        if (err)
            return err;
        loaded++;
    }
    if (!loaded)
        return "no loadable segments";
    return NULL;
}

/* Does PT_INTERP name our one dynamic loader? The bytes come from the file:
   checked to be inside it and to be exactly the path with its 0. */
static int names_our_loader(const struct elf64_phdr *ph, const uint8_t *image, uint64_t size)
{
    static const char want[] = ELF_INTERP_PATH;
    if (ph->filesz != sizeof(want) || !in_bounds(ph->offset, ph->filesz, size))
        return 0;
    return memcmp(image + ph->offset, want, sizeof(want)) == 0;
}

static const char *load(uint64_t pml4, const uint8_t *image, uint64_t size,
                        struct elf_loaded *out, struct headers *prog, struct headers *ldso)
{
    const struct elf64_phdr *interp, *tls;
    uint64_t dynamic, phdr;
    memset(out, 0, sizeof(*out));
    const char *err = load_file(pml4, image, size, prog, &interp, &dynamic, &tls, &phdr);
    if (err)
        return err;
    if (tls) {                      /* thread-local storage: a sane template? */
        uint64_t a = tls->align ? tls->align : 1;
        if (tls->filesz > tls->memsz || tls->memsz > ELF_TLS_MAX ||
            !in_bounds(tls->offset, tls->filesz, size))
            return "bad thread-local storage segment";
        if ((a & (a - 1)) || a > PAGE_SIZE)
            return "thread-local storage aligned beyond a page";
    }
    uint64_t entry = prog->h.entry;
    if (!interp) {
        out->entry = entry;         /* statically linked: it starts itself */
        if (tls) {
            out->tls_offset = tls->offset;
            out->tls_filesz = tls->filesz;
            out->tls_memsz = tls->memsz;
            out->tls_align = tls->align ? tls->align : 1;
        }
        return NULL;
    }
    if (tls && !phdr)
        return "thread-local storage, but no PT_PHDR for ld.so to find it";

    /* Dynamically linked: ld.so goes in beside it (at its own fixed
       address; overlapping the program fails as "two segments share a
       page") and starts first, told where the program starts and where
       its dynamic table is. */
    if (!names_our_loader(interp, image, size))
        return "unknown program interpreter (only " ELF_INTERP_PATH ")";
    if (!dynamic)
        return "dynamically linked program without a dynamic table";
    const struct boot_module *m = boot_module_find(ELF_INTERP_MODULE);
    if (!m)
        return "no dynamic loader (boot module " ELF_INTERP_MODULE ")";
    const struct elf64_phdr *interp2, *tls2;
    uint64_t dynamic2, phdr2;
    err = load_file(pml4, boot_module_data(m), boot_module_size(m), ldso, &interp2,
                    &dynamic2, &tls2, &phdr2);
    if (err)
        return err;
    if (interp2 || tls2)
        return "the dynamic loader itself names an interpreter, or has thread-locals";
    out->entry = ldso->h.entry;
    out->prog_entry = entry;
    out->prog_dynamic = dynamic;
    out->prog_phdr = phdr;
    out->prog_phnum = phdr ? prog->h.phnum : 0;
    return NULL;
}

const char *elf_load(uint64_t pml4, const uint8_t *image, uint64_t size,
                     struct elf_loaded *out)
{
    struct headers *copy = kmalloc(2 * sizeof(*copy));  /* the program's, ld.so's */
    if (!copy)
        return "out of memory";
    const char *err = load(pml4, image, size, out, &copy[0], &copy[1]);
    kfree(copy);
    return err;
}
