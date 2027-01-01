/*
 * packfs - serve a .lapp application pack as a read-only filesystem.
 *
 * Launched as "packfs <pack-path> <name>", it opens the pack (an ordinary
 * zip, see tools/mkpack), parses its central directory, and registers <name>
 * as a filesystem server. mountd then mounts it at /apps/<app>, so the pack's
 * entries appear as files -- e.g. /apps/doom/bin/doom, /apps/doom/manifest.json.
 *
 * It is both a server (it answers the fs protocol, <rat/fs.h>) and a client of
 * the root fs (it reads the pack with the fs client library, <fs.h>). Every
 * entry is STORED (uncompressed), so a client's read at some offset becomes a
 * read of the backing pack at (the entry's data offset + that offset): no
 * decompression, and no need to hold the pack in memory. The pack is read-only
 * in shape; every attempt to change it is refused.
 *
 * File modes come from the pack's manifest (its "files" list: "path" and
 * "mode"; the zip itself carries none), less every write bit: a program
 * declared 0755 is served as 0555, a document declared 0644 as 0444. So a
 * file browser tells programs from documents in a pack as it does anywhere.
 *
 * It registers its name BEFORE reading the pack, so that resolving the mount
 * table (which already lists this very name) finds it at once instead of
 * stalling -- the pack itself lives on the root fs, never under our own mount.
 */

#include <rat/fs.h>
#include "rat.h"
#include "fs.h"

#define MAX_NODES 1536              /* mkpack's 1024 entries and their directories */
#define TEXT_MAX  (1u << 20)        /* the central directory, the manifest: no larger */
#define POOL_PART 16384             /* paths are kept in parts of this size */

/* One served node: a file from the pack, or a directory synthesized from the
   entry paths. `path` is relative to the pack root, with no leading slash
   ("" is the root directory, "bin", "bin/doom", "share/doom/COPYING"). */
static struct node {
    const char *path;
    uint8_t is_dir;
    uint32_t size;                  /* file size (0 for a directory) */
    uint64_t data_off;              /* byte offset of the data in the pack */
    uint32_t mode;                  /* permission bits, never a write bit */
} nodes[MAX_NODES];
static int nnodes;

static int64_t lapp;                /* handle on the backing pack (root fs) */

/* Memory for the central directory, then for the manifest. Every pack has a
   packfs of its own that stays, so it is given back once read. */
static uint8_t *text_alloc(uint32_t size)
{
    int64_t m = size <= TEXT_MAX ? sys_mmap(0, (size + 4096ull) & ~4095ull) : -1;
    return m < 0 ? 0 : (uint8_t *)m;
}

static void text_free(uint8_t *p, uint32_t size)
{
    sys_munmap((uint64_t)p, (size + 4096ull) & ~4095ull);
}

/* A copy of a path that stays; 0 if there is no memory. */
static const char *keep(const char *s)
{
    static char *part;
    static size_t left;
    size_t n = strlen(s) + 1;
    if (n > left) {
        int64_t m = sys_mmap(0, POOL_PART);
        if (m < 0)
            return 0;
        part = (char *)m;
        left = POOL_PART;
    }
    memcpy(part, s, n);
    part += n;
    left -= n;
    return part - n;
}

static struct { struct fs_request rq; uint8_t data[FS_DATA_MAX]; } req;
static struct { struct fs_reply rp;  uint8_t data[FS_DATA_MAX]; } rep;

static void scopy(char *d, const char *s) { size_t n = strlen(s); memcpy(d, s, n + 1); }
static uint32_t rd16(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8); }
static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

/* The last path component (the name shown in a listing). */
static const char *base_name(const char *p)
{
    const char *s = p;
    for (const char *q = p; *q; q++)
        if (*q == '/')
            s = q + 1;
    return s;
}

/* Read `n` bytes from the pack at `off` into `buf`, in protocol-sized chunks. */
static int64_t back_read(uint64_t off, void *buf, uint32_t n)
{
    uint8_t *b = buf;
    uint32_t done = 0;
    while (done < n) {
        uint32_t chunk = n - done;
        if (chunk > FS_DATA_MAX)
            chunk = FS_DATA_MAX;
        int64_t r = fs_read((uint32_t)lapp, off + done, b + done, chunk);
        if (r < 0)
            return r;
        if (r == 0)
            break;
        done += (uint32_t)r;
    }
    return (int64_t)done;
}

