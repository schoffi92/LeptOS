/*
 * devfs - a tiny synthetic filesystem, mounted at /dev.
 *
 * It owns no disk: it answers the fs protocol (<rat/fs.h>) out of a fixed set
 * of nodes -- the directory itself, /dev/null (a sink) and /dev/zero (an
 * endless source of zero bytes). It is the first filesystem besides the root
 * "fs", so it is what proves the client library routes a path to the right
 * server and sends that server's handles back to it.
 *
 * Handles are the node numbers themselves; the nodes are stateless, so there
 * is nothing per-open to track. devfs is read-only in shape: it refuses to
 * create, delete, rename or change anything.
 */

#include <rat/fs.h>
#include "rat.h"

enum { NODE_NONE = 0, NODE_ROOT = 1, NODE_NULL = 2, NODE_ZERO = 3 };

static struct {
    struct fs_request rq;
    uint8_t data[FS_DATA_MAX];
} req;

static struct {
    struct fs_reply rp;
    uint8_t data[FS_DATA_MAX];
} rep;

/* The node a sub-path names, or NODE_NONE. Paths arrive rooted at the mount
   point: "/" is the directory, "/null" and "/zero" are the files. */
static int node_of(const char *path)
{
    if (strcmp(path, "/") == 0)
        return NODE_ROOT;
    if (strcmp(path, "/null") == 0)
        return NODE_NULL;
    if (strcmp(path, "/zero") == 0)
        return NODE_ZERO;
    return NODE_NONE;
}

/* Copy the request's path (its data part) into a NUL-terminated buffer. */
static void get_path(char *out)
{
    size_t n = req.rq.length;
    if (n >= FS_PATH_MAX)
        n = FS_PATH_MAX - 1;
    memcpy(out, req.data, n);
    out[n] = '\0';
}

static void fill_stat(int node)
{
    rep.rp.inode = (uint32_t)node;
    rep.rp.uid = 0;                     /* root:root */
    rep.rp.gid = 0;
    rep.rp.size = 0;
    if (node == NODE_ROOT) {
        rep.rp.type = FS_TYPE_DIR;
        rep.rp.mode = 0755;
    } else {
        rep.rp.type = FS_TYPE_FILE;
        rep.rp.mode = 0666;             /* null and zero: anyone may use them */
    }
}

static uint64_t do_open(void)
{
    char path[FS_PATH_MAX];
    get_path(path);
    int node = node_of(path);
    if (node == NODE_NONE) {
        /* No file to create here: devfs's shape is fixed. */
        rep.rp.status = (req.rq.flags & FS_CREATE) ? RAT_EPERM : RAT_ENOENT;
        return sizeof(rep.rp);
    }
    rep.rp.status = 0;
    rep.rp.file = (uint32_t)node;       /* the handle is the node number */
    fill_stat(node);
    return sizeof(rep.rp);
}

static uint64_t do_stat(void)
{
    char path[FS_PATH_MAX];
    get_path(path);
    int node = node_of(path);
    if (node == NODE_NONE) {
        rep.rp.status = RAT_ENOENT;
        return sizeof(rep.rp);
    }
    rep.rp.status = 0;
    fill_stat(node);
    return sizeof(rep.rp);
}

static uint64_t do_read(void)
{
    uint32_t len = req.rq.length;
    if (len > FS_DATA_MAX)
        len = FS_DATA_MAX;
    switch (req.rq.file) {
    case NODE_ZERO:
        memset(rep.data, 0, len);
        rep.rp.status = (int64_t)len;
        return sizeof(rep.rp) + len;
    case NODE_NULL:
        rep.rp.status = 0;              /* always at end of file */
        return sizeof(rep.rp);
    default:
        rep.rp.status = RAT_EINVAL;     /* the directory is not readable */
        return sizeof(rep.rp);
    }
}

static uint64_t do_write(void)
{
    switch (req.rq.file) {
    case NODE_NULL:
    case NODE_ZERO:
        rep.rp.status = (int64_t)req.rq.length;     /* accepted and discarded */
        return sizeof(rep.rp);
    default:
        rep.rp.status = RAT_EINVAL;
        return sizeof(rep.rp);
    }
}

static uint64_t do_list(void)
{
    /* Only the root directory lists, and it holds null then zero. */
    static const struct { const char *name; int node; } entries[] = {
        { "null", NODE_NULL }, { "zero", NODE_ZERO },
    };
    if (req.rq.file != NODE_ROOT) {
        rep.rp.status = RAT_ENOTDIR;
        return sizeof(rep.rp);
    }
    uint64_t i = req.rq.offset;
    if (i >= sizeof(entries) / sizeof(entries[0])) {
        rep.rp.status = RAT_ENOENT;     /* past the end */
        return sizeof(rep.rp);
    }
    rep.rp.status = (int64_t)i;         /* the index found at/after offset */
    fill_stat(entries[i].node);
    memset(rep.rp.name, 0, FS_NAME_MAX);
    memcpy(rep.rp.name, entries[i].name, strlen(entries[i].name));
    return sizeof(rep.rp);
}

static uint64_t handle(uint64_t len)
{
    memset(&rep.rp, 0, sizeof(rep.rp));
    if (len < sizeof(struct fs_request)) {
        rep.rp.status = RAT_EINVAL;
        return sizeof(rep.rp);
    }
    switch (req.rq.op) {
    case FS_OPEN:
        return do_open();
    case FS_STAT:
    case FS_LSTAT:
        return do_stat();
    case FS_FSTAT:
        if (req.rq.file < NODE_ROOT || req.rq.file > NODE_ZERO) {
            rep.rp.status = RAT_EINVAL;
            return sizeof(rep.rp);
        }
        rep.rp.status = 0;
        fill_stat((int)req.rq.file);
        return sizeof(rep.rp);
    case FS_READ:
        return do_read();
    case FS_WRITE:
    case FS_APPEND:
        return do_write();
    case FS_LIST:
        return do_list();
    case FS_CLOSE:
    case FS_TRUNCATE:
    case FS_GRANT:
        rep.rp.status = 0;              /* stateless: nothing to do */
        return sizeof(rep.rp);
    default:
        /* MKDIR, DELETE, CHMOD, CHOWN, RENAME, SYMLINK, READLINK, STATFS,
           CHECK: devfs is read-only in shape. */
        rep.rp.status = RAT_EPERM;
        return sizeof(rep.rp);
    }
}

int main(uint64_t arg0, uint64_t arg1)
{
    (void)arg0;
    (void)arg1;

    if (sys_register("devfs") < 0) {
        print("devfs: cannot register the name 'devfs'\n");
        return 1;
    }
    print("devfs: serving /null and /zero\n");

    for (;;) {
        uint64_t len;
        uint32_t uid, gid;
        int64_t client = sys_accept_cred(&req, sizeof(req), &len, 0, &uid, &gid);
        if (client < 0)
            continue;
        uint64_t out = handle(len);
        sys_reply((uint64_t)client, &rep, out);
    }
}
