/* src/user/lib/ffi/leptos_closures.c - closure memory for libffi on LeptOS.
 *
 * A closure is a function pointer made at run time: calling it runs
 * libffi's closure code, which hands the arguments to a C function along
 * with user data (ffi_prep_closure_loc). Its entry point must be
 * executable code, and LeptOS never lets a page be writable and
 * executable at once (W^X).
 *
 * Upstream solves the same problem in closures.c and tramp.c, with
 * "static trampolines": unix64.S holds a page of identical trampolines
 * (trampoline_code_table, from ffi_tramp_arch), and each one jumps to the
 * target whose address, with its data, sits in the page right after it.
 * Upstream maps that code page from libffi's own file (found through
 * /proc/self/maps) above a writable parameter page. LeptOS cannot map
 * files, so this file builds the same layout from anonymous memory:
 *
 *   mmap two pages read+write
 *   copy the code table into the first, then mprotect it read+execute
 *   the second stays read+write: one {data, target} pair per trampoline
 *
 * The code is libffi's own, copied from its read-only text, and never
 * written again; only the parameters change. So the copy is as
 * trustworthy as upstream's mapping, and nothing is writable and
 * executable. This replaces closures.c and tramp.c (not built): the same
 * functions, with the same contracts, which ffi64.c and ffiw64.c call.
 *
 * The closure itself (ffi_closure: cif, function, user data) is ordinary
 * malloc memory; its ftramp field names its trampoline slot. A closure
 * whose memory the caller manages itself (not from ffi_closure_alloc) has
 * no slot: ffi_prep_closure_loc then writes upstream's dynamic trampoline
 * into it, which the caller must make executable itself. */

#include <fficonfig.h>
#include <ffi.h>
#include <ffi_common.h>
#include <tramp.h>

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

/* ffi64.c: the code table, the size of one trampoline and of the table. */
void *ffi_tramp_arch(size_t *tramp_size, size_t *map_size);

/* What a trampoline reads from the page after it (upstream's tramp_parm). */
struct parm {
    void *data;
    void *target;
};

struct table;

struct slot {
    struct table *table;
    struct slot *next;      /* on its table's free list */
    void *owner;            /* the closure it serves; NULL if none */
};

/* One code page and one parameter page, with a slot per trampoline. */
struct table {
    struct table *next;
    char *code;             /* map_size bytes, read+execute */
    char *parm;             /* the map_size bytes after it, read+write */
    struct slot *free;
    size_t nfree;
    struct slot slots[];
};

static struct {
    int ready;
    const char *text;       /* the code table in libffi's text */
    size_t size;            /* one trampoline */
    size_t map_size;        /* the whole table: one page */
    size_t count;           /* trampolines per table */
    struct table *tables;
    size_t ntables;
} g;

/* Taken around every change to the tables, should two threads make or
 * free closures at once. */
static volatile char g_lock;

static void lock(void)
{
    while (__atomic_test_and_set(&g_lock, __ATOMIC_ACQUIRE))
        ;
}

static void unlock(void)
{
    __atomic_clear(&g_lock, __ATOMIC_RELEASE);
}

static int init(void)
{
    if (!g.ready) {
        g.text = ffi_tramp_arch(&g.size, &g.map_size);
        if (g.text == NULL || g.size == 0)
            return 0;
        g.count = g.map_size / g.size;
        g.ready = 1;
    }
    return 1;
}

static struct table *table_new(void)
{
    char *mem = mmap(NULL, g.map_size * 2, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mem == MAP_FAILED)
        return NULL;
    memcpy(mem, g.text, g.map_size);
    if (mprotect(mem, g.map_size, PROT_READ | PROT_EXEC) != 0) {
        munmap(mem, g.map_size * 2);
        return NULL;
    }

    struct table *t = malloc(sizeof(*t) + g.count * sizeof(struct slot));
    if (t == NULL) {
        munmap(mem, g.map_size * 2);
        return NULL;
    }
    t->code = mem;
    t->parm = mem + g.map_size;
    t->free = NULL;
    for (size_t i = g.count; i-- > 0;) {
        t->slots[i].table = t;
        t->slots[i].owner = NULL;
        t->slots[i].next = t->free;
        t->free = &t->slots[i];
    }
    t->nfree = g.count;
    t->next = g.tables;
    g.tables = t;
    g.ntables++;
    return t;
}

