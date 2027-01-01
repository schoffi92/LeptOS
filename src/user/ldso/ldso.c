/*
 * ld.so - the dynamic loader (docs/shared_libraries.md).
 *
 * The kernel maps this program beside every dynamically linked one (from
 * the boot module "ldso": the kernel reads no files) and starts it here:
 *
 *   main(arg0, arg1, prog_entry, prog_dynamic)
 *
 * arg0 and arg1 are the program's own (argc and argv, or what its parent
 * gave), prog_entry is where the program starts and prog_dynamic where its
 * dynamic table (_DYNAMIC) is. Then:
 *
 *   1. the program's dynamic table names the libraries it needs
 *      (DT_NEEDED); each is read from /lib, and the libraries they need
 *      in turn, breadth first, each once;
 *   2. a library goes wherever mmap puts it (its code is position-
 *      independent): its segments are copied in, its .bss stays zero;
 *   3. relocation: every address in the files that depends on where
 *      things ended up is written now (-z now: no lazy binding). Symbols
 *      are looked up in the program first, then the libraries in load
 *      order, so the program's definition wins (and its copies of library
 *      variables: R_X86_64_COPY);
 *   4. each library's pages get their final permissions (code read+
 *      execute, read-only data and RELRO read-only), and its constructors
 *      run, the most deeply needed library first;
 *   5. the program starts, with arg0 and arg1, as if the kernel had
 *      started it, and a pointer to this loader's services in rdx
 *      (lib/ldso_api.h).
 *
 * Thread-local storage (__thread variables; docs/threads.md): each object
 * with a PT_TLS segment is a "module" and gets a block at a fixed distance
 * below the thread pointer (the FS base), the program's nearest, as the
 * linker assumed when it wrote the program's code ("variant II"). The main
 * thread's block is made after relocation (the templates may hold
 * relocated pointers) and before the constructors run; other threads get
 * theirs from tls_new.
 *
 * A library dlopened later can have thread-locals too, as glibc allows:
 * every block has TLS_SURPLUS bytes of room below the start-up objects'
 * blocks, and a dlopened library's block is placed there, at a fixed
 * distance like the others (so its code needs nothing new). ld.so keeps
 * the live blocks in a list (tls_new adds, tls_free removes), and a
 * dlopened library's template is copied into each of them before its
 * constructors run; threads made afterwards get it from tls_new. A
 * library that does not fit in the room left cannot be dlopened (it can
 * still be needed from the start).
 *
 * Anything wrong is reported ("ld.so: <program>: ...") and the program
 * exits with 127, as a shell reports "command not found".
 *
 * The services stay: ld.so stays mapped while the program runs, and
 * dlopen (posix/dlfcn.c) calls back into it to load a library later, the
 * same way (steps 1 to 4, for the new objects only); dlsym looks a symbol
 * up in what is loaded. While dlopen works, an error does not end the
 * program: fail() throws back to dlopen, which forgets the objects it
 * had added and reports the reason.
 *
 * A pack may carry libraries of its own (LP6): a library is looked for in
 * the folders of the needing object's DT_RUNPATH (or DT_RPATH) that start
 * with $ORIGIN, the folder that object's file is in, before /lib. Only
 * when the folder, made plain (no "." or ".."), is inside the program's
 * own pack, /apps/<name>/: read-only and installed by pkg, as /lib is
 * root's. The program's path comes from its spawner (RAT_EXE in the
 * environment, which the POSIX layer sets and children never inherit),
 * and is believed only if that file's program headers are the ones the
 * kernel loaded. Other RUNPATH folders are not looked in. A false
 * RAT_EXE (from a native spawner) can at most name another installed
 * pack's program with the same headers: libraries pkg installed too.
 *
 * Otherwise the libraries come only from /lib (root-owned). There
 * is no LD_LIBRARY_PATH: sudo and runas start programs as root, and a
 * search path the user could set would let them run any code as root.
 * dlopen takes a path, though: the program asks for it itself (and could
 * as well load the code by hand).
 */

#include "rat.h"
#include "fs.h"
#include "elf.h"
#include "ldso_api.h"

#define MAX_OBJECTS 64          /* the program and the libraries */
#define MAX_SEGMENTS 8          /* PT_LOADs in one library */
#define LIB_DIR "/lib/"
#define LOCAL_DIR "/usr/local/lib/"
#define PAGE 4096ull
#define TCB_SIZE 64             /* above the thread pointer: tp itself, ... */
#define TLS_SURPLUS 2048        /* room in each thread's block for dlopened libraries */

__attribute__((noreturn)) void ldso_jump(uint64_t entry, uint64_t arg0, uint64_t arg1,
                                         const struct ldso_api *api);

/* Bytes and alignment of a power-of-two `a`. */
static uint64_t round_up(uint64_t n, uint64_t a)
{
    return (n + a - 1) & ~(a - 1);
}
__attribute__((returns_twice)) int ldso_catch(uint64_t ctx[8]);
__attribute__((noreturn)) void ldso_throw(uint64_t ctx[8]);

/* A loaded file: the program (base 0: its addresses are absolute) or a
   library (base: where its address 0 went). */
struct object {
    char name[64];                      /* its soname, or the name it was loaded by */
    uint64_t base;
    const struct elf_dyn *dynamic;
    const char *strtab;
    const struct elf_sym *symtab;
    const uint32_t *hash;               /* nbucket, nchain, buckets, chains */
    const struct elf_rela *rela, *jmprel;
    uint64_t relasz, pltrelsz;
    const uint64_t *init_array;
    uint64_t init_arraysz;
    struct elf_phdr segments[MAX_SEGMENTS];     /* libraries: for mprotect */
    int nsegments;
    uint64_t relro, relro_size;

