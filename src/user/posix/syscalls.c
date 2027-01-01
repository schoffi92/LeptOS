/*
 * The system call layer underneath newlib.
 *
 * newlib implements stdio, malloc, strings, math... but leaves the
 * operating system part to us: read, write, open, sbrk and friends. These
 * translate POSIX calls into LeptOS system calls and filesystem server
 * requests.
 *
 * File descriptors live here, in the program, not in the kernel: the
 * kernel knows nothing about files. Descriptors 0, 1 and 2 are the
 * console; others refer to a file on the filesystem server, a terminal, or
 * a socket (socket.c, which talks to netd). As POSIX requires, descriptors made with dup/dup2 share one
 * "open file description" (and so one offset).
 */

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pty.h>
#include <poll.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/termios.h>
#include <sys/time.h>
#include <sys/times.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <utime.h>

#include "rat.h"
#include "fs.h"
#include "posix.h"
#include "pty_client.h"
#include <rat/lock.h>

/* The service takes the termios values as they are: they must agree. */
_Static_assert(ICANON == PTY_ICANON && ECHO == PTY_ECHO && ECHOE == PTY_ECHOE &&
               ISIG == PTY_ISIG && ECHONL == PTY_ECHONL && ICRNL == PTY_ICRNL &&
               OPOST == PTY_OPOST && ONLCR == PTY_ONLCR && VINTR == PTY_VINTR &&
               VERASE == PTY_VERASE && VEOF == PTY_VEOF && VMIN == PTY_VMIN &&
               VTIME == PTY_VTIME && VQUIT == PTY_VQUIT && VSUSP == PTY_VSUSP &&
               NOFLSH == PTY_NOFLSH && TOSTOP == PTY_TOSTOP &&
               NCCS == sizeof(((struct pty_attr *)0)->cc),
               "termios and rat/pty.h disagree");

/* ------------------------------------------------------------------------ */
/* Errors, paths and the working directory                                  */
/* ------------------------------------------------------------------------ */

int posix_errno(int64_t e)
{
    switch (e) {
    case RAT_EINVAL:  return EINVAL;
    case RAT_EFAULT:  return EFAULT;
    case RAT_ENOPROC: return ESRCH;
    case RAT_EFULL:   return EAGAIN;
    case RAT_ENOENT:  return ENOENT;
    case RAT_EEXIST:  return EEXIST;
    case RAT_EPERM:   return EPERM;
    case RAT_ENOSPC:  return ENOSPC;
    case RAT_EISDIR:  return EISDIR;
    case RAT_ENOTDIR: return ENOTDIR;
    case RAT_ENOTEMPTY: return ENOTEMPTY;
    case RAT_EBADF:   return EBADF;
    case RAT_EACCES:  return EACCES;
    case RAT_EAGAIN:  return EAGAIN;
    case RAT_ELOOP:   return ELOOP;
    case RAT_ETIMEOUT: return ETIMEDOUT;
    case RAT_ECONNREFUSED: return ECONNREFUSED;
    case RAT_ECONNRESET:   return ECONNRESET;
    case RAT_EADDRINUSE:   return EADDRINUSE;
    case RAT_EADDRNOTAVAIL: return EADDRNOTAVAIL;
    case RAT_ENAMETOOLONG: return ENAMETOOLONG;
    case RAT_EXDEV:   return EXDEV;
    case RAT_EROFS:   return EROFS;
    case RAT_EMLINK:  return EMLINK;
    case RAT_EBUSY:   return EBUSY;
    case RAT_EPIPE:   return EPIPE;
    case RAT_EINTR:   return EINTR;
    case RAT_EDEADLK: return EDEADLK;
    case RAT_ENXIO:   return ENXIO;
    default:          return EIO;
    }
}

int posix_fail(int64_t rat_error)
{
    errno = posix_errno(rat_error);
    return -1;
}

static char cwd[FS_PATH_MAX] = "/";

/* The file creation mask: bits a new file or directory does NOT get,
   whatever mode the program asks for. 022: others and the group may not
   write. Kept here, in the process; the server never sees it. */
static mode_t creation_mask = 022;

mode_t umask(mode_t mask)
{
    mode_t old = creation_mask;
    creation_mask = mask & 0777;
    return old;
}

mode_t posix_umask(void)
{
    return creation_mask;
}

void posix_set_umask(const char *octal)
{
    char *end;
    long m = strtol(octal, &end, 8);
    if (end != octal && !*end && m >= 0 && m <= 0777)
        creation_mask = (mode_t)m;
}

static int may_as(const struct fs_stat *st, int want, uint32_t uid, uint32_t gid)
{
    if (uid == RAT_ROOT_UID)
        return !(want & X_OK) || st->type == FS_TYPE_DIR || (st->mode & 0111);
    unsigned shift = uid == st->uid ? 6 : gid == st->gid ? 3 : 0;
    return (int)((st->mode >> shift) & (unsigned)want) == want;
}

int posix_may(const struct fs_stat *st, int want)
{
    uint32_t uid, gid;
    sys_getcred(&uid, &gid);
    return may_as(st, want, uid, gid);
}

const char *posix_cwd(void)
{
    return cwd;
}

/* Append one component to an absolute path being built: "." does nothing,
   ".." takes the last component away (and stays at "/" at the root). */
static int path_push(char *out, size_t *len, const char *comp, size_t comp_len)
{
    if (comp_len == 1 && comp[0] == '.')
        return 0;
    if (comp_len == 2 && comp[0] == '.' && comp[1] == '.') {
        while (*len > 1 && out[*len - 1] != '/')
            (*len)--;
        if (*len > 1)
            (*len)--;                   /* the slash before it */
        out[*len] = '\0';
        return 0;
    }
    if (comp_len >= FS_NAME_MAX)
        return ENAMETOOLONG;
    if (*len + (*len > 1) + comp_len >= FS_PATH_MAX)
        return ENAMETOOLONG;
    if (*len > 1)
        out[(*len)++] = '/';
    memcpy(out + *len, comp, comp_len);
    *len += comp_len;
    out[*len] = '\0';
    return 0;
}

static int path_push_all(char *out, size_t *len, const char *path)
{
    while (*path) {
        while (*path == '/')
            path++;
        const char *start = path;
        while (*path && *path != '/')
            path++;
        if (path > start) {
            int err = path_push(out, len, start, (size_t)(path - start));
            if (err)
                return err;
        }
    }
    return 0;
}

int posix_path(const char *path, char *out)
{
    if (!path || !*path) {
        errno = ENOENT;                 /* POSIX: "" names nothing */
        return -1;
    }
    size_t len = 1;
    strcpy(out, "/");
    int err = path[0] == '/' ? 0 : path_push_all(out, &len, cwd);
    if (!err)
        err = path_push_all(out, &len, path);
    if (err) {
        errno = err;
        return -1;
    }
    return 0;
}

int chdir(const char *path)
{
    char abs[FS_PATH_MAX];
    if (posix_path(path, abs) < 0)
        return -1;
    struct fs_stat st;
    int64_t r = fs_stat(abs, &st);
    if (r < 0)
        return posix_fail(r);
    if (st.type != FS_TYPE_DIR) {
        errno = ENOTDIR;
        return -1;
    }
    strcpy(cwd, abs);
    return 0;
}

char *getcwd(char *buf, size_t size)
{
    size_t len = strlen(cwd) + 1;
    if (!buf) {
        size = size ? size : len;
        buf = malloc(size);
        if (!buf) {
            errno = ENOMEM;
            return NULL;
        }
    }
    if (size < len) {
        errno = ERANGE;
        return NULL;
    }
    memcpy(buf, cwd, len);
    return buf;
}

/* The failure r of making something at abs. When something is there, POSIX
   programs count on EEXIST ("mkdir -p" tries every folder on the way), but a
   file system may look first at who asks, or refuse whatever it is asked. */
static int create_fail(const char *abs, int64_t r)
{
    struct stat st;
    if (r != RAT_EEXIST && lstat(abs, &st) == 0)
        r = RAT_EEXIST;
    return posix_fail(r);
}

int mkdir(const char *path, mode_t mode)
{
    char abs[FS_PATH_MAX];
    if (posix_path(path, abs) < 0)
        return -1;
    int64_t r = fs_mkdir(abs, mode & 01777 & ~creation_mask);
    return r < 0 ? create_fail(abs, r) : 0;
}

/* A named pipe (RatFS and ext2 volumes). Opening it: open_description. */
int mkfifo(const char *path, mode_t mode)
{
    char abs[FS_PATH_MAX];
    if (posix_path(path, abs) < 0)
        return -1;
    int64_t r = fs_mkfifo(abs, mode & 0777 & ~creation_mask);
    return r < 0 ? create_fail(abs, r) : 0;
}

int rmdir(const char *path)
{
    char abs[FS_PATH_MAX];
    if (posix_path(path, abs) < 0)
        return -1;
    struct fs_stat st;
    int64_t r = fs_stat(abs, &st);
    if (r < 0)
        return posix_fail(r);
    if (st.type != FS_TYPE_DIR) {
        errno = ENOTDIR;
        return -1;
    }
    if (!strcmp(abs, "/")) {
        errno = EBUSY;
        return -1;
    }
    r = fs_delete(abs);
    return r < 0 ? posix_fail(r) : 0;
}

/* ------------------------------------------------------------------------ */
/* File descriptors                                                         */
/* ------------------------------------------------------------------------ */

/* Note: newlib declares read/write as returning an int unless an OS port
   changes it; tools/build-newlib.sh makes that POSIX's ssize_t. It matters
   to languages that do not read our headers: Rust took the int -1 of a
   failed read for 4294967295 bytes. */

#define MAX_FDS  32
#define MAX_OPEN 32

/* OFD_SPIPE: one end of a pipe of the pty service, which can join two
   processes (a shell's `a | b`). */
enum ofd_kind { OFD_FREE, OFD_CONSOLE, OFD_FILE, OFD_PTY, OFD_SOCKET, OFD_PIPE, OFD_SPIPE };

/* A pipe made by pipe(): a buffer in this process's memory, as long as
   both ends stay in this process. A write never waits -- the buffer grows
   -- and a read with nothing there waits for another thread's write; without
   one it could wait for ever, and says EDEADLK (EAGAIN on a non-blocking
   end). Programs use such pipes to wake their own select() loop. fd_lock is
   held for all of it, as the pipe may go away or move meanwhile. When an end is passed to a child, posix_spawn
   first moves the pipe to the pty service (posix_fd_plan_finish): then it
   becomes OFD_SPIPE, with that service's waiting and end of file. */
struct posix_pipe {
    char *data;
    size_t cap, head, len;
    int readers, writers;
};
#define PIPE_MAX (1024 * 1024)
#define PIPE_SLICE_MS 20        /* a waiting read looks for signals so often */
static volatile uint32_t pipe_change;   /* counts writes and closed ends: a futex */

/* An "open file description": what open() created. Several descriptors
   may point to the same one (dup2), sharing its offset -- after fork,
   descriptors in several processes (below, "Shared descriptions"). */
struct ofd {
    int refs;                   /* descriptors pointing here, in every
                                   process (changed atomically) */
    enum ofd_kind kind;
    int flags;                  /* O_RDONLY / O_WRONLY / O_RDWR, O_APPEND */
    uint32_t file;              /* fs or pty handle, or a pipe end's (closed with the last reference) */
    uint64_t offset;
    int master;                 /* OFD_PTY: the master end (else the slave) */
    struct posix_sock *sock;    /* OFD_SOCKET (socket.c) */
    struct posix_pipe *pipe;    /* OFD_PIPE */
    int nonblock;               /* O_NONBLOCK, for pipes and terminals */
};

/*
 * Shared descriptions (POSIX.1-1990, 3.1.1: after fork, parent and child
 * share each open file description, its offset and flags). The table of
 * descriptions starts in our own memory (ofds_local). At our first fork, or
 * the first posix_spawn that passes on an open file, it moves into a page
 * of shared memory (share_table), which the kernel keeps shared with the
 * child; from then on parent and child see one offset. With threads it
 * moves before the first of them starts (posix_share_table): a thread busy
 * in write() holds a pointer into the table, and would go on moving the
 * offset of the old copy.
 *
 * Only the table's owner -- the process that moved it there -- makes new
 * descriptions in it. A child starts a table of its own (its new opens are
 * its own business), and moves that one in turn if it forks. So a process
 * may hold descriptions in several tables: its own and its ancestors'.
 *
 * `refs` counts descriptors in every process: fork adds the child's. Any
 * process may drop the last one, so refs changes atomically, and the slot
 * then becomes free (only its owner fills it again). The handle in a
 * description is valid in each holder: fork gave the child a copy with the
 * same number (fs_grant, pty_grant). Each process closes its own copy when
 * its own last descriptor for the description goes (release).
 *
 * A process that ends drops its references in _exit (posix_fds_drop). One
 * killed by a signal cannot, nor can a program that is not a POSIX one:
 * their references stay counted, and those slots stay taken. When that
 * leaves no free slot, the owner starts another table (make_room).
 */
static struct ofd console = { .refs = 3, .kind = OFD_CONSOLE, .flags = O_RDWR };
static struct ofd ofds_local[MAX_OPEN];
static struct ofd *ofds = ofds_local;   /* where new descriptions go */
static struct ofd *fds[MAX_FDS] = { &console, &console, &console };

/* Terminal input poll() read ahead to see if there was any; read() hands
   it out first. An end of file too (eof): Ctrl-D counts for one read only,
   and the service has given it already. Ours alone (a buffer in our memory),
   kept apart from the description, which another process may share. */
struct ahead {
    const struct ofd *o;        /* NULL: a free entry */
    char *buf;
    uint16_t pos, len;
    int eof;                    /* after those bytes: a read that gives 0 */
};
static struct ahead aheads[MAX_FDS];

/* Threads share the table: what picks a free slot, fills or empties one
   holds this (recursive: dup calls dup2, which may call close). Reading and
   writing an open descriptor do not: closing a descriptor another thread
   is still using is the program's mistake, in POSIX too. (Taking one of the
   aheads does: two threads may poll two descriptors at once.) */
static struct posix_lock fd_lock;

static void pipe_changed(void)
{
    __atomic_add_fetch(&pipe_change, 1, __ATOMIC_ACQ_REL);
    sys_futex_wake(&pipe_change, (uint64_t)-1);
}

static struct ahead *ahead_find(const struct ofd *o, int make)
{
    struct ahead *free_one = NULL;
    for (int i = 0; i < MAX_FDS; i++) {
        if (aheads[i].o == o)
            return &aheads[i];
        if (!aheads[i].o && !free_one)
            free_one = &aheads[i];
    }
    if (!make || !free_one)
        return NULL;
    if (!free_one->buf && !(free_one->buf = malloc(PTY_DATA_MAX)))
        return NULL;
    free_one->pos = free_one->len = 0;
    free_one->eof = 0;
    free_one->o = o;
    return free_one;
}

static struct ahead *ahead_of(const struct ofd *o, int make)
{
    posix_lock(&fd_lock);
    struct ahead *a = ahead_find(o, make);
    posix_unlock(&fd_lock);
    return a;
}

/* What poll() read ahead and read() has not taken yet. */
static size_t ahead_left(const struct ofd *o)
{
    struct ahead *a = ahead_of(o, 0);
    return a ? (size_t)(a->len - a->pos) : 0;
}

/* Would read() answer at once from there? */
static int ahead_ready(const struct ofd *o)
{
    struct ahead *a = ahead_of(o, 0);
    return a && (a->pos < a->len || a->eof);
}

