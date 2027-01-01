/*
 * regd - the application registry service.
 *
 * It remembers which packs are installed (see <rat/reg.h>), persisting the
 * list to /var/lib/pkg/registry, and it is their lifecycle manager: for each
 * installed pack it starts a packfs on the .lapp and mounts it at /apps/<name>.
 * It does this for every pack at boot, and again whenever root installs one
 * (REG_RECORD) or removes one (REG_REMOVE). The "pkg" tool is the usual client.
 *
 * regd runs as root (init starts it). It brings every pack up BEFORE it
 * registers the name "regd", so that whoever waits for "regd" to appear knows
 * the installed apps are already mounted.
 */

#include <rat/reg.h>
#include <rat/abi.h>
#include "rat.h"
#include "fs.h"

#define REGISTRY "/var/lib/pkg/registry"

static struct reg_entry table[REG_MAX];
static uint32_t ntable;
static uint64_t pids[REG_MAX];          /* the packfs pid serving each pack */
static uint32_t generation = 1;

/* The registry file: a line for each pack, at most what an entry holds. */
static char regbuf[REG_MAX * sizeof(struct reg_entry) + 256];

static struct reg_request request;
static struct reg_reply reply;

static void copyf(char *d, size_t cap, const char *s)
{
    size_t n = strlen(s);
    if (n > cap - 1)
        n = cap - 1;
    memcpy(d, s, n);
    d[n] = '\0';
}

/* The registered name a pack is served under: "pack.<name>". Must fit
   MOUNT_NAME_MAX (16), so the name part is capped at 10. */
static void make_srv(const char *name, char *out)
{
    memcpy(out, "pack.", 5);
    size_t n = strlen(name);
    if (n > 10)
        n = 10;
    memcpy(out + 5, name, n);
    out[5 + n] = '\0';
}

static int find_name(const char *name)
{
    for (uint32_t i = 0; i < ntable; i++)
        if (strcmp(table[i].name, name) == 0)
            return (int)i;
    return -1;
}

/* ---- parsing and persisting the registry file ------------------------- */

static void parse_registry(char *buf, size_t n)
{
    size_t i = 0;
    while (i < n) {
        size_t start = i;
        while (i < n && buf[i] != '\n')
            i++;
        size_t end = i;
        if (i < n)
            i++;                        /* step past the newline */
        buf[end] = '\0';                /* terminate the line */

        char *p = buf + start, *e = buf + end;
        while (p < e && (*p == ' ' || *p == '\t'))
            p++;
        if (p >= e || *p == '#')
            continue;                   /* blank or comment */

        char *tok[5];
        int nt = 0;
        while (p < e && nt < 5) {
            tok[nt++] = p;
            while (p < e && *p != ' ' && *p != '\t')
                p++;
            if (p < e)
                *p++ = '\0';
            while (p < e && (*p == ' ' || *p == '\t'))
                p++;
        }
        if (nt < 5 || ntable >= REG_MAX)
            continue;

        struct reg_entry *en = &table[ntable];
        memset(en, 0, sizeof(*en));
        copyf(en->name, sizeof(en->name), tok[0]);
        copyf(en->version, sizeof(en->version), tok[1]);
        copyf(en->type, sizeof(en->type), tok[2]);
        copyf(en->mount, sizeof(en->mount), tok[3]);
        copyf(en->pack, sizeof(en->pack), tok[4]);
        ntable++;
    }
}

static void load(void)
{
    struct fs_stat st;
    int64_t h = -1;
    for (int t = 0; t < 100 && h < 0; t++) {
        h = fs_open(REGISTRY, FS_READ_ACCESS, 0, &st);
        if (h < 0)
            sys_sleep(10);
    }
    if (h < 0) {
        rat_printf("regd: no registry file (%ld); starting empty\n", h);
        return;
    }
    uint64_t n = 0;
    while (n < st.size && n < sizeof(regbuf) - 1) {
        int64_t r = fs_read((uint32_t)h, n, regbuf + n, (sizeof(regbuf) - 1) - (size_t)n);
        if (r <= 0)
            break;
        n += (uint64_t)r;
    }
    fs_close((uint32_t)h);
    regbuf[n] = '\0';
    parse_registry(regbuf, (size_t)n);
}

static size_t appendf(char *buf, size_t len, size_t cap, const char *s)
{
    size_t n = strlen(s);
    if (len + n < cap)
        memcpy(buf + len, s, n);
    return len + n;
}