    /* The file itself (volume 0: not known): another path to it, the same
       library. With its size and time, for the number alone may belong to
       a new file by now: we keep none open. */
    uint32_t inode;
    uint64_t volume, file_size, file_time;

    /* Where its file is (for $ORIGIN; "" if not known) and its
       DT_RUNPATH or DT_RPATH (NULL: none). */
    char dir[128];
    const char *runpath;

    /* Thread-locals (PT_TLS): the template (filesz bytes at tls_image,
       zeros up to memsz); its module number and the block's distance
       below the thread pointer, once laid out. tls_memsz 0: none. */
    uint64_t tls_image, tls_filesz, tls_memsz, tls_align;
    uint64_t tls_module, tls_offset;
};

/* The thread-local layout (tls_layout): by module number, each block's
   distance below the thread pointer. tls_static: how far below tp a
   thread's block reaches (the start-up objects' blocks and the surplus);
   tls_used: how much of that is taken; tls_blocks: the live blocks, by
   their thread pointers, linked through TCB word 1. */
static uint64_t tls_offsets[MAX_OBJECTS + 1];
static uint64_t tls_static, tls_used, tls_maxalign = 16;
static int tls_modules, tls_fixed;
static uint64_t tls_blocks;

static struct object objects[MAX_OBJECTS];
static int nobjects;
static const char *program = "program";     /* for messages: argv[0] if any */

/* dlopen and dlsym's errors (ldso_api.error). While dlopen works,
   `catching` is set and fail() throws to it instead of ending the
   program. */
static char dl_error[200];
static int dl_has_error;
static int catching;
static uint64_t catch_ctx[8];

__attribute__((noreturn)) static void fail(const char *what, const char *detail)
{
    if (catching) {
        rat_snprintf(dl_error, sizeof dl_error, "%s%s%s", what, detail ? " " : "", detail ? detail : "");
        dl_has_error = 1;
        ldso_throw(catch_ctx);
    }
    rat_printf("ld.so: %s: %s%s%s\n", program, what, detail ? " " : "", detail ? detail : "");
    sys_exit(127);
}

/* ---- Reading the dynamic table ------------------------------------------------- */

/* Fill in the pointers an object's dynamic table gives (as addresses in
   the file: + base). */
static const char *read_dynamic(struct object *o)
{
    uint64_t soname = ~0ull, runpath = ~0ull;
    for (const struct elf_dyn *d = o->dynamic; d->tag != DT_NULL; d++) {
        uint64_t p = o->base + d->val;
        switch (d->tag) {
        case DT_STRTAB:       o->strtab = (const char *)p; break;
        case DT_SYMTAB:       o->symtab = (const struct elf_sym *)p; break;
        case DT_HASH:         o->hash = (const uint32_t *)p; break;
        case DT_RELA:         o->rela = (const struct elf_rela *)p; break;
        case DT_RELASZ:       o->relasz = d->val; break;
        case DT_JMPREL:       o->jmprel = (const struct elf_rela *)p; break;
        case DT_PLTRELSZ:     o->pltrelsz = d->val; break;
        case DT_INIT_ARRAY:   o->init_array = (const uint64_t *)p; break;
        case DT_INIT_ARRAYSZ: o->init_arraysz = d->val; break;
        case DT_SONAME:       soname = d->val; break;
        case DT_RUNPATH:      runpath = d->val; break;
        case DT_RPATH:        if (runpath == ~0ull) runpath = d->val; break;
        case DT_RELAENT:
            if (d->val != sizeof(struct elf_rela))
                fail(o->name, "has relocations of an unknown size");
            break;
        case DT_TEXTREL:
            fail(o->name, "has relocations in its code (not built with -fPIC)");
        }
    }
    if (!o->strtab || !o->symtab || !o->hash)
        fail(o->name, "has no symbol table (link with --hash-style=sysv)");
    o->runpath = runpath == ~0ull ? NULL : o->strtab + runpath;
    return soname == ~0ull ? NULL : o->strtab + soname;     /* its soname, if it has one */
}

/* ---- Thread-local storage ------------------------------------------------------- */

/* An object's PT_TLS: its template, checked. */
static void note_tls(struct object *o, const struct elf_phdr *ph)
{
    uint64_t a = ph->align ? ph->align : 1;
    if (ph->filesz > ph->memsz || ph->memsz > (1u << 20) || (a & (a - 1)) || a > PAGE)
        fail(o->name, "has a bad thread-local segment");
    o->tls_image = o->base + ph->vaddr;
    o->tls_filesz = ph->filesz;
    o->tls_memsz = ph->memsz;
    o->tls_align = a;
}

/* Give each object with thread-locals its block: the program's first,
   nearest the thread pointer, round_up(memsz, align) below it -- what the
   linker assumed for the program's own code. */
static void tls_layout(void)
{
    uint64_t off = 0;
    for (int i = 0; i < nobjects; i++) {
        struct object *o = &objects[i];
        if (!o->tls_memsz)
            continue;
        off = round_up(off + o->tls_memsz, o->tls_align);
        o->tls_offset = off;
        o->tls_module = (uint64_t)++tls_modules;
        tls_offsets[o->tls_module] = off;
        if (o->tls_align > tls_maxalign)
            tls_maxalign = o->tls_align;
    }
    tls_used = off;
    tls_static = round_up(off + TLS_SURPLUS, tls_maxalign);
    tls_fixed = 1;
}