static void ahead_drop(const struct ofd *o)
{
    posix_lock(&fd_lock);
    struct ahead *a = ahead_find(o, 0);
    if (a) {
        a->pos = a->len = 0;            /* the buffer stays, for the next */
        a->eof = 0;
        a->o = NULL;
    }
    posix_unlock(&fd_lock);
}

/* A file's offset: several processes may move it at once. */
static uint64_t offset_get(struct ofd *o)
{
    return __atomic_load_n(&o->offset, __ATOMIC_RELAXED);
}

/* From `from` to `to`, unless somebody moved it meanwhile (then 0). */
static int offset_move(struct ofd *o, uint64_t from, uint64_t to)
{
    return __atomic_compare_exchange_n(&o->offset, &from, to, 0, __ATOMIC_RELAXED,
                                       __ATOMIC_RELAXED);
}

static void offset_set(struct ofd *o, uint64_t v)
{
    __atomic_store_n(&o->offset, v, __ATOMIC_RELAXED);
}

/* Is o in our own memory (not a table shared with other processes)? */
static int is_local(const struct ofd *o)
{
    return o >= ofds_local && o < ofds_local + MAX_OPEN;
}

/* A shared table is one page of shared memory (share_table): the page o
   is in. */
_Static_assert(sizeof(struct ofd) * MAX_OPEN <= 4096, "a table is one page");
#define TABLE_PAGE 4096
static uintptr_t table_of(const struct ofd *o)
{
    return (uintptr_t)o & ~(uintptr_t)(TABLE_PAGE - 1);
}

/* One descriptor more for o. */
static void ref_add(struct ofd *o)
{
    __atomic_add_fetch(&o->refs, 1, __ATOMIC_RELAXED);
}
/* FD_CLOEXEC, per descriptor (not per description): posix_spawn is this
   system's exec, so a child does not get these (posix_fd_plan_finish). */
static unsigned char cloexec[MAX_FDS];

/* Record locks (fcntl, below): lockd's pid, looked up at the first use;
   and whether we ever set a lock -- then a close must tell lockd (POSIX:
   closing any of our descriptors for a file releases all our locks on
   it). Never set: no close asks lockd anything. exec passes it on
   (RAT_DROP "L"). */
static int64_t lock_server;
static int locks_used;

static struct ofd *get(int fd)
{
    if (fd < 0 || fd >= MAX_FDS || !fds[fd]) {
        errno = EBADF;
        return NULL;
    }
    return fds[fd];
}

/* The pty slave handle behind fd, for sudo: it hands this to the program
   it has the sudo service start as root, so the program shares our
   terminal. -1 if fd is not the slave end of a pseudo-terminal. */
int posix_pty_handle(int fd)
{
    if (fd < 0 || fd >= MAX_FDS || !fds[fd])
        return -1;
    struct ofd *o = fds[fd];
    return o->kind == OFD_PTY && !o->master ? (int)o->file : -1;
}

static int lowest_free_fd(void)
{
    for (int fd = 0; fd < MAX_FDS; fd++)
        if (!fds[fd])
            return fd;
    return -1;
}

static int can_read(const struct ofd *o)
{
    return (o->flags & O_ACCMODE) != O_WRONLY;
}

static int can_write(const struct ofd *o)
{
    return (o->flags & O_ACCMODE) != O_RDONLY;
}

/* ------------------------------------------------------------------------ */
/* Passing descriptors to a child                                           */
/* ------------------------------------------------------------------------ */

/*
 * The kernel knows nothing about descriptors, so it cannot pass them on.
 * Instead the parent describes the child's table in a string, which
 * travels in the child's environment as RAT_FDS (see posix_spawn), and the
 * child's startup code rebuilds the table from it:
 *
 *   "0c;1f3,0,577;2=1"    fd 0: the console; fd 1: handle 3 at offset 0,
 *                         flags 577; fd 2: the same description as fd 1
 *   "0p2,2,0"             fd 0: pseudo-terminal handle 2, flags 2, the
 *                         slave end (1 would be the master)
 *   "1s4,1"               fd 1: the pty service's pipe end 4, flags 1
 *                         (O_WRONLY: the write end)
 *
 * A handle only works for the process that opened it, so posix_spawn
 * starts the child suspended and has the filesystem server give it copies
 * under the same numbers (posix_fd_plan_grant) before it runs; the
 * pseudo-terminal service does the same for terminal ends.
 *
 *   "1S<table>,<slot>"    fd 1: a description in memory shared with the
 *                         parent (above, "Shared descriptions")
 *
 * Files go the last way: parent and child then move one offset, so that
 * in `( a; b ) > file` b writes after a. Terminals and pipes have none, and
 * go by value. So does a file when the child is another user's program (it
 * could write to the table, which we trust), in the simulator (its
 * processes cannot map memory at one address), and when there is no
 * memory to share: the child then starts at our offset, but moves its own.
 */

struct posix_fd_plan {
    struct ofd *fd[MAX_FDS];        /* the parent's descriptions, or own[] */
    unsigned char cloexec[MAX_FDS]; /* left out of the child (FD_CLOEXEC) */
    struct ofd own[MAX_FDS];        /* opened for the child (addopen) */
    int own_count;
    int share;                      /* files go as shared descriptions */
    unsigned char shared[MAX_FDS];  /* this one does (encode) */
    uint64_t keep[RAT_EXEC_KEEP];   /* the tables they are in */
};

/* Open `path` into *o: the part of open() that does not touch the table.
   The server checks the permissions for the access asked for; O_EXCL is
   checked there too, in the same step as creating (no gap in between). */
static int open_description(const char *path, int flags, mode_t mode, struct ofd *o)
{
    char name[FS_PATH_MAX];
    if (posix_path(path, name) < 0)
        return -1;
    uint32_t fs_flags = 0;
    if ((flags & O_ACCMODE) != O_WRONLY)
        fs_flags |= FS_READ_ACCESS;
    if ((flags & O_ACCMODE) != O_RDONLY)
        fs_flags |= FS_WRITE_ACCESS;
    if (flags & O_CREAT)
        fs_flags |= FS_CREATE | ((flags & O_EXCL) ? FS_EXCL : 0);
    struct fs_stat st;
    int64_t file = fs_open(name, fs_flags, mode & 0777 & ~creation_mask, &st);
    if (file < 0)
        return posix_fail(file);
    /* A directory can be opened to look at it (fstat, or to see that it is
       one); read() says EISDIR, its entries come from opendir. */
    int is_dir = st.type == FS_TYPE_DIR;
    if (is_dir ? (flags & O_ACCMODE) != O_RDONLY || (flags & O_CREAT) : (flags & O_DIRECTORY) != 0) {
        fs_close((uint32_t)file);
        errno = is_dir ? EISDIR : ENOTDIR;
        return -1;
    }
    if (st.type == FS_TYPE_FIFO) {
        /* A named pipe: the server checked the permissions; the pipe
           itself is the pty service's, where the two sides meet. A reader
           waits for a writer and a writer for a reader, unless
           O_NONBLOCK (then a writer with no reader fails: ENXIO). One
           end per description: O_RDWR, which POSIX leaves open, is
           refused. */
        fs_close((uint32_t)file);
        if ((flags & O_ACCMODE) == O_RDWR) {
            errno = EINVAL;
            return -1;
        }
        uint32_t end;
        int64_t r = pty_fifo(st.volume, st.inode, (flags & O_ACCMODE) == O_WRONLY,
                             (flags & O_NONBLOCK) != 0, &end);
        if (r < 0)
            return posix_fail(r);
        *o = (struct ofd){ .refs = 1, .kind = OFD_SPIPE, .flags = flags & ~(O_CREAT | O_EXCL | O_TRUNC),
                           .file = end, .nonblock = (flags & O_NONBLOCK) != 0 };
        return 0;
    }
    if ((flags & O_TRUNC) && (flags & O_ACCMODE) != O_RDONLY)
        fs_truncate((uint32_t)file);
    *o = (struct ofd){ .refs = 1, .kind = OFD_FILE, .flags = flags, .file = (uint32_t)file };
    return 0;
}

/* Does a descriptor of ours still point at o? */
static int still_ours(const struct ofd *o)
{
    for (int fd = 0; fd < MAX_FDS; fd++)
        if (fds[fd] == o)
            return 1;
    return 0;
}

/* Our part of o is over: close our copy of its handle (other processes
   that share o keep theirs), and forget what we read ahead from it. */
static void close_handle(struct ofd *o)
{
    if (o->kind == OFD_FILE)
        fs_close(o->file);
    else if (o->kind == OFD_PTY || o->kind == OFD_SPIPE)
        pty_close(o->file);
    else if (o->kind == OFD_SOCKET)
        posix_sock_close(o->sock);
    else if (o->kind == OFD_PIPE) {
        struct posix_pipe *p = o->pipe;
        if ((o->flags & O_ACCMODE) == O_RDONLY) p->readers--;
        else p->writers--;
        pipe_changed();
        if (!p->readers && !p->writers) {
            free(p->data);
            free(p);
        }
    }
    ahead_drop(o);
}

/*
 * One of our descriptors has stopped pointing at o (close, or dup2 over
 * it): fds[] no longer holds it. Called with fd_lock held.
 *
 * Two separate questions. Our copy of the handle goes when no descriptor
 * of ours points at o any more (a dup of it may remain); other processes
 * sharing o keep theirs. The slot goes when the count -- the value our
 * own atomic decrement left, never a second read, which another process
 * may have changed -- reaches 0 in every process. The slot is freed last:
 * its owner may fill it again at once, and close_handle reads o.
 */
static void release(struct ofd *o)
{
    if (o == &console) {
        o->refs--;
        return;
    }

    int left = __atomic_sub_fetch(&o->refs, 1, __ATOMIC_ACQ_REL);
    if (!still_ours(o))
        close_handle(o);

    if (left == 0)
        __atomic_store_n(&o->kind, OFD_FREE, __ATOMIC_RELEASE);
}

/* _exit: we are ending, and our handles with us (the services drop a
   process's handles when it ends): just count our descriptors out of the
   shared descriptions, so their slots can be used again. */
static void posix_fds_drop(void)
{
    for (int fd = 0; fd < MAX_FDS; fd++) {
        struct ofd *o = fds[fd];
        fds[fd] = NULL;
        if (o && o != &console && !is_local(o) &&
            __atomic_sub_fetch(&o->refs, 1, __ATOMIC_ACQ_REL) == 0)
            __atomic_store_n(&o->kind, OFD_FREE, __ATOMIC_RELEASE);
    }
}

static int share_table(void);

/* share: files may go to the child as shared descriptions. Our table must
   be in shared memory for that; if it cannot be, they go by value. */
struct posix_fd_plan *posix_fd_plan_new(int share)
{
    struct posix_fd_plan *plan = calloc(1, sizeof(*plan));
    if (!plan)
        return NULL;
    posix_lock(&fd_lock);
    for (int fd = 0; fd < MAX_FDS && share; fd++)
        if (fds[fd] && fds[fd]->kind == OFD_FILE && is_local(fds[fd])) {
            share_table();
            break;
        }
    plan->share = share;
    memcpy(plan->fd, fds, sizeof(fds));
    memcpy(plan->cloexec, cloexec, sizeof(cloexec));
    posix_unlock(&fd_lock);
    return plan;
}

/* The shared tables the child needs mapped (RAT_SPAWN_KEEP); NULL: none. */
const uint64_t *posix_fd_plan_keep(const struct posix_fd_plan *plan)
{
    return plan->keep[0] ? plan->keep : NULL;
}

/* What addopen opened was only ever for the child: we close our copies. */
void posix_fd_plan_free(struct posix_fd_plan *plan)
{
    for (int i = 0; i < plan->own_count; i++)
        if (plan->own[i].kind == OFD_FILE)
            fs_close(plan->own[i].file);
        else
            pty_close(plan->own[i].file);       /* a FIFO's end */
    free(plan);
}

/* The child exists, suspended: its descriptors in shared descriptions are
   counted (it gives them back itself, as a forked child does), and it gets
   its copies of the handles. */
int posix_fd_plan_grant(const struct posix_fd_plan *plan, uint64_t pid)
{
    for (int fd = 0; fd < MAX_FDS; fd++)
        if (plan->shared[fd])
            ref_add(plan->fd[fd]);
    for (int fd = 0; fd < MAX_FDS; fd++) {
        const struct ofd *o = plan->fd[fd];
        int seen = 0;
        for (int j = 0; j < fd && !seen; j++)
            seen = plan->fd[j] == o;
        if (o && (o->kind == OFD_FILE || o->kind == OFD_PTY || o->kind == OFD_SPIPE) && !seen) {
            int64_t r = o->kind == OFD_FILE ? fs_grant(o->file, pid) : pty_grant(o->file, pid);
            if (r < 0)
                return posix_errno(r);
        }
    }
    return 0;
}

int posix_fd_plan_open(struct posix_fd_plan *plan, int fd, const char *path, int flags,
                       mode_t mode)
{
    if (fd < 0 || fd >= MAX_FDS || plan->own_count == MAX_FDS)
        return EBADF;
    struct ofd *o = &plan->own[plan->own_count];
    if (open_description(path, flags, mode, o) < 0)
        return errno;
    plan->own_count++;
    plan->fd[fd] = o;
    plan->cloexec[fd] = 0;
    return 0;
}

/* Move in-memory pipe `p` to the pty service: every description of it
   becomes the matching end of a service pipe, holding what was written so
   far. An end nobody holds any more is closed there at once (no writer
   left: the reader gets the end of file after the data). */
static int share_pipe(struct posix_pipe *p)
{
    uint32_t r_end, w_end;
    if (p->len > 4096)
        return EAGAIN;                  /* more than the service pipe holds */
    int64_t e = pty_pipe(&r_end, &w_end);
    if (e < 0)
        return posix_errno(e);
    for (size_t done = 0; done < p->len; ) {
        size_t at = (p->head + done) % p->cap;
        size_t n = p->len - done < p->cap - at ? p->len - done : p->cap - at;
        int64_t w = pty_write(w_end, p->data + at, n);
        if (w <= 0) {
            pty_close(r_end);
            pty_close(w_end);
            return EIO;
        }
        done += (size_t)w;
    }
    int readers = 0, writers = 0;
    for (int fd = 0; fd < MAX_FDS; fd++) {
        struct ofd *o = fds[fd];
        if (!o || o->kind != OFD_PIPE || o->pipe != p)
            continue;                   /* (a dup's: changed already) */
        int read_end = (o->flags & O_ACCMODE) == O_RDONLY;
        o->kind = OFD_SPIPE;
        o->pipe = NULL;
        o->file = read_end ? r_end : w_end;
        readers += read_end;
        writers += !read_end;
    }
    if (!readers)
        pty_close(r_end);
    if (!writers)
        pty_close(w_end);
    free(p->data);
    free(p);
    return 0;
}

/* After the file actions, before the child gets the descriptors: those
   marked close-on-exec are left out (the actions ran "in the child" first,
   as POSIX has it), and pipes among the rest move to the pty service,
   since a buffer in our memory cannot reach another process. */
int posix_fd_plan_finish(struct posix_fd_plan *plan)
{
    int err = 0;
    for (int fd = 0; fd < MAX_FDS; fd++)
        if (plan->cloexec[fd])
            plan->fd[fd] = NULL;
    posix_lock(&fd_lock);
    for (int fd = 0; fd < MAX_FDS && !err; fd++)
        if (plan->fd[fd] && plan->fd[fd]->kind == OFD_PIPE)
            err = share_pipe(plan->fd[fd]->pipe);
    posix_unlock(&fd_lock);
    return err;
}

