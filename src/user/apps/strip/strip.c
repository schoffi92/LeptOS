/*
 * strip - programs and shared libraries without their symbol table and
 * debug information: what they need to run stays, byte for byte.
 *
 *   strip prog...                each in place
 *   strip -o small prog          the result in another file
 *   strip -g prog                debug information only, the symbols stay
 *   strip -R .comment prog       this section too (one that is not loaded)
 *
 * Also --strip-all (-s), --strip-debug (-S, -d) and --strip-unneeded, as
 * GNU's; -p, -x, -X, -D and -v are accepted. Object files (.o) and
 * archives (.a) are left, or copied, as they are: linking needs their
 * symbols.
 *
 * What is loaded keeps its place in the file, so the program headers stay
 * as they are; behind it come the other sections that are kept, the names
 * and a new section table.
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "objfile.h"
#include "tool.h"

enum { SYMTAB = 2, STRTAB = 3, RELA = 4, NOBITS = 8, REL = 9 };
enum { ALLOC = 2, INFO_LINK = 0x40 };

static int debug_only;
static const char *also[32];            /* -R */
static int nalso;

struct section {
    const uint8_t *h;                   /* its header in the file */
    const char *name;
    uint64_t off, size;
    uint32_t type, link, info, to;      /* to: its new number, 0: gone */
    uint64_t flags;
    uint8_t *data;                      /* a table made anew */
};

struct out {
    uint8_t *d;
    size_t n, cap;
};

static void put_le(uint8_t *p, uint64_t v, int n)
{
    for (; n--; v >>= 8)
        *p++ = (uint8_t)v;
}

static size_t append(struct out *o, const void *d, size_t n, size_t align)
{
    size_t at = (o->n + align - 1) / align * align;
    if (at + n > o->cap) {
        o->cap = (at + n) * 2;
        o->d = tool_grow(o->d, o->cap);
    }
    memset(o->d + o->n, 0, at - o->n);
    if (n)
        memcpy(o->d + at, d, n);
    o->n = at + n;
    return at;
}

static int is_debug(const char *s)
{
    return !strncmp(s, ".debug", 6) || !strncmp(s, ".zdebug", 7) || !strncmp(s, ".stab", 5) ||
           !strncmp(s, ".gnu.debuglto_", 14) || !strncmp(s, ".gnu.linkonce.wi.", 17) || !strcmp(s, ".line") ||
           !strcmp(s, ".gdb_index");
}

/* The symbols of sections that go go too. */
static void clean_symbols(struct section *t, const struct section *s, uint32_t count, const uint8_t *d)
{
    uint64_t n = t->size / 24, kept = 0;
    uint32_t locals = 0;
    t->data = tool_alloc(t->size);
    for (uint64_t i = 0; i < n; i++) {
        uint8_t *y = t->data + kept * 24;
        memcpy(y, d + t->off + i * 24, 24);
        uint32_t in = (uint32_t)obj_le(y + 6, 2);
        if (in && in < 0xff00) {
            if (in >= count || !s[in].to)
                continue;
            put_le(y + 6, s[in].to, 2);
        }
        kept++;
        if (i < t->info)
            locals = (uint32_t)kept;
    }
    t->size = kept * 24;
    t->info = locals;
}

/* The stripped file in o; 0 when there is nothing it could do (NULL: ok,
   else what is wrong with the file). */