/* A dlopened object's block: the next place in the surplus. Its alignment
   can be no more than the thread pointer's (tls_maxalign), which was fixed
   at the start. */
static void tls_place(struct object *o)
{
    uint64_t off = round_up(tls_used + o->tls_memsz, o->tls_align);
    if (o->tls_align > tls_maxalign || off > tls_static || tls_modules >= MAX_OBJECTS)
        fail(o->name, "has more thread-local variables than a dlopened library can have");
    tls_used = off;
    o->tls_offset = off;
    o->tls_module = (uint64_t)++tls_modules;
    tls_offsets[o->tls_module] = off;
}

/* An object's template into the block below tp: its data, then zeros (the
   room may have been another try's, if a dlopen failed). */
static void tls_fill(uint64_t tp, const struct object *o)
{
    uint8_t *b = (uint8_t *)(tp - o->tls_offset);
    if (o->tls_filesz)
        memcpy(b, (const void *)o->tls_image, o->tls_filesz);
    for (uint64_t i = o->tls_filesz; i < o->tls_memsz; i++)
        b[i] = 0;
}

/* A thread's block: the templates below tp, the thread control block above
   it. TCB words: tp itself (%fs:0), unused, then where the mapping starts
   and how long it is (for tls_free). */
static void *tls_new(void)
{
    uint64_t size = round_up(tls_static + tls_maxalign + TCB_SIZE, PAGE);
    int64_t base = sys_mmap(0, size);
    if (base < 0)
        return NULL;
    uint64_t tp = round_up((uint64_t)base + tls_static, tls_maxalign);
    for (int i = 0; i < nobjects; i++) {
        const struct object *o = &objects[i];
        if (o->tls_memsz && o->tls_filesz)     /* the rest is mmap's zeros */
            memcpy((void *)(tp - o->tls_offset), (const void *)o->tls_image, o->tls_filesz);
    }
    uint64_t *tcb = (uint64_t *)tp;
    tcb[0] = tp;
    tcb[1] = tls_blocks;                        /* into the list of live blocks */
    tcb[2] = (uint64_t)base;
    tcb[3] = size;
    tls_blocks = tp;
    return (void *)tp;
}

static void tls_free(void *tp)
{
    uint64_t *tcb = tp;
    if (!tp || tcb[0] != (uint64_t)tp)
        return;
    for (uint64_t *link = &tls_blocks; *link; link = &((uint64_t *)*link)[1])
        if (*link == (uint64_t)tp) {
            *link = tcb[1];
            break;
        }
    sys_munmap(tcb[2], tcb[3]);
}

static uint64_t thread_pointer(void)
{
    uint64_t tp;
    __asm__ volatile("mov %%fs:0, %0" : "=r"(tp));
    return tp;
}

/* What code compiled for a library (-fPIC, "general dynamic") calls to find
   a thread-local: its module and offset in, the calling thread's address
   out. Every block is static (made with the thread), so no lazy
   allocation: just arithmetic. Programs and libraries are linked to this
   one, whoever else defines the name. */
struct tls_index {
    uint64_t module, offset;
};

static void *tls_get_addr(const struct tls_index *ti)
{
    return (void *)(thread_pointer() - tls_offsets[ti->module] + ti->offset);
}

/* ---- Loading a library --------------------------------------------------------- */

static int has_slash(const char *s)
{
    for (; *s; s++)
        if (*s == '/')
            return 1;
    return 0;
}

static int find_object(const char *name)
{
    for (int i = 1; i < nobjects; i++)
        if (!strcmp(objects[i].name, name))
            return i;
    return -1;
}

/* Read the whole file into fresh memory. */
static uint8_t *read_file(const char *path, uint64_t *size, struct object *o)
{
    struct fs_stat st;
    int64_t h = fs_open(path, FS_READ_ACCESS, 0, &st);
    if (h < 0)
        return NULL;
    o->inode = st.inode;
    o->volume = st.volume;
    o->file_size = st.size;
    o->file_time = st.mtime;
    int64_t buf = st.size ? sys_mmap(0, st.size) : -1;
    if (buf < 0) {
        fs_close((uint32_t)h);
        return NULL;
    }
    uint64_t n = 0;
    while (n < st.size) {
        int64_t got = fs_read((uint32_t)h, n, (uint8_t *)buf + n, st.size - n);
        if (got <= 0)
            break;
        n += (uint64_t)got;
    }
    fs_close((uint32_t)h);
    if (n != st.size) {
        sys_munmap((uint64_t)buf, st.size);
        return NULL;
    }
    *size = n;
    return (uint8_t *)buf;
}

static int in_file(uint64_t offset, uint64_t len, uint64_t size)
{
    return offset <= size && len <= size - offset;
}

/* ---- A pack's own libraries ($ORIGIN) ------------------------------------------- */

/* The program's pack, "/apps/<name>", once its path is believed; "" if not. */
static char pack_root[128];

/* o->dir: the folder of `path` (an absolute path), or "". */
static void set_dir(struct object *o, const char *path)
{
    o->dir[0] = '\0';
    const char *slash = NULL;
    for (const char *p = path; *p; p++)
        if (*p == '/')
            slash = p;
    size_t n = slash ? (size_t)(slash - path) : 0;
    if (path[0] != '/' || !slash || n >= sizeof o->dir)
        return;
    memcpy(o->dir, path, n);
    o->dir[n] = '\0';
    if (!n)
        memcpy(o->dir, "/", 2);
}

