/*
 * ar - archives of object files: the static libraries (.a) programs are
 * linked with. ranlib, the same program by its other name, only writes an
 * archive's index anew.
 *
 *   ar rcs libx.a a.o b.o   put files in: replace those of the same name
 *   ar q libx.a c.o         add at the end, without looking
 *   ar d libx.a b.o         take out
 *   ar t libx.a [name...]   list          ar tv: with sizes
 *   ar x libx.a [name...]   extract into the current folder
 *   ar p libx.a [name...]   print
 *   ar s libx.a             the index only (ranlib libx.a)
 *
 *   c  say nothing when making the archive   v  name each thing done
 *   u, o, D, U, S, P are accepted: owners and times are always
 *   written as 0 (GNU's D), so there is no time in the archive to compare,
 *   and there is always an index.
 *
 * The files are GNU's: long names in a "//" member, the index of symbols
 * in "/". The archive is written beside the old one and renamed over it.
 */

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "argfile.h"
#include "objfile.h"
#include "tool.h"

struct member {
    struct ar_member m;
    size_t name_at;             /* in the long names, or (size_t)-1 */
    size_t at;                  /* its header in the new archive */
};
static struct member *members;
static size_t nmembers;

static int verbose;

static int die(const char *what, const char *why)
{
    fprintf(stderr, "%s: %s: %s\n", tool_name, what, why);
    exit(1);
}

static void usage(void)
{
    fprintf(stderr, "usage: ar r|q[cv] lib.a file...\n"
                    "       ar d|t|x|p[v] lib.a [file...]\n"
                    "       ar s lib.a | ranlib lib.a...\n");
    exit(1);
}

static uint8_t *read_file(const char *path, size_t *n, unsigned *mode)
{
    struct stat st;
    FILE *f = fopen(path, "rb");
    if (!f || fstat(fileno(f), &st) != 0) {
        if (f)
            fclose(f);
        return NULL;
    }
    if (S_ISDIR(st.st_mode)) {
        fclose(f);
        errno = EISDIR;
        return NULL;
    }
    uint8_t *d = tool_alloc((size_t)st.st_size + 1);
    *n = fread(d, 1, (size_t)st.st_size, f);
    if (*n != (size_t)st.st_size)
        die(path, "cannot read all of it");
    if (mode)
        *mode = st.st_mode & 07777;
    fclose(f);
    return d;
}

/* The archive's members, in memory. 0 when there is no such file. */
static int load(const char *path)
{
    size_t n;
    struct ar_reader r;
    struct member mem = { .name_at = (size_t)-1 };
    uint8_t *d = read_file(path, &n, NULL);
    if (!d) {
        if (errno != ENOENT)
            die(path, strerror(errno));
        return 0;
    }
    if (!ar_begin(&r, d, n))
        die(path, "not an archive");
    int k;
    while ((k = ar_next(&r, &mem.m)) > 0) {
        members = tool_grow(members, (nmembers + 1) * sizeof *members);
        members[nmembers++] = mem;
    }
    if (k < 0)
        die(path, "a damaged archive");
    return 1;
}

static const char *base(const char *path)
{
    const char *s = strrchr(path, '/');
    return s ? s + 1 : path;
}

static size_t find(const char *name)
{
    size_t i = 0;
    while (i < nmembers && strcmp(members[i].m.name, name))
        i++;
    return i;
}

/* ---- writing ---- */

struct index {
    uint32_t count;
    size_t member;
    size_t *of;                 /* the member each symbol is in */
    char *names;
    size_t len;
};

static void index_symbol(void *ctx, const char *name, enum obj_kind kind)
{
    struct index *x = ctx;
    size_t l = strlen(name) + 1;
    if (kind != OBJ_DEFINED)
        return;
    if (!(x->count & (x->count + 1)))
        x->of = tool_grow(x->of, ((size_t)x->count + 1) * 2 * sizeof *x->of);
    x->of[x->count++] = x->member;
    x->names = tool_grow(x->names, x->len + l);
    memcpy(x->names + x->len, name, l);
    x->len += l;
}

static void header(FILE *f, const char *name, const char *rest, size_t size)
{
    fprintf(f, "%-16s%-32s%-10lu`\n", name, rest, (unsigned long)size);
}