int posix_fd_plan_dup2(struct posix_fd_plan *plan, int oldfd, int newfd)
{
    if (oldfd < 0 || oldfd >= MAX_FDS || newfd < 0 || newfd >= MAX_FDS || !plan->fd[oldfd])
        return EBADF;
    plan->fd[newfd] = plan->fd[oldfd];
    plan->cloexec[newfd] = 0;           /* dup2 clears it, in the child too */
    return 0;
}

int posix_fd_plan_close(struct posix_fd_plan *plan, int fd)
{
    if (fd < 0 || fd >= MAX_FDS)
        return EBADF;
    plan->fd[fd] = NULL;
    plan->cloexec[fd] = 0;
    return 0;
}

/* The server of an open file's handle, for RAT_FDS: the new program counts
   its servers itself (fs_adopt). 0: not a file. */
static unsigned long long server_of(const struct ofd *o)
{
    return o->kind == OFD_FILE ? (unsigned long long)fs_handle_server(o->file) : 0;
}

/* The plan as a RAT_FDS value; "" when it is the default (0, 1, 2 the
   console, nothing else), which needs no variable at all. */
static int keep_table(uint64_t keep[RAT_EXEC_KEEP], uintptr_t table);

int posix_fd_plan_encode(struct posix_fd_plan *plan, char *buf, size_t size)
{
    int is_default = 1;
    for (int fd = 0; fd < MAX_FDS; fd++)
        if (plan->fd[fd] != (fd < 3 ? &console : NULL))
            is_default = 0;
    buf[0] = '\0';
    if (is_default)
        return 0;

    size_t len = 0;
    for (int fd = 0; fd < MAX_FDS; fd++) {
        struct ofd *o = plan->fd[fd];
        if (!o || o->kind == OFD_SOCKET || o->kind == OFD_PIPE)
            continue;                   /* a socket is netd's, a pipe our memory: this process only */
        int same = -1;
        for (int j = 0; j < fd && same < 0; j++)
            if (plan->fd[j] == o)
                same = j;
        char item[96];
        int own = o >= plan->own && o < plan->own + MAX_FDS;
        if (same >= 0) {
            snprintf(item, sizeof(item), "%d=%d", fd, same);
            plan->shared[fd] = plan->shared[same];
        } else if (o->kind == OFD_CONSOLE)
            snprintf(item, sizeof(item), "%dc", fd);
        else if (o->kind == OFD_PTY)
            snprintf(item, sizeof(item), "%dp%lu,%d,%d", fd, (unsigned long)o->file, o->flags,
                     o->master);
        else if (o->kind == OFD_SPIPE)
            snprintf(item, sizeof(item), "%ds%lu,%d", fd, (unsigned long)o->file, o->flags);
        else if (plan->share && !own && !is_local(o) && keep_table(plan->keep, table_of(o)) == 0) {
            snprintf(item, sizeof(item), "%dS%llu,%d,%llu", fd, (unsigned long long)table_of(o),
                     (int)(o - (const struct ofd *)table_of(o)), server_of(o));
            plan->shared[fd] = 1;
        } else
            snprintf(item, sizeof(item), "%df%lu,%llu,%d,%llu", fd, (unsigned long)o->file,
                     (unsigned long long)offset_get(o), o->flags, server_of(o));
        size_t n = strlen(item);
        if (len + n + 2 > size)
            return -1;
        if (len)
            buf[len++] = ';';
        memcpy(buf + len, item, n + 1);
        len += n;
    }
    return (int)len;
}

/*
 * exec (posix.c): what the new program gets of our descriptors. Those
 * marked close-on-exec and sockets (netd's, about memory that goes) are
 * left out; in-memory pipes move to the pty service first, as for spawn.
 *
 * fds_out (RAT_FDS) describes the rest. A description of our own goes by
 * value: the new program makes its own copy, with our handle (it is the
 * same process: no grant). One shared with other processes since a fork
 * must stay shared: "S<table>,<slot>,<server>" names its slot, and the table's
 * page goes into keep[] -- the kernel leaves it mapped where it is.
 *
 * drop_out (RAT_DROP) is what the new program undoes at startup for the
 * descriptors left out: "f<handle>,<server>" / "p<handle>" closes a file or pty
 * handle nobody passed on uses, "d<table>,<slot>" counts one descriptor
 * out of a shared description (release, at the new program's start).
 * Their tables go into keep[] too.
 *
 * 0, or E2BIG (more than RAT_EXEC_KEEP tables, or too much to say).
 */
static int keep_table(uint64_t keep[RAT_EXEC_KEEP], uintptr_t table)
{
    for (int i = 0; i < RAT_EXEC_KEEP; i++) {
        if (keep[i] == table)
            return 0;
        if (!keep[i]) {
            keep[i] = table;
            return 0;
        }
    }
    return E2BIG;
}

static int put_item(char *buf, size_t size, size_t *len, const char *item)
{
    size_t n = strlen(item);
    if (*len + n + 2 > size)
        return E2BIG;
    if (*len)
        buf[(*len)++] = ';';
    memcpy(buf + *len, item, n + 1);
    *len += n;
    return 0;
}

int posix_exec_fds(char *fds_out, size_t fds_size, char *drop_out, size_t drop_size,
                   uint64_t keep[RAT_EXEC_KEEP])
{
    posix_lock(&fd_lock);
    int err = 0;
    for (int fd = 0; fd < MAX_FDS && !err; fd++)
        if (fds[fd] && fds[fd]->kind == OFD_PIPE)
            err = share_pipe(fds[fd]->pipe);
    unsigned char passed[MAX_FDS];
    for (int fd = 0; fd < MAX_FDS; fd++)
        passed[fd] = fds[fd] && !cloexec[fd] && fds[fd]->kind != OFD_SOCKET;
    size_t fl = 0, dl = 0;
    fds_out[0] = drop_out[0] = '\0';
    char item[96];

    for (int fd = 0; fd < MAX_FDS && !err; fd++) {
        const struct ofd *o = fds[fd];
        if (!passed[fd])
            continue;
        int same = -1;
        for (int j = 0; j < fd && same < 0; j++)
            if (passed[j] && fds[j] == o)
                same = j;
        if (same >= 0)
            snprintf(item, sizeof(item), "%d=%d", fd, same);
        else if (o->kind == OFD_CONSOLE)
            snprintf(item, sizeof(item), "%dc", fd);
        else if (!is_local(o)) {
            err = keep_table(keep, table_of(o));
            snprintf(item, sizeof(item), "%dS%llu,%d,%llu", fd, (unsigned long long)table_of(o),
                     (int)(o - (const struct ofd *)table_of(o)), server_of(o));
        } else if (o->kind == OFD_PTY)
            snprintf(item, sizeof(item), "%dp%lu,%d,%d", fd, (unsigned long)o->file, o->flags,
                     o->master);
        else if (o->kind == OFD_SPIPE)
            snprintf(item, sizeof(item), "%ds%lu,%d", fd, (unsigned long)o->file, o->flags);
        else
            snprintf(item, sizeof(item), "%df%lu,%llu,%d,%llu", fd, (unsigned long)o->file,
                     (unsigned long long)offset_get((struct ofd *)o), o->flags, server_of(o));
        if (!err)
            err = put_item(fds_out, fds_size, &fl, item);
    }

    /* Left out: first the handles nobody passed on uses (once each)... */
    for (int fd = 0; fd < MAX_FDS && !err; fd++) {
        const struct ofd *o = fds[fd];
        if (!o || passed[fd] || o == &console)
            continue;
        int used = 0;
        for (int j = 0; j < MAX_FDS && !used; j++)
            used = (passed[j] && fds[j] == o) || (j < fd && !passed[j] && fds[j] == o);
        if (used || (o->kind != OFD_FILE && o->kind != OFD_PTY && o->kind != OFD_SPIPE))
            continue;
        snprintf(item, sizeof(item), "%c%lu,%llu", o->kind == OFD_FILE ? 'f' : 'p',
                 (unsigned long)o->file, server_of(o));
        err = put_item(drop_out, drop_size, &dl, item);
    }
    /* lockd holds locks of ours (they stay: the same process): the new
       program's closes must tell it too. */
    if (!err && locks_used)
        err = put_item(drop_out, drop_size, &dl, "L");
    /* ...then each left-out descriptor's count in a shared description. */
    for (int fd = 0; fd < MAX_FDS && !err; fd++) {
        const struct ofd *o = fds[fd];
        if (!o || passed[fd] || o == &console || is_local(o))
            continue;
        err = keep_table(keep, table_of(o));
        snprintf(item, sizeof(item), "d%llu,%d", (unsigned long long)table_of(o),
                 (int)(o - (const struct ofd *)table_of(o)));
        if (!err)
            err = put_item(drop_out, drop_size, &dl, item);
    }
    posix_unlock(&fd_lock);
    return err;
}

/* At startup, after exec: undo what RAT_DROP lists (posix_exec_fds). */
void posix_exec_drop(const char *spec)
{
    const char *p = spec;
    while (*p) {
        char *end;
        char what = *p;
        unsigned long long a = strtoull(p + 1, &end, 10);
        if (what == 'L') {
            locks_used = 1;
        } else if (what == 'f') {
            unsigned long long server = *end == ',' ? strtoull(end + 1, &end, 10) : 0;
            int64_t h = fs_adopt((uint32_t)a, server, 0);
            if (h >= 0)
                fs_close((uint32_t)h);
        } else if (what == 'p') {
            pty_close((uint32_t)a);
        } else if (what == 'd' && *end == ',') {
            long slot = strtol(end + 1, &end, 10);
            if (a && !(a & (TABLE_PAGE - 1)) && slot >= 0 && slot < MAX_OPEN) {
                struct ofd *o = (struct ofd *)(uintptr_t)a + slot;
                if (__atomic_sub_fetch(&o->refs, 1, __ATOMIC_ACQ_REL) == 0)
                    __atomic_store_n(&o->kind, OFD_FREE, __ATOMIC_RELEASE);
            }
        }
        p = end;
        while (*p && *p != ';')
            p++;
        if (*p == ';')
            p++;
    }
}

/* A shared description, for a program started set-ID: its own copy, of
   a plain kind, with no pointers. The table it is in is its caller's
   memory (a forked sibling still maps it, and may change it at any time),
   so nothing in it is believed for longer than this copy takes. Offsets
   are no longer shared with the caller; the handles are this process's
   own (the servers keep them per process). */
static struct ofd *copy_shared(const struct ofd *shared)
{
    struct ofd c = *(const volatile struct ofd *)shared;
    if (c.kind == OFD_CONSOLE)
        return &console;
    if (c.kind != OFD_FILE && c.kind != OFD_PTY && c.kind != OFD_SPIPE)
        return NULL;                    /* sockets and local pipes hold pointers */
    for (int i = 0; i < MAX_OPEN; i++)
        if (ofds[i].kind == OFD_FREE) {
            ofds[i] = (struct ofd){ .refs = 0, .kind = c.kind, .flags = c.flags & (O_ACCMODE | O_APPEND),
                                    .file = c.file, .offset = c.offset, .master = c.master != 0,
                                    .nonblock = c.nonblock != 0 };
            return &ofds[i];
        }
    return NULL;
}

/* At startup: rebuild the table a parent described (RAT_FDS). */
void posix_fds_inherit(const char *spec)
{
    int secure = posix_started_setid();
    for (int fd = 0; fd < MAX_FDS; fd++)
        fds[fd] = NULL;
    console.refs = 0;

    const char *p = spec;
    while (*p) {
        char *end;
        long fd = strtol(p, &end, 10);
        p = end;
        struct ofd *o = NULL;
        if (fd >= 0 && fd < MAX_FDS) {
            if (*p == 'c') {
                o = &console;
                p++;
            } else if (*p == '=') {
                long same = strtol(p + 1, &end, 10);
                p = end;
                o = same >= 0 && same < MAX_FDS ? fds[same] : NULL;
            } else if (*p == 'p') {
                unsigned long handle = strtoul(p + 1, &end, 10);
                long flags = *end == ',' ? strtol(end + 1, &end, 10) : 0;
                long master = *end == ',' ? strtol(end + 1, &end, 10) : 0;
                p = end;
                for (int i = 0; i < MAX_OPEN && !o; i++)
                    if (ofds[i].kind == OFD_FREE)
                        o = &ofds[i];
                if (o)
                    *o = (struct ofd){ .refs = 0, .kind = OFD_PTY, .flags = (int)flags,
                                       .file = (uint32_t)handle, .master = master != 0 };
            } else if (*p == 's') {
                unsigned long handle = strtoul(p + 1, &end, 10);
                long flags = *end == ',' ? strtol(end + 1, &end, 10) : 0;
                p = end;
                for (int i = 0; i < MAX_OPEN && !o; i++)
                    if (ofds[i].kind == OFD_FREE)
                        o = &ofds[i];
                if (o)
                    *o = (struct ofd){ .refs = 0, .kind = OFD_SPIPE, .flags = (int)flags,
                                       .file = (uint32_t)handle };
            } else if (*p == 'S') {
                /* A description shared with other processes (exec): in a
                   table the kernel kept mapped where it was. */
                unsigned long long table = strtoull(p + 1, &end, 10);
                long slot = *end == ',' ? strtol(end + 1, &end, 10) : -1;
                unsigned long long server = *end == ',' ? strtoull(end + 1, &end, 10) : 0;
                p = end;
                if (table && !(table & (TABLE_PAGE - 1)) && slot >= 0 && slot < MAX_OPEN)
                    o = (struct ofd *)(uintptr_t)table + slot;
                if (o && secure)
                    o = copy_shared(o);
                if (o && o->kind == OFD_FILE) {
                    int64_t h = fs_adopt(o->file, server, secure);
                    if (h < 0)
                        o = NULL;
                    else if (secure)
                        o->file = (uint32_t)h;  /* (else the same: its id was free) */
                }
            } else if (*p == 'f') {
                unsigned long file = strtoul(p + 1, &end, 10);
                unsigned long long offset = *end == ',' ? strtoull(end + 1, &end, 10) : 0;
                long flags = *end == ',' ? strtol(end + 1, &end, 10) : 0;
                unsigned long long server = *end == ',' ? strtoull(end + 1, &end, 10) : 0;
                p = end;
                int64_t h = fs_adopt((uint32_t)file, server, secure);
                for (int i = 0; h >= 0 && i < MAX_OPEN && !o; i++)
                    if (ofds[i].kind == OFD_FREE)
                        o = &ofds[i];
                if (o)
                    *o = (struct ofd){ .refs = 0, .kind = OFD_FILE, .flags = (int)flags,
                                       .file = (uint32_t)h, .offset = offset };
            }
        }
        if (o) {
            fds[fd] = o;
            if (o == &console || is_local(o))
                o->refs++;              /* a shared one counts this already */
        }
        while (*p && *p != ';')
            p++;                        /* skip anything we did not understand */
        if (*p == ';')
            p++;
    }
}

/* At startup: the working directory a parent passed on (RAT_CWD). */
void posix_set_cwd(const char *path)
{
    if (path[0] == '/' && strlen(path) < FS_PATH_MAX)
        strcpy(cwd, path);
}

#ifdef RAT_SIM
static void make_room(int n)
{
    (void)n;
}
#else
static int ofds_shared;                 /* ofds is in shared memory */

/* Shared tables of ours that take no new descriptions any more. */
static struct ofd *old_tables[MAX_OPEN];