/* Make an absolute path plain, in place: no "", "." or ".." parts (".."
   above / stays at /). 0 if it does not fit or is not absolute. */
static int plain_path(char *path, size_t cap)
{
    char out[300];
    size_t n = 0;
    if (path[0] != '/')
        return 0;
    const char *p = path;
    while (*p) {
        while (*p == '/')
            p++;
        const char *start = p;
        while (*p && *p != '/')
            p++;
        size_t len = (size_t)(p - start);
        if (len == 0 || (len == 1 && start[0] == '.'))
            continue;
        if (len == 2 && start[0] == '.' && start[1] == '.') {
            while (n > 0 && out[n - 1] != '/')
                n--;
            if (n > 0)
                n--;                    /* the slash before it */
            continue;
        }
        if (n + 1 + len + 1 > sizeof out)
            return 0;
        out[n++] = '/';
        memcpy(out + n, start, len);
        n += len;
    }
    if (n == 0)
        out[n++] = '/';
    if (n + 1 > cap)
        return 0;
    memcpy(path, out, n);
    path[n] = '\0';
    return 1;
}

static int file_exists(const char *path)
{
    struct fs_stat st;
    int64_t h = fs_open(path, FS_READ_ACCESS, 0, &st);
    if (h < 0)
        return 0;
    fs_close((uint32_t)h);
    return 1;
}

/* <name> in one of o's RUNPATH folders that start with $ORIGIN (or
   ${ORIGIN}), made plain and inside the program's pack: its path in out. */
static int find_in_runpath(const struct object *o, const char *name, char *out, size_t cap)
{
    if (!o->runpath || !o->dir[0] || !pack_root[0])
        return 0;
    size_t root = strlen(pack_root);
    for (const char *p = o->runpath; *p;) {
        const char *end = p;
        while (*end && *end != ':')
            end++;
        size_t len = (size_t)(end - p), skip = 0;
        if (len >= 7 && !memcmp(p, "$ORIGIN", 7))
            skip = 7;
        else if (len >= 9 && !memcmp(p, "${ORIGIN}", 9))
            skip = 9;
        if (skip && (len == skip || p[skip] == '/')) {
            char path[300];
            size_t dl = strlen(o->dir), rl = len - skip, nl = strlen(name);
            if (dl + rl + 1 + nl + 1 <= sizeof path) {
                memcpy(path, o->dir, dl);
                memcpy(path + dl, p + skip, rl);
                path[dl + rl] = '/';
                memcpy(path + dl + rl + 1, name, nl + 1);
                if (plain_path(path, sizeof path) && strlen(path) < cap &&
                    !memcmp(path, pack_root, root) && path[root] == '/' && file_exists(path)) {
                    memcpy(out, path, strlen(path) + 1);
                    return 1;
                }
            }
        }
        p = *end ? end + 1 : end;
    }
    return 0;
}

/* The program's path, from RAT_EXE in its environment (argv + argc + 1),
   believed only if that file's ELF header and program headers are the
   ones the kernel loaded (at prog_phdr). Then the program's folder and,
   if it is in /apps/<name>/, its pack. */
static void find_program(uint64_t argc, uint64_t argv, uint64_t prog_phdr, uint64_t prog_phnum)
{
    if (!prog_phdr || !prog_phnum || prog_phnum > 64 || argc > 64 ||
        argv < 0x7F0000000000ull || argv >= 0x7FFFFFFFF000ull)
        return;
    /* The kernel put the pointers and strings at the top of the stack
       (as main's argc and argv), below 0x7FFFFFFFF000: stay there. */
    const uint64_t top = 0x7FFFFFFFF000ull;
    char **envp = (char **)argv + argc + 1;
    const char *exe = NULL;
    for (int i = 0; i < 256 && (uint64_t)&envp[i + 1] <= top && envp[i]; i++)
        if ((uint64_t)envp[i] >= argv && (uint64_t)envp[i] + 8 < top &&
            !memcmp(envp[i], "RAT_EXE=", 8))
            exe = envp[i] + 8;
    if (!exe || exe[0] != '/')
        return;
    size_t exe_len = 0;
    while (exe_len < 256 && (uint64_t)(exe + exe_len) < top && exe[exe_len])
        exe_len++;
    if (exe_len >= 256 || (uint64_t)(exe + exe_len) >= top)
        return;
    struct fs_stat st;
    int64_t h = fs_open(exe, FS_READ_ACCESS, 0, &st);
    if (h < 0)
        return;
    struct elf_header eh;
    static struct elf_phdr ph[64];
    uint64_t want = prog_phnum * sizeof(struct elf_phdr);
    int same = fs_read((uint32_t)h, 0, (uint8_t *)&eh, sizeof eh) == (int64_t)sizeof eh &&
               eh.phnum == prog_phnum && eh.phentsize == sizeof(struct elf_phdr) &&
               fs_read((uint32_t)h, eh.phoff, (uint8_t *)ph, want) == (int64_t)want &&
               !memcmp(ph, (const void *)prog_phdr, want);
    fs_close((uint32_t)h);
    if (!same)
        return;
    char path[256];
    memcpy(path, exe, strlen(exe) + 1);
    if (!plain_path(path, sizeof path))
        return;
    set_dir(&objects[0], path);
    if (!memcmp(path, "/apps/", 6)) {
        const char *name_end = path + 6;
        while (*name_end && *name_end != '/')
            name_end++;
        size_t n = (size_t)(name_end - path);
        if (*name_end == '/' && n > 6 && n < sizeof pack_root) {
            memcpy(pack_root, path, n);
            pack_root[n] = '\0';
        }
    }
}

