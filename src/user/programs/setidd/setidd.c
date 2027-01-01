/*
 * setidd - the set-user-ID helper (rat/setid.h). A boot module, run as
 * root: the kernel starts it after lockd.
 *
 * One request at a time, each answered at once: open the file as root,
 * check it, read it into a new shared memory object, grant that to the
 * caller read-only and register the kernel's set-ID grant, which holds
 * the object from then on, so our own mapping goes at once.
 */

#include "fs.h"
#include "rat.h"
#include <rat/setid.h>

#define S_ISUID 04000
#define S_ISGID 02000

static char path[FS_PATH_MAX];
static char real[FS_PATH_MAX];          /* path, links followed */

static size_t len_of(const char *s)
{
    size_t n = 0;
    while (s[n])
        n++;
    return n;
}

/* in made plain into out: absolute, without ".", ".." or symbolic links
   (each followed, 32 at most). 0, or a negative RAT_E*. So may_reach looks
   at the directories a link leads through, not only the path's text. */
static int64_t resolve(const char *in, char out[FS_PATH_MAX])
{
    static char rest[FS_PATH_MAX], next[FS_PATH_MAX], target[FS_PATH_MAX];
    size_t n = len_of(in);
    if (in[0] != '/' || n >= FS_PATH_MAX)
        return RAT_EINVAL;
    for (size_t i = 0; i <= n; i++)
        rest[i] = in[i];
    size_t olen = 0;                    /* out holds olen bytes: "" is / */
    out[0] = '\0';
    int links = 0;
    size_t at = 0;
    while (rest[at]) {
        while (rest[at] == '/')
            at++;
        size_t start = at;
        while (rest[at] && rest[at] != '/')
            at++;
        size_t clen = at - start;
        if (clen == 0 || (clen == 1 && rest[start] == '.'))
            continue;
        if (clen == 2 && rest[start] == '.' && rest[start + 1] == '.') {
            while (olen > 0 && out[olen - 1] != '/')
                olen--;
            if (olen > 0)
                olen--;                 /* the '/' before it */
            out[olen] = '\0';
            continue;
        }
        if (olen + 1 + clen >= FS_PATH_MAX)
            return RAT_ENAMETOOLONG;
        size_t was = olen;
        out[olen++] = '/';
        for (size_t i = 0; i < clen; i++)
            out[olen++] = rest[start + i];
        out[olen] = '\0';
        struct fs_stat st;
        int64_t r = fs_lstat(out, &st);
        if (r < 0)
            return r;
        if (st.type != FS_TYPE_SYMLINK)
            continue;
        if (++links > 32)
            return RAT_ELOOP;
        int64_t t = fs_readlink(out, target, sizeof target - 1);
        if (t <= 0)
            return t < 0 ? t : RAT_EINVAL;
        target[t] = '\0';
        /* What is left becomes the link's target, then the rest. */
        size_t tail = len_of(rest + at);
        if ((size_t)t + tail >= FS_PATH_MAX)
            return RAT_ENAMETOOLONG;
        size_t k = 0;
        for (int64_t i = 0; i < t; i++)
            next[k++] = target[i];
        for (size_t i = 0; i <= tail; i++)
            next[k++] = rest[at + i];
        for (size_t i = 0; i < k; i++)
            rest[i] = next[i];
        at = 0;
        olen = target[0] == '/' ? 0 : was;      /* absolute: from /; else from its folder */
        out[olen] = '\0';
    }
    if (olen == 0) {
        out[0] = '/';
        out[1] = '\0';
    }
    return 0;
}

/* May (uid, gid) execute a file of this owner, group and mode? Root may
   if any x bit is set. */
static int may_execute(uint32_t uid, uint32_t gid, const struct fs_stat *st)
{
    if (uid == RAT_ROOT_UID)
        return (st->mode & 0111) != 0;
    unsigned shift = uid == st->uid ? 6 : gid == st->gid ? 3 : 0;
    return (st->mode >> shift & 1) != 0;
}

/* May (uid, gid) search every directory on the way to path? We open the
   file as root, so we look for the caller: a set-user-ID program in a
   directory it cannot enter is not its to run, even asking us directly. */
