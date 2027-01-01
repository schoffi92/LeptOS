#include "fs.h"
#include "callbufs.h"
#include "rat.h"
#include <rat/mount.h>

/* The request and the reply: each thread its own in libc.so, and a signal
   handler too (callbufs.h). */
struct fs_buffers {
    struct {
        struct fs_request rq;
        uint8_t data[FS_DATA_MAX];
    } req_;
    struct {
        struct fs_reply rp;
        uint8_t data[FS_DATA_MAX];
    } rep_;
    int64_t server;             /* whom the last call asked: a stat's volume */
};
CALL_BUFFERS(buffers, struct fs_buffers)
#define req (buffers()->req_)
#define rep (buffers()->rep_)

/* The mount table below (and mount_rp) is shared by the threads: whoever
   reads or rebuilds it holds this. */
static struct rat_mutex mount_lock;

#if defined RAT_SHARED_LIB && !defined RAT_SIM
#define block_signals()     ((uint64_t)sys_sigprocmask(RAT_SIG_BLOCK, ~0ull))
#define restore_signals(w)  ((void)sys_sigprocmask(RAT_SIG_SETMASK, (w)))
#else                                   /* no signal handlers there */
#define block_signals()     0
#define restore_signals(w)  ((void)(w))
#endif

/* A signal handler may open and stat files too (POSIX says so). One that came
   while its own thread held the lock would wait for itself: so signals are
   blocked meanwhile, and mounts_unlock puts back the set that was. */
static uint64_t mounts_lock(void)
{
    uint64_t was = block_signals();
    rat_mutex_lock(&mount_lock);
    return was;
}

static void mounts_unlock(uint64_t was)
{
    rat_mutex_unlock(&mount_lock);
    restore_signals(was);
}

/* fork (posix/lock.c): the child has only the thread that forked. Another
   one's lock would stay taken there for ever, so fork holds it. */
static uint64_t fork_mask;

void fs_fork_lock(int take)
{
    if (take) {
        uint64_t was = mounts_lock();
        fork_mask = was;                /* (the lock keeps it ours) */
    } else {
        mounts_unlock(fork_mask);
    }
}

/*
 * The client-side mount table. Each entry routes a subtree of the path space
 * to a filesystem server; the longest mount point that prefixes a path (on a
 * component boundary) wins, and the root "/" is the fallback. The routing is
 * here in the client, so both native fs_* users and the POSIX layer get it,
 * and each request goes straight to the server that owns the subtree -- no
 * proxy on the read/write path. For now the table holds just the root ("/" ->
 * the "fs" server); mountd will fill it in a later step.
 */
#define MAX_MOUNTS MOUNT_MAX

/* mountd's reply carries the whole table (15 KiB at 192 entries): too big for
   a native program's 16 KiB stack, so the calls below share this one. */
static struct mount_reply mount_rp;
struct mount {
    char at[MOUNT_POINT_MAX];   /* the mount point, e.g. "/" or "/dev" */
    size_t atlen;
    int64_t server;             /* the filesystem server's pid */
    int server_id;              /* its index in servers[] (see below) */
};
static struct mount mounts[MAX_MOUNTS];
static int nmounts;

/*
 * A handle is opened on one server, so read/write/close must go back to that
 * server -- even after a fork, where the handle travels as an opaque number.
 * We give each distinct server a small id (its order of first appearance in
 * the table) and carry that id in the handle's top bits; the low bits are the
 * server's own handle. The root fs is mostly id 0, so its handles keep their
 * plain small values.
 *
 * The ids are this process's own: after a disk was mounted again, a new
 * program counts others than one that was running. So whoever passes a handle
 * to a new program says its server too (fs_handle_server), and the new program
 * gives that server the id the handle has (fs_adopt), before any other call
 * here. That can leave holes in servers[] (0), filled by the next new server.
 */
#define HANDLE_SERVER_SHIFT 24
#define HANDLE_MASK         ((1u << HANDLE_SERVER_SHIFT) - 1)
static int64_t servers[MAX_MOUNTS];     /* server_id -> pid */
static int nservers;