/* The library loaded from the file at `path`, whatever name that has: its
   index, or -1. dlopen("/lib/libz.so.1") when a program came with libz.so.1
   must not make a second one, with variables of its own. */
static int find_file(const char *path)
{
    struct fs_stat st;
    if (fs_stat(path, &st) < 0 || !st.volume)
        return -1;
    for (int i = 0; i < nobjects; i++)
        if (objects[i].volume == st.volume && objects[i].inode == st.inode &&
            objects[i].file_size == st.size && objects[i].file_time == st.mtime)
            return i;
    return -1;
}

/* Load the library at `path` (called `name`) and add it to the objects:
   its index. If its file, or its soname is one already loaded (dlopen("/lib/libz.so")
   when libz.so.1 is), that one's index instead, and the new copy goes.
   The file is untrusted: every offset and size in it is checked against
   the file before use. */
static int load_object(const char *path, const char *name)
{
    if (nobjects == MAX_OBJECTS)
        fail("needs too many libraries; at", name);
    size_t len = strlen(name);
    if (len == 0 || len >= sizeof(objects[0].name))
        fail("needs a library with a bad name:", name);
    int loaded = find_file(path);
    if (loaded >= 0)
        return loaded;
    struct object *o = &objects[nobjects];
    memset(o, 0, sizeof(*o));
    memcpy(o->name, name, len + 1);
    set_dir(o, path);

    uint64_t size;
    uint8_t *file = read_file(path, &size, o);
    if (!file)
        fail("cannot open", path);

    const struct elf_header *h = (const struct elf_header *)file;
    if (size < sizeof(*h) || memcmp(h->ident, "\177ELF\2\1", 6) != 0 ||
        h->type != ET_DYN || h->machine != EM_X86_64 || h->phentsize != sizeof(struct elf_phdr) ||
        !in_file(h->phoff, (uint64_t)h->phnum * sizeof(struct elf_phdr), size))
        fail(path, "is not an x86-64 shared library");
    const struct elf_phdr *ph = (const struct elf_phdr *)(file + h->phoff);

    /* The span of its segments: one region holds them all, so their
       distances stay what the linker made them. */
    uint64_t low = ~0ull, high = 0, dynamic = 0;
    const struct elf_phdr *tls = NULL;
    for (int i = 0; i < h->phnum; i++) {
        if (ph[i].type == PT_DYNAMIC)
            dynamic = ph[i].vaddr;
        if (ph[i].type == PT_TLS && ph[i].memsz)
            tls = &ph[i];
        if (ph[i].type == PT_GNU_RELRO) {
            o->relro = ph[i].vaddr;
            o->relro_size = ph[i].memsz;
        }
        if (ph[i].type != PT_LOAD || ph[i].memsz == 0)
            continue;
        if (o->nsegments == MAX_SEGMENTS)
            fail(path, "has too many segments");
        if (ph[i].filesz > ph[i].memsz || !in_file(ph[i].offset, ph[i].filesz, size) ||
            ph[i].vaddr + ph[i].memsz < ph[i].vaddr || ph[i].vaddr + ph[i].memsz > (1ull << 40))
            fail(path, "has a bad segment");
        o->segments[o->nsegments++] = ph[i];
        if (ph[i].vaddr < low)
            low = ph[i].vaddr;
        if (ph[i].vaddr + ph[i].memsz > high)
            high = ph[i].vaddr + ph[i].memsz;
    }
    if (!o->nsegments || !dynamic || dynamic < low || dynamic >= high)
        fail(path, "has no segments or no dynamic table");
    if (tls && (tls->vaddr < low || tls->vaddr + tls->filesz > high))
        fail(path, "has a bad thread-local segment");
    low &= ~(PAGE - 1);
    high = (high + PAGE - 1) & ~(PAGE - 1);

    int64_t region = sys_mmap(0, high - low);
    if (region < 0)
        fail("out of memory for", path);
    o->base = (uint64_t)region - low;
    for (int i = 0; i < o->nsegments; i++)      /* the rest stays zero: .bss */
        memcpy((void *)(o->base + o->segments[i].vaddr), file + o->segments[i].offset,
               o->segments[i].filesz);
    o->dynamic = (const struct elf_dyn *)(o->base + dynamic);
    const char *soname = read_dynamic(o);
    if (soname && strcmp(soname, o->name)) {
        int same = find_object(soname);
        if (same >= 0) {                        /* loaded already, by another name */
            sys_munmap((uint64_t)region, high - low);
            sys_munmap((uint64_t)file, size);
            return same;
        }
        if (strlen(soname) < sizeof(o->name))
            memcpy(o->name, soname, strlen(soname) + 1);    /* known by it from now on */
    }
    /* Only now: dlopen("/lib/libc.so") of the libc.so loaded at the start
       is fine, and gives that one (tcc does it). */
    if (tls) {
        note_tls(o, tls);                       /* (tls points into the file) */
        if (tls_fixed)
            tls_place(o);                       /* dlopened: in the surplus */
    }
    sys_munmap((uint64_t)file, size);
    return nobjects++;
}