static void save(const char *path)
{
    /* Names of 16 characters and more go in "//". */
    char *longs = NULL;
    size_t nlongs = 0;
    struct index x = { 0 };
    for (size_t i = 0; i < nmembers; i++) {
        struct member *m = &members[i];
        size_t l = strlen(m->m.name);
        m->name_at = (size_t)-1;
        if (l > 15) {
            longs = tool_grow(longs, nlongs + l + 3);
            m->name_at = nlongs;
            nlongs += (size_t)sprintf(longs + nlongs, "%s/\n", m->m.name);
        }
        x.member = i;
        if (obj_type(m->m.data, m->m.size) == 1)
            obj_symbols(m->m.data, m->m.size, 0, index_symbol, &x);
    }
    size_t index_size = 4 + 4 * (size_t)x.count + x.len, at = 8;
    index_size += index_size & 1;
    if (x.count)
        at += 60 + index_size;
    nlongs += nlongs & 1;
    if (nlongs)
        at += 60 + nlongs;
    for (size_t i = 0; i < nmembers; i++) {
        members[i].at = at;
        at += 60 + members[i].m.size + (members[i].m.size & 1);
    }
    if (at > 0xffffffffu)
        die(path, "larger than 4 GiB");

    size_t tl = strlen(path) + 16;
    char *tmp = tool_alloc(tl);
    snprintf(tmp, tl, "%s.XXXXXX", path);
    int fd = mkstemp(tmp);
    FILE *f = fd < 0 ? NULL : fdopen(fd, "wb");
    if (!f)
        die(path, strerror(errno));
    fwrite("!<arch>\n", 1, 8, f);
    if (x.count) {
        header(f, "/", "0           0     0     0", index_size);
        for (uint32_t i = 0; i <= x.count; i++) {
            uint32_t v = i ? (uint32_t)members[x.of[i - 1]].at : x.count;
            uint8_t be[4] = { (uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v };
            fwrite(be, 1, 4, f);
        }
        fwrite(x.names, 1, x.len, f);
        if ((4 + 4 * (size_t)x.count + x.len) & 1)
            putc(0, f);
    }
    if (nlongs) {
        size_t l = 0;
        for (size_t i = 0; i < nmembers; i++)
            if (members[i].name_at != (size_t)-1)
                l = members[i].name_at + strlen(members[i].m.name) + 2;
        header(f, "//", "", nlongs);
        fwrite(longs, 1, l, f);
        if (l & 1)
            putc('\n', f);
    }
    for (size_t i = 0; i < nmembers; i++) {
        struct member *m = &members[i];
        char name[32], rest[40];
        if (m->name_at == (size_t)-1)
            snprintf(name, sizeof name, "%s/", m->m.name);
        else
            snprintf(name, sizeof name, "/%lu", (unsigned long)m->name_at);
        snprintf(rest, sizeof rest, "%-12d%-6d%-6d%-8o", 0, 0, 0, m->m.mode & 07777);
        header(f, name, rest, m->m.size);
        fwrite(m->m.data, 1, m->m.size, f);
        if (m->m.size & 1)
            putc('\n', f);
    }
    struct stat st;
    mode_t mask = umask(0);
    umask(mask);
    int bad = ferror(f);
    if (fclose(f) != 0 || bad || chmod(tmp, stat(path, &st) == 0 ? st.st_mode & 0777 : 0666 & ~mask) != 0 ||
        rename(tmp, path) != 0) {
        int e = errno;
        unlink(tmp);
        die(path, e ? strerror(e) : "cannot write it");
    }
}

/* ---- the operations ---- */

static void put(const char *path, int replace)
{
    struct member m = { .name_at = (size_t)-1 };
    m.m.data = read_file(path, &m.m.size, &m.m.mode);
    if (!m.m.data)
        die(path, strerror(errno));
    m.m.mode = 0644;
    m.m.name = strdup(base(path));
    size_t i = replace ? find(m.m.name) : nmembers;
    if (verbose)
        printf("%c - %s\n", i < nmembers ? 'r' : 'a', path);
    if (i == nmembers)
        members = tool_grow(members, ++nmembers * sizeof *members);
    members[i] = m;
}

static void extract(const struct ar_member *m)
{
    if (strchr(m->name, '/') || !strcmp(m->name, "..") || !strcmp(m->name, "."))
        die(m->name, "a name that leads out of this folder: not extracted");
    if (verbose)
        printf("x - %s\n", m->name);
    unlink(m->name);
    int fd = open(m->name, O_WRONLY | O_CREAT | O_EXCL, m->mode & 0777);
    FILE *f = fd < 0 ? NULL : fdopen(fd, "wb");
    if (!f || fwrite(m->data, 1, m->size, f) != m->size || fclose(f) != 0)
        die(m->name, strerror(errno));
}

static void list(const struct ar_member *m)
{
    if (verbose) {
        for (int b = 8; b >= 0; b--)
            putchar(m->mode >> b & 1 ? "xwr"[b % 3] : '-');
        printf(" 0/0 %6lu ", (unsigned long)m->size);
    }
    puts(m->name);
}

static void print(const struct ar_member *m)
{
    if (verbose)
        printf("\n<%s>\n\n", m->name);
    fwrite(m->data, 1, m->size, stdout);
}

int main(int argc, char **argv)
{
    tool_name = strstr(base(argv[0]), "ranlib") ? "ranlib" : "ar";
    argfile_expand(&argc, &argv);
    if (argc > 1 && !strcmp(argv[1], "--version")) {
        printf("%s (LeptOS)\n", tool_name);
        return 0;
    }
    if (!strcmp(tool_name, "ranlib")) {
        int i = 1;
        while (i < argc && argv[i][0] == '-')       /* -D, -U, -t */
            i++;
        if (i == argc)
            usage();
        for (; i < argc; i++) {
            nmembers = 0;
            if (!load(argv[i]))
                die(argv[i], strerror(ENOENT));
            save(argv[i]);
        }
        return 0;
    }

    int op = 0, quiet = 0, index_too = 0, i = 1;
    for (; i < argc && (i == 1 || argv[i][0] == '-'); i++) {
        for (const char *s = argv[i] + (argv[i][0] == '-'); *s; s++) {
            switch (*s) {
            case 'r': case 'q': case 'd': case 't': case 'x': case 'p':
                if (op && op != *s)
                    usage();
                op = *s;
                break;
            case 's': index_too = 1; break;
            case 'c': quiet = 1; break;
            case 'v': verbose = 1; break;
            case 'u': case 'o': case 'D': case 'U': case 'S': case 'P': break;
            default:
                fprintf(stderr, "ar: no option '%c' here\n", *s);
                usage();
            }
        }
    }
    if (!op && index_too)
        op = 's';
    if (!op || i >= argc)
        usage();
    const char *lib = argv[i++];
    int there = load(lib), status = 0;

    if (op == 'r' || op == 'q') {
        if (!there && !quiet)
            fprintf(stderr, "ar: creating %s\n", lib);
        for (; i < argc; i++)
            put(argv[i], op == 'r');
        save(lib);
        return 0;
    }
    if (!there)
        die(lib, strerror(ENOENT));
    if (op == 's') {
        save(lib);
        return 0;
    }
    if (op == 'd') {
        for (; i < argc; i++) {
            size_t k = find(base(argv[i]));
            if (k == nmembers) {
                if (verbose)
                    printf("No member named '%s'\n", argv[i]);
                continue;
            }
            if (verbose)
                printf("d - %s\n", argv[i]);
            memmove(members + k, members + k + 1, (--nmembers - k) * sizeof *members);
        }
        save(lib);
        return 0;
    }
    void (*fn)(const struct ar_member *) = op == 't' ? list : op == 'x' ? extract : print;
    if (i == argc)
        for (size_t k = 0; k < nmembers; k++)
            fn(&members[k].m);
    for (; i < argc; i++) {
        size_t k = find(base(argv[i]));
        if (k == nmembers) {
            fprintf(stderr, "ar: no entry %s in archive\n", argv[i]);
            status = 1;
        } else {
            fn(&members[k].m);
        }
    }
    return fflush(stdout) != 0 || ferror(stdout) ? 1 : status;
}