static void mounts_ensure(void);

static int server_id_of(int64_t pid)
{
    int hole = -1;
    for (int i = 0; i < nservers; i++) {
        if (servers[i] == pid)
            return i;
        if (!servers[i] && hole < 0)
            hole = i;
    }
    if (hole >= 0) {
        servers[hole] = pid;
        return hole;
    }
    if (nservers >= MAX_MOUNTS)
        return -1;
    servers[nservers] = pid;            /* before it counts: handle_server */
    __atomic_store_n(&nservers, nservers + 1, __ATOMIC_RELEASE);
    return nservers - 1;
}

static uint32_t encode_handle(int server_id, uint32_t h)
{
    return ((uint32_t)server_id << HANDLE_SERVER_SHIFT) | (h & HANDLE_MASK);
}

/* The server a handle belongs to, and the server's own handle in *real.
   servers[] only grows, so it is read without the lock: a signal handler
   that writes to a file must not wait for what it interrupted. */
static int64_t handle_server(uint32_t h, uint32_t *real)
{
    *real = h & HANDLE_MASK;
    uint32_t id = h >> HANDLE_SERVER_SHIFT;
    if (id < (uint32_t)__atomic_load_n(&nservers, __ATOMIC_ACQUIRE) && servers[id])
        return servers[id];
    uint64_t was = mounts_lock();
    mounts_ensure();
    int64_t srv = id < (uint32_t)nservers && servers[id] ? servers[id] : RAT_EINVAL;
    mounts_unlock(was);
    return srv;
}

/* Look up a server by name, giving it time to come up at boot. */
static int64_t lookup_retry(const char *name, int tries)
{
    int64_t pid = -1;
    for (int i = 0; pid < 0 && i < tries; i++) {
        pid = sys_lookup(name);
        if (pid < 0)
            sys_sleep(10);
    }
    return pid;
}

/* Add one entry to the local routing table, resolving its server name. */
static void add_mount(const char *at, const char *server, int tries)
{
    int64_t srv = lookup_retry(server, tries);
    size_t len = strlen(at);
    if (srv < 0 || len == 0 || len >= MOUNT_POINT_MAX || nmounts >= MAX_MOUNTS)
        return;                 /* skip an entry we can't use */
    int id = server_id_of(srv);
    if (id < 0)
        return;
    memcpy(mounts[nmounts].at, at, len + 1);
    mounts[nmounts].atlen = len;
    mounts[nmounts].server = srv;
    mounts[nmounts].server_id = id;
    nmounts++;
}

static int64_t md_pid = -1;     /* cached mountd pid */
static int fetched;             /* has the table been built at least once? */
static uint32_t table_gen;      /* mountd generation the cached table reflects */

static int64_t mountd(int tries)
{
    if (md_pid < 0)
        md_pid = lookup_retry("mountd", tries);
    return md_pid;
}

/*
 * (Re)build the local routing table from mountd's authoritative one. The
 * routing table (mounts[]) is rebuilt from scratch, but servers[] is left
 * alone: it only ever grows, so a handle opened before an unmount still
 * decodes to the same server. If mountd cannot be reached, fall back to the
 * root alone ("/" -> fs) so a standalone or very-early client still works.
 * `tries` is how long to wait for each server's name (long at boot, short at
 * a runtime refresh).
 */
static void fetch_table(int tries)
{
    nmounts = 0;
    int64_t md = mountd(tries);
    if (md >= 0) {
        struct mount_request rq = { .op = MOUNT_LIST };
        int64_t n = sys_call((uint64_t)md, &rq, sizeof(rq), &mount_rp, sizeof(mount_rp));
        if (n >= (int64_t)MOUNT_REPLY_SIZE(0) && mount_rp.status >= 0) {
            uint32_t c = mount_rp.count <= MOUNT_MAX ? mount_rp.count : MOUNT_MAX;
            for (uint32_t i = 0; i < c; i++)
                add_mount(mount_rp.table[i].at, mount_rp.table[i].server, tries);
            table_gen = mount_rp.generation;
        }
    }
    if (nmounts == 0)           /* mountd absent or empty: assume root -> fs */
        add_mount("/", "fs", tries);
    fetched = 1;
}