/* Load <name>, as a DT_NEEDED entry of objects[from] names it: from a
   $ORIGIN folder of its RUNPATH inside the program's pack, else /lib, else
   /usr/local/lib. */
static int load_library(const char *name, int from)
{
    size_t len = strlen(name);
    if (len == 0 || len >= sizeof(objects[0].name) || has_slash(name))
        fail("needs a library with a bad name:", name);
    char found[300];
    if (from >= 0 && from < nobjects && find_in_runpath(&objects[from], name, found, sizeof found))
        return load_object(found, name);
    char path[sizeof(objects[0].name) + sizeof(LIB_DIR)];
    memcpy(path, LIB_DIR, sizeof(LIB_DIR) - 1);
    memcpy(path + sizeof(LIB_DIR) - 1, name, len + 1);
    /* Not the system's: one an administrator put in /usr/local (only root
       writes there, as in /lib). */
    char local[sizeof(objects[0].name) + sizeof(LOCAL_DIR)];
    memcpy(local, LOCAL_DIR, sizeof(LOCAL_DIR) - 1);
    memcpy(local + sizeof(LOCAL_DIR) - 1, name, len + 1);
    if (!file_exists(path) && file_exists(local))
        return load_object(local, name);
    return load_object(path, name);
}

/* Every library the objects from `first` on need, breadth first (at the
   start: the program's, then theirs). */
static void load_all(int first)
{
    for (int i = first; i < nobjects; i++) {
        for (const struct elf_dyn *d = objects[i].dynamic; d->tag != DT_NULL; d++) {
            if (d->tag != DT_NEEDED)
                continue;
            const char *name = objects[i].strtab + d->val;
            if (find_object(name) < 0)
                load_library(name, i);
        }
    }
}

/* ---- Symbols --------------------------------------------------------------------- */

/* The System V ELF hash of a symbol name: buckets[hash % nbucket] starts
   the chain of the symbols with that hash (mod nbucket). */
static uint32_t elf_hash(const char *name)
{
    uint32_t h = 0;
    for (const uint8_t *p = (const uint8_t *)name; *p; p++) {
        h = (h << 4) + *p;
        uint32_t g = h & 0xF0000000u;
        if (g)
            h ^= g >> 24;
        h &= ~g;
    }
    return h;
}

/* What a lookup is for. A program linked without -fPIC that takes the
   address of a library function gets a PLT entry that stands for the
   function everywhere (its "canonical address"): the program's symbol is
   undefined (SHN_UNDEF) but has a value, and pointers to the function must
   all be that address, or comparing them would fail. Calls through the
   program's own PLT must not resolve to it, though: they would call
   themselves. */
enum lookup { FOR_POINTER, FOR_CALL, FOR_COPY };

/* Find `name` in one object: its address, or 0. */
static uint64_t find_in(const struct object *o, const char *name, uint32_t hash, enum lookup why,
                        const struct elf_sym **found)
{
    uint32_t nbucket = o->hash[0];
    const uint32_t *buckets = o->hash + 2, *chains = buckets + nbucket;
    if (nbucket == 0)
        return 0;
    for (uint32_t i = buckets[hash % nbucket]; i != 0; i = chains[i]) {
        const struct elf_sym *s = &o->symtab[i];
        int bind = s->info >> 4;
        if ((bind != STB_GLOBAL && bind != STB_WEAK) || strcmp(o->strtab + s->name, name))
            continue;
        if (s->shndx == SHN_UNDEF && (s->value == 0 || why != FOR_POINTER))
            continue;                   /* not a definition (see enum lookup) */
        *found = s;
        if ((s->info & 0xF) == STT_TLS)     /* dlsym: this thread's copy */
            return o->tls_module ? thread_pointer() - o->tls_offset + s->value : 0;
        return o->base + s->value;
    }
    return 0;
}

/* The program first, then the libraries in load order; a copy relocation
   wants the library's own variable, so it skips the program. */
static uint64_t lookup(const char *name, enum lookup why, const struct elf_sym **found)
{
    if (!strcmp(name, "__tls_get_addr"))
        return (uint64_t)tls_get_addr;  /* ours: it knows the layout */
    uint32_t hash = elf_hash(name);
    for (int i = why == FOR_COPY ? 1 : 0; i < nobjects; i++) {
        uint64_t a = find_in(&objects[i], name, hash, why, found);
        if (a)
            return a;
    }
    return 0;
}

/* A thread-local symbol's definition: in the object itself if it is local
   to it (or index 0, as "local dynamic" code has), else looked up like any
   symbol. Its object, and its offset in that object's block. */
static const struct object *tls_definition(const struct object *o, uint32_t index,
                                           uint64_t *value)
{
    *value = 0;
    if (index == 0)
        return o;
    const struct elf_sym *sym = &o->symtab[index];
    if ((sym->info >> 4) == STB_LOCAL) {
        *value = sym->value;
        return o;
    }
    const char *name = o->strtab + sym->name;
    uint32_t hash = elf_hash(name);
    for (int i = 0; i < nobjects; i++) {
        const struct object *d = &objects[i];
        uint32_t nbucket = d->hash[0];
        const uint32_t *buckets = d->hash + 2, *chains = buckets + nbucket;
        for (uint32_t k = nbucket ? buckets[hash % nbucket] : 0; k != 0; k = chains[k]) {
            const struct elf_sym *s = &d->symtab[k];
            int bind = s->info >> 4;
            if ((bind == STB_GLOBAL || bind == STB_WEAK) && s->shndx != SHN_UNDEF &&
                (s->info & 0xF) == STT_TLS && !strcmp(d->strtab + s->name, name)) {
                *value = s->value;
                return d;
            }
        }
    }
    fail("undefined thread-local symbol", name);
}