/* The registry is replaced whole: a power cut or a full disk leaves the old one. */
static int64_t save(void)
{
    size_t len = 0;
    len = appendf(regbuf, len, sizeof(regbuf),
                  "# Installed application packs -- managed by regd and pkg.\n"
                  "# <name> <version> <type> <mountpoint> <packfile>\n");
    for (uint32_t i = 0; i < ntable; i++) {
        len = appendf(regbuf, len, sizeof(regbuf), table[i].name);
        len = appendf(regbuf, len, sizeof(regbuf), " ");
        len = appendf(regbuf, len, sizeof(regbuf), table[i].version);
        len = appendf(regbuf, len, sizeof(regbuf), " ");
        len = appendf(regbuf, len, sizeof(regbuf), table[i].type);
        len = appendf(regbuf, len, sizeof(regbuf), " ");
        len = appendf(regbuf, len, sizeof(regbuf), table[i].mount);
        len = appendf(regbuf, len, sizeof(regbuf), " ");
        len = appendf(regbuf, len, sizeof(regbuf), table[i].pack);
        len = appendf(regbuf, len, sizeof(regbuf), "\n");
    }
    if (len >= sizeof(regbuf)) {
        print("regd: registry too large to save\n");
        return RAT_ENOSPC;
    }
    int64_t h = fs_open(REGISTRY ".new", FS_WRITE_ACCESS | FS_CREATE, 0644, NULL);
    if (h < 0) {
        rat_printf("regd: cannot write the registry (%ld)\n", h);
        return h;
    }
    int64_t err = fs_truncate((uint32_t)h);
    uint64_t off = 0;
    while (err >= 0 && off < len) {
        uint32_t chunk = len - off > FS_DATA_MAX ? FS_DATA_MAX : (uint32_t)(len - off);
        int64_t w = fs_write((uint32_t)h, off, regbuf + off, chunk);
        if (w <= 0)
            err = w < 0 ? w : RAT_EIO;
        else
            off += (uint64_t)w;
    }
    fs_close((uint32_t)h);
    if (err >= 0)
        err = fs_rename(REGISTRY ".new", REGISTRY);
    if (err < 0) {
        rat_printf("regd: cannot write the registry (%ld); the old one stays\n", err);
        fs_delete(REGISTRY ".new");
        return err;
    }
    return 0;
}

/* ---- bringing a pack up: packfs + mount ------------------------------- */

/* Read /sbin/packfs and spawn it as "packfs <pack> <srv>". Returns the pid. */
static int64_t spawn_packfs(const char *pack, const char *srv)
{
    struct fs_stat st;
    int64_t h = fs_open("/sbin/packfs", FS_READ_ACCESS, 0, &st);
    if (h < 0)
        return h;
    uint64_t size = (st.size + 4095) & ~4095ull;
    if (!size)
        size = 4096;
    int64_t image = sys_mmap(0, size);
    if (image < 0) {
        fs_close((uint32_t)h);
        return image;
    }
    int64_t err = 0;
    uint64_t done = 0;
    while (done < st.size) {
        int64_t n = fs_read((uint32_t)h, done, (char *)image + done, st.size - done);
        if (n <= 0) {
            err = n < 0 ? n : RAT_EIO;
            break;
        }
        done += (uint64_t)n;
    }
    fs_close((uint32_t)h);

    int64_t pid = err;
    if (!err) {
        char args[REG_PATH_MAX + REG_NAME_MAX + 16];
        size_t len = 0, n;
        n = strlen("packfs") + 1; memcpy(args + len, "packfs", n); len += n;
        n = strlen(pack) + 1;     memcpy(args + len, pack, n);     len += n;
        n = strlen(srv) + 1;      memcpy(args + len, srv, n);      len += n;
        char name[16];
        rat_snprintf(name, sizeof(name), "packfs");
        struct rat_spawn s = {
            .image = (uint64_t)image, .image_size = st.size, .name = (uint64_t)name,
            .args = (uint64_t)args, .args_size = len, .argc = 3,
        };
        pid = sys_spawn_full(&s);
        /* We stop a pack server with kill, never wait for it: detach it,
           else each one would hold one of our 16 child slots -- and there
           are more packs than that. */
        if (pid > 0)
            sys_detach((uint64_t)pid);
    }
    sys_munmap((uint64_t)image, size);
    return pid;
}

/* Whether the pack file is there. A pre-installed pack is a boot module
   (/proc/boot/<name>.lapp): on a system started without it (an installed
   disk the user left it off, mk/iso.mk) the entry stays in the registry,
   but nothing is mounted, so its /apps/<name> is simply absent. An error
   other than "no such file" (the filesystem not answering yet) is tried
   again for a second. */
static int pack_present(const char *path)
{
    int64_t h = RAT_ENOENT;
    for (int t = 0; t < 100; t++) {
        h = fs_open(path, FS_READ_ACCESS, 0, NULL);
        if (h >= 0 || h == RAT_ENOENT)
            break;
        sys_sleep(10);
    }
    if (h < 0)
        return 0;
    fs_close((uint32_t)h);
    return 1;
}