/* Make sure the table has been built once (does not check for changes). */
static void mounts_ensure(void)
{
    if (!fetched)
        fetch_table(300);
}

/*
 * Resolve a path against an up-to-date table. Data operations go by cached
 * handle and never come here, so this is the only place that pings mountd:
 * a tiny generation query, and a full re-fetch only when it has changed, so a
 * mount or unmount becomes visible to an already-running process.
 */
static void refresh(void)
{
    mounts_ensure();
    int64_t md = mountd(1);
    if (md < 0)
        return;                 /* no mountd: keep what we have */
    struct mount_request rq = { .op = MOUNT_GEN };
    int64_t n = sys_call((uint64_t)md, &rq, sizeof(rq), &mount_rp, sizeof(mount_rp));
    if (n >= (int64_t)MOUNT_REPLY_SIZE(0) && mount_rp.status >= 0 && (uint32_t)mount_rp.status != table_gen)
        fetch_table(50);
}

/* The mount that owns `path` (a copy in *m: another thread may rebuild the
   table), and the path within that filesystem in *subpath (always starting
   with '/'). Longest matching mount point wins; "/" is the fallback.
   Returns 0, or RAT_ENOENT if none match. */
static int route_locked(const char *path, const char **subpath, struct mount *m);

static int route(const char *path, const char **subpath, struct mount *m)
{
    uint64_t was = mounts_lock();
    int r = route_locked(path, subpath, m);
    mounts_unlock(was);
    return r;
}

static int route_locked(const char *path, const char **subpath, struct mount *mnt)
{
    refresh();
    int best = -1;
    size_t bestlen = 0;
    for (int i = 0; i < nmounts; i++) {
        size_t m = mounts[i].atlen;
        if (m == 1) {                           /* the root fallback */
            if (best < 0) {
                best = i;
                bestlen = 1;
            }
            continue;
        }
        if (memcmp(path, mounts[i].at, m) == 0 &&
            (path[m] == '\0' || path[m] == '/') && m > bestlen) {
            best = i;
            bestlen = m;
        }
    }
    if (best < 0)
        return RAT_ENOENT;
    const char *sub = path + (bestlen == 1 ? 0 : bestlen);
    *subpath = (*sub == '\0') ? "/" : sub;      /* the mount point itself -> "/" */
    *mnt = mounts[best];
    return 0;
}

/* Send req (header + data_len bytes) to `server`; returns the reply status.
   RAT_EINTR: a signal took the call back while it was still queued (the
   server never saw it), and its handler has run. Sent again, whatever the
   handler's SA_RESTART says: a file server never waits for long, and
   programs do not expect EINTR from close() or open() on a file. The second
   time with signals blocked, or a fast timer could take it back for ever. */
static int64_t transact(int64_t server, size_t data_len)
{
    if (server < 0)
        return server;
    buffers()->server = server;
    int64_t n = sys_call((uint64_t)server, &req, sizeof(req.rq) + data_len, &rep, sizeof(rep));
    if (n == RAT_EINTR) {
        uint64_t was = block_signals();
        n = sys_call((uint64_t)server, &req, sizeof(req.rq) + data_len, &rep, sizeof(rep));
        restore_signals(was);
    }
    if (n < 0)
        return n;
    if (n < (int64_t)sizeof(rep.rp))
        return RAT_EIO;
    return rep.rp.status;
}

/* A request that names a path: route it, then put the sub-path in the data. */
static int64_t path_op(struct fs_request rq, const char *path)
{
    const char *sub;
    struct mount m;
    int r = route(path, &sub, &m);
    if (r < 0)
        return r;
    size_t len = strlen(sub);
    if (len == 0 || len >= FS_PATH_MAX)
        return RAT_EINVAL;
    rq.length = (uint32_t)len;
    req.rq = rq;
    memcpy(req.data, sub, len);
    return transact(m.server, len);
}