/* ---- Relocation ------------------------------------------------------------------ */

static void relocate_table(struct object *o, const struct elf_rela *r, uint64_t bytes)
{
    for (uint64_t n = 0; n < bytes / sizeof(*r); n++, r++) {
        uint32_t type = (uint32_t)r->info, index = (uint32_t)(r->info >> 32);
        uint64_t *where = (uint64_t *)(o->base + r->offset);
        if (type == R_X86_64_NONE)
            continue;
        if (type == R_X86_64_RELATIVE) {        /* no symbol: base + addend */
            *where = o->base + r->addend;
            continue;
        }
        if (type == R_X86_64_DTPMOD64 || type == R_X86_64_DTPOFF64 ||
            type == R_X86_64_TPOFF64) {         /* thread-locals */
            uint64_t value;
            const struct object *d = tls_definition(o, index, &value);
            if (!d->tls_module)
                fail(d->name, "has no thread-local storage for a thread-local symbol");
            if (type == R_X86_64_DTPMOD64)
                *where = d->tls_module;
            else if (type == R_X86_64_DTPOFF64)
                *where = value + (uint64_t)r->addend;
            else                                /* below the thread pointer */
                *where = value + (uint64_t)r->addend - d->tls_offset;
            continue;
        }

        const struct elf_sym *sym = &o->symtab[index];
        const char *name = o->strtab + sym->name;
        enum lookup why = type == R_X86_64_JUMP_SLOT ? FOR_CALL
                        : type == R_X86_64_COPY ? FOR_COPY : FOR_POINTER;
        const struct elf_sym *def = NULL;
        uint64_t s = lookup(name, why, &def);
        if (!s) {
            if ((sym->info >> 4) == STB_WEAK && type != R_X86_64_COPY) {
                *where = 0;                     /* an absent weak symbol is 0 */
                continue;
            }
            fail("undefined symbol", name);
        }
        switch (type) {
        case R_X86_64_64:
            *where = s + r->addend;
            break;
        case R_X86_64_GLOB_DAT:
        case R_X86_64_JUMP_SLOT:
            *where = s;
            break;
        case R_X86_64_COPY:
            if (def->size != sym->size)
                fail("variable changed size in its library:", name);
            memcpy(where, (const void *)s, sym->size);
            break;
        default:
            fail("unsupported relocation type in", o->name);
        }
    }
}

/* ---- Permissions and constructors ------------------------------------------------- */

static void protect(struct object *o)
{
    for (int i = 0; i < o->nsegments; i++) {
        const struct elf_phdr *s = &o->segments[i];
        uint64_t from = (o->base + s->vaddr) & ~(PAGE - 1);
        uint64_t to = (o->base + s->vaddr + s->memsz + PAGE - 1) & ~(PAGE - 1);
        uint64_t prot = RAT_PROT_READ | (s->flags & PF_W ? RAT_PROT_WRITE : 0) |
                        (s->flags & PF_X ? RAT_PROT_EXEC : 0);
        if ((prot & RAT_PROT_WRITE) && (prot & RAT_PROT_EXEC))
            fail(o->name, "has a writable and executable segment");
        if (sys_mprotect(from, to - from, prot) < 0)
            fail("cannot set the permissions of", o->name);
    }
    /* RELRO: data written only by relocation (the GOT, pointers in
       constant tables), read-only from now on. Whole pages only: the
       part of its last page that is ordinary data stays writable. */
    if (o->relro_size) {
        uint64_t from = (o->base + o->relro) & ~(PAGE - 1);
        uint64_t to = (o->base + o->relro + o->relro_size) & ~(PAGE - 1);
        if (to > from && sys_mprotect(from, to - from, RAT_PROT_READ) < 0)
            fail("cannot make the relocated data of", o->name);
    }
}

static void run_constructors(const struct object *o)
{
    for (uint64_t i = 0; i < o->init_arraysz / sizeof(uint64_t); i++) {
        uint64_t f = o->init_array[i];
        if (f != 0 && f != ~0ull)
            ((void (*)(void))f)();
    }
}

/* ---- dlopen and dlsym (lib/ldso_api.h) ----------------------------------------- */

/* Relocate, protect and construct the objects from `first` on: steps 3
   and 4 for what was just loaded. */
static void finish(int first)
{
    for (int i = nobjects - 1; i >= first; i--) {
        relocate_table(&objects[i], objects[i].rela, objects[i].relasz);
        relocate_table(&objects[i], objects[i].jmprel, objects[i].pltrelsz);
    }
    if (first == 0) {                   /* the start: the main thread's block */
        void *tp = tls_new();
        if (!tp || sys_set_fs_base((uint64_t)tp) < 0)
            fail("out of memory for", "thread-local storage");
    } else {                            /* dlopened: into every thread's block */
        for (int i = first; i < nobjects; i++)
            if (objects[i].tls_memsz)
                for (uint64_t tp = tls_blocks; tp; tp = ((const uint64_t *)tp)[1])
                    tls_fill(tp, &objects[i]);
    }
    for (int i = first > 1 ? first : 1; i < nobjects; i++)
        protect(&objects[i]);
    for (int i = nobjects - 1; i >= (first > 1 ? first : 1); i--)
        run_constructors(&objects[i]);
}