static const char *strip(const uint8_t *d, size_t n, struct out *o)
{
    uint64_t shoff = obj_le(d + 40, 8), phoff = obj_le(d + 32, 8), end = 64;
    uint32_t count = (uint32_t)obj_le(d + 60, 2), names = (uint32_t)obj_le(d + 62, 2);
    uint32_t phnum = (uint32_t)obj_le(d + 56, 2);
    if (!count) {                       /* no section table: nothing to take */
        append(o, d, n, 1);
        return NULL;
    }
    if (obj_le(d + 58, 2) != 64 || shoff > n || count > (n - shoff) / 64 || names >= count ||
        (phnum && (obj_le(d + 54, 2) != 56 || phoff > n || phnum > (n - phoff) / 56)))
        return "a damaged ELF file";

    struct section *s = tool_alloc(count * sizeof *s);
    memset(s, 0, count * sizeof *s);
    for (uint32_t i = 0; i < count; i++) {
        const uint8_t *h = s[i].h = d + shoff + (uint64_t)i * 64;
        s[i].type = (uint32_t)obj_le(h + 4, 4);
        s[i].flags = obj_le(h + 8, 8);
        s[i].off = obj_le(h + 24, 8);
        s[i].size = obj_le(h + 32, 8);
        s[i].link = (uint32_t)obj_le(h + 40, 4);
        s[i].info = (uint32_t)obj_le(h + 44, 4);
        if (i && s[i].type != NOBITS && s[i].type && (s[i].off > n || s[i].size > n - s[i].off))
            return "a damaged ELF file";
    }
    const struct section *nt = &s[names];
    if (nt->type != STRTAB || !nt->size || d[nt->off + nt->size - 1])
        return "a damaged ELF file";
    for (uint32_t i = 0; i < count; i++) {
        uint32_t at = (uint32_t)obj_le(s[i].h, 4);
        if (at >= nt->size)
            return "a damaged ELF file";
        s[i].name = (const char *)d + nt->off + at;
    }

    /* What stays: all that is loaded, and the rest but symbols, debug
       information, and relocations and strings of what went. */
    uint32_t left = 1;
    for (uint32_t i = 1; i < count; i++) {
        int keep = (s[i].flags & ALLOC) != 0;
        if (!keep && i != names && !is_debug(s[i].name) && (debug_only || s[i].type != SYMTAB)) {
            keep = 1;
            for (int k = 0; k < nalso; k++)
                keep &= strcmp(also[k], s[i].name) != 0;
            if ((s[i].type == RELA || s[i].type == REL) && s[i].info < count)
                keep &= debug_only && !is_debug(s[s[i].info].name);
            for (uint32_t k = 1; k < count && s[i].type == STRTAB; k++)
                if (s[k].type == SYMTAB && s[k].link == i)
                    keep &= debug_only;
        }
        if (keep)
            s[i].to = left++;
    }

    for (uint32_t i = 0; i < phnum; i++) {
        const uint8_t *p = d + phoff + (uint64_t)i * 56;
        uint64_t off = obj_le(p + 8, 8), size = obj_le(p + 32, 8);
        if (off > n || size > n - off)
            return "a damaged ELF file";
        if (size && off + size > end)
            end = off + size;
    }
    if (phnum && phoff + (uint64_t)phnum * 56 > end)
        end = phoff + (uint64_t)phnum * 56;
    for (uint32_t i = 1; i < count; i++)
        if ((s[i].flags & ALLOC) && s[i].type != NOBITS && s[i].off + s[i].size > end)
            end = s[i].off + s[i].size;
    append(o, d, end, 1);

    struct out table = { 0 }, strings = { 0 };
    uint8_t h[64];
    memset(h, 0, sizeof h);
    append(&table, h, 64, 1);
    append(&strings, "", 1, 1);
    for (uint32_t i = 1; i < count; i++) {
        if (!s[i].to)
            continue;
        if (s[i].type == SYMTAB && !(s[i].flags & ALLOC) && obj_le(s[i].h + 56, 8) == 24)
            clean_symbols(&s[i], s, count, d);
        memcpy(h, s[i].h, 64);
        put_le(h, append(&strings, s[i].name, strlen(s[i].name) + 1, 1), 4);
        if (!(s[i].flags & ALLOC)) {
            uint64_t align = obj_le(h + 48, 8);
            if (!align || align > 4096)
                align = 1;
            if (s[i].type != NOBITS)
                put_le(h + 24, append(o, s[i].data ? s[i].data : d + s[i].off, s[i].size, align), 8);
            put_le(h + 32, s[i].size, 8);
        }
        put_le(h + 40, s[i].link < count ? s[s[i].link].to : 0, 4);
        if (s[i].type == RELA || s[i].type == REL || (s[i].flags & INFO_LINK))
            put_le(h + 44, s[i].info < count ? s[s[i].info].to : 0, 4);
        else
            put_le(h + 44, s[i].info, 4);
        append(&table, h, 64, 1);
        free(s[i].data);
    }
    /* The names, the last section. */
    memset(h, 0, sizeof h);
    put_le(h, append(&strings, ".shstrtab", 10, 1), 4);
    put_le(h + 4, STRTAB, 4);
    put_le(h + 24, append(o, strings.d, strings.n, 1), 8);
    put_le(h + 32, strings.n, 8);
    put_le(h + 48, 1, 8);
    append(&table, h, 64, 1);

    uint64_t at = append(o, table.d, table.n, 8);
    put_le(o->d + 40, at, 8);
    put_le(o->d + 60, left + 1, 2);
    put_le(o->d + 62, left, 2);
    free(table.d);
    free(strings.d);
    free(s);
    return NULL;
}