static void get_stat(struct fs_stat *st)
{
    if (st)
        *st = (struct fs_stat){ .inode = rep.rp.inode, .type = rep.rp.type,
                                .mode = rep.rp.mode, .uid = rep.rp.uid, .gid = rep.rp.gid,
                                .size = rep.rp.size,
                                .nlink = rep.rp.nlink ? rep.rp.nlink : 1,
                                .atime = rep.rp.atime, .mtime = rep.rp.mtime,
                                .ctime = rep.rp.ctime, .volume = (uint64_t)buffers()->server };
}

int64_t fs_open(const char *path, uint32_t flags, uint32_t mode, struct fs_stat *st)
{
    const char *sub;
    struct mount m;
    int64_t r = route(path, &sub, &m);
    if (r < 0)
        return r;
    size_t len = strlen(sub);
    if (len == 0 || len >= FS_PATH_MAX)
        return RAT_EINVAL;
    req.rq = (struct fs_request){ .op = FS_OPEN, .flags = flags, .mode = mode,
                                  .length = (uint32_t)len };
    memcpy(req.data, sub, len);
    r = transact(m.server, len);
    if (r < 0)
        return r;
    get_stat(st);
    /* Tag the handle with its server, so later read/write reach that server. */
    return encode_handle(m.server_id, rep.rp.file);
}

/* An operation on a handle, with no data; routed to the handle's server. */
static int64_t handle_op(uint32_t op, uint32_t handle, uint64_t offset)
{
    uint32_t real;
    int64_t server = handle_server(handle, &real);
    req.rq = (struct fs_request){ .op = op, .file = real, .offset = offset };
    return transact(server, 0);
}

int64_t fs_close(uint32_t handle)
{
    return handle_op(FS_CLOSE, handle, 0);
}

int64_t fs_grant(uint32_t handle, uint64_t pid)
{
    return handle_op(FS_GRANT, handle, pid);
}

uint64_t fs_handle_server(uint32_t handle)
{
    uint32_t real;
    int64_t server = handle_server(handle, &real);
    return server > 0 ? (uint64_t)server : 0;
}

int64_t fs_adopt(uint32_t handle, uint64_t server, int check)
{
    uint32_t id = handle >> HANDLE_SERVER_SHIFT;
    if (!server)
        return check && id ? RAT_EINVAL : (int64_t)handle;  /* not said: as it is */
    uint64_t was = mounts_lock();
    int64_t r = RAT_EINVAL;
    if (check) {
        mounts_ensure();
        for (int i = 0; i < nmounts && r < 0; i++)
            if (mounts[i].server == (int64_t)server)
                r = encode_handle(mounts[i].server_id, handle);
    } else {
        while (id < MAX_MOUNTS && (uint32_t)nservers <= id)
            servers[nservers++] = 0;
        if (id < MAX_MOUNTS && !servers[id]) {
            int known = 0;
            for (int i = 0; i < nservers; i++)
                known |= servers[i] == (int64_t)server;
            if (!known)
                servers[id] = (int64_t)server;
        }
        int at = server_id_of((int64_t)server);
        if (at >= 0)
            r = encode_handle(at, handle);
    }
    mounts_unlock(was);
    return r;
}

int64_t fs_stat(const char *path, struct fs_stat *st)
{
    int64_t r = path_op((struct fs_request){ .op = FS_STAT }, path);
    if (r < 0)
        return r;
    get_stat(st);
    return 0;
}

int64_t fs_fstat(uint32_t handle, struct fs_stat *st)
{
    int64_t r = handle_op(FS_FSTAT, handle, 0);
    if (r < 0)
        return r;
    get_stat(st);
    return 0;
}