/* Does anything of ours still point into this table? */
static int table_used(const struct ofd *table)
{
    for (int fd = 0; fd < MAX_FDS; fd++)
        if (fds[fd] >= table && fds[fd] < table + MAX_OPEN)
            return 1;
    return 0;
}

/* Before n new descriptions: is there room? Slots of a shared table can be
   lost to processes that ended without giving their references back. Then
   ofds_local, empty since the table moved, takes the new ones; the old
   table stays mapped as long as a descriptor of ours is in it. Called with
   fd_lock held. */
static void make_room(int n)
{
    if (!ofds_shared)
        return;
    for (int i = 0; i < MAX_OPEN; i++)
        n -= ofds[i].kind == OFD_FREE && !ofds[i].refs;
    if (n <= 0)
        return;
    int slot = -1;
    for (int i = 0; i < MAX_OPEN; i++) {
        if (old_tables[i] && !table_used(old_tables[i])) {
            sys_shm_unmap((uint64_t)(uintptr_t)old_tables[i]);
            old_tables[i] = NULL;
        }
        if (!old_tables[i])
            slot = i;
    }
    if (slot < 0)
        return;
    old_tables[slot] = ofds;
    if (posix_other_threads()) {        /* one that never has to move (share_table) */
        struct rat_shm shm;
        if (sys_shm_create(sizeof(struct ofd) * MAX_OPEN, &shm) >= 0) {
            ofds = (struct ofd *)shm.address;       /* (it comes zeroed) */
            return;
        }
    }
    memset(ofds_local, 0, sizeof(ofds_local));
    ofds = ofds_local;
    ofds_shared = 0;
}
#endif

/* A free descriptor, and in *slot a free description for it (neither is
   taken yet); -1 with EMFILE. Called with fd_lock held. */
static int free_slot(struct ofd **slot)
{
    make_room(1);
    *slot = NULL;
    for (int i = 0; i < MAX_OPEN && !*slot; i++)
        if (ofds[i].kind == OFD_FREE)
            *slot = &ofds[i];
    int fd = lowest_free_fd();
    if (!*slot || fd < 0) {
        errno = EMFILE;
        return -1;
    }
    return fd;
}

int posix_controlling_fd(void);

int open(const char *path, int flags, ...)
{
    mode_t mode = 0;
    if (flags & O_CREAT) {
        va_list ap;
        va_start(ap, flags);
        mode = (mode_t)va_arg(ap, int);     /* mode_t is promoted to int */
        va_end(ap);
    }
    /* /dev/tty (ctermid) is the controlling terminal: a new descriptor of
       the one we hold. It shares that one's description (its O_NONBLOCK):
       a pty end has no second handle to give. */
    if (path && strcmp(path, "/dev/tty") == 0) {
        posix_lock(&fd_lock);
        int tty = posix_controlling_fd(), fd = tty < 0 ? -1 : lowest_free_fd();
        if (tty >= 0 && fd < 0)
            errno = EMFILE;
        if (fd >= 0) {
            fds[fd] = fds[tty];
            ref_add(fds[fd]);
            cloexec[fd] = (flags & O_CLOEXEC) != 0;
        }
        posix_unlock(&fd_lock);
        return fd;
    }

    /* No descriptor free: say so before the file is made or emptied. The
       open itself holds no lock: that of a FIFO waits for the other side,
       which may be another thread's open. */
    posix_lock(&fd_lock);
    struct ofd *slot;
    int fd = free_slot(&slot);
    posix_unlock(&fd_lock);
    struct ofd made;
    if (fd < 0 || open_description(path, flags, mode, &made) < 0)
        return -1;
    posix_lock(&fd_lock);
    fd = free_slot(&slot);
    if (fd >= 0) {
        *slot = made;
        fds[fd] = slot;
        cloexec[fd] = (flags & O_CLOEXEC) != 0;
    }
    posix_unlock(&fd_lock);
    if (fd < 0) {                       /* other threads took the last ones */
        if (made.kind == OFD_FILE)
            fs_close(made.file);
        else
            pty_close(made.file);
        errno = EMFILE;
    }
    return fd;
}

/* The descriptor of ours that is our controlling terminal: the slave end
   of a pty whose session is ours. -1 (errno ENXIO) if none is open. */
int posix_controlling_fd(void)
{
#ifndef RAT_SIM
    pid_t sid = getsid(0);
    for (int fd = 0; fd < MAX_FDS; fd++) {
        struct ofd *o = fds[fd];
        if (o && o->kind == OFD_PTY && !o->master && pty_ctl(PTY_GETSID, o->file, 0, 0) == (int64_t)sid)
            return fd;
    }
#endif
    errno = ENXIO;
    return -1;
}

/* ---- Record locks (fcntl F_GETLK, F_SETLK, F_SETLKW) -------------------- */

static int64_t lock_call(struct lock_request *rq, struct lock_reply *rp)
{
    if (lock_server <= 0) {
        lock_server = sys_lookup(LOCK_SERVICE);
        if (lock_server < 0) {
            lock_server = 0;
            return RAT_ENOENT;
        }
    }
    int64_t n;
    do                                  /* only a lock that waits may be cut short */
        n = sys_call((uint64_t)lock_server, rq, sizeof(*rq), rp, sizeof(*rp));
    while (n == RAT_EINTR && rq->op != LOCK_SET_WAIT);
    if (n < 0)
        return n;                       /* RAT_EINTR: a signal, still queued */
    return n < (int64_t)sizeof(*rp) ? RAT_EIO : rp->status;
}

/* The file behind o, as lockd names it. */
static int lock_file(const struct ofd *o, uint64_t *volume, uint64_t *inode, uint64_t *size)
{
    struct fs_stat st;
    int64_t r = fs_fstat(o->file, &st);
    if (r < 0)
        return posix_fail(r);
    *volume = st.volume;
    *inode = st.inode;
    *size = st.size;
    return 0;
}

/* close: our locks on o's file go. */
static void lock_release(const struct ofd *o)
{
    struct lock_request rq = { .op = LOCK_RELEASE, .start = 0, .end = LOCK_TO_EOF };
    struct lock_reply rp;
    uint64_t size;
    if (lock_file(o, &rq.volume, &rq.inode, &size) == 0)
        lock_call(&rq, &rp);
}

static int record_lock(struct ofd *o, int cmd, struct flock *fl)
{
    if (!fl) {
        errno = EINVAL;
        return -1;
    }
    if (o->kind != OFD_FILE) {
        errno = EINVAL;                 /* only files have byte ranges */
        return -1;
    }
    uint32_t type = fl->l_type == F_RDLCK ? LOCK_READ
                  : fl->l_type == F_WRLCK ? LOCK_WRITE
                  : fl->l_type == F_UNLCK ? LOCK_UNLOCK : 99;
    if (type == 99 || (cmd == F_GETLK && type == LOCK_UNLOCK)) {
        errno = EINVAL;
        return -1;
    }
    /* A read lock needs a descriptor open for reading, a write lock one
       open for writing. */
    if (cmd != F_GETLK && ((type == LOCK_READ && !can_read(o)) ||
                           (type == LOCK_WRITE && !can_write(o)))) {
        errno = EBADF;
        return -1;
    }
    struct lock_request rq = { .type = type };
    uint64_t size = 0;
    if (lock_file(o, &rq.volume, &rq.inode, &size) < 0)
        return -1;

    /* The range: l_start from l_whence, l_len bytes (0: to the end of the
       file, however long it grows; negative: the bytes before). */
    int64_t base = fl->l_whence == SEEK_SET ? 0
                 : fl->l_whence == SEEK_CUR ? (int64_t)offset_get(o)
                 : fl->l_whence == SEEK_END ? (int64_t)size : -1;
    if (base < 0) {
        errno = EINVAL;
        return -1;
    }
    int64_t start = base + fl->l_start, len = fl->l_len;
    if (len < 0) {
        start += len;
        len = -len;
    }
    if (start < 0) {
        errno = EINVAL;
        return -1;
    }
    rq.start = (uint64_t)start;
    rq.end = len == 0 ? LOCK_TO_EOF : (uint64_t)start + (uint64_t)len;
    if (rq.end < rq.start) {
        errno = EOVERFLOW;
        return -1;
    }

    rq.op = cmd == F_GETLK ? LOCK_GET : cmd == F_SETLK ? LOCK_SET : LOCK_SET_WAIT;
    struct lock_reply rp;
    int64_t r = lock_call(&rq, &rp);
    if (r < 0) {
        errno = r == RAT_EAGAIN ? EAGAIN
              : r == RAT_ENOSPC || r == RAT_ENOENT ? ENOLCK     /* full, or no lockd */
              : posix_errno(r);
        return -1;
    }
    if (cmd == F_GETLK) {
        if (rp.type == LOCK_UNLOCK) {
            fl->l_type = F_UNLCK;       /* the rest as it was (POSIX) */
        } else {
            fl->l_type = rp.type == LOCK_READ ? F_RDLCK : F_WRLCK;
            fl->l_whence = SEEK_SET;
            fl->l_start = (long)rp.start;
            fl->l_len = rp.end == LOCK_TO_EOF ? 0 : (long)(rp.end - rp.start);
            fl->l_pid = (int)rp.pid;
        }
    } else if (type != LOCK_UNLOCK) {
        locks_used = 1;
    }
    return 0;
}

int close(int fd)
{
    posix_lock(&fd_lock);
    struct ofd *o = get(fd);
    if (o) {
        fds[fd] = NULL;
        cloexec[fd] = 0;
        if (locks_used && o->kind == OFD_FILE)
            lock_release(o);            /* before the handle goes */
        release(o);
    }
    posix_unlock(&fd_lock);
    return o ? 0 : -1;
}

int dup2(int oldfd, int newfd)
{
    posix_lock(&fd_lock);
    struct ofd *o = get(oldfd);
    int r = -1;
    if (o && (newfd < 0 || newfd >= MAX_FDS))
        errno = EBADF;
    else if (o) {
        if (oldfd != newfd) {
            if (fds[newfd])
                close(newfd);
            fds[newfd] = o;
            cloexec[newfd] = 0;         /* a duplicate never inherits it */
            ref_add(o);
        }
        r = newfd;
    }
    posix_unlock(&fd_lock);
    return r;
}

/* ---- for socket.c and poll -------------------------------------------- */

int posix_fd_new_socket(struct posix_sock *s)
{
    posix_lock(&fd_lock);
    struct ofd *o;
    int fd = free_slot(&o);
    if (fd >= 0) {
        *o = (struct ofd){ .refs = 1, .kind = OFD_SOCKET, .flags = O_RDWR, .sock = s };
        fds[fd] = o;
    }
    posix_unlock(&fd_lock);
    return fd;
}

struct posix_sock *posix_fd_sock(int fd)
{
    struct ofd *o = get(fd);
    if (!o)
        return NULL;
    if (o->kind != OFD_SOCKET) {
        errno = ENOTSOCK;
        return NULL;
    }
    return o->sock;
}

int posix_fd_valid(int fd)
{
    return fd >= 0 && fd < MAX_FDS && fds[fd];
}

int fcntl(int fd, int cmd, ...)
{
    struct ofd *o = get(fd);
    if (!o)
        return -1;
    va_list ap;
    va_start(ap, cmd);
    if (cmd == F_GETLK || cmd == F_SETLK || cmd == F_SETLKW) {
        struct flock *fl = va_arg(ap, struct flock *);    /* a pointer, not an int */
        va_end(ap);
        return record_lock(o, cmd, fl);
    }
    int arg = va_arg(ap, int);
    va_end(ap);
    switch (cmd) {
    case F_DUPFD:
        posix_lock(&fd_lock);
        for (int n = arg < 0 ? 0 : arg; n < MAX_FDS; n++)
            if (!fds[n]) {
                int r = dup2(fd, n);
                posix_unlock(&fd_lock);
                return r;
            }
        posix_unlock(&fd_lock);
        errno = EMFILE;
        return -1;
#ifdef F_DUPFD_CLOEXEC
    case F_DUPFD_CLOEXEC: {
        int n = fcntl(fd, F_DUPFD, arg);
        if (n >= 0)
            cloexec[n] = 1;
        return n;
    }
#endif
    case F_GETFD:
        return cloexec[fd] ? FD_CLOEXEC : 0;
    case F_SETFD:
        cloexec[fd] = (arg & FD_CLOEXEC) != 0;
        return 0;
    case F_GETFL:
        if (o->kind == OFD_SOCKET)
            return o->flags | (posix_sock_nonblock(o->sock, -1) ? O_NONBLOCK : 0);
        return o->flags | (o->nonblock ? O_NONBLOCK : 0);
    case F_SETFL:
        if (o->kind == OFD_SOCKET)
            posix_sock_nonblock(o->sock, (arg & O_NONBLOCK) != 0);
        else
            o->nonblock = (arg & O_NONBLOCK) != 0;
        o->flags = (o->flags & ~O_APPEND) | (arg & O_APPEND);
        return 0;
    default:
        errno = EINVAL;
        return -1;
    }
}

/* May readv go on with its next buffer, with bytes in the one before? From
   a file yes. From anything else only when there is more already: the read
   would wait, though there is something to return. A terminal's read is one
   line; it ends there. */
static int more_to_read(int fd)
{
    struct ofd *o = get(fd);
    if (!o || o->kind == OFD_PTY)
        return 0;
    if (o->kind == OFD_FILE || o->kind == OFD_CONSOLE)
        return 1;
    struct pollfd p = { .fd = fd, .events = POLLIN };
    return poll(&p, 1, 0) > 0 && (p.revents & POLLIN);
}

ssize_t readv(int fd, const struct iovec *iov, int count)
{
    ssize_t total = 0;
    struct ofd *o = get(fd);
    if (o && o->kind == OFD_SOCKET && posix_sock_datagrams(o->sock)) {
        struct msghdr m = { .msg_iov = (struct iovec *)iov, .msg_iovlen = count };
        return recvmsg(fd, &m, 0);      /* one datagram, over all buffers */
    }
    for (int i = 0; i < count; i++) {
        if (total && iov[i].iov_len && !more_to_read(fd))
            break;
        ssize_t n = read(fd, iov[i].iov_base, iov[i].iov_len);
        if (n < 0)
            return total ? total : -1;
        total += n;
        if ((size_t)n < iov[i].iov_len)
            break;
    }
    return total;
}

ssize_t writev(int fd, const struct iovec *iov, int count)
{
    ssize_t total = 0;
    struct ofd *o = get(fd);
    if (o && o->kind == OFD_SOCKET && posix_sock_datagrams(o->sock)) {
        struct msghdr m = { .msg_iov = (struct iovec *)iov, .msg_iovlen = count };
        return sendmsg(fd, &m, 0);      /* one datagram, of all buffers */
    }
    for (int i = 0; i < count; i++) {
        ssize_t n = write(fd, iov[i].iov_base, iov[i].iov_len);
        if (n < 0)
            return total ? total : -1;
        total += n;
        if ((size_t)n < iov[i].iov_len)
            break;
    }
    return total;
}

int dup(int oldfd)
{
    posix_lock(&fd_lock);
    int fd = -1;
    if (get(oldfd)) {
        fd = lowest_free_fd();
        if (fd < 0)
            errno = EMFILE;
        else
            fd = dup2(oldfd, fd);
    }
    posix_unlock(&fd_lock);
    return fd;
}

/* ---- pipes ---- */