static int may_reach(uint32_t uid, uint32_t gid, char *p)
{
    if (uid == RAT_ROOT_UID)
        return 1;
    for (char *s = p + 1; *s; s++) {
        if (*s != '/')
            continue;
        *s = '\0';
        struct fs_stat d;
        int ok = fs_stat(p, &d) == 0 && d.type == FS_TYPE_DIR &&
                 (d.mode >> (uid == d.uid ? 6 : gid == d.gid ? 3 : 0) & 1);
        *s = '/';
        if (!ok)
            return 0;
    }
    struct fs_stat root;
    return fs_stat("/", &root) == 0 && (root.mode >> (uid == root.uid ? 6 : gid == root.gid ? 3 : 0) & 1);
}

/* Read the open file into a new object; its id, or a negative RAT_E*. */
static int64_t image_of(uint32_t file, uint64_t size, uint64_t *address)
{
    struct rat_shm shm;
    int64_t r = sys_shm_create(size, &shm);
    if (r < 0)
        return r;
    for (uint64_t done = 0; done < size;) {
        int64_t n = fs_read(file, done, (char *)(uintptr_t)shm.address + done, size - done);
        if (n <= 0) {
            sys_shm_unmap(shm.address);
            return n < 0 ? n : RAT_EIO;
        }
        done += (uint64_t)n;
    }
    *address = shm.address;
    return (int64_t)shm.id;
}

static struct setid_reply serve(uint64_t client, uint32_t uid, uint32_t gid)
{
    struct setid_reply rp = { .status = RAT_EPERM };
    struct fs_stat root, st;
    if (path[0] != '/' || fs_stat("/", &root) < 0) {
        rp.status = RAT_EINVAL;
        return rp;
    }
    /* The caller must reach the file both ways: through the path it gave
       (the folders up to any link) and through where the links lead. */
    int64_t rr = resolve(path, real);
    if (rr < 0) {
        rp.status = rr;
        return rp;
    }
    int64_t file = fs_open(real, FS_READ_ACCESS, 0, &st);
    if (file < 0) {
        rp.status = file;
        return rp;
    }
    /* The handle's server, not the path's text: a link from / to a USB
       stick names a file on the stick. */
    if (st.type != FS_TYPE_FILE || !(st.mode & (S_ISUID | S_ISGID)) || st.volume != root.volume) {
        fs_close((uint32_t)file);
        return rp;                      /* RAT_EPERM: an ordinary program */
    }
    if (!may_execute(uid, gid, &st) || !may_reach(uid, gid, path) || !may_reach(uid, gid, real)) {
        fs_close((uint32_t)file);
        rp.status = RAT_EACCES;
        return rp;
    }
    if (st.size == 0 || st.size > RAT_SHM_MAX) {
        fs_close((uint32_t)file);
        rp.status = RAT_EINVAL;
        return rp;
    }
    uint64_t address = 0;
    int64_t id = image_of((uint32_t)file, st.size, &address);
    fs_close((uint32_t)file);
    if (id < 0) {
        rp.status = id;
        return rp;
    }
    struct rat_setid_grant g = { .pid = client, .shm = (uint64_t)id,
                                 .uid = (st.mode & S_ISUID) ? st.uid : RAT_NO_ID,
                                 .gid = (st.mode & S_ISGID) ? st.gid : RAT_NO_ID,
                                 .size = st.size };
    int64_t r = sys_shm_grant((uint64_t)id, client, 1);
    if (r == 0)
        r = sys_setid_grant(&g);
    sys_shm_unmap(address);             /* the kernel's grant holds it now */
    rp.status = r;
    rp.shm = (uint64_t)id;
    rp.size = st.size;
    return rp;
}

int main(void)
{
    if (sys_register(SETID_SERVICE) < 0) {
        print("setidd: cannot register as '" SETID_SERVICE "'\n");
        return 1;
    }
    print("set-user-ID helper ready\n");
    for (;;) {
        uint64_t len;
        uint32_t uid, gid;
        int64_t client = sys_accept_cred(path, sizeof(path) - 1, &len, 0, &uid, &gid);
        if (client < 0)
            continue;
        struct setid_reply rp;
        if (len == 0 || len >= sizeof(path)) {
            rp = (struct setid_reply){ .status = RAT_EINVAL };
        } else {
            path[len] = '\0';
            rp = serve((uint64_t)client, uid, gid);
        }
        sys_reply((uint64_t)client, &rp, sizeof(rp));
    }
}