int64_t fs_mkdir(const char *path, uint32_t mode)
{
    int64_t r = path_op((struct fs_request){ .op = FS_MKDIR, .mode = mode }, path);
    return r < 0 ? r : rep.rp.inode;
}

int64_t fs_mkfifo(const char *path, uint32_t mode)
{
    int64_t r = path_op((struct fs_request){ .op = FS_MKFIFO, .mode = mode }, path);
    return r < 0 ? r : rep.rp.inode;
}

int64_t fs_chmod(const char *path, uint32_t mode)
{
    return path_op((struct fs_request){ .op = FS_CHMOD, .mode = mode }, path);
}

int64_t fs_chown(const char *path, uint32_t uid, uint32_t gid)
{
    return path_op((struct fs_request){ .op = FS_CHOWN, .uid = uid, .gid = gid }, path);
}

int64_t fs_delete(const char *path)
{
    return path_op((struct fs_request){ .op = FS_DELETE }, path);
}

/* An operation on two paths of one server (rename, link): data =
   <from><to>, `length` = from's length. */
static int64_t two_path_op(uint32_t op, const char *from, const char *to)
{
    const char *subf, *subt;
    struct mount m1, m2;
    int i1 = route(from, &subf, &m1);
    int i2 = route(to, &subt, &m2);
    if (i1 < 0)
        return i1;
    if (i2 < 0)
        return i2;
    if (m1.server != m2.server)
        return RAT_EXDEV;               /* not across a mount point */
    size_t fl = strlen(subf), tl = strlen(subt);
    if (fl == 0 || fl >= FS_PATH_MAX || tl == 0 || tl >= FS_PATH_MAX)
        return RAT_EINVAL;
    if (fl + tl > FS_DATA_MAX)
        return RAT_EINVAL;
    req.rq = (struct fs_request){ .op = op, .length = (uint32_t)fl };
    memcpy(req.data, subf, fl);
    memcpy(req.data + fl, subt, tl);
    return transact(m1.server, fl + tl);
}

int64_t fs_rename(const char *from, const char *to)
{
    return two_path_op(FS_RENAME, from, to);
}

int64_t fs_link(const char *existing, const char *newpath)
{
    return two_path_op(FS_LINK, existing, newpath);
}

int64_t fs_utimes(const char *path, uint64_t atime, uint64_t mtime)
{
    const char *sub;
    struct mount m;
    int r = route(path, &sub, &m);
    if (r < 0)
        return r;
    size_t len = strlen(sub);
    if (len == 0 || len >= FS_PATH_MAX)
        return RAT_EINVAL;
    req.rq = (struct fs_request){ .op = FS_UTIMES, .length = (uint32_t)len };
    memcpy(req.data, sub, len);
    memcpy(req.data + len, &atime, 8);
    memcpy(req.data + len + 8, &mtime, 8);
    return transact(m.server, len + 16);
}

int64_t fs_futimes(uint32_t handle, uint64_t atime, uint64_t mtime)
{
    uint32_t real;
    int64_t server = handle_server(handle, &real);
    req.rq = (struct fs_request){ .op = FS_UTIMES, .file = real };
    memcpy(req.data, &atime, 8);
    memcpy(req.data + 8, &mtime, 8);
    return transact(server, 16);
}

int64_t fs_symlink(const char *target, const char *linkpath)
{
    const char *subl;                   /* only the link's path is routed; the */
    struct mount m;                     /* target is stored content */
    int r = route(linkpath, &subl, &m);
    if (r < 0)
        return r;
    size_t tl = strlen(target), ll = strlen(subl);
    if (tl == 0 || tl >= FS_PATH_MAX || ll == 0 || ll >= FS_PATH_MAX)
        return RAT_EINVAL;
    if (tl + ll > FS_DATA_MAX)
        return RAT_EINVAL;
    req.rq = (struct fs_request){ .op = FS_SYMLINK, .length = (uint32_t)tl };
    memcpy(req.data, target, tl);
    memcpy(req.data + tl, subl, ll);
    return transact(m.server, tl + ll);
}