#define PIPE_MOVED (-2)         /* it is no OFD_PIPE any more: ask again */
static ssize_t pipe_take(struct posix_pipe *p, void *buf, size_t count);
static ssize_t pipe_put(struct posix_pipe *p, const void *buf, size_t count);

static ssize_t pipe_read(struct ofd *o, void *buf, size_t count)
{
    unsigned handlers = posix_handlers_run();
    posix_lock(&fd_lock);
    while (o->kind == OFD_PIPE && !o->pipe->len && o->pipe->writers && count) {
        uint32_t seen = pipe_change;
        int e = o->nonblock ? EAGAIN : posix_other_threads() ? 0 : EDEADLK;
        posix_unlock(&fd_lock);
        if (!e) {
            sys_futex_wait(&pipe_change, seen, PIPE_SLICE_MS);
            if (posix_handlers_run() != handlers)
                e = EINTR;
        }
        if (e) {
            errno = e;
            return -1;
        }
        posix_lock(&fd_lock);
    }
    ssize_t r = o->kind == OFD_PIPE ? pipe_take(o->pipe, buf, count) : PIPE_MOVED;
    posix_unlock(&fd_lock);
    return r;
}

static ssize_t pipe_write(struct ofd *o, const void *buf, size_t count)
{
    posix_lock(&fd_lock);
    ssize_t r = o->kind == OFD_PIPE ? pipe_put(o->pipe, buf, count) : PIPE_MOVED;
    posix_unlock(&fd_lock);
    if (r > 0)
        pipe_changed();
    return r;
}

/* What is there, up to count bytes; 0: nothing, and every write end closed. */
static ssize_t pipe_take(struct posix_pipe *p, void *buf, size_t count)
{
    size_t n = count < p->len ? count : p->len, done = 0;
    while (done < n) {                  /* the ring may wrap: two pieces */
        size_t piece = p->cap - p->head;
        if (piece > n - done) piece = n - done;
        memcpy((char *)buf + done, p->data + p->head, piece);
        p->head = (p->head + piece) % p->cap;
        done += piece;
    }
    p->len -= n;
    if (!p->len) p->head = 0;
    return (ssize_t)n;
}

static ssize_t pipe_put(struct posix_pipe *p, const void *buf, size_t count)
{
    if (!p->readers) {
        errno = EPIPE;                  /* (write() sends SIGPIPE) */
        return -1;
    }
    if (p->len + count > p->cap) {      /* grow: unwrap into a bigger buffer */
        if (p->len + count > PIPE_MAX) {
            errno = EAGAIN;
            return -1;
        }
        size_t cap = p->cap ? p->cap : 256;
        while (cap < p->len + count) cap *= 2;
        char *d = malloc(cap);
        if (!d) {
            errno = ENOMEM;
            return -1;
        }
        for (size_t i = 0; i < p->len; i++) d[i] = p->data[(p->head + i) % p->cap];
        free(p->data);
        p->data = d;
        p->cap = cap;
        p->head = 0;
    }
    for (size_t i = 0; i < count; i++) p->data[(p->head + p->len + i) % p->cap] = ((const char *)buf)[i];
    p->len += count;
    return (ssize_t)count;
}

static int pipe_locked(int fd[2]);

int pipe(int fd[2])
{
    posix_lock(&fd_lock);
    int r = pipe_locked(fd);
    posix_unlock(&fd_lock);
    return r;
}

static int pipe_locked(int fd[2])
{
    int r = -1, w = -1;
    struct ofd *ro = NULL, *wo = NULL;
    make_room(2);
    for (int i = 0; i < MAX_OPEN; i++) {
        if (ofds[i].kind != OFD_FREE || ofds[i].refs) continue;
        if (!ro) ro = &ofds[i];
        else if (!wo) wo = &ofds[i];
    }
    for (int i = 0; i < MAX_FDS; i++) {
        if (fds[i]) continue;
        if (r < 0) r = i;
        else if (w < 0) w = i;
    }
    struct posix_pipe *p = calloc(1, sizeof *p);
    if (!ro || !wo || r < 0 || w < 0 || !p) {
        free(p);
        errno = p ? EMFILE : ENOMEM;
        return -1;
    }
    p->readers = p->writers = 1;
    *ro = (struct ofd){ .refs = 1, .kind = OFD_PIPE, .flags = O_RDONLY, .pipe = p };
    *wo = (struct ofd){ .refs = 1, .kind = OFD_PIPE, .flags = O_WRONLY, .pipe = p };
    fds[r] = ro;
    fds[w] = wo;
    fd[0] = r;
    fd[1] = w;
    return 0;
}

/* A background job touched its terminal (RAT_EBACKGROUND, rat/pty.h):
   1 if SIGTTIN / SIGTTOU went to our process group (it stops us; once
   continued, ask again), 0 if we ignore or block it (then a read fails
   with EIO, a write or setting goes on with PTY_FORCE). A job brought to
   the foreground meanwhile just asks again. */
static int tty_stop(struct ofd *o, int sig)
{
#ifndef RAT_SIM
    struct sigaction a;
    sigset_t blocked;
    sigaction(sig, NULL, &a);
    sigprocmask(SIG_BLOCK, NULL, &blocked);
    if (a.sa_handler == SIG_IGN || sigismember(&blocked, sig))
        return 0;
    if (pty_ctl(PTY_GETPGRP, o->file, 0, 0) != (int64_t)getpgrp())
        kill(0, sig);
    return 1;
#else
    (void)o;
    (void)sig;
    return 0;                           /* the simulator has no job control */
#endif
}

/* A terminal read, as a background job would be stopped for it. */
static int64_t tty_read(struct ofd *o, void *buf, size_t room, int nowait)
{
    for (;;) {
        int64_t n = nowait ? pty_read_nowait(o->file, buf, room) : pty_read(o->file, buf, room);
        if (n != RAT_EBACKGROUND)
            return n;
        if (!tty_stop(o, SIGTTIN))
            return RAT_EIO;
    }
}

static int64_t tty_write(struct ofd *o, const void *buf, size_t len)
{
    uint32_t flags = o->nonblock ? PTY_NOWAIT : 0;
    for (;;) {
        int64_t n = pty_write_flags(o->file, buf, len, flags);
        if (n != RAT_EBACKGROUND)
            return n;
        if (!tty_stop(o, SIGTTOU))
            flags |= PTY_FORCE;
    }
}

/* For poll() (socket.c), for descriptors that are not sockets: which of
   POLLIN/POLLOUT `fd` is ready for now, without waiting. A terminal is
   asked with a read that does not wait, and what it gives is kept for
   read(). *later is set if input may still come while poll waits: to a
   terminal from its other end, to a pipe of this process from another thread
   or a signal handler. */
int posix_fd_local_ready(int fd, int events, int *later)
{
    struct ofd *o = get(fd);
    if (!o)
        return POLLNVAL;
    int in = events & (POLLIN | POLLRDNORM), out = events & (POLLOUT | POLLWRNORM);
    switch (o->kind) {
    case OFD_PIPE: {
        posix_lock(&fd_lock);
        struct posix_pipe *p = o->kind == OFD_PIPE ? o->pipe : NULL;
        int r = 0;
        if (!p || (can_read(o) && !p->len && p->writers))
            *later = 1;                 /* (!p: it moved just now; look again) */
        else if (can_read(o))
            r = p->len ? in : in | POLLHUP;
        else
            r = p->readers ? out : POLLERR;
        posix_unlock(&fd_lock);
        return r;
    }
    case OFD_SPIPE:
    case OFD_PTY: {
        int r = 0;
        if (can_write(o) && (out || o->kind == OFD_SPIPE)) {
            int64_t w = pty_can_write(o->file);
            if (w == RAT_EAGAIN)
                *later = 1;             /* full */
            else                        /* (in the background: write() stops us) */
                r = out | (w < 0 && w != RAT_EBACKGROUND ? POLLERR : 0);
        }
        if (!in || !can_read(o))
            return r;
        if (ahead_ready(o))
            return r | in;
        struct ahead *a = ahead_of(o, 1);   /* read ahead, to see */
        if (!a)
            return r | in;
        int64_t n = pty_read_poll(o->file, a->buf, PTY_DATA_MAX);
        if (n == RAT_EBACKGROUND)
            return r | in;              /* read() then stops us (SIGTTIN) */
        if (n == RAT_EAGAIN) {
            *later = 1;
            return r;
        }
        a->pos = 0;
        a->len = n > 0 ? (uint16_t)n : 0;
        a->eof = n == 0;                /* the next read says so */
        /* On a terminal an end of file may be one Ctrl-D: no hang-up. */
        return r | in | (n == 0 && (o->kind == OFD_SPIPE || o->master) ? POLLHUP : 0);
    }
    default:                            /* files, the console: never wait */
        return in | out;
    }
}

static struct ofd *terminal(int fd);

/* ioctl: the few requests programs ask of terminals and pipes. */
int ioctl(int fd, unsigned long request, ...)
{
    struct ofd *o = get(fd);
    if (!o)
        return -1;
    va_list ap;
    va_start(ap, request);
    void *arg = va_arg(ap, void *);
    va_end(ap);
    switch (request) {
    case TIOCGWINSZ:
        return tcgetwinsize(fd, arg);
    case TIOCSWINSZ:
        return tcsetwinsize(fd, arg);
    case TIOCGPGRP: {
        pid_t g = tcgetpgrp(fd);
        if (g < 0)
            return -1;
        *(pid_t *)arg = g;
        return 0;
    }
    case TIOCSPGRP:
        return tcsetpgrp(fd, *(const pid_t *)arg);
    case TIOCGSID: {
        pid_t s = tcgetsid(fd);
        if (s < 0)
            return -1;
        *(pid_t *)arg = s;
        return 0;
    }
    case TIOCSCTTY:
    case TIOCNOTTY: {
        struct ofd *t = terminal(fd);
        if (!t)
            return -1;
        int64_t r = pty_ctl(request == TIOCSCTTY ? PTY_SETCTTY : PTY_NOTTY, t->file, 0, 0);
        if (r < 0) {
            errno = r == RAT_ENOENT ? ENOTTY : EPERM;
            return -1;
        }
        return 0;
    }
    case FIONBIO:
        if (o->kind == OFD_SOCKET) posix_sock_nonblock(o->sock, *(int *)arg != 0);
        else o->nonblock = *(int *)arg != 0;
        return 0;
    case FIONREAD:                      /* bytes readable without waiting */
        if ((o->kind == OFD_PTY || o->kind == OFD_SPIPE) && can_read(o) && !ahead_left(o)) {
            int later;                  /* (read ahead; of much, only the beginning) */
            posix_fd_local_ready(fd, POLLIN, &later);
        }
        posix_lock(&fd_lock);           /* (the pipe may move meanwhile) */
        *(int *)arg = o->kind == OFD_PIPE ? (int)o->pipe->len
                    : o->kind == OFD_PTY || o->kind == OFD_SPIPE ? (int)ahead_left(o) : 0;
        posix_unlock(&fd_lock);
        return 0;
    default:
        errno = ENOTTY;
        return -1;
    }
}

ssize_t read(int fd, void *buf, size_t count)
{
    struct ofd *o = get(fd);
    if (!o)
        return -1;
    if (!can_read(o)) {
        errno = EBADF;
        return -1;
    }
    if (o->kind == OFD_CONSOLE)
        return 0;               /* the boot console has no keyboard: EOF */
    if (o->kind == OFD_SOCKET)
        return posix_sock_read(o->sock, buf, count);
    if (o->kind == OFD_PIPE) {
        ssize_t n = pipe_read(o, buf, count);
        if (n != PIPE_MOVED)
            return n;
    }
    if (o->kind == OFD_PTY || o->kind == OFD_SPIPE) {
        struct ahead *a = ahead_of(o, 0);
        if (a && a->pos < a->len) {     /* what poll() read ahead */
            size_t n = a->len - a->pos;
            if (n > count) n = count;
            memcpy(buf, a->buf + a->pos, n);
            a->pos += (uint16_t)n;
            return (ssize_t)n;
        }
        if (a && a->eof && count) {     /* ...or the end of file it met */
            a->eof = 0;
            return 0;
        }
        /* A terminal read returns what there is (a line, in canonical
           mode), not necessarily `count` bytes. */
        size_t room = count < PTY_DATA_MAX ? count : PTY_DATA_MAX;
        int64_t n = o->kind == OFD_PTY ? tty_read(o, buf, room, o->nonblock)
                  : o->nonblock ? pty_read_nowait(o->file, buf, room) : pty_read(o->file, buf, room);
        return n < 0 ? posix_fail(n) : (ssize_t)n;
    }

    size_t done = 0;
    while (done < count) {
        size_t chunk = count - done < FS_DATA_MAX ? count - done : FS_DATA_MAX;
        uint64_t at = offset_get(o);
        int64_t n = fs_read(o->file, at, (char *)buf + done, chunk);
        if (n < 0)
            return done ? (ssize_t)done : posix_fail(n);
        if (n == 0)
            break;              /* end of file */
        if (!offset_move(o, at, at + (uint64_t)n)) {
            if (done)           /* another reader of this description took */
                break;          /* that piece: ours ends here, or is the next */
            continue;
        }
        done += (size_t)n;
    }
    return (ssize_t)done;
}

static ssize_t write_ofd(int fd, const void *buf, size_t count);

/* Writing where nobody reads any more (a pipe, a socket, a terminal gone)
   sends SIGPIPE, which ends the program unless it is caught or ignored;
   if it is, write() fails with EPIPE. */
ssize_t write(int fd, const void *buf, size_t count)
{
    ssize_t r = write_ofd(fd, buf, count);
    if (r < 0 && errno == EPIPE) {
        raise(SIGPIPE);
        errno = EPIPE;
    }
    return r;
}

/*
 * Several processes and threads may write through one description at once
 * (`( a & b & wait ) > log`). So a write takes its piece of the file first,
 * by moving the offset past it in one step, and then fills it: were the
 * offset moved afterwards, two of them would write to the same place. What
 * could not be written is given back, if nobody took the piece behind it.
 * With O_APPEND the server finds the place, and says where the file ends.
 */
static ssize_t file_write(struct ofd *o, const void *buf, size_t count)
{
    int append = (o->flags & O_APPEND) != 0;
    uint64_t at = 0;
    if (!append) {
        at = __atomic_fetch_add(&o->offset, count, __ATOMIC_RELAXED);
        if (at + count < at || at + count > INT64_MAX) {
            __atomic_fetch_sub(&o->offset, count, __ATOMIC_RELAXED);
            errno = EFBIG;
            return -1;
        }
    }
    size_t done = 0;
    int64_t n = 0;
    while (done < count) {
        size_t chunk = count - done < FS_DATA_MAX ? count - done : FS_DATA_MAX;
        uint64_t end = 0;
        n = append ? fs_append_end(o->file, (const char *)buf + done, chunk, &end)
                   : fs_write(o->file, at + done, (const char *)buf + done, chunk);
        if (n <= 0)
            break;
        if (end)                        /* (0: a device, which has no end) */
            offset_set(o, end);
        done += (size_t)n;
    }
    if (done < count && !append)
        offset_move(o, at + count, at + done);
    return done || !count ? (ssize_t)done : posix_fail(n ? n : RAT_EIO);
}