static void table_free(struct table *t)
{
    struct table **p = &g.tables;
    while (*p != t)
        p = &(*p)->next;
    *p = t->next;
    g.ntables--;
    munmap(t->code, g.map_size * 2);
    free(t);
}

static struct slot *slot_alloc(void)
{
    struct table *t;
    lock();
    for (t = g.tables; t != NULL && t->nfree == 0; t = t->next)
        ;
    if (t == NULL)
        t = table_new();
    struct slot *s = NULL;
    if (t != NULL) {
        s = t->free;
        t->free = s->next;
        t->nfree--;
        s->next = NULL;
    }
    unlock();
    return s;
}

static void slot_free(struct slot *s)
{
    struct table *t = s->table;
    lock();
    s->owner = NULL;
    s->next = t->free;
    t->free = s;
    /* An empty table goes, unless it is the last one. */
    if (++t->nfree == g.count && g.ntables > 1)
        table_free(t);
    unlock();
}

/* The slot P is, if it is one: a pointer read from a closure may be
 * anything, so it is only compared, never followed, until found. */
static struct slot *slot_find(const void *p)
{
    struct slot *found = NULL;
    lock();
    for (struct table *t = g.tables; t != NULL; t = t->next) {
        uintptr_t first = (uintptr_t)t->slots, a = (uintptr_t)p;
        if (a >= first && a < first + g.count * sizeof(struct slot)) {
            if ((a - first) % sizeof(struct slot) == 0)
                found = (struct slot *)p;
            break;
        }
    }
    unlock();
    return found;
}

static size_t slot_index(const struct slot *s)
{
    return (size_t)(s - s->table->slots);
}

/* The slot serving the closure at DATA, if it came from ffi_closure_alloc. */
static struct slot *closure_slot(void *data)
{
    struct slot *s = slot_find(((ffi_closure *)data)->ftramp);
    return s != NULL && s->owner == data ? s : NULL;
}

/* ---- tramp.h ---------------------------------------------------------- */

int ffi_tramp_is_supported(void)
{
    lock();
    int ok = init();
    unlock();
    return ok;
}

void *ffi_tramp_alloc(int flags)
{
    if (flags != 0 || !ffi_tramp_is_supported())
        return NULL;
    return slot_alloc();
}

void ffi_tramp_set_parms(void *tramp, void *target, void *data)
{
    struct slot *s = tramp;
    struct parm *p = (struct parm *)(s->table->parm + slot_index(s) * g.size);
    lock();
    p->target = target;
    p->data = data;
    unlock();
}

void *ffi_tramp_get_addr(void *tramp)
{
    struct slot *s = tramp;
    return s->table->code + slot_index(s) * g.size;
}

void ffi_tramp_free(void *tramp)
{
    slot_free(tramp);
}

/* ---- closures.c ------------------------------------------------------- */

void *ffi_closure_alloc(size_t size, void **code)
{
    if (code == NULL || size < sizeof(ffi_closure))
        return NULL;
    void *c = malloc(size);
    if (c == NULL)
        return NULL;
    struct slot *s = ffi_tramp_alloc(0);
    if (s == NULL) {
        free(c);
        return NULL;
    }
    s->owner = c;
    ((ffi_closure *)c)->ftramp = s;
    *code = ffi_tramp_get_addr(s);
    return c;
}

void ffi_closure_free(void *ptr)
{
    if (ptr == NULL)
        return;
    struct slot *s = closure_slot(ptr);
    if (s != NULL)
        slot_free(s);
    free(ptr);
}

int ffi_tramp_is_present(void *closure)
{
    return closure_slot(closure) != NULL;
}

void *ffi_data_to_code_pointer(void *data)
{
    struct slot *s = closure_slot(data);
    return s != NULL ? ffi_tramp_get_addr(s) : data;
}