int64_t fs_readlink(const char *path, char *buf, size_t n)
{
    int64_t r = path_op((struct fs_request){ .op = FS_READLINK }, path);
    if (r < 0)
        return r;
    size_t len = (size_t)r;
    if (len > n)
        len = n;
    memcpy(buf, rep.data, len);         /* the reply data holds the target */
    return (int64_t)len;
}

int64_t fs_lstat(const char *path, struct fs_stat *st)
{
    int64_t r = path_op((struct fs_request){ .op = FS_LSTAT }, path);
    if (r < 0)
        return r;
    get_stat(st);
    return 0;
}

int64_t fs_read(uint32_t handle, uint64_t offset, void *buffer, size_t len)
{
    if (len > FS_DATA_MAX)
        len = FS_DATA_MAX;
    uint32_t real;
    int64_t server = handle_server(handle, &real);
    req.rq = (struct fs_request){ .op = FS_READ, .file = real, .offset = offset,
                                  .length = (uint32_t)len };
    int64_t st = transact(server, 0);
    if (st > 0)
        memcpy(buffer, rep.data, (size_t)st);
    return st;
}

static int64_t write_op(uint32_t op, uint32_t handle, uint64_t offset, const void *data,
                        size_t len)
{
    if (len > FS_DATA_MAX)
        len = FS_DATA_MAX;
    uint32_t real;
    int64_t server = handle_server(handle, &real);
    req.rq = (struct fs_request){ .op = op, .file = real, .offset = offset,
                                  .length = (uint32_t)len };
    memcpy(req.data, data, len);
    return transact(server, len);
}

int64_t fs_write(uint32_t handle, uint64_t offset, const void *data, size_t len)
{
    return write_op(FS_WRITE, handle, offset, data, len);
}

int64_t fs_append(uint32_t handle, const void *data, size_t len)
{
    return write_op(FS_APPEND, handle, 0, data, len);
}

int64_t fs_append_end(uint32_t handle, const void *data, size_t len, uint64_t *end)
{
    int64_t r = write_op(FS_APPEND, handle, 0, data, len);
    if (r > 0)
        *end = rep.rp.size;             /* the file's size after it */
    return r;
}

int64_t fs_truncate(uint32_t handle)
{
    return handle_op(FS_TRUNCATE, handle, 0);
}

int64_t fs_truncate_to(uint32_t handle, uint64_t size)
{
    return handle_op(FS_TRUNCATE, handle, size);
}

/* A request for the whole filesystem (no path, no handle), sent to the
   server that owns `path`. */
static int64_t volume_op(uint32_t op, const char *path)
{
    const char *sub;
    struct mount m;
    int r = route(path, &sub, &m);
    if (r < 0)
        return r;
    req.rq = (struct fs_request){ .op = op };
    return transact(m.server, 0);
}

static void get_statfs(struct fs_statfs *out)
{
    *out = (struct fs_statfs){ .blocks = rep.rp.file, .free = rep.rp.size,
                               .avail = rep.rp.avail, .block_size = rep.rp.block_size,
                               .files = rep.rp.files, .files_free = rep.rp.files_free };
    /* "<kind> <device>": only from a server that fills it in (an older one
       may leave other text there), so the kind must be one we know. */
    const char *n = rep.rp.name;
    size_t k = 0;
    while (k < sizeof out->kind - 1 && n[k] && n[k] != ' ')
        k++;
    if (n[k] != ' ' || !((k == 5 && !memcmp(n, "ratfs", 5)) || (k == 4 && !memcmp(n, "ext2", 4)) ||
                         (k == 3 && !memcmp(n, "fat", 3)) || (k == 7 && !memcmp(n, "iso9660", 7))))
        return;
    memcpy(out->kind, n, k);
    size_t d = 0;
    while (d < sizeof out->device - 1 && n[k + 1 + d] && n[k + 1 + d] != ' ')
        out->device[d] = n[k + 1 + d], d++;
}