static void *dl_open(const char *file)
{
    if (!file)
        return &objects[0];                     /* the program: everything */
    /* By name: one already loaded is that one. */
    int i = has_slash(file) ? -1 : find_object(file);
    if (i >= 0)
        return &objects[i];

    int first = nobjects;
    static uint64_t used_before;        /* (static: kept across the throw) */
    static int modules_before;
    used_before = tls_used;
    modules_before = tls_modules;
    if (ldso_catch(catch_ctx)) {
        /* fail() threw: forget what this call added (its memory stays
           allocated: it may be half relocated, and nothing points to it),
           and the thread-local room it took. */
        catching = 0;
        nobjects = first;
        tls_used = used_before;
        tls_modules = modules_before;
        return NULL;
    }
    catching = 1;
    const char *base = file;                    /* (after the catch: a throw may clobber it) */
    for (const char *p = file; *p; p++)
        if (*p == '/')
            base = p + 1;
    i = has_slash(file) ? load_object(file, base) : load_library(file, 0);  /* the program's RUNPATH */
    if (i >= first) {                           /* new: what it needs, then steps 3 and 4 */
        load_all(first);
        finish(first);
    }
    catching = 0;
    return &objects[i];
}

/* The object a handle stands for, or NULL if it is not one of ours. */
static struct object *handle_object(void *handle)
{
    struct object *o = handle;
    if (o < &objects[0] || o >= &objects[nobjects] ||
        ((uint64_t)o - (uint64_t)objects) % sizeof(struct object))
        return NULL;
    return o;
}

static void *dl_sym(void *handle, const char *name)
{
    const struct elf_sym *def;
    uint32_t hash = elf_hash(name);
    uint64_t a = 0;
    struct object *o = handle ? handle_object(handle) : &objects[0];
    if (!o) {
        rat_snprintf(dl_error, sizeof dl_error, "not a handle dlopen gave");
        dl_has_error = 1;
        return NULL;
    }
    if (o == &objects[0]) {
        a = lookup(name, FOR_POINTER, &def);    /* everything, the program first */
    } else {
        /* The library, then those it needs, breadth first. */
        int order[MAX_OBJECTS], n = 0;
        order[n++] = (int)(o - objects);
        for (int k = 0; k < n && !a; k++) {
            const struct object *ob = &objects[order[k]];
            a = find_in(ob, name, hash, FOR_POINTER, &def);
            for (const struct elf_dyn *d = ob->dynamic; !a && d->tag != DT_NULL; d++) {
                if (d->tag != DT_NEEDED)
                    continue;
                int dep = find_object(ob->strtab + d->val), seen = 0;
                for (int m = 0; m < n; m++)
                    seen |= order[m] == dep;
                if (dep >= 0 && !seen && n < MAX_OBJECTS)
                    order[n++] = dep;
            }
        }
    }
    if (!a) {
        rat_snprintf(dl_error, sizeof dl_error, "undefined symbol %s", name);
        dl_has_error = 1;
    }
    return (void *)a;
}

static const char *dl_err(void)
{
    if (!dl_has_error)
        return NULL;
    dl_has_error = 0;
    return dl_error;
}

static const struct ldso_api api = {
    LDSO_API_MAGIC, LDSO_API_VERSION, dl_open, dl_sym, dl_err, tls_new, tls_free,
};

/* ---- Start ------------------------------------------------------------------------ */

int main(uint64_t arg0, uint64_t arg1, uint64_t prog_entry, uint64_t prog_dynamic,
         uint64_t prog_phdr, uint64_t prog_phnum)
{
    if (!prog_entry) {
        rat_printf("ld.so: the dynamic loader starts dynamically linked programs; "
                   "it does not run by itself\n");
        return 127;
    }
    /* argv[0] names the program in messages, when there is a command
       line (argc 1..64 and a pointer into the stack). */
    if (arg0 >= 1 && arg0 <= 64 && arg1 >= 0x7F0000000000ull && arg1 < 0x7FFFFFFFF000ull)
        program = ((const char **)arg1)[0];

    struct object *prog = &objects[0];
    memcpy(prog->name, "the program", 12);
    prog->base = 0;
    prog->dynamic = (const struct elf_dyn *)prog_dynamic;
    read_dynamic(prog);
    nobjects = 1;
    /* A program started set-ID has its caller's environment: no RAT_EXE
       (so no $ORIGIN libraries), only /lib's. */
    struct rat_ids ids;
    if (sys_getids(&ids) == 0 && !ids.secure)
        find_program(arg0, arg1, prog_phdr, prog_phnum);     /* for $ORIGIN */
    /* The program's headers (the kernel says where): its thread-locals. */
    const struct elf_phdr *ph = (const struct elf_phdr *)prog_phdr;
    for (uint64_t i = 0; ph && i < prog_phnum; i++)
        if (ph[i].type == PT_TLS && ph[i].memsz)
            note_tls(prog, &ph[i]);

    load_all(0);
    tls_layout();                       /* before relocation: TPOFF64 needs it */

    /* Libraries first, the most deeply needed first, the program last: a
       copy relocation must copy a variable's final value, after its own
       library has relocated it. The program is not protected here, and
       its own constructors are its start code's business (crt0); the
       libraries' run here. */
    finish(0);

    ldso_jump(prog_entry, arg0, arg1, &api);
}