static ssize_t write_ofd(int fd, const void *buf, size_t count)
{
    struct ofd *o = get(fd);
    if (!o)
        return -1;
    if (!can_write(o)) {
        errno = EBADF;
        return -1;
    }
    if (o->kind == OFD_SOCKET)
        return posix_sock_write(o->sock, buf, count);
    if (o->kind == OFD_PIPE) {
        ssize_t n = pipe_write(o, buf, count);
        if (n != PIPE_MOVED)
            return n;
    }

    size_t done = 0;
    while (done < count) {
        size_t chunk = count - done < FS_DATA_MAX ? count - done : FS_DATA_MAX;
        int64_t n;
        if (o->kind == OFD_CONSOLE) {
            n = sys_write((const char *)buf + done, chunk);
        } else if (o->kind == OFD_PTY || o->kind == OFD_SPIPE) {
            n = o->kind == OFD_PTY ? tty_write(o, (const char *)buf + done, chunk)
                                   : pty_write_flags(o->file, (const char *)buf + done, chunk,
                                                     o->nonblock ? PTY_NOWAIT : 0);
        } else {
            return file_write(o, buf, count);
        }
        if (n <= 0)
            return done ? (ssize_t)done : posix_fail(n ? n : RAT_EIO);
        done += (size_t)n;
    }
    return (ssize_t)done;
}

off_t lseek(int fd, off_t offset, int whence)
{
    struct ofd *o = get(fd);
    if (!o)
        return -1;
    if (o->kind == OFD_CONSOLE || o->kind == OFD_PTY || o->kind == OFD_SOCKET || o->kind == OFD_PIPE ||
        o->kind == OFD_SPIPE) {
        errno = ESPIPE;
        return -1;
    }

    int64_t base;
    switch (whence) {
    case SEEK_SET:
        base = 0;
        break;
    case SEEK_CUR:
        base = (int64_t)offset_get(o);
        break;
    case SEEK_END: {
        struct fs_stat st;
        int64_t r = fs_fstat(o->file, &st);
        if (r < 0)
            return posix_fail(r);
        base = (int64_t)st.size;
        break;
    }
    default:
        errno = EINVAL;
        return -1;
    }
    if (base + offset < 0) {
        errno = EINVAL;
        return -1;
    }
    offset_set(o, (uint64_t)(base + offset));
    return (off_t)(base + offset);
}

/* From what the server said; fs NULL for the console. */
static void fill_stat(struct stat *st, const struct fs_stat *fs)
{
    memset(st, 0, sizeof(*st));
    st->st_nlink = 1;
    st->st_blksize = 4096;              /* a block of RatFS and ext2; stdio's buffers are as big */
    if (!fs) {
        st->st_mode = S_IFCHR | 0666;
        return;
    }
    mode_t fmt = fs->type == FS_TYPE_DIR     ? S_IFDIR
               : fs->type == FS_TYPE_SYMLINK ? S_IFLNK
               : fs->type == FS_TYPE_FIFO    ? S_IFIFO
               :                               S_IFREG;
    st->st_mode = fmt | (fs->mode & 07777);
    st->st_ino = fs->inode;
    st->st_dev = (dev_t)fs->volume;     /* the volume's server: st_dev + st_ino name one file */
    st->st_uid = (uid_t)fs->uid;
    st->st_gid = (gid_t)fs->gid;
    st->st_size = (off_t)fs->size;
    st->st_blocks = (blkcnt_t)((fs->size + 511) / 512);
    st->st_nlink = fs->nlink;
    st->st_atime = (time_t)fs->atime;   /* whole seconds: what ext2 keeps */
    st->st_mtime = (time_t)fs->mtime;   /* (0: not known) */
    st->st_ctime = (time_t)fs->ctime;
}

int fstat(int fd, struct stat *st)
{
    struct ofd *o = get(fd);
    if (!o)
        return -1;
    if (o->kind == OFD_CONSOLE || o->kind == OFD_PTY || o->kind == OFD_SOCKET || o->kind == OFD_PIPE ||
        o->kind == OFD_SPIPE) {
        fill_stat(st, NULL);            /* a character device */
        if (o->kind == OFD_SOCKET)
            st->st_mode = S_IFSOCK | 0777;
        if (o->kind == OFD_SPIPE)
            st->st_mode = S_IFIFO | 0600;
        posix_lock(&fd_lock);           /* (the pipe may move meanwhile) */
        if (o->kind == OFD_PIPE) {
            st->st_mode = S_IFIFO | 0600;
            st->st_size = (off_t)o->pipe->len;
        }
        posix_unlock(&fd_lock);
        return 0;
    }
    struct fs_stat fs;
    int64_t r = fs_fstat(o->file, &fs);
    if (r < 0)
        return posix_fail(r);
    fill_stat(st, &fs);
    return 0;
}

int stat(const char *path, struct stat *st)
{
    char name[FS_PATH_MAX];
    if (posix_path(path, name) < 0)
        return -1;
    struct fs_stat fs;
    int64_t r = fs_stat(name, &fs);
    if (r < 0)
        return posix_fail(r);
    fill_stat(st, &fs);
    return 0;
}

/* Like stat, but reports a symbolic link itself rather than its target. */
int lstat(const char *path, struct stat *st)
{
    char name[FS_PATH_MAX];
    if (posix_path(path, name) < 0)
        return -1;
    struct fs_stat fs;
    int64_t r = fs_lstat(name, &fs);
    if (r < 0)
        return posix_fail(r);
    fill_stat(st, &fs);
    return 0;
}

/* Create a symbolic link. `target` is stored verbatim (it may be relative);
   only `linkpath` is resolved against the working directory. */
int symlink(const char *target, const char *linkpath)
{
    char name[FS_PATH_MAX];
    if (posix_path(linkpath, name) < 0)
        return -1;
    int64_t r = fs_symlink(target, name);
    return r < 0 ? create_fail(name, r) : 0;
}

/* Read a symbolic link's target into buf (not NUL-terminated); returns the
   number of bytes placed, at most bufsiz. */
ssize_t readlink(const char *path, char *buf, size_t bufsiz)
{
    char name[FS_PATH_MAX];
    if (posix_path(path, name) < 0)
        return -1;
    int64_t r = fs_readlink(name, buf, bufsiz);
    return r < 0 ? posix_fail(r) : (ssize_t)r;
}

/* Random bytes from the kernel. getentropy() is OpenBSD's (newlib's
   arc4random is built on it): at most 256 bytes, all or an error.
   getrandom() is Linux's: any length; our kernel never blocks. */
int getentropy(void *buf, size_t len)
{
    if (len > 256) {
        errno = EIO;
        return -1;
    }
    int64_t n = sys_getrandom(buf, len);
    if (n < 0) {
        errno = EFAULT;
        return -1;
    }
    return 0;
}

ssize_t getrandom(void *buf, size_t len, unsigned int flags)
{
    (void)flags;
    size_t done = 0;
    while (done < len) {
        size_t n = len - done < RAT_GETRANDOM_MAX ? len - done : RAT_GETRANDOM_MAX;
        if (sys_getrandom((char *)buf + done, n) < 0) {
            if (done) break;
            errno = EFAULT;
            return -1;
        }
        done += n;
    }
    return (ssize_t)done;
}

int isatty(int fd)
{
    struct ofd *o = get(fd);
    if (o && (o->kind == OFD_CONSOLE || o->kind == OFD_PTY))
        return 1;
    errno = ENOTTY;
    return 0;
}

/* ------------------------------------------------------------------------ */
/* Terminals: the ends of pseudo-terminals                                  */
/* ------------------------------------------------------------------------ */

static struct ofd *terminal(int fd)
{
    struct ofd *o = get(fd);
    if (o && o->kind != OFD_PTY) {
        errno = ENOTTY;                 /* the boot console has no settings */
        return NULL;
    }
    return o;
}

int tcgetattr(int fd, struct termios *t)
{
    struct ofd *o = terminal(fd);
    struct pty_attr a;
    if (!o)
        return -1;
    int64_t r = pty_getattr(o->file, &a);
    if (r < 0)
        return posix_fail(r);
    t->c_iflag = a.iflag;
    t->c_oflag = a.oflag;
    t->c_cflag = a.cflag;
    t->c_lflag = a.lflag;
    memcpy(t->c_cc, a.cc, NCCS);
    return 0;
}

/* All three `when`s act at once: output is never held back here, and
   TCSAFLUSH's "discard unread input" is not done. */
int tcsetattr(int fd, int when, const struct termios *t)
{
    struct ofd *o = terminal(fd);
    struct pty_attr a;
    if (!o)
        return -1;
    if (when != TCSANOW && when != TCSADRAIN && when != TCSAFLUSH) {
        errno = EINVAL;
        return -1;
    }
    int64_t r = pty_getattr(o->file, &a);       /* keeps the window size */
    if (r >= 0) {
        a.iflag = t->c_iflag;
        a.oflag = t->c_oflag;
        a.cflag = t->c_cflag;
        a.lflag = t->c_lflag;
        memcpy(a.cc, t->c_cc, NCCS);
        uint32_t flags = 0;
        while ((r = pty_setattr_flags(o->file, &a, flags)) == RAT_EBACKGROUND)
            if (!tty_stop(o, SIGTTOU))
                flags = PTY_FORCE;
    }
    return r < 0 ? posix_fail(r) : 0;
}

/* tcdrain, tcflow, tcflush and tcsendbreak change the line, so a
   background job is stopped for them (SIGTTOU) as for tcsetattr: setting
   the terminal's settings to what they are asks ptyd that question and
   changes nothing. */
static struct ofd *terminal_control(int fd)
{
    struct ofd *o = terminal(fd);
    struct pty_attr a;
    if (!o)
        return NULL;
    if (o->master)
        return o;                       /* the terminal's own side */
    int64_t r = pty_getattr(o->file, &a);
    uint32_t flags = 0;
    while (r >= 0 && (r = pty_setattr_flags(o->file, &a, flags)) == RAT_EBACKGROUND)
        if (!tty_stop(o, SIGTTOU))
            flags = PTY_FORCE;
    if (r < 0) {
        posix_fail(r);
        return NULL;
    }
    return o;
}

/* Output is never held back: ptyd has it as soon as write returns. */
int tcdrain(int fd)
{
    return terminal_control(fd) ? 0 : -1;
}

/* A pty has no line to stop or a far end to send STOP/START to: the
   actions are checked and do nothing. */
int tcflow(int fd, int action)
{
    if (action != TCOOFF && action != TCOON && action != TCIOFF && action != TCION) {
        errno = EINVAL;
        return -1;
    }
    return terminal_control(fd) ? 0 : -1;
}

/* TCIFLUSH discards what was typed and not read yet: the bytes ready to
   read (in canonical mode, whole lines; the line still being typed
   stays). Output has nothing to discard: ptyd took it already. */
int tcflush(int fd, int queue)
{
    if (queue != TCIFLUSH && queue != TCOFLUSH && queue != TCIOFLUSH) {
        errno = EINVAL;
        return -1;
    }
    struct ofd *o = terminal_control(fd);
    if (!o)
        return -1;
    if (queue != TCOFLUSH && !o->master) {
        char junk[256];
        while (pty_read_nowait(o->file, junk, sizeof(junk)) > 0)
            ;
        ahead_drop(o);                  /* what poll read of it, too */
    }
    return 0;
}

/* No line, so no break to send. */
int tcsendbreak(int fd, int duration)
{
    (void)duration;
    return terminal_control(fd) ? 0 : -1;
}

/* Job control: the terminal's foreground process group and session. */
pid_t tcgetpgrp(int fd)
{
    struct ofd *o = terminal(fd);
    if (!o)
        return -1;
    int64_t r = pty_ctl(PTY_GETPGRP, o->file, 0, 0);
    if (r < 0) {
        errno = ENOTTY;                 /* not our controlling terminal */
        return -1;
    }
    return (pid_t)r;
}

int tcsetpgrp(int fd, pid_t pgrp)
{
    struct ofd *o = terminal(fd);
    if (!o)
        return -1;
    if (pgrp <= 0) {
        errno = EINVAL;
        return -1;
    }
    uint32_t flags = 0;
    int64_t r;
    while ((r = pty_ctl(PTY_SETPGRP, o->file, (uint64_t)pgrp, flags)) == RAT_EBACKGROUND)
        if (!tty_stop(o, SIGTTOU))
            flags = PTY_FORCE;
    if (r < 0) {
        errno = r == RAT_ENOENT ? ENOTTY : EPERM;
        return -1;
    }
    return 0;
}

pid_t tcgetsid(int fd)
{
    struct ofd *o = terminal(fd);
    if (!o)
        return -1;
    int64_t r = pty_ctl(PTY_GETSID, o->file, 0, 0);
    if (r < 0) {
        errno = ENOTTY;
        return -1;
    }
    return (pid_t)r;
}

int tcgetwinsize(int fd, struct winsize *w)
{
    struct ofd *o = terminal(fd);
    struct pty_attr a;
    if (!o)
        return -1;
    int64_t r = pty_getattr(o->file, &a);
    if (r < 0)
        return posix_fail(r);
    *w = (struct winsize){ .ws_row = a.rows, .ws_col = a.cols };
    return 0;
}

int tcsetwinsize(int fd, const struct winsize *w)
{
    struct ofd *o = terminal(fd);
    struct pty_attr a;
    if (!o)
        return -1;
    int64_t r = pty_getattr(o->file, &a);
    if (r >= 0) {
        a.rows = w->ws_row;
        a.cols = w->ws_col;
        r = pty_setattr(o->file, &a);
    }
    return r < 0 ? posix_fail(r) : 0;
}

void cfmakeraw(struct termios *t)
{
    t->c_iflag &= ~(tcflag_t)(ICRNL | IXON);
    t->c_oflag &= ~(tcflag_t)OPOST;
    t->c_lflag &= ~(tcflag_t)(ECHO | ECHOE | ECHONL | ICANON | ISIG | IEXTEN);
    t->c_cc[VMIN] = 1;
    t->c_cc[VTIME] = 0;
}

static int openpty_locked(int *amaster, int *aslave, char *name, const struct termios *termp,
                          const struct winsize *winp);

int openpty(int *amaster, int *aslave, char *name, const struct termios *termp,
            const struct winsize *winp)
{
    posix_lock(&fd_lock);
    int r = openpty_locked(amaster, aslave, name, termp, winp);
    posix_unlock(&fd_lock);
    return r;
}

static int openpty_locked(int *amaster, int *aslave, char *name, const struct termios *termp,
                          const struct winsize *winp)
{
    if (name) {
        errno = EINVAL;                 /* the ends have no names */
        return -1;
    }
    make_room(2);
    struct ofd *m = NULL, *s = NULL;
    for (int i = 0; i < MAX_OPEN && !s; i++)
        if (ofds[i].kind == OFD_FREE) {
            if (!m)
                m = &ofds[i];
            else
                s = &ofds[i];
        }
    int mfd = lowest_free_fd(), sfd = -1;
    for (int fd = mfd + 1; mfd >= 0 && fd < MAX_FDS && sfd < 0; fd++)
        if (!fds[fd])
            sfd = fd;
    if (!s || sfd < 0) {
        errno = EMFILE;
        return -1;
    }
    uint32_t master, slave;
    int64_t r = pty_create(&master, &slave);
    if (r < 0)
        return posix_fail(r);
    *m = (struct ofd){ .refs = 1, .kind = OFD_PTY, .flags = O_RDWR, .file = master, .master = 1 };
    *s = (struct ofd){ .refs = 1, .kind = OFD_PTY, .flags = O_RDWR, .file = slave };
    fds[mfd] = m;
    fds[sfd] = s;
    *amaster = mfd;
    *aslave = sfd;
    if ((termp && tcsetattr(sfd, TCSANOW, termp) < 0) ||
        (winp && tcsetwinsize(sfd, winp) < 0)) {
        int saved = errno;
        close(mfd);
        close(sfd);
        errno = saved;
        return -1;
    }
    return 0;
}