static int find_node(const char *p)
{
    for (int i = 0; i < nnodes; i++)
        if (strcmp(nodes[i].path, p) == 0)
            return i;
    return -1;
}

static int add_node(const char *p, int is_dir, uint32_t size, uint64_t off)
{
    int e = find_node(p);
    if (e >= 0)
        return e;
    if (nnodes >= MAX_NODES || !(nodes[nnodes].path = keep(p)))
        return -1;
    nodes[nnodes].is_dir = (uint8_t)is_dir;
    nodes[nnodes].size = size;
    nodes[nnodes].data_off = off;
    nodes[nnodes].mode = is_dir ? 0555 : 0444;  /* until the manifest says */
    return nnodes++;
}

/* Add a file and every directory on the way to it. */
static int add_path(const char *path, uint32_t size, uint64_t off)
{
    char tmp[FS_PATH_MAX];
    scopy(tmp, path);
    for (int i = 0; tmp[i]; i++)
        if (tmp[i] == '/') {
            tmp[i] = '\0';
            if (add_node(tmp, 1, 0, 0) < 0)
                return -1;
            tmp[i] = '/';
        }
    return add_node(path, 0, size, off);
}

/* Each central header, and with it the entry's place in the pack. */
static int parse_entries(const uint8_t *cdbuf, uint32_t cd_size, uint32_t total)
{
    if (add_node("", 1, 0, 0) < 0)  /* the root directory, node 0 */
        return -10;

    uint32_t p = 0;
    for (uint32_t i = 0; i < total; i++) {
        if (p + 46 > cd_size || rd32(cdbuf + p) != 0x02014b50)
            return -6;
        uint32_t method = rd16(cdbuf + p + 10);
        uint32_t usize = rd32(cdbuf + p + 24);
        uint32_t nlen = rd16(cdbuf + p + 28);
        uint32_t elen = rd16(cdbuf + p + 30);
        uint32_t clen = rd16(cdbuf + p + 32);
        uint32_t lho = rd32(cdbuf + p + 42);
        if (method != 0)            /* read-on-demand needs stored entries */
            return -7;
        if (p + 46 + nlen > cd_size)
            return -8;
        char name[FS_PATH_MAX];
        uint32_t cn = nlen >= FS_PATH_MAX ? FS_PATH_MAX - 1 : nlen;
        memcpy(name, cdbuf + p + 46, cn);
        name[cn] = '\0';

        /* The data starts after the entry's LOCAL header, whose name/extra
           lengths can differ from the central ones -- so read it. */
        uint8_t lh[30];
        if (back_read(lho, lh, 30) != 30 || rd32(lh) != 0x04034b50)
            return -9;
        uint64_t data_off = (uint64_t)lho + 30 + rd16(lh + 26) + rd16(lh + 28);

        if (add_path(name, usize, data_off) < 0)
            return -10;             /* more than we serve: better none than some */
        p += 46 + nlen + elen + clen;
    }
    return 0;
}

/* Parse the zip: end-of-central-directory, then each central header. Packs
   carry no archive comment, so the EOCD is the last 22 bytes. */
static int parse_lapp(uint64_t filesize)
{
    if (filesize < 22)
        return -1;
    uint8_t eocd[22];
    if (back_read(filesize - 22, eocd, 22) != 22)
        return -2;
    if (rd32(eocd) != 0x06054b50)
        return -3;
    uint32_t total = rd16(eocd + 10);
    uint32_t cd_size = rd32(eocd + 12);
    uint32_t cd_off = rd32(eocd + 16);
    uint8_t *cdbuf = text_alloc(cd_size);
    if (!cdbuf)
        return -4;
    int r = back_read(cd_off, cdbuf, cd_size) != (int64_t)cd_size ? -5 : parse_entries(cdbuf, cd_size, total);
    text_free(cdbuf, cd_size);
    return r;
}

/* The first `needle` in `hay`, or 0 (the native library has no strstr). */
static const char *find_str(const char *hay, const char *needle)
{
    size_t n = strlen(needle);
    for (; *hay; hay++)
        if (memcmp(hay, needle, n) == 0)
            return hay;
    return 0;
}

/* Skip spaces; then expect `c`. Returns the position after it, or 0. */
static const char *expect(const char *p, char c)
{
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')
        p++;
    return *p == c ? p + 1 : 0;
}

