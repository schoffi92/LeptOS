/*
 * cmdout.c - a native command's standard output (cmdout.h).
 *
 * A program's descriptors come in its environment, in RAT_FDS
 * (posix/syscalls.c describes it); this reads descriptor 1's entry.
 */
#include "cmdout.h"
#include "fs.h"
#include "pty_client.h"
#include "rat.h"

/* The start of posix/syscalls.c's struct ofd: a file's description that
   several processes share, so that in `( a; b ) > file` b writes after a. */
struct shared_file {
    int      refs, kind, flags;
    uint32_t file;
    uint64_t offset;
};
#define SHARED_SIZE   56                /* sizeof(struct ofd); shtest checks it */
#define FLAG_APPEND   0x0008            /* newlib's O_APPEND */

static enum { TO_LOG, TO_PTY, TO_FILE } to;
static int      also_log, append;
static uint32_t handle;
static uint64_t own_offset, *offset = &own_offset;

static uint64_t number(const char **p)
{
    uint64_t v = 0;
    while (**p >= '0' && **p <= '9')
        v = v * 10 + (uint64_t)(*(*p)++ - '0');
    if (**p == ',')
        (*p)++;
    return v;
}

/* Descriptor fd's entry, "1p2,2,0;" from the letter on, or 0. */
static const char *entry(const char *p, uint64_t fd)
{
    while (*p) {
        if (number(&p) == fd)
            return p;
        while (*p && *p++ != ';')
            ;
    }
    return 0;
}

static void write_out(const char *s, size_t len)
{
    if (to == TO_LOG || also_log)
        sys_write(s, len);
    if (to == TO_PTY) {
        pty_write(handle, s, len);
    } else if (to == TO_FILE) {
        struct fs_stat st;
        if (append && fs_fstat(handle, &st) == 0)
            __atomic_store_n(offset, st.size, __ATOMIC_RELAXED);
        while (len) {
            int64_t n = fs_write(handle, __atomic_load_n(offset, __ATOMIC_RELAXED), s, len);
            if (n <= 0)
                return;                 /* a full disk: the rest is lost */
            __atomic_fetch_add(offset, (uint64_t)n, __ATOMIC_RELAXED);
            s += n;
            len -= (size_t)n;
        }
    }
}

/* The handle is a file's, of this server (fs.h). */
static void adopt(uint64_t server)
{
    int64_t h = fs_adopt(handle, server, 0);
    if (h >= 0) {
        handle = (uint32_t)h;
        to = TO_FILE;
    }
}

void cmd_output(int log_too)
{
    const char *fds = rat_getenv("RAT_FDS"), *p = fds ? entry(fds, 1) : 0;
    also_log = log_too;
    for (int i = 0; p && *p == '=' && i < 32; i++) {    /* the same as another */
        p++;
        p = entry(fds, number(&p));
    }
    if (!p)
        return;
    char kind = *p++;
    if (kind == 'p' || kind == 's') {   /* a terminal, or a pipe */
        handle = (uint32_t)number(&p);
        to = TO_PTY;
    } else if (kind == 'f') {
        handle = (uint32_t)number(&p);
        own_offset = number(&p);
        append = (number(&p) & FLAG_APPEND) != 0;
        adopt(number(&p));
    } else if (kind == 'S') {
        uint64_t table = number(&p), slot = number(&p);
        struct shared_file *f = (struct shared_file *)(table + slot * SHARED_SIZE);
        handle = f->file;
        offset = &f->offset;
        append = (f->flags & FLAG_APPEND) != 0;
        adopt(number(&p));
    }
    if (to != TO_LOG)
        rat_print_to = write_out;
}