int unlink(const char *path)
{
    char name[FS_PATH_MAX];
    if (posix_path(path, name) < 0)
        return -1;
    struct fs_stat fs;
    int64_t r = fs_lstat(name, &fs);    /* the link itself, even if it points nowhere */
    if (r < 0)
        return posix_fail(r);
    if (fs.type == FS_TYPE_DIR) {
        errno = EISDIR;                 /* directories go with rmdir */
        return -1;
    }
    r = fs_delete(name);
    return r < 0 ? posix_fail(r) : 0;
}

/* remove(3): a file, or an empty directory (newlib's takes files only). */
int remove(const char *path)
{
    if (unlink(path) == 0)
        return 0;
    struct stat st;
    int e = errno;
    if (lstat(path, &st) == 0 && S_ISDIR(st.st_mode))
        return rmdir(path);
    errno = e;
    return -1;
}

/* What newlib's tmpfile() calls; it lived in the same object as its remove(). */
struct _reent;
int _remove_r(struct _reent *r, const char *path)
{
    (void)r;
    return remove(path);
}

/* rename(2): move old_path to new_path. The server replaces any file at
   new_path atomically, so a program can save safely by writing a temporary
   file and renaming it over the real one. (newlib's own rename falls back to
   link + unlink, which we have no link for; this is the real thing.) */
int rename(const char *old_path, const char *new_path)
{
    char from[FS_PATH_MAX], to[FS_PATH_MAX];
    if (posix_path(old_path, from) < 0 || posix_path(new_path, to) < 0)
        return -1;
    int64_t r = fs_rename(from, to);
    return r < 0 ? posix_fail(r) : 0;
}

/* Who may do what: the server decides, these only ask it. */
int chmod(const char *path, mode_t mode)
{
    char name[FS_PATH_MAX];
    if (posix_path(path, name) < 0)
        return -1;
    int64_t r = fs_chmod(name, mode & 07777);
    return r < 0 ? posix_fail(r) : 0;
}

/* (uid_t)-1 or (gid_t)-1: leave that one as it is. */
int chown(const char *path, uid_t owner, gid_t group)
{
    char name[FS_PATH_MAX];
    if (posix_path(path, name) < 0)
        return -1;
    int64_t r = fs_chown(name, owner == (uid_t)-1 ? FS_KEEP : (uint32_t)owner,
                         group == (gid_t)-1 ? FS_KEEP : (uint32_t)group);
    return r < 0 ? posix_fail(r) : 0;
}

int lchown(const char *path, uid_t owner, gid_t group)
{
    return chown(path, owner, group);           /* no symbolic links */
}

/* access: would this process be allowed? It asks for the file's bits and
   applies the same rule as the server, but for the real user and group: a
   set-user-ID program asks what the one who started it may do. (Only a hint:
   the answer may be out of date by the time the file is opened. open() is
   what counts.) */
int access(const char *path, int mode)
{
    char name[FS_PATH_MAX];
    if (posix_path(path, name) < 0)
        return -1;
    struct fs_stat st;
    int64_t r = fs_stat(name, &st);
    if (r < 0)
        return posix_fail(r);
    if (mode != F_OK && !may_as(&st, mode & (R_OK | W_OK | X_OK), (uint32_t)getuid(),
                                (uint32_t)getgid())) {
        errno = EACCES;
        return -1;
    }
    return 0;
}

/* A hard link: ext2 has them, RatFS answers EPERM, and two filesystems
   EXDEV. */
int link(const char *old, const char *new)
{
    char from[FS_PATH_MAX], to[FS_PATH_MAX];
    if (posix_path(old, from) < 0 || posix_path(new, to) < 0)
        return -1;
    int64_t r = fs_link(from, to);
    return r < 0 ? create_fail(to, r) : 0;
}

/* ------------------------------------------------------------------------ */
/* Processes                                                                */
/* ------------------------------------------------------------------------ */

void _exit(int code)
{
    posix_fds_drop();
    sys_exit(code);
}

pid_t getpid(void)
{
    return (pid_t)sys_getpid();
}

/* Identities: real, effective and saved user and group IDs, in the
   kernel (SYS_GETIDS, SYS_SETIDS: the rules are there). A set-user-ID
   program starts with its owner's effective and saved IDs and the
   caller's real ones (exec_file, sudod). No supplementary groups. The
   simulator has one user and one group: all three are the same there. */
static struct rat_ids ids_now(void)
{
    struct rat_ids ids;
#ifndef RAT_SIM
    if (sys_getids(&ids) == 0)
        return ids;
#endif
    uint32_t uid, gid;
    sys_getcred(&uid, &gid);
    ids = (struct rat_ids){ uid, uid, uid, gid, gid, gid, 0, 0 };
    return ids;
}

int posix_started_setid(void)
{
    return ids_now().secure != 0;
}

uid_t getuid(void)  { return (uid_t)ids_now().ruid; }
uid_t geteuid(void) { return (uid_t)ids_now().euid; }
gid_t getgid(void)  { return (gid_t)ids_now().rgid; }
gid_t getegid(void) { return (gid_t)ids_now().egid; }

static int set_id(uint32_t op, uint32_t id)
{
#ifdef RAT_SIM
    struct rat_ids ids = ids_now();
    int group = op == RAT_SET_GID || op == RAT_SET_EGID;
    int64_t r = sys_setcred(group ? ids.euid : id, group ? id : ids.egid);
#else
    int64_t r = sys_setids(op, id);
#endif
    return r < 0 ? posix_fail(r) : 0;
}

int setuid(uid_t uid)  { return set_id(RAT_SET_UID, (uint32_t)uid); }
int setgid(gid_t gid)  { return set_id(RAT_SET_GID, (uint32_t)gid); }
int seteuid(uid_t uid) { return set_id(RAT_SET_EUID, (uint32_t)uid); }
int setegid(gid_t gid) { return set_id(RAT_SET_EGID, (uint32_t)gid); }

#ifdef RAT_SIM
/* The simulator has no signals (posix/signal.c is LeptOS's): kill() ends
   a process, as SYS_KILL does, or ourselves with 128 + sig; a signal
   whose default is to be ignored does nothing, and 0 checks nothing. */
int kill(pid_t pid, int sig)
{
    if (sig < 0 || sig >= NSIG) {
        errno = EINVAL;
        return -1;
    }
    if (pid <= 0) {
        errno = ESRCH;
        return -1;
    }
    if (sig == 0 || sig == SIGCHLD || sig == SIGWINCH || sig == SIGURG || sig == SIGCONT)
        return 0;
    if (pid == getpid())
        sys_exit(128 + sig);
    int64_t r = sys_kill((uint64_t)pid);
    if (r < 0) {
        errno = r == RAT_ENOPROC ? ESRCH : posix_errno(r);
        return -1;
    }
    return 0;
}
#endif

#ifdef RAT_SIM
/* The simulator's processes are the host's: no fork() there. */
int fork(void)
{
    errno = ENOSYS;
    return -1;
}
static int share_table(void)
{
    return ENOSYS;
}
void posix_share_table(void)
{
}
#else
/* fork, posix_spawn: the first time, our table of descriptions moves into shared
   memory (above, "Shared descriptions"): ours point into the copy. */
static int share_table(void)
{
    if (ofds_shared)
        return 0;
    struct rat_shm shm;
    int64_t r = sys_shm_create(sizeof(struct ofd) * MAX_OPEN, &shm);
    if (r < 0)
        return posix_errno(r);
    struct ofd *table = (struct ofd *)shm.address;
    memcpy(table, ofds, sizeof(struct ofd) * MAX_OPEN);
    for (int fd = 0; fd < MAX_FDS; fd++)
        if (fds[fd] >= ofds && fds[fd] < ofds + MAX_OPEN)
            fds[fd] = table + (fds[fd] - ofds);
    for (int i = 0; i < MAX_FDS; i++)
        if (aheads[i].o >= ofds && aheads[i].o < ofds + MAX_OPEN)
            aheads[i].o = table + (aheads[i].o - ofds);
    ofds = table;
    ofds_shared = 1;
    return 0;
}

void posix_share_table(void)
{
    posix_lock(&fd_lock);
    share_table();                      /* (no memory for it: as it was) */
    posix_unlock(&fd_lock);
}

/* The descriptors fork passes on: all but the console (each process has
   its own) and sockets (netd's handles cannot be granted). */
static int forked(const struct ofd *o)
{
    return o && o != &console && o->kind != OFD_SOCKET;
}

/*
 * fork (POSIX.1-1990, 3.1.1). The kernel copies the process (SYS_FORK:
 * memory shared copy-on-write, only this thread) and keeps the child
 * suspended. Its descriptors are in its memory too, but the descriptions
 * are in our shared table, and what they stand for lives in the services:
 * so in-memory pipes move to the pty service (as for posix_spawn), the
 * child's descriptors are counted in, and every file and terminal handle
 * is granted to the child under the same number. Only then does it run.
 *
 * Not inherited: sockets (the child's descriptors for them are closed),
 * and directory streams (opendir's handle is not a descriptor).
 */
static void fork_lock(void)
{
    posix_atfork_run(0);
    posix_fork_locks(1);
    posix_fork_threads(1);
    posix_lock(&fd_lock);
}

static void fork_unlock(int child)
{
    posix_unlock(&fd_lock);
    posix_fork_threads(child ? -1 : 0);
    posix_fork_locks(0);
    posix_atfork_run(child ? 2 : 1);
}

int fork(void)
{
    fork_lock();
    int err = share_table();
    for (int fd = 0; fd < MAX_FDS && !err; fd++)
        if (fds[fd] && fds[fd]->kind == OFD_PIPE)
            err = share_pipe(fds[fd]->pipe);
    if (err) {
        fork_unlock(0);
        errno = err;
        return -1;
    }
    for (int fd = 0; fd < MAX_FDS; fd++)
        if (forked(fds[fd]))
            ref_add(fds[fd]);           /* the child's descriptor */
    posix_fork_malloc_lock(1);
    fs_fork_lock(1);                    /* the last: file calls need it */
    int64_t pid = sys_fork();
    fs_fork_lock(0);
    posix_fork_malloc_lock(0);
    if (pid == 0) {
        /* The child, running: the parent gave it its handles. */
        for (int fd = 0; fd < MAX_FDS; fd++)
            if (fds[fd] && fds[fd] != &console && !forked(fds[fd])) {
                fds[fd] = NULL;         /* a socket: the parent's alone */
                cloexec[fd] = 0;
            }
        for (int i = 0; i < MAX_FDS; i++) {
            aheads[i].o = NULL;         /* what the parent read ahead: */
            aheads[i].pos = aheads[i].len = 0;  /* the parent's to hand out */
            aheads[i].eof = 0;
        }
        memset(ofds_local, 0, sizeof(ofds_local));
        ofds = ofds_local;              /* our new descriptions: our own */
        locks_used = 0;                 /* locks are not inherited */
        ofds_shared = 0;
        memset(old_tables, 0, sizeof(old_tables));  /* the parent's */
        fork_unlock(1);
        return 0;
    }
    int64_t r = pid;
    for (int fd = 0; fd < MAX_FDS && r >= 0; fd++) {
        struct ofd *o = fds[fd];
        int seen = 0;
        for (int j = 0; j < fd && !seen; j++)
            seen = fds[j] == o;
        if (!forked(o) || seen)
            continue;
        if (o->kind == OFD_FILE)
            r = fs_grant(o->file, (uint64_t)pid);
        else if (o->kind == OFD_PTY || o->kind == OFD_SPIPE)
            r = pty_grant(o->file, (uint64_t)pid);
    }
    if (r < 0) {
        if (pid > 0) {
            /* The child never runs: ended while suspended, then collected. */
            sys_kill((uint64_t)pid);
            sys_wait((uint64_t)pid);
        }
        for (int fd = 0; fd < MAX_FDS; fd++)
            if (forked(fds[fd]))
                __atomic_sub_fetch(&fds[fd]->refs, 1, __ATOMIC_ACQ_REL);  /* ours stay */
        fork_unlock(0);
        return posix_fail(r);
    }
    sys_resume((uint64_t)pid);
    fork_unlock(0);
    return (pid_t)pid;
}
#endif

pid_t wait(int *status)
{
    return waitpid(-1, status, 0);      /* any child */
}

/* The environment: empty until posix_start sets it to what the parent
   passed (on our stack); setenv/getenv (newlib) work on top. */
static char *initial_env[1] = { NULL };
char **environ = initial_env;

/* ------------------------------------------------------------------------ */
/* Memory: sbrk on top of mmap                                              */
/* ------------------------------------------------------------------------ */

/*
 * newlib's malloc grows its heap with sbrk(increment), which must hand out
 * memory directly after the previous piece. We keep the heap in its own
 * region (RAT_HEAP_BASE) and map more pages there, at exactly the next
 * address, whenever the break moves past what is mapped.
 */
static uint64_t heap_break = RAT_HEAP_BASE;
static uint64_t heap_mapped = RAT_HEAP_BASE;
static struct posix_lock heap_lock;     /* malloc holds its own; others may not */

static void *sbrk_locked(ptrdiff_t increment);

void *sbrk(ptrdiff_t increment)
{
    posix_lock(&heap_lock);
    void *r = sbrk_locked(increment);
    posix_unlock(&heap_lock);
    return r;
}

static void *sbrk_locked(ptrdiff_t increment)
{
    uint64_t old = heap_break;
    uint64_t new_break = old + (uint64_t)increment;
    if (increment < 0 && new_break < RAT_HEAP_BASE) {
        errno = EINVAL;
        return (void *)-1;
    }
    if (new_break > heap_mapped) {
        uint64_t end = (new_break + 4095) & ~(uint64_t)4095, at = heap_mapped;
        while (at < end) {      /* the kernel maps no more than so much at once */
            uint64_t need = end - at < RAT_MMAP_MAX ? end - at : RAT_MMAP_MAX;
            if (sys_mmap(at, need) != (int64_t)at) {
                if (at > heap_mapped)
                    sys_munmap(heap_mapped, at - heap_mapped);
                errno = ENOMEM;
                return (void *)-1;
            }
            at += need;
        }
        heap_mapped = end;
    }
    heap_break = new_break;     /* shrinking keeps the pages: cheap and safe */
    return (void *)old;
}

/* ------------------------------------------------------------------------ */
/* Time                                                                     */
/* ------------------------------------------------------------------------ */

/* No real-time clock yet: all clocks count from boot. */

/* This process's CPU time so far, in nanoseconds: the kernel samples it
   (each timer tick is charged to the process it finds running; see struct
   rat_procstat), so it is as fine as a tick. -1 if procstat fails. */
static int64_t process_cpu_ns(void)
{
    uint64_t max = 128, pid = (uint64_t)sys_getpid();
    for (;;) {
        struct rat_procinfo *list = malloc(max * sizeof *list);
        if (!list)
            return -1;
        struct rat_procstat st;
        memset(&st, 0, sizeof st);
        st.buffer = (uint64_t)list;
        st.max = max;
        if (sys_procstat(&st) < 0) {
            free(list);
            return -1;
        }
        for (uint64_t i = 0; i < st.count; i++)
            if (list[i].pid == pid) {
                uint64_t ticks = list[i].cpu_ticks, hz = st.tick_hz ? st.tick_hz : 1;
                free(list);
                return (int64_t)(ticks / hz * 1000000000ull + ticks % hz * 1000000000ull / hz);
            }
        free(list);
        if (st.total <= max || max >= RAT_PROCSTAT_MAX)
            return -1;                  /* not there (it should be) */
        max = st.total + 16 < RAT_PROCSTAT_MAX ? st.total + 16 : RAT_PROCSTAT_MAX;
    }
}