/* Give each file the mode its manifest entry declares. The manifest is
   mkpack's, already checked as JSON at build time, so a plain scan does:
   each "path": "<p>" and the "mode": "<octal>" in the same {...} entry. */
static void apply_modes(void)
{
    int m = find_node("manifest.json");
    if (m < 0)
        return;
    uint32_t size = nodes[m].size;
    uint8_t *buf = text_alloc(size);
    if (!buf)
        return;
    if (back_read(nodes[m].data_off, buf, size) != (int64_t)size) {
        text_free(buf, size);
        return;
    }
    buf[size] = '\0';
    const char *text = (const char *)buf;
    for (const char *p = text; (p = find_str(p, "\"path\"")) != 0; ) {
        p += 6;
        const char *v = expect(p, ':');
        if (v) v = expect(v, '"');
        if (!v) continue;
        char path[FS_PATH_MAX];
        size_t n = 0;
        while (v[n] && v[n] != '"' && n < sizeof(path) - 1) { path[n] = v[n]; n++; }
        path[n] = '\0';
        const char *end = find_str(v, "}");           /* this entry's end */
        const char *mo = find_str(v, "\"mode\"");
        if (!end || !mo || mo > end) continue;
        mo = expect(mo + 6, ':');
        if (mo) mo = expect(mo, '"');
        if (!mo) continue;
        uint32_t mode = 0;
        while (*mo >= '0' && *mo <= '7') mode = mode * 8 + (uint32_t)(*mo++ - '0');
        int i = find_node(path);
        if (i >= 0 && !nodes[i].is_dir)
            nodes[i].mode = mode & 0555;            /* read-only, whatever it says */
    }
    text_free(buf, size);
}

static void fill_stat(int idx)
{
    rep.rp.inode = (uint32_t)(idx + 1);
    rep.rp.uid = 0;                 /* a pack is root's, read-only */
    rep.rp.gid = 0;
    rep.rp.size = nodes[idx].size;
    rep.rp.type = nodes[idx].is_dir ? FS_TYPE_DIR : FS_TYPE_FILE;
    rep.rp.mode = nodes[idx].mode;  /* from the manifest, never a write bit */
}

/* Copy the request's path and trim a leading / and any trailing /. */
static void get_path(char *out)
{
    size_t n = req.rq.length;
    if (n >= FS_PATH_MAX)
        n = FS_PATH_MAX - 1;
    const uint8_t *src = req.data;
    if (n > 0 && src[0] == '/') { src++; n--; }
    while (n > 0 && src[n - 1] == '/')
        n--;
    memcpy(out, src, n);
    out[n] = '\0';
}

/* Is node `c` a direct child of directory `d`? */
static int is_child(int d, int c)
{
    if (c == d)
        return 0;
    const char *dp = nodes[d].path, *np = nodes[c].path;
    size_t dl = strlen(dp);
    const char *rest;
    if (dl == 0) {
        rest = np;                  /* children of the root */
    } else {
        if (strlen(np) <= dl + 1 || memcmp(np, dp, dl) != 0 || np[dl] != '/')
            return 0;
        rest = np + dl + 1;
    }
    if (*rest == '\0')
        return 0;
    for (const char *q = rest; *q; q++)
        if (*q == '/')
            return 0;               /* a grandchild, not a child */
    return 1;
}

static uint64_t do_open(void)
{
    char path[FS_PATH_MAX];
    get_path(path);
    int idx = find_node(path);
    if (idx < 0) {
        rep.rp.status = (req.rq.flags & FS_CREATE) ? RAT_EPERM : RAT_ENOENT;
        return sizeof(rep.rp);
    }
    if (req.rq.flags & FS_WRITE_ACCESS) {
        rep.rp.status = RAT_EPERM;  /* a pack cannot be written */
        return sizeof(rep.rp);
    }
    rep.rp.status = 0;
    rep.rp.file = (uint32_t)(idx + 1);
    fill_stat(idx);
    return sizeof(rep.rp);
}

static uint64_t do_stat(void)
{
    char path[FS_PATH_MAX];
    get_path(path);
    int idx = find_node(path);
    if (idx < 0) {
        rep.rp.status = RAT_ENOENT;
        return sizeof(rep.rp);
    }
    rep.rp.status = 0;
    fill_stat(idx);
    return sizeof(rep.rp);
}