static int fail(const char *path, const char *why)
{
    fprintf(stderr, "strip: %s: %s\n", path, why);
    return 1;
}

static int do_file(const char *path, const char *to)
{
    struct stat st;
    FILE *f = fopen(path, "rb");
    if (!f || fstat(fileno(f), &st) != 0) {
        int e = errno;
        if (f)
            fclose(f);
        return fail(path, strerror(e));
    }
    if (!S_ISREG(st.st_mode)) {
        fclose(f);
        return fail(path, "not a file");
    }
    size_t n = (size_t)st.st_size;
    uint8_t *d = tool_alloc(n);
    size_t got = fread(d, 1, n, f);
    fclose(f);
    if (got != n)
        return fail(path, "cannot read all of it");

    struct out o = { 0 };
    int type = obj_type(d, n);
    if (type == 2 || type == 3) {
        const char *why = strip(d, n, &o);
        if (why)
            return fail(path, why);
    } else if (type == 1 || (n >= 8 && !memcmp(d, "!<arch>\n", 8))) {
        if (!to)
            return 0;                   /* an object or archive: as it is */
        append(&o, d, n, 1);
    } else {
        return fail(path, "not a program or library (x86-64 ELF)");
    }

    /* Beside the old file and renamed over it: it may be running. */
    if (!to)
        to = path;
    size_t l = strlen(to) + 8;
    char *tmp = tool_alloc(l);
    snprintf(tmp, l, "%s.XXXXXX", to);
    int fd = mkstemp(tmp);
    if (fd < 0 || !(f = fdopen(fd, "wb")))
        return fail(to, strerror(errno));
    int bad = fwrite(o.d, 1, o.n, f) != o.n;
    bad |= fclose(f) != 0;
    if (bad || chmod(tmp, st.st_mode & 0777) != 0 || rename(tmp, to) != 0) {
        int e = errno;
        unlink(tmp);
        return fail(to, strerror(e));
    }
    free(tmp);
    free(o.d);
    free(d);
    return 0;
}

static void usage(void)
{
    fprintf(stderr, "usage: strip [-g] [-R section] [-o out] file...\n");
    exit(1);
}

int main(int argc, char **argv)
{
    const char *out = NULL;
    int nfiles = 0, status = 0;
    tool_name = "strip";
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (a[0] != '-') {
            argv[nfiles++] = argv[i];
        } else if (a[1] == 'o' || a[1] == 'R') {
            const char *v = a[2] ? a + 2 : ++i < argc ? argv[i] : NULL;
            if (!v || (a[1] == 'R' && nalso == 32))
                usage();
            if (a[1] == 'o')
                out = v;
            else
                also[nalso++] = v;
        } else if (!strncmp(a, "--remove-section=", 17) && nalso < 32) {
            also[nalso++] = a + 17;
        } else if (!strcmp(a, "-g") || !strcmp(a, "-S") || !strcmp(a, "-d") || !strcmp(a, "--strip-debug")) {
            debug_only = 1;
        } else if (!strcmp(a, "-s") || !strcmp(a, "--strip-all") || !strcmp(a, "--strip-unneeded")) {
            debug_only = 0;
        } else if (!strcmp(a, "--version")) {
            puts("strip (LeptOS)");
            return 0;
        } else if (strlen(a) != 2 || !strchr("pxXDv", a[1])) {
            if (strcmp(a, "--preserve-dates") && strcmp(a, "--enable-deterministic-archives")) {
                fprintf(stderr, "strip: no option '%s' here\n", a);
                usage();
            }
        }
    }
    if (!nfiles || (out && nfiles != 1))
        usage();
    for (int i = 0; i < nfiles; i++)
        status |= do_file(argv[i], out);
    return status;
}