clock_t times(struct tms *t)
{
    clock_t ticks = (clock_t)(sys_clock() / (1000000000 / CLOCKS_PER_SEC));
    if (t) {
        int64_t cpu = process_cpu_ns();
        /* All of it as user time: the kernel's work for the process is
           not told apart. Children's times are not kept. */
        t->tms_utime = cpu > 0 ? (clock_t)(cpu / (1000000000 / CLOCKS_PER_SEC)) : 0;
        t->tms_stime = 0;
        t->tms_cutime = 0;
        t->tms_cstime = 0;
    }
    return ticks;
}

/* The CPU time used, as times() reports it: RUSAGE_SELF (and
   RUSAGE_THREAD, which gets the whole process's) has it all as ru_utime;
   RUSAGE_CHILDREN is zero (not kept). */
int getrusage(int who, struct rusage *usage)
{
    if (!usage) {
        errno = EFAULT;
        return -1;
    }
    if (who != RUSAGE_SELF && who != RUSAGE_CHILDREN && who != 1 /* RUSAGE_THREAD */) {
        errno = EINVAL;
        return -1;
    }
    memset(usage, 0, sizeof *usage);
    if (who == RUSAGE_CHILDREN)
        return 0;
    int64_t cpu = process_cpu_ns();
    if (cpu < 0) {
        errno = EIO;
        return -1;
    }
    usage->ru_utime.tv_sec = (time_t)(cpu / 1000000000);
    usage->ru_utime.tv_usec = (suseconds_t)(cpu % 1000000000 / 1000);
    return 0;
}

/* The date and time (newlib's time() is built on this). */
int gettimeofday(struct timeval *tv, void *tz)
{
    (void)tz;
    int64_t ns = posix_wall_ns();
    tv->tv_sec = (time_t)(ns / 1000000000);
    tv->tv_usec = (suseconds_t)((ns % 1000000000) / 1000);
    return 0;
}

/* ------------------------------------------------------------------------ */
/* Reading and writing at an offset, leaving the file's own offset alone
   (libgit2 reads pack files this way). Only files have offsets. */

static struct ofd *seekable(int fd)
{
    struct ofd *o = get(fd);
    if (o && o->kind != OFD_FILE) {
        errno = ESPIPE;
        return NULL;
    }
    return o;
}

ssize_t pread(int fd, void *buf, size_t count, off_t offset)
{
    struct ofd *o = seekable(fd);
    if (!o)
        return -1;
    if (!can_read(o) || offset < 0) {
        errno = !can_read(o) ? EBADF : EINVAL;
        return -1;
    }
    size_t done = 0;
    while (done < count) {
        size_t chunk = count - done < FS_DATA_MAX ? count - done : FS_DATA_MAX;
        int64_t n = fs_read(o->file, (uint64_t)offset + done, (char *)buf + done, chunk);
        if (n < 0)
            return done ? (ssize_t)done : posix_fail(n);
        done += (size_t)n;
        if ((size_t)n < chunk)
            break;              /* the end of the file */
    }
    return (ssize_t)done;
}

ssize_t pwrite(int fd, const void *buf, size_t count, off_t offset)
{
    struct ofd *o = seekable(fd);
    if (!o)
        return -1;
    if (!can_write(o) || offset < 0) {
        errno = !can_write(o) ? EBADF : EINVAL;
        return -1;
    }
    size_t done = 0;
    while (done < count) {
        size_t chunk = count - done < FS_DATA_MAX ? count - done : FS_DATA_MAX;
        int64_t n = fs_write(o->file, (uint64_t)offset + done, (const char *)buf + done, chunk);
        if (n <= 0)
            return done ? (ssize_t)done : posix_fail(n ? n : RAT_EIO);
        done += (size_t)n;
    }
    return (ssize_t)done;
}

/* The server cuts or extends (with zeros). */
int ftruncate(int fd, off_t length)
{
    struct ofd *o = seekable(fd);
    if (!o)
        return -1;
    if (!can_write(o) || length < 0) {
        errno = !can_write(o) ? EBADF : EINVAL;
        return -1;
    }
    int64_t r = fs_truncate_to(o->file, (uint64_t)length);
    return r < 0 ? posix_fail(r) : 0;
}

int truncate(const char *path, off_t length)
{
    char name[FS_PATH_MAX];
    if (posix_path(path, name) < 0)
        return -1;
    if (length < 0) {
        errno = EINVAL;
        return -1;
    }
    int64_t h = fs_open(name, FS_WRITE_ACCESS, 0, NULL);
    if (h < 0)
        return posix_fail(h);
    int64_t r = fs_truncate_to((uint32_t)h, (uint64_t)length);
    fs_close((uint32_t)h);
    return r < 0 ? posix_fail(r) : 0;
}

/* Each write is in the fs server (and its journal) when write() returns:
   there is no cache in this process to flush. */
int fsync(int fd)
{
    return get(fd) ? 0 : -1;
}

int fdatasync(int fd)
{
    return fsync(fd);
}

/* Setting times: whole seconds, which is what the filesystems keep (RatFS
   and FAT only the modification time). NULL times mean "now", which the
   server reads from its own clock. */
static uint64_t ts_secs(const struct timespec *t)
{
    if (t->tv_nsec == UTIME_NOW)
        return FS_TIME_NOW;
    if (t->tv_nsec == UTIME_OMIT)
        return FS_TIME_OMIT;
    return t->tv_sec < 0 ? 0 : (uint64_t)t->tv_sec;
}

static int set_times_path(const char *path, uint64_t atime, uint64_t mtime)
{
    char name[FS_PATH_MAX];
    if (posix_path(path, name) < 0)
        return -1;
    int64_t r = fs_utimes(name, atime, mtime);
    return r < 0 ? posix_fail(r) : 0;
}

static int set_times_fd(int fd, uint64_t atime, uint64_t mtime)
{
    struct ofd *o = seekable(fd);
    if (!o)
        return -1;
    int64_t r = fs_futimes(o->file, atime, mtime);
    return r < 0 ? posix_fail(r) : 0;
}

int utimes(const char *path, const struct timeval times[2])
{
    if (!times)
        return set_times_path(path, FS_TIME_NOW, FS_TIME_NOW);
    return set_times_path(path, (uint64_t)times[0].tv_sec, (uint64_t)times[1].tv_sec);
}

int futimes(int fd, const struct timeval times[2])
{
    if (!times)
        return set_times_fd(fd, FS_TIME_NOW, FS_TIME_NOW);
    return set_times_fd(fd, (uint64_t)times[0].tv_sec, (uint64_t)times[1].tv_sec);
}

int utime(const char *path, const struct utimbuf *times)
{
    if (!times)
        return set_times_path(path, FS_TIME_NOW, FS_TIME_NOW);
    return set_times_path(path, (uint64_t)times->actime, (uint64_t)times->modtime);
}

int futimens(int fd, const struct timespec times[2])
{
    if (!times)
        return set_times_fd(fd, FS_TIME_NOW, FS_TIME_NOW);
    return set_times_fd(fd, ts_secs(&times[0]), ts_secs(&times[1]));
}

/* Only AT_FDCWD (or an absolute path): there are no directory
   descriptors. AT_SYMLINK_NOFOLLOW is not supported: links are followed. */
int utimensat(int dirfd, const char *path, const struct timespec times[2], int flags)
{
    (void)flags;
    if (dirfd != AT_FDCWD && path && path[0] != '/') {
        errno = ENOSYS;
        return -1;
    }
    if (!times)
        return set_times_path(path, FS_TIME_NOW, FS_TIME_NOW);
    return set_times_path(path, ts_secs(&times[0]), ts_secs(&times[1]));
}

/* Sizes and free space of the filesystem that holds a path or a file. */
static void fill_statvfs(struct statvfs *v, const struct fs_statfs *s)
{
    memset(v, 0, sizeof(*v));
    v->f_bsize = v->f_frsize = s->block_size;
    v->f_blocks = s->blocks;
    v->f_bfree = s->free;
    v->f_bavail = s->avail;
    v->f_files = s->files;
    v->f_ffree = v->f_favail = s->files_free;
    v->f_namemax = FS_NAME_MAX - 1;
}

/* fpathconf: the filesystem behind fd. 0 with *s filled for a file, 1
   for a descriptor that is no file (a pipe, terminal, socket), -1 (errno
   EBADF) for none. */
int posix_fd_statfs(int fd, struct fs_statfs *s)
{
    struct ofd *o = get(fd);
    if (!o)
        return -1;
    if (o->kind != OFD_FILE)
        return 1;
    int64_t r = fs_fstatfs(o->file, s);
    return r < 0 ? posix_fail(r) : 0;
}

int statvfs(const char *path, struct statvfs *v)
{
    char name[FS_PATH_MAX];
    if (posix_path(path, name) < 0)
        return -1;
    struct fs_statfs s;
    int64_t r = fs_statfs(name, &s);
    if (r < 0)
        return posix_fail(r);
    fill_statvfs(v, &s);
    return 0;
}

int fstatvfs(int fd, struct statvfs *v)
{
    struct ofd *o = seekable(fd);
    if (!o)
        return -1;
    struct fs_statfs s;
    int64_t r = fs_fstatfs(o->file, &s);
    if (r < 0)
        return posix_fail(r);
    fill_statvfs(v, &s);
    return 0;
}

/* The absolute path, with ".", ".." and every symbolic link resolved; each
   part must exist. resolved: PATH_MAX bytes, or NULL for a malloc'd copy. */
char *realpath(const char *path, char *resolved)
{
    char cur[FS_PATH_MAX], next[FS_PATH_MAX], target[FS_PATH_MAX];
    if (posix_path(path, cur) < 0)
        return NULL;
    for (int links = 0;;) {
        /* Walk the prefixes /a, /a/b, ...: the first that is a link is
           replaced by its target, and the walk starts again. */
        size_t len = strlen(cur), end = 0;
        int replaced = 0;
        while (end < len) {
            const char *slash = strchr(cur + end + 1, '/');
            end = slash ? (size_t)(slash - cur) : len;
            char saved = cur[end];
            cur[end] = 0;
            struct fs_stat st;
            int64_t r = fs_lstat(cur, &st);
            if (r < 0) {
                posix_fail(r);
                return NULL;
            }
            if (st.type == FS_TYPE_SYMLINK) {
                if (++links > 40) {
                    errno = ELOOP;
                    return NULL;
                }
                int64_t n = fs_readlink(cur, target, sizeof target - 1);
                if (n < 0) {
                    posix_fail(n);
                    return NULL;
                }
                target[n] = 0;
                cur[end] = saved;
                /* A relative target is relative to the link's directory. */
                size_t dir = 0;
                if (target[0] != '/')
                    for (size_t i = 0; i < end; i++)
                        if (cur[i] == '/')
                            dir = i;
                int w = snprintf(next, sizeof next, "%.*s/%s%s", (int)dir, cur, target, cur + end);
                if (w < 0 || (size_t)w >= sizeof next || posix_path(next, cur) < 0) {
                    errno = ENAMETOOLONG;
                    return NULL;
                }
                replaced = 1;
                break;
            }
            if (saved && st.type != FS_TYPE_DIR) {
                errno = ENOTDIR;
                return NULL;
            }
            cur[end] = saved;
        }
        if (!replaced)
            break;
    }
    if (!resolved) {
        resolved = malloc(PATH_MAX);
        if (!resolved)
            return NULL;
    }
    snprintf(resolved, PATH_MAX, "%s", cur);
    return resolved;
}

/* ------------------------------------------------------------------------ */
/* Process groups and sessions (the kernel's SYS_PROCCTL). A shell puts
   each job in a group of its own; a terminal's shell leads a session.
   The simulator has neither: there each process is its own group and
   session, and getppid says 1. */

#ifndef RAT_SIM
static pid_t procctl(uint64_t op, pid_t pid, uint64_t arg)
{
    if (pid < 0) {
        errno = EINVAL;
        return -1;
    }
    int64_t r = sys_procctl(op, (uint64_t)pid, arg);
    if (r < 0) {
        errno = r == RAT_ENOPROC ? ESRCH : r == RAT_EPERM ? EPERM : posix_errno(r);
        return -1;
    }
    return (pid_t)r;
}

pid_t getppid(void)
{
    return procctl(RAT_PROC_GETPPID, 0, 0);
}

pid_t getpgid(pid_t pid)
{
    return procctl(RAT_PROC_GETPGID, pid, 0);
}

pid_t getpgrp(void)
{
    return procctl(RAT_PROC_GETPGID, 0, 0);
}

pid_t getsid(pid_t pid)
{
    return procctl(RAT_PROC_GETSID, pid, 0);
}

int setpgid(pid_t pid, pid_t pgid)
{
    if (pgid < 0) {
        errno = EINVAL;
        return -1;
    }
    return procctl(RAT_PROC_SETPGID, pid, (uint64_t)pgid) < 0 ? -1 : 0;
}

int setpgrp(void)
{
    return setpgid(0, 0);
}

pid_t setsid(void)
{
    return procctl(RAT_PROC_SETSID, 0, 0);
}
#else
pid_t getppid(void)
{
    return 1;
}

pid_t getpgid(pid_t pid)
{
    return pid ? pid : getpid();
}

pid_t getpgrp(void)
{
    return getpid();
}

pid_t getsid(pid_t pid)
{
    return pid ? pid : getpid();
}

int setpgid(pid_t pid, pid_t pgid)
{
    (void)pid;
    (void)pgid;
    return 0;
}

pid_t setsid(void)
{
    return getpid();
}
#endif

/* The processors: how many the firmware lists, or how many run. */
static long processors(int running)
{
    struct rat_cpu cpu;
    if (sys_cpuinfo(0, &cpu) < 0)
        return 1;
    return running ? (long)cpu.count_online : (long)cpu.count;
}

/* What the system is like. */
long sysconf(int name)
{
    switch (name) {
    case _SC_PAGESIZE:          return 4096;
    case _SC_OPEN_MAX:          return MAX_FDS;
    case _SC_CLK_TCK:           return CLOCKS_PER_SEC;
    case _SC_NPROCESSORS_CONF:  return processors(0);
    case _SC_NPROCESSORS_ONLN:  return processors(1);
    case _SC_GETPW_R_SIZE_MAX:
    case _SC_GETGR_R_SIZE_MAX:  return 1024;
    case _SC_ARG_MAX:           return RAT_ARGS_MAX;
    case _SC_HOST_NAME_MAX:     return 64;
    case _SC_LOGIN_NAME_MAX:    return 32;
    case _SC_LINE_MAX:          return 2048;
    case _SC_CHILD_MAX:         return 64;      /* the kernel's PROCESS_MAX_CHILDREN */
    case _SC_NGROUPS_MAX:       return NGROUPS_MAX;     /* getgroups gives none yet */
    case _SC_JOB_CONTROL:       return 1;
    case _SC_SAVED_IDS:         return 1;
    case _SC_VERSION:           return 199009L; /* <unistd.h>'s _POSIX_VERSION */
    case _SC_STREAM_MAX:        return FOPEN_MAX;
    case _SC_TZNAME_MAX:        return 11;      /* lib/tz.h: std_name[12] */
    default:
        errno = EINVAL;
        return -1;
    }
}