int64_t fs_shutdown(const char *server)
{
    int64_t pid = sys_lookup(server);
    if (pid < 0)
        return pid;
    req.rq = (struct fs_request){ .op = FS_SHUTDOWN };
    return transact(pid, 0);
}

int64_t fs_statfs(const char *path, struct fs_statfs *out)
{
    int64_t st = volume_op(FS_STATFS, path);
    if (st < 0)
        return st;
    get_statfs(out);
    return 0;
}

int64_t fs_fstatfs(uint32_t handle, struct fs_statfs *out)
{
    int64_t st = handle_op(FS_STATFS, handle, 0);
    if (st < 0)
        return st;
    get_statfs(out);
    return 0;
}

int64_t fs_check(const char *path, uint64_t *used, uint64_t *referenced)
{
    int64_t st = volume_op(FS_CHECK, path);
    *used = rep.rp.file;
    *referenced = rep.rp.size;
    return st;
}

int64_t fs_list(uint32_t handle, uint64_t start, char name[FS_NAME_MAX], struct fs_stat *st)
{
    int64_t r = handle_op(FS_LIST, handle, start);
    if (r < 0)
        return r;
    memcpy(name, rep.rp.name, FS_NAME_MAX);
    get_stat(st);
    return r;
}

/* Talk to mountd. These change or read the mount table; the local routing
   table catches up on the next path resolution (refresh()'s generation check). */
static int64_t mount_change(uint32_t op, const char *at, const char *server)
{
    int64_t md = mountd(50);
    if (md < 0)
        return RAT_ENOENT;
    size_t al = strlen(at);
    if (al == 0 || al >= MOUNT_POINT_MAX)
        return RAT_EINVAL;
    struct mount_request rq;
    memset(&rq, 0, sizeof(rq));
    rq.op = op;
    memcpy(rq.entry.at, at, al + 1);
    if (server) {
        size_t sl = strlen(server);
        if (sl == 0 || sl >= MOUNT_NAME_MAX)
            return RAT_EINVAL;
        memcpy(rq.entry.server, server, sl + 1);
    }
    int64_t n = sys_call((uint64_t)md, &rq, sizeof(rq), &mount_rp, sizeof(mount_rp));
    if (n < (int64_t)MOUNT_REPLY_SIZE(0))
        return n < 0 ? n : RAT_EIO;
    return mount_rp.status;
}

int64_t fs_mount(const char *at, const char *server)
{
    uint64_t was = mounts_lock();
    int64_t r = mount_change(MOUNT_ADD, at, server);
    mounts_unlock(was);
    return r;
}

int64_t fs_umount(const char *at)
{
    uint64_t was = mounts_lock();
    int64_t r = mount_change(MOUNT_REMOVE, at, NULL);
    mounts_unlock(was);
    return r;
}

static int64_t mount_list_locked(struct mount_entry *out, int max);

int64_t fs_mount_list(struct mount_entry *out, int max)
{
    uint64_t was = mounts_lock();
    int64_t r = mount_list_locked(out, max);
    mounts_unlock(was);
    return r;
}

/* Fill out[0..max) with the current mount table; returns the entry count
   (which may exceed max if out was too small). */
static int64_t mount_list_locked(struct mount_entry *out, int max)
{
    int64_t md = mountd(50);
    if (md < 0)
        return RAT_ENOENT;
    struct mount_request rq;
    memset(&rq, 0, sizeof(rq));
    rq.op = MOUNT_LIST;
    int64_t n = sys_call((uint64_t)md, &rq, sizeof(rq), &mount_rp, sizeof(mount_rp));
    if (n < (int64_t)MOUNT_REPLY_SIZE(0))
        return n < 0 ? n : RAT_EIO;
    if (mount_rp.status < 0)
        return mount_rp.status;
    uint32_t c = mount_rp.count < (uint32_t)max ? mount_rp.count : (uint32_t)max;
    for (uint32_t i = 0; i < c; i++)
        out[i] = mount_rp.table[i];
    return (int64_t)mount_rp.count;
}