static int64_t bring_up(const struct reg_entry *e, int idx)
{
    char srv[REG_NAME_MAX + 8];
    make_srv(e->name, srv);
    if (!pack_present(e->pack)) {
        rat_printf("regd: '%s': no pack file %s; not mounted\n", e->name, e->pack);
        return RAT_ENOENT;
    }
    int64_t pid = spawn_packfs(e->pack, srv);
    if (pid < 0) {
        rat_printf("regd: cannot start packfs for '%s' (%ld)\n", e->name, pid);
        return pid;
    }
    pids[idx] = (uint64_t)pid;
    int64_t r = fs_mount(e->mount, srv);
    if (r < 0)
        rat_printf("regd: cannot mount '%s' at %s (%ld)\n", srv, e->mount, r);
    return r;
}

static void take_down(int idx)
{
    char srv[REG_NAME_MAX + 8];
    make_srv(table[idx].name, srv);
    fs_umount(table[idx].mount);
    if (pids[idx])
        sys_kill(pids[idx]);
}

/* ---- request handlers -------------------------------------------------- */

static int valid_entry(const struct reg_entry *e)
{
    if (!e->name[0] || !e->version[0] || !e->type[0])
        return 0;
    if (e->mount[0] != '/' || !e->pack[0])
        return 0;
    if (strlen(e->name) > 10)           /* "pack.<name>" must fit MOUNT_NAME_MAX */
        return 0;
    return 1;
}

static int64_t do_record(const struct reg_entry *e)
{
    if (!valid_entry(e))
        return RAT_EINVAL;
    int idx = find_name(e->name);
    if (idx >= 0) {
        take_down(idx);                 /* replacing: drop the old one first */
    } else {
        if (ntable >= REG_MAX)
            return RAT_ENOSPC;
        idx = (int)ntable++;
    }
    table[idx] = *e;
    pids[idx] = 0;
    int64_t saved = save();
    generation++;
    return bring_up(&table[idx], idx) < 0 ? RAT_EIO : saved;
}

static int64_t do_remove(const char *name)
{
    int idx = find_name(name);
    if (idx < 0)
        return RAT_ENOENT;
    take_down(idx);
    uint32_t last = --ntable;           /* swap with the last entry */
    table[idx] = table[last];
    pids[idx] = pids[last];
    memset(&table[last], 0, sizeof(table[last]));
    pids[last] = 0;
    int64_t saved = save();
    generation++;
    return saved;
}

static uint64_t handle(uint64_t len, uint32_t uid)
{
    memset(&reply, 0, sizeof(reply));
    if (len < sizeof(struct reg_request)) {
        reply.status = RAT_EINVAL;
        reply.count = ntable;
        reply.generation = generation;
        return sizeof(reply);
    }
    switch (request.op) {
    case REG_LIST:
        if (request.index >= ntable) {
            reply.status = RAT_ENOENT;
        } else {
            reply.entry = table[request.index];
            reply.status = (int64_t)request.index;
        }
        break;
    case REG_LOOKUP: {
        int idx = find_name(request.name);
        if (idx < 0) {
            reply.status = RAT_ENOENT;
        } else {
            reply.entry = table[idx];
            reply.status = 0;
        }
        break;
    }
    case REG_RECORD:
        reply.status = (uid == 0) ? do_record(&request.entry) : RAT_EPERM;
        break;
    case REG_REMOVE:
        reply.status = (uid == 0) ? do_remove(request.name) : RAT_EPERM;
        break;
    case REG_GEN:
        reply.status = (int64_t)generation;
        break;
    default:
        reply.status = RAT_EINVAL;
    }
    reply.count = ntable;
    reply.generation = generation;
    return sizeof(reply);
}

int main(uint64_t arg0, uint64_t arg1)
{
    (void)arg0;
    (void)arg1;

    load();
    uint32_t up = 0;
    for (uint32_t i = 0; i < ntable; i++)
        up += bring_up(&table[i], (int)i) >= 0;

    if (sys_register("regd") < 0) {
        print("regd: cannot register the name 'regd'\n");
        return 1;
    }
    rat_printf("regd: %u pack(s) installed, %u mounted\n", ntable, up);

    for (;;) {
        uint64_t len;
        uint32_t uid, gid;
        int64_t client = sys_accept_cred(&request, sizeof(request), &len, 0, &uid, &gid);
        if (client < 0)
            continue;
        uint64_t out = handle(len, uid);
        sys_reply((uint64_t)client, &reply, out);
    }
}