static uint64_t do_read(void)
{
    uint32_t h = req.rq.file;
    if (h < 1 || h > (uint32_t)nnodes || nodes[h - 1].is_dir) {
        rep.rp.status = RAT_EINVAL;
        return sizeof(rep.rp);
    }
    struct node *f = &nodes[h - 1];
    uint64_t off = req.rq.offset;
    uint32_t want = req.rq.length > FS_DATA_MAX ? FS_DATA_MAX : req.rq.length;
    uint32_t avail = off >= f->size ? 0 : (uint32_t)(f->size - off);
    uint32_t n = want < avail ? want : avail;
    if (n > 0) {
        int64_t r = back_read(f->data_off + off, rep.data, n);
        if (r < 0) {
            rep.rp.status = RAT_EIO;
            return sizeof(rep.rp);
        }
        n = (uint32_t)r;
    }
    rep.rp.status = (int64_t)n;
    return sizeof(rep.rp) + n;
}

static uint64_t do_list(void)
{
    uint32_t h = req.rq.file;
    if (h < 1 || h > (uint32_t)nnodes || !nodes[h - 1].is_dir) {
        rep.rp.status = RAT_ENOTDIR;
        return sizeof(rep.rp);
    }
    int dir = (int)h - 1;
    uint64_t start = req.rq.offset, k = 0;
    for (int c = 0; c < nnodes; c++) {
        if (!is_child(dir, c))
            continue;
        if (k == start) {
            rep.rp.status = (int64_t)start;
            fill_stat(c);
            const char *name = base_name(nodes[c].path);
            size_t nl = strlen(name);
            if (nl >= FS_NAME_MAX)
                nl = FS_NAME_MAX - 1;
            memset(rep.rp.name, 0, FS_NAME_MAX);
            memcpy(rep.rp.name, name, nl);
            return sizeof(rep.rp);
        }
        k++;
    }
    rep.rp.status = RAT_ENOENT;     /* past the last entry */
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
        if (req.rq.file < 1 || req.rq.file > (uint32_t)nnodes) {
            rep.rp.status = RAT_EINVAL;
            return sizeof(rep.rp);
        }
        rep.rp.status = 0;
        fill_stat((int)req.rq.file - 1);
        return sizeof(rep.rp);
    case FS_READ:
        return do_read();
    case FS_LIST:
        return do_list();
    case FS_STATFS:
        rep.rp.status = 0;
        rep.rp.file = 0;            /* total blocks (not tracked) */
        rep.rp.size = 0;            /* free blocks: none, it is read-only */
        rep.rp.block_size = FS_DATA_MAX;
        rep.rp.name[0] = '\0';     /* on no block device of its own */
        return sizeof(rep.rp);
    case FS_CLOSE:
    case FS_GRANT:
        rep.rp.status = 0;         /* handles are node indices: stateless */
        return sizeof(rep.rp);
    default:
        /* WRITE, APPEND, TRUNCATE, DELETE, MKDIR, CHMOD, CHOWN, RENAME,
           SYMLINK, READLINK, CHECK: read-only in shape. */
        rep.rp.status = RAT_EPERM;
        return sizeof(rep.rp);
    }
}

int main(uint64_t arg0, uint64_t arg1)
{
    uint64_t argc = arg0;
    char **argv = (char **)arg1;
    if (argc < 3 || !argv) {
        print("packfs: usage: packfs <pack-path> <name>\n");
        return 1;
    }
    const char *packpath = argv[1];
    const char *regname = argv[2];

    /* Register first: the mount table already names us, so resolving it while
       we open the pack must find us immediately, not wait for us. */
    if (sys_register(regname) < 0) {
        rat_printf("packfs: cannot register the name '%s'\n", regname);
        return 2;
    }

    struct fs_stat st;
    int64_t h = -1;
    for (int t = 0; t < 300 && h < 0; t++) {
        h = fs_open(packpath, FS_READ_ACCESS, 0, &st);
        if (h < 0)
            sys_sleep(10);
    }
    if (h < 0) {
        rat_printf("packfs: cannot open pack '%s' (%ld)\n", packpath, h);
        return 3;
    }
    lapp = h;

    int r = parse_lapp(st.size);
    if (r < 0) {
        rat_printf("packfs: '%s' is not a valid .lapp (code %d)\n", packpath, r);
        return 4;
    }
    apply_modes();
    rat_printf("packfs: serving '%s' as '%s' (%d nodes)\n", packpath, regname, nnodes);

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
