/*
 * pkg - install, remove and list application packs (.lapp files).
 *
 *   pkg list                 show the installed packs
 *   pkg install <file.lapp>  install a pack (needs root)
 *   pkg remove  <name>       uninstall a pack (needs root)
 *   pkg verify  <file.lapp>  check a pack, say who signed it
 *   pkg keys                 the keys packs may be signed with
 *
 * install and verify take --key <file.pub>: only that key will do, whatever
 * is in /etc/pkg/keys. The Software Center (in the DevKit) installs so: the
 * key of one source counts for its packs, and for no others.
 *
 * Install checks the pack first: every entry against its SHA256SUMS, every
 * entry listed there, and SHA256SUMS.minisig, a minisign signature of
 * SHA256SUMS by a key in /etc/pkg/keys whose trusted comment names this
 * pack ("leptos-pack <name> <version>"). A pack not signed by a trusted key
 * is refused; `pkg install --allow-untrusted` installs it with a warning.
 * docs/signing.md.
 *
 * pkg writes to its standard output and to the system log, where what was
 * installed stays on record. The exit code says why a pack was refused, for
 * appman and scripts (PKG_* below):
 *   0 done   1 error (no such file, not a pack, no root, ...)
 *   2 the contents do not match SHA256SUMS (changed, missing or extra)
 *   3 not signed   4 signed by a key not in /etc/pkg/keys
 *   5 the signature does not match (or is damaged)
 *   6 signed, but for another pack (trusted comment)
 *
 * It talks to the registry service, regd (<rat/reg.h>): install reads the
 * pack's manifest, copies the .lapp into /var/lib/pkg, and asks regd to record
 * it -- regd then starts a packfs and mounts it at /apps/<name>. Remove asks
 * regd to drop it (unmount + stop its packfs) and deletes the pack file.
 *
 * A daemon pack (type native-daemon or lua-daemon, docs/daemons.md) also
 * gets its service: install writes /etc/daemons/<name>.conf from the
 * manifest's "service" object (user, enable, restart, after) unless the
 * file is already there, and asks svcd to reload, which starts it if it is
 * enabled. Remove stops it first (the file goes, svcd reloads and stops
 * it), so it is not running from a pack that is being unmounted. A file
 * the administrator wrote (without pkg's first line) is left alone.
 *
 * A library pack ("type": "library", LP7) puts its lib/ files into /lib:
 * lib/libfoo.so.1.2.0 becomes /lib/libfoo.so.1.2.0, with a link from its
 * soname (/lib/libfoo.so.1 -> libfoo.so.1.2.0), and lib/lua/vec.so
 * /lib/lua/vec.so. Every path it made is listed in /var/lib/pkg/<name>.files:
 * the pack owns them. Install refuses to put a file where one is already,
 * unless this pack owns it (an upgrade): a system library or another pack's
 * is never replaced. Remove deletes them again, and refuses while an
 * installed pack needs one of them.
 *
 * A pack's "needs" (lib/needs.h) are checked by install: one whose library
 * is not in /lib (or is older than its "min") is refused, with which
 * library pack to install first.
 *
 *   7 a need is not met (install), or a library is needed (remove)
 *   8 a library pack would replace a file it does not own
 *
 * The pack is an ordinary zip; pkg reads just its manifest.json entry (stored,
 * so a plain read) and pulls the name/version/type out of it.
 */

#include <rat/reg.h>
#include <rat/svc.h>
#include "rat.h"
#include "cmdout.h"
#include "fs.h"
#include "sha256.h"
#include "minisig.h"
#include <monocypher.h>
#include "needs.h"
#include "errtext.h"

#define KEYS_DIR "/etc/pkg/keys"
enum { PKG_OK, PKG_ERROR, PKG_CONTENTS, PKG_UNSIGNED, PKG_UNTRUSTED_KEY, PKG_BAD_SIGNATURE, PKG_WRONG_PACK,
       PKG_NEEDS, PKG_CONFLICT };
#define IDX_MAX  1024               /* = mkpack's MAX_ENTRIES */
#define ENT_NAME 96

static uint8_t cdbuf[IDX_MAX * (46 + ENT_NAME)];
static char manifest[128 * 1024];
static uint8_t copybuf[FS_DATA_MAX];
static char sums[IDX_MAX * (64 + 3 + ENT_NAME)];    /* a line: hash, spaces, name */

/* An index of the pack's zip entries. */
static struct entry {
    char name[ENT_NAME];
    uint32_t size;
    uint64_t off;           /* where the entry's data starts in the file */
} idx[IDX_MAX];
static int nidx;

static uint32_t rd16(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8); }
static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static const char *find_sub(const char *hay, const char *needle)
{
    for (const char *p = hay; *p; p++) {
        size_t i = 0;
        while (p[i] && needle[i] && p[i] == needle[i])
            i++;
        if (!needle[i])
            return p;
    }
    return 0;
}

/* Pull a "key": "value" string field out of the (small, trusted) manifest. */
static int get_field(const char *buf, const char *key, char *out, size_t cap)
{
    char pat[40];
    rat_snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = find_sub(buf, pat);
    if (!p)
        return -1;
    p += strlen(pat);
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
        p++;
    if (*p++ != ':')
        return -1;
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
        p++;
    if (*p++ != '"')
        return -1;
    size_t i = 0;
    while (*p && *p != '"' && i < cap - 1)
        out[i++] = *p++;
    out[i] = '\0';
    return (int)i;
}

static int64_t bread(int64_t h, uint64_t off, void *buf, uint32_t n)
{
    uint8_t *b = buf;
    uint32_t done = 0;
    while (done < n) {
        uint32_t c = n - done > FS_DATA_MAX ? FS_DATA_MAX : n - done;
        int64_t r = fs_read((uint32_t)h, off + done, b + done, c);
        if (r < 0)
            return r;
        if (r == 0)
            break;
        done += (uint32_t)r;
    }
    return (int64_t)done;
}

/* Build an index of the pack's zip entries (name, size, data offset). */
static int parse_index(int64_t h, uint64_t fsize)
{
    nidx = 0;
    uint8_t eocd[22];
    if (fsize < 22 || bread(h, fsize - 22, eocd, 22) != 22 || rd32(eocd) != 0x06054b50)
        return -1;
    uint32_t total = rd16(eocd + 10), cdsz = rd32(eocd + 12), cdoff = rd32(eocd + 16);
    if (cdsz > sizeof(cdbuf) || bread(h, cdoff, cdbuf, cdsz) != (int64_t)cdsz)
        return -1;
    /* Every entry must be indexed, with its whole name, once: the checks
       below ("each entry is listed in SHA256SUMS") rely on it. */
    if (total > IDX_MAX)
        return -1;
    uint32_t p = 0;
    for (uint32_t i = 0; i < total; i++) {
        if (p + 46 > cdsz || rd32(cdbuf + p) != 0x02014b50)
            return -1;
        uint32_t usize = rd32(cdbuf + p + 24), nlen = rd16(cdbuf + p + 28);
        uint32_t elen = rd16(cdbuf + p + 30), clen = rd16(cdbuf + p + 32), lho = rd32(cdbuf + p + 42);
        if (p + 46 + nlen > cdsz || nlen == 0 || nlen >= ENT_NAME)
            return -1;
        uint8_t lh[30];
        if (bread(h, lho, lh, 30) != 30 || rd32(lh) != 0x04034b50)
            return -1;
        memcpy(idx[nidx].name, cdbuf + p + 46, nlen);
        idx[nidx].name[nlen] = '\0';
        if (strlen(idx[nidx].name) != nlen)
            return -1;                  /* a 0 byte inside a name */
        for (int j = 0; j < nidx; j++)
            if (strcmp(idx[j].name, idx[nidx].name) == 0)
                return -1;              /* the same name twice */
        idx[nidx].size = usize;
        idx[nidx].off = (uint64_t)lho + 30 + rd16(lh + 26) + rd16(lh + 28);
        nidx++;
        p += 46 + nlen + elen + clen;
    }
    return nidx;
}

static int find_entry(const char *name)
{
    for (int i = 0; i < nidx; i++)
        if (strcmp(idx[i].name, name) == 0)
            return i;
    return -1;
}

static int read_entry(int64_t h, int i, char *out, size_t cap)
{
    uint32_t n = idx[i].size < cap - 1 ? idx[i].size : (uint32_t)(cap - 1);
    if (bread(h, idx[i].off, out, n) != (int64_t)n)
        return -1;
    out[n] = '\0';
    return (int)n;
}

static void to_hex(const uint8_t *d, char out[65])
{
    static const char hx[] = "0123456789abcdef";
    for (int i = 0; i < 32; i++) {
        out[i * 2] = hx[d[i] >> 4];
        out[i * 2 + 1] = hx[d[i] & 15];
    }
    out[64] = '\0';
}

static int hash_entry(int64_t h, int i, char hex[65])
{
    struct sha256 s;
    sha256_init(&s);
    uint64_t done = 0, size = idx[i].size;
    while (done < size) {
        uint32_t c = size - done > sizeof(copybuf) ? sizeof(copybuf) : (uint32_t)(size - done);
        int64_t r = bread(h, idx[i].off + done, copybuf, c);
        if (r <= 0)
            return -1;
        sha256_update(&s, copybuf, (size_t)r);
        done += (uint64_t)r;
    }
    uint8_t out[SHA256_SIZE];
    sha256_final(&s, out);
    to_hex(out, hex);
    return 0;
}

/* ---- signatures ---- */

/* Who signed a pack, as far as check_signature could tell. */
enum { SIG_TRUSTED, SIG_UNSIGNED, SIG_UNKNOWN_KEY, SIG_BAD, SIG_WRONG_PACK, SIG_DAMAGED };
static struct {
    int status;
    char keyid[17];
    char keyfile[160];          /* the trusted key that matched */
    char trusted[200];          /* the signature's trusted comment */
} signer;
static char sigtext[2048];
static char keytext[1024];

/* --key: the one key that counts (NULL: those in /etc/pkg/keys). */
static const char *only_key;

/* A public key file: 1 and pub filled if it is the key with this id. */
static int key_file(const char *path, const uint8_t keyid[MINISIG_KEYID_SIZE], struct minisig_pub *pub)
{
    struct fs_stat st;
    int64_t k = fs_open(path, FS_READ_ACCESS, 0, &st);
    if (k < 0)
        return 0;
    int64_t n = bread(k, 0, keytext, st.size < sizeof(keytext) ? (uint32_t)st.size : sizeof(keytext) - 1);
    fs_close((uint32_t)k);
    if (n <= 0 || minisig_parse_pub(keytext, (size_t)n, pub) != MINISIG_OK ||
        memcmp(pub->keyid, keyid, MINISIG_KEYID_SIZE) != 0)
        return 0;
    rat_snprintf(signer.keyfile, sizeof(signer.keyfile), "%s", path);
    return 1;
}

/* The trusted key with this key id: 1 and pub filled, or 0. */
static int find_key(const uint8_t keyid[MINISIG_KEYID_SIZE], struct minisig_pub *pub)
{
    struct fs_stat st;
    if (only_key)
        return key_file(only_key, keyid, pub);
    int64_t d = fs_open(KEYS_DIR, FS_READ_ACCESS, 0, &st);
    if (d < 0)
        return 0;
    int found = 0;
    for (uint64_t i = 0; !found;) {
        char nm[FS_NAME_MAX];
        struct fs_stat es;
        int64_t r = fs_list((uint32_t)d, i, nm, &es);
        if (r < 0)
            break;
        i = (uint64_t)r + 1;
        size_t l = strlen(nm);
        if (es.type == FS_TYPE_DIR || l < 5 || strcmp(nm + l - 4, ".pub") != 0)
            continue;
        char path[160];
        rat_snprintf(path, sizeof(path), "%s/%s", KEYS_DIR, nm);
        found = key_file(path, keyid, pub);
    }
    fs_close((uint32_t)d);
    return found;
}

/* Check SHA256SUMS.minisig: a minisign signature of SHA256SUMS (n bytes,
   in sums[]) by a trusted key (find_key), its trusted comment naming this
   pack, "leptos-pack <name> <version>". Fills signer. */
static void check_signature(int64_t h, int sums_len, const char *name, const char *version)
{
    memset(&signer, 0, sizeof(signer));
    int i = find_entry("SHA256SUMS.minisig");
    if (i < 0) {
        signer.status = SIG_UNSIGNED;
        return;
    }
    struct minisig_sig sig;
    int n = read_entry(h, i, sigtext, sizeof(sigtext));
    if (n <= 0 || minisig_parse_sig(sigtext, (size_t)n, &sig) != MINISIG_OK) {
        signer.status = SIG_DAMAGED;
        return;
    }
    minisig_keyid_hex(sig.keyid, signer.keyid);
    size_t tl = sig.trusted_len < sizeof(signer.trusted) - 1 ? sig.trusted_len : sizeof(signer.trusted) - 1;
    memcpy(signer.trusted, sig.trusted, tl);
    signer.trusted[tl] = 0;

    struct minisig_pub pub;
    if (!find_key(sig.keyid, &pub)) {
        signer.status = SIG_UNKNOWN_KEY;
        return;
    }
    uint8_t hash[64];
    crypto_blake2b(hash, 64, (const uint8_t *)sums, (size_t)sums_len);
    if (minisig_verify(&pub, &sig, hash, sizeof(hash), 0) != MINISIG_OK) {
        signer.status = SIG_BAD;
        return;
    }
    char want[200];
    rat_snprintf(want, sizeof(want), "leptos-pack %s %s", name, version);
    signer.status = strcmp(signer.trusted, want) == 0 ? SIG_TRUSTED : SIG_WRONG_PACK;
}

/* One line saying who signed the pack, after `prefix` (one write, so the
   system log keeps it on one line). */
static void explain_signature(const char *prefix)
{
    switch (signer.status) {
    case SIG_TRUSTED:
        rat_printf("%ssigned by key %s (%s)\n", prefix, signer.keyid, signer.keyfile);
        break;
    case SIG_UNSIGNED:
        rat_printf("%snot signed (no SHA256SUMS.minisig)\n", prefix);
        break;
    case SIG_UNKNOWN_KEY:
        if (only_key)
            rat_printf("%ssigned by key %s, not by the one in %s\n", prefix, signer.keyid, only_key);
        else
            rat_printf("%ssigned by key %s, which is not trusted: no key in " KEYS_DIR " has that id\n", prefix,
                       signer.keyid);
        break;
    case SIG_BAD:
        rat_printf("%sthe signature by key %s does not match: the pack was changed after signing\n", prefix,
                   signer.keyid);
        break;
    case SIG_WRONG_PACK:
        rat_printf("%ssigned by key %s, but for another pack: \"%s\"\n", prefix, signer.keyid, signer.trusted);
        break;
    default:
        rat_printf("%sthe signature (SHA256SUMS.minisig) is damaged\n", prefix);
    }
}

/* The exit code for a pack refused for its signature (see the top). */
static int signature_exit(void)
{
    switch (signer.status) {
    case SIG_TRUSTED:     return PKG_OK;
    case SIG_UNSIGNED:    return PKG_UNSIGNED;
    case SIG_UNKNOWN_KEY: return PKG_UNTRUSTED_KEY;
    case SIG_WRONG_PACK:  return PKG_WRONG_PACK;
    default:              return PKG_BAD_SIGNATURE;
    }
}

/* The exit code for check_pack's result. */
static int check_exit(int verified)
{
    return verified == -2 ? PKG_CONTENTS : PKG_ERROR;
}

/* ---- checking a pack ---- */

/* Verify every entry against the pack's SHA256SUMS, and that every entry
   but SHA256SUMS and its signature is listed there. Returns the count of
   files checked, or < 0 (explained). *sums_len: SHA256SUMS's length. */
static int verify_pack(int64_t h, int *sums_len)
{
    int si = find_entry("SHA256SUMS");
    if (si < 0) {
        print("pkg: pack has no SHA256SUMS -- refusing to install\n");
        return -2;
    }
    int n = read_entry(h, si, sums, sizeof(sums));
    if (n <= 0 || (uint32_t)n != idx[si].size) {
        print("pkg: the pack's SHA256SUMS is unreadable\n");
        return -2;
    }
    *sums_len = n;
    static uint8_t listed[IDX_MAX];
    memset(listed, 0, sizeof(listed));
    int verified = 0;
    char *p = sums, *end = sums + n;
    while (p < end) {
        char *ls = p;
        while (p < end && *p != '\n')
            p++;
        char *le = p;
        if (p < end)
            p++;
        if (le - ls < 66)
            continue;
        char expect[65];
        memcpy(expect, ls, 64);
        expect[64] = '\0';
        char *np = ls + 64;
        while (np < le && *np == ' ')
            np++;
        char name[ENT_NAME];
        int nl = (int)(le - np);
        if (nl >= ENT_NAME)
            nl = ENT_NAME - 1;
        memcpy(name, np, nl);
        name[nl] = '\0';
        if (strcmp(name, "SHA256SUMS") == 0)
            continue;
        int ei = find_entry(name);
        if (ei < 0) {
            rat_printf("pkg: SHA256SUMS lists '%s', which is not in the pack\n", name);
            return -2;
        }
        char got[65];
        if (hash_entry(h, ei, got) < 0 || strcmp(got, expect) != 0) {
            rat_printf("pkg: checksum mismatch for '%s' -- refusing\n", name);
            return -2;
        }
        listed[ei] = 1;
        verified++;
    }
    for (int i = 0; i < nidx; i++)
        if (!listed[i] && strcmp(idx[i].name, "SHA256SUMS") != 0 && strcmp(idx[i].name, "SHA256SUMS.minisig") != 0) {
            rat_printf("pkg: '%s' is in the pack but not in its SHA256SUMS -- refusing\n", idx[i].name);
            return -2;
        }
    return verified;
}

/* Open a pack and check it: index, manifest, SHA256SUMS, signature.
   Fills manifest[], name/version/type and signer. Returns the count of
   files checked, or < 0 (explained). */
static int check_pack(const char *path, char *name, char *version, char *type)
{
    struct fs_stat st;
    int64_t h = fs_open(path, FS_READ_ACCESS, 0, &st);
    if (h < 0) {
        rat_printf("pkg: cannot open '%s': %s\n", path, rat_strerror(h));
        return -1;
    }
    int mi, sums_len = 0;
    if (parse_index(h, st.size) < 0 || (mi = find_entry("manifest.json")) < 0) {
        fs_close((uint32_t)h);
        rat_printf("pkg: '%s' is not a valid pack\n", path);
        return -1;
    }
    if (idx[mi].size >= sizeof(manifest) || read_entry(h, mi, manifest, sizeof(manifest)) < 0) {
        fs_close((uint32_t)h);
        rat_printf("pkg: the manifest of '%s' is too long, or cannot be read\n", path);
        return -1;
    }
    int verified = verify_pack(h, &sums_len);
    if (verified >= 0) {
        if (get_field(manifest, "name", name, REG_NAME_MAX) <= 0 ||
            get_field(manifest, "version", version, REG_VERSION_MAX) <= 0 ||
            get_field(manifest, "type", type, REG_TYPE_MAX) <= 0) {
            print("pkg: the manifest is missing name, version or type\n");
            verified = -1;
        } else {
            check_signature(h, sums_len, name, version);
        }
    }
    fs_close((uint32_t)h);
    return verified;
}

static int64_t copy_file(const char *src, const char *dst)
{
    struct fs_stat st;
    int64_t s = fs_open(src, FS_READ_ACCESS, 0, &st);
    if (s < 0)
        return s;
    int64_t d = fs_open(dst, FS_WRITE_ACCESS | FS_CREATE, 0644, NULL);
    if (d < 0) {
        fs_close((uint32_t)s);
        return d;
    }
    fs_truncate((uint32_t)d);
    int64_t err = 0;
    uint64_t off = 0;
    while (off < st.size) {
        uint32_t c = st.size - off > FS_DATA_MAX ? FS_DATA_MAX : (uint32_t)(st.size - off);
        int64_t r = fs_read((uint32_t)s, off, copybuf, c);
        if (r <= 0) { err = r < 0 ? r : RAT_EIO; break; }
        int64_t w = fs_write((uint32_t)d, off, copybuf, (size_t)r);
        if (w <= 0) { err = w < 0 ? w : RAT_EIO; break; }
        off += (uint64_t)w;
    }
    fs_close((uint32_t)s);
    fs_close((uint32_t)d);
    return err;
}

static int64_t regd_pid(void)
{
    int64_t r = -1;
    for (int i = 0; i < 1500 && r < 0; i++) {   /* 15 s: it answers once the packs are mounted */
        r = sys_lookup("regd");
        if (r < 0)
            sys_sleep(10);
    }
    return r;
}

/* s, then spaces up to width, one at least: the native printf has no
   field widths (%-12s). Into out; returns out. */
static const char *padded(char *out, size_t cap, const char *s, size_t width)
{
    size_t n = 0;
    for (; *s && n + 1 < cap; s++)
        out[n++] = *s;
    do
        out[n++] = ' ';
    while (n < width && n + 1 < cap);
    out[n] = '\0';
    return out;
}

static int cmd_list(int64_t regd)
{
    struct reg_request rq;
    struct reg_reply rp;
    int printed = 0;
    for (uint32_t i = 0;; i++) {
        memset(&rq, 0, sizeof(rq));
        rq.op = REG_LIST;
        rq.index = i;
        if (sys_call((uint64_t)regd, &rq, sizeof(rq), &rp, sizeof(rp)) < 0 || rp.status < 0)
            break;
        char a[40], b[40], c[40];
        rat_printf("%s%s%s%s\n", padded(a, sizeof a, rp.entry.name, 12),
                   padded(b, sizeof b, rp.entry.version, 9), padded(c, sizeof c, rp.entry.type, 12),
                   rp.entry.mount);
        printed++;
    }
    if (!printed)
        print("no packs installed\n");
    return 0;
}

/* ---- daemon packs: their file in /etc/daemons ---- */

#define SVC_MARK "# written by pkg install"

static int is_daemon(const char *type)
{
    return !strcmp(type, "native-daemon") || !strcmp(type, "lua-daemon");
}

static int64_t svcd_ask(uint32_t op, const char *name, struct svc_info *info)
{
    int64_t svcd = sys_lookup("svcd");
    if (svcd < 0)
        return svcd;
    struct svc_request rq;
    struct svc_reply rp;
    memset(&rq, 0, sizeof(rq));
    memset(&rp, 0, sizeof(rp));
    rq.op = op;
    rat_snprintf(rq.name, sizeof(rq.name), "%s", name ? name : "");
    int64_t r = sys_call((uint64_t)svcd, &rq, sizeof(rq), &rp, sizeof(rp));
    if (info)
        *info = rp.info;
    return r < 0 ? r : rp.status;
}

/* A word fit for the file: letters, digits, '-', '_', spaces (after). */
static int plain(const char *v, int spaces)
{
    for (; *v; v++)
        if (!((*v >= 'a' && *v <= 'z') || (*v >= '0' && *v <= '9') || *v == '-' || *v == '_' ||
              (spaces && *v == ' ')))
            return 0;
    return 1;
}

static int starts(const char *s, const char *prefix)
{
    while (*prefix)
        if (*s++ != *prefix++)
            return 0;
    return 1;
}

/* "key": true|false in obj: 1, 0, or dflt. */
static int get_bool(const char *obj, const char *key, int dflt)
{
    char pat[40];
    rat_snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = find_sub(obj, pat);
    if (!p)
        return dflt;
    p += strlen(pat);
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r' || *p == ':')
        p++;
    return starts(p, "true") ? 1 : starts(p, "false") ? 0 : dflt;
}

static void service_install(const char *name)
{
    char path[96], obj[512] = "";
    rat_snprintf(path, sizeof(path), "/etc/daemons/%s.conf", name);
    struct fs_stat st;
    if (fs_stat(path, &st) >= 0) {
        rat_printf("pkg: %s is kept (daemon restart %s runs the new version)\n", path, name);
        return;
    }
    /* the "service" object: up to its closing brace (it holds no other) */
    const char *o = find_sub(manifest, "\"service\"");
    if (o) {
        const char *b = o;
        while (*b && *b != '{' && *b != ',' && *b != '}')
            b++;
        size_t i = 0;
        if (*b == '{')
            while (*b && *b != '}' && i < sizeof(obj) - 1)
                obj[i++] = *b++;
        obj[i] = '\0';
    }
    char user[32] = "root", restart[16] = "on-failure", after[96] = "";
    get_field(obj, "user", user, sizeof(user));
    get_field(obj, "restart", restart, sizeof(restart));
    get_field(obj, "after", after, sizeof(after));
    int enable = get_bool(obj, "enable", 1);
    if (!plain(user, 0) || !user[0] || !plain(after, 1) ||
        (strcmp(restart, "no") && strcmp(restart, "on-failure") && strcmp(restart, "always"))) {
        rat_printf("pkg: the manifest's \"service\" is not usable: no %s written\n", path);
        return;
    }
    char text[512];
    int n = rat_snprintf(text, sizeof(text),
                         SVC_MARK " %s; pkg remove %s deletes it. Edit it freely: then it stays.\n"
                         "app = %s\nuser = %s\nenable = %s\nrestart = %s\n%s%s%s",
                         name, name, name, user, enable ? "yes" : "no", restart,
                         after[0] ? "after = " : "", after, after[0] ? "\n" : "");
    int64_t h = fs_open(path, FS_WRITE_ACCESS | FS_CREATE | FS_EXCL, 0644, NULL);
    if (h < 0 || fs_write((uint32_t)h, 0, text, (size_t)n) != n) {
        rat_printf("pkg: cannot write %s: %s\n", path, rat_strerror(h < 0 ? h : RAT_EIO));
        if (h >= 0)
            fs_close((uint32_t)h);
        return;
    }
    fs_close((uint32_t)h);
    int64_t r = svcd_ask(SVC_RELOAD, NULL, NULL);
    rat_printf("pkg: daemon %s in %s%s%s\n", name, path,
               r < 0 ? " (svcd is not running)" : enable ? ", started" : "",
               enable ? "" : " (enable = no: daemon start or enable it)");
}

/* Remove pkg's file and wait until svcd has stopped the daemon (and so
   dropped the service), for at most 15 s. */
static void service_remove(const char *name)
{
    char path[96], head[sizeof(SVC_MARK)];
    rat_snprintf(path, sizeof(path), "/etc/daemons/%s.conf", name);
    int64_t h = fs_open(path, FS_READ_ACCESS, 0, NULL);
    if (h < 0)
        return;
    int64_t got = fs_read((uint32_t)h, 0, head, sizeof(head) - 1);
    fs_close((uint32_t)h);
    head[got > 0 ? got : 0] = '\0';
    if (strcmp(head, SVC_MARK) != 0) {
        rat_printf("pkg: %s is not pkg's: kept (stop the daemon and remove it yourself)\n", path);
        svcd_ask(SVC_STOP, name, NULL);
    } else {
        fs_delete(path);
        svcd_ask(SVC_RELOAD, NULL, NULL);
    }
    for (int i = 0; i < 150; i++) {
        struct svc_info in;
        if (svcd_ask(SVC_STATUS, name, &in) < 0 ||     /* dropped (or no svcd) */
            in.state == SVC_STOPPED || in.state == SVC_FAILED)
            return;
        sys_sleep(100);
    }
    rat_printf("pkg: the service %s did not stop in time\n", name);
}

/* ---- library packs: their files in /lib ---- */

#define LIB_FILES_MAX 64
#define LIB_PATH_MAX  (ENT_NAME + 8)

/* What a library pack puts in /lib: each file (from pack entry `entry`)
   and each soname link (entry -1, target the file's name). */
static struct lib_file {
    char path[LIB_PATH_MAX];
    char target[ENT_NAME];
    int entry;
} lib_files[LIB_FILES_MAX];
static int nlib_files;

/* The paths a pack owns (its .files list), in one buffer. */
static char owned[LIB_FILES_MAX * LIB_PATH_MAX];
static int owned_len;

static void owned_path(char *out, size_t cap, const char *name)
{
    rat_snprintf(out, cap, "/var/lib/pkg/%s.files", name);
}

/* Read <name>.files into owned (one path a line); 0 lines if none. */
static int read_owned(const char *name)
{
    char path[64];
    owned_path(path, sizeof path, name);
    owned_len = 0;
    owned[0] = '\0';
    struct fs_stat st;
    int64_t h = fs_open(path, FS_READ_ACCESS, 0, &st);
    if (h < 0)
        return 0;
    uint32_t n = st.size < sizeof(owned) - 1 ? (uint32_t)st.size : (uint32_t)sizeof(owned) - 1;
    int64_t got = bread(h, 0, owned, n);
    fs_close((uint32_t)h);
    owned_len = got > 0 ? (int)got : 0;
    owned[owned_len] = '\0';
    return owned_len;
}

/* Is `path` a line of owned? */
static int is_owned(const char *path)
{
    size_t n = strlen(path);
    for (const char *p = owned; *p;) {
        const char *e = p;
        while (*e && *e != '\n')
            e++;
        if ((size_t)(e - p) == n && !memcmp(p, path, n))
            return 1;
        p = *e ? e + 1 : e;
    }
    return 0;
}

/* Delete every owned path (links and files). Folders made for them
   (/lib/lua) stay: one may be the system's, and an empty one is no harm. */
static void delete_owned(void)
{
    for (char *p = owned; *p;) {
        char *e = p;
        while (*e && *e != '\n')
            e++;
        char c = *e;
        *e = '\0';
        if (p[0] == '/')
            fs_delete(p);
        *e = c;
        p = c ? e + 1 : e;
    }
}

/* A path that exists, as a file, folder or link (dangling too). */
static int exists(const char *path)
{
    struct fs_stat st;
    int64_t h = fs_open(path, FS_READ_ACCESS, 0, &st);
    if (h >= 0) {
        fs_close((uint32_t)h);
        return 1;
    }
    char t[8];
    return fs_readlink(path, t, sizeof t) >= 0;
}

/* The DT_SONAME of the ELF shared object that is pack entry i (handle h),
   into out; 0 if it has none or is not one. */
static int entry_soname(int64_t h, int i, char *out, size_t cap)
{
    uint8_t eh[64], ph[56], dyn[16];
    uint64_t base = idx[i].off, size = idx[i].size;
    if (size < 64 || bread(h, base, eh, 64) != 64 || memcmp(eh, "\177ELF\2\1", 6))
        return 0;
    uint64_t phoff = 0, dynoff = ~0ull, dynsz = 0;
    for (int k = 0; k < 8; k++)
        phoff |= (uint64_t)eh[32 + k] << (8 * k);
    uint32_t phnum = rd16(eh + 56);
    if (rd16(eh + 54) != 56 || phnum > 64 || phoff > size || phnum * 56ull > size - phoff)
        return 0;
    struct { uint64_t off, va, sz; } loads[8];
    int nloads = 0;
    for (uint32_t k = 0; k < phnum; k++) {
        if (bread(h, base + phoff + k * 56ull, ph, 56) != 56)
            return 0;
        uint64_t off = 0, va = 0, fsz = 0;
        for (int b = 0; b < 8; b++) {
            off |= (uint64_t)ph[8 + b] << (8 * b);
            va |= (uint64_t)ph[16 + b] << (8 * b);
            fsz |= (uint64_t)ph[32 + b] << (8 * b);
        }
        if (rd32(ph) == 2) {
            dynoff = off;
            dynsz = fsz;
        } else if (rd32(ph) == 1 && nloads < 8) {
            loads[nloads].off = off;
            loads[nloads].va = va;
            loads[nloads++].sz = fsz;
        }
    }
    if (dynoff == ~0ull || dynoff > size || dynsz > size - dynoff)
        return 0;
    uint64_t strtab = ~0ull, soname = ~0ull;
    for (uint64_t o = 0; o + 16 <= dynsz; o += 16) {
        if (bread(h, base + dynoff + o, dyn, 16) != 16)
            return 0;
        uint64_t tag = 0, val = 0;
        for (int b = 0; b < 8; b++) {
            tag |= (uint64_t)dyn[b] << (8 * b);
            val |= (uint64_t)dyn[8 + b] << (8 * b);
        }
        if (tag == 0)
            break;
        if (tag == 5)
            strtab = val;
        if (tag == 14)
            soname = val;
    }
    if (strtab == ~0ull || soname == ~0ull)
        return 0;
    uint64_t str = ~0ull;
    for (int k = 0; k < nloads; k++)
        if (strtab >= loads[k].va && strtab - loads[k].va < loads[k].sz)
            str = loads[k].off + (strtab - loads[k].va);
    if (str == ~0ull || str + soname >= size)
        return 0;
    uint32_t n = size - (str + soname) < cap - 1 ? (uint32_t)(size - (str + soname)) : (uint32_t)(cap - 1);
    if (bread(h, base + str + soname, out, n) != (int64_t)n)
        return 0;
    out[n] = '\0';
    return out[0] != '\0';             /* (it ends at its own 0) */
}

static int has_slash(const char *s)
{
    for (; *s; s++)
        if (*s == '/')
            return 1;
    return 0;
}

/* A plain name in a pack: letters, digits, ._+- and /, no "..", no
   leading, trailing or doubled /. */
static int plain_name(const char *s)
{
    if (!s[0] || s[0] == '/')
        return 0;
    for (const char *p = s; *p; p++) {
        char c = *p;
        int ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                 c == '.' || c == '_' || c == '+' || c == '-' || c == '/';
        if (!ok || (c == '/' && (p[1] == '/' || !p[1])) || (c == '.' && p[1] == '.'))
            return 0;
    }
    return 1;
}

/* Plan what library pack `name` (its pack file open as h, indexed) puts in
   /lib, and check none of it would replace a file it does not own. 0, or
   the exit code. */
static int lib_plan(int64_t h, const char *name)
{
    nlib_files = 0;
    read_owned(name);
    for (int i = 0; i < nidx; i++) {
        const char *e = idx[i].name;
        if (memcmp(e, "lib/", 4) || !e[4])
            continue;
        if (!plain_name(e)) {
            rat_printf("pkg: the library pack has a file with a bad name: %s\n", e);
            return PKG_ERROR;
        }
        if (nlib_files + 2 > LIB_FILES_MAX) {
            print("pkg: the library pack has too many files\n");
            return PKG_ERROR;
        }
        struct lib_file *f = &lib_files[nlib_files++];
        rat_snprintf(f->path, sizeof f->path, "/%s", e);
        f->entry = i;
        f->target[0] = '\0';
        /* Its soname, if another name: a link to it, beside it. */
        char so[ENT_NAME];
        const char *base = e;
        for (const char *p = e; *p; p++)
            if (*p == '/')
                base = p + 1;
        if (entry_soname(h, i, so, sizeof so) && strcmp(so, base) && plain_name(so) && !has_slash(so)) {
            struct lib_file *l = &lib_files[nlib_files++];
            /* "/" + the entry's folder (lib/, lib/lua/) + the soname
               (the native printf has no %.*s) */
            size_t dl = (size_t)(base - e), sl = strlen(so);
            if (1 + dl + sl + 1 > sizeof l->path) {
                nlib_files--;
                continue;
            }
            l->path[0] = '/';
            memcpy(l->path + 1, e, dl);
            memcpy(l->path + 1 + dl, so, sl + 1);
            rat_snprintf(l->target, sizeof l->target, "%s", base);
            l->entry = -1;
            for (int k = 0; k < nlib_files - 1; k++)
                if (!strcmp(lib_files[k].path, l->path))
                    nlib_files--;       /* the pack has a file of that name itself */
        }
    }
    if (!nlib_files) {
        print("pkg: a library pack needs files in lib/\n");
        return PKG_ERROR;
    }
    int bad = 0;
    for (int k = 0; k < nlib_files; k++)
        if (exists(lib_files[k].path) && !is_owned(lib_files[k].path)) {
            rat_printf("pkg: %s is already there (the system's, or another pack's): "
                       "a library pack does not replace it\n", lib_files[k].path);
            bad = 1;
        }
    return bad ? PKG_CONFLICT : 0;
}

/* Is `path` one of the files the pack being installed brings? */
static int is_planned(const char *path)
{
    for (int k = 0; k < nlib_files; k++)
        if (!strcmp(lib_files[k].path, path))
            return 1;
    return 0;
}

/* Write <name>.files, whole or not at all: 0 or -1. */
static int put_owned(const char *name, const char *list, int len)
{
    char path[64], tmp[72];
    owned_path(path, sizeof path, name);
    rat_snprintf(tmp, sizeof tmp, "%s.new", path);
    int64_t d = fs_open(tmp, FS_WRITE_ACCESS | FS_CREATE, 0644, NULL);
    int bad = d < 0 || fs_truncate((uint32_t)d) < 0;
    for (int at = 0; at < len && !bad; ) {
        uint32_t c = len - at > FS_DATA_MAX ? FS_DATA_MAX : (uint32_t)(len - at);
        bad = fs_write((uint32_t)d, (uint64_t)at, list + at, c) != (int64_t)c;
        at += (int)c;
    }
    if (d >= 0)
        fs_close((uint32_t)d);
    if (!bad && fs_rename(tmp, path) >= 0)
        return 0;
    fs_delete(tmp);
    rat_printf("pkg: cannot write %s\n", path);
    return -1;
}

/* Put the planned files in /lib (the pack file at pack). The .files list
   comes first, with the old files and the new ones, so that whatever a cut
   leaves is the pack's: installing it again puts it right. Then each file,
   written beside its place and renamed, so a program finds the old library
   or the new one, whole. Last, what the pack does not bring any more goes,
   and the list says what is there. 0 or -1. */
static int lib_install(const char *pack, const char *name)
{
    struct fs_stat st;
    int64_t h = fs_open(pack, FS_READ_ACCESS, 0, &st);
    if (h < 0)
        return -1;
    static char list[2 * LIB_FILES_MAX * LIB_PATH_MAX];
    int len = 0, err = 0;
    for (int k = 0; k < nlib_files; k++)
        len += rat_snprintf(list + len, sizeof(list) - (size_t)len, "%s\n", lib_files[k].path);
    int planned = len;
    for (char *p = owned; *p;) {
        char *nl = p;
        while (*nl && *nl != '\n')
            nl++;
        char end = *nl;
        *nl = '\0';
        if (*p && !is_planned(p))
            len += rat_snprintf(list + len, sizeof(list) - (size_t)len, "%s\n", p);
        *nl = end;
        p = end ? nl + 1 : nl;
    }
    if (put_owned(name, list, len) < 0) {
        fs_close((uint32_t)h);
        return -1;
    }
    for (int k = 0; k < nlib_files && !err; k++) {
        struct lib_file *f = &lib_files[k];
        /* Its folders (lib/lua/...): made if missing. */
        for (char *p = f->path + 5; *p; p++)
            if (*p == '/') {
                *p = '\0';
                fs_mkdir(f->path, 0755);
                *p = '/';
            }
        char tmp[LIB_PATH_MAX + 8];
        rat_snprintf(tmp, sizeof tmp, "%s.new", f->path);
        fs_delete(tmp);                 /* a cut's */
        if (f->entry < 0) {
            err = fs_symlink(f->target, tmp) < 0;
        } else {
            int64_t d = fs_open(tmp, FS_WRITE_ACCESS | FS_CREATE, 0644, NULL);
            uint64_t off = 0, size = idx[f->entry].size;
            err = d < 0;
            while (off < size && !err) {
                uint32_t c = size - off > FS_DATA_MAX ? FS_DATA_MAX : (uint32_t)(size - off);
                if (bread(h, idx[f->entry].off + off, copybuf, c) != (int64_t)c ||
                    fs_write((uint32_t)d, off, copybuf, c) != (int64_t)c)
                    err = 1;
                off += c;
            }
            if (d >= 0)
                fs_close((uint32_t)d);
        }
        if (!err)
            err = fs_rename(tmp, f->path) < 0;
        if (err) {
            fs_delete(tmp);
            rat_printf("pkg: cannot write %s\n", f->path);
        }
    }
    fs_close((uint32_t)h);
    if (err)
        return -1;
    for (char *p = owned; *p;) {        /* an upgrade: what it had and has no more */
        char *nl = p;
        while (*nl && *nl != '\n')
            nl++;
        char end = *nl;
        *nl = '\0';
        if (*p && !is_planned(p))
            fs_delete(p);
        *nl = end;
        p = end ? nl + 1 : nl;
    }
    return put_owned(name, list, planned);
}

/* Install's check of the pack's "needs": 0, or PKG_NEEDS with why. A need
   the library pack itself provides (one of its own lib/ files) is met. */
static int check_needs(const char *name, int library)
{
    static struct need needs[NEEDS_MAX];
    int n = needs_parse(manifest, needs, NEEDS_MAX);
    if (n < 0) {
        print("pkg: the manifest's \"needs\" is not a list of libraries "
              "([{ \"lib\": \"libfoo.so.1\", \"min\": \"1.2\" }, ...])\n");
        return PKG_ERROR;
    }
    int bad = 0;
    for (int i = 0; i < n; i++) {
        char have[NEED_VERSION_MAX * 2], own[ENT_NAME];
        rat_snprintf(own, sizeof own, "lib/%s", needs[i].lib);
        if (library && find_entry(own) >= 0)
            continue;
        int r = need_check(&needs[i], have, sizeof have);
        if (r == NEED_MISSING)
            rat_printf("pkg: %s needs /lib/%s%s%s%s, which is not installed: install its library pack first\n",
                       name, needs[i].lib, needs[i].min[0] ? " (" : "", needs[i].min,
                       needs[i].min[0] ? " or later)" : "");
        else if (r == NEED_OLD)
            rat_printf("pkg: %s needs /lib/%s %s or later; the installed one is %s: "
                       "update its library pack first\n", name, needs[i].lib, needs[i].min,
                       have[0] ? have : "of no known release");
        bad |= r != NEED_MET;
    }
    return bad ? PKG_NEEDS : 0;
}

/* Remove's check: the installed packs (other than `name`) that need one of
   the paths owned lists -- for an upgrade, one that the new pack does not
   bring any more. Prints them; 1 if any. */
static int needed_by_others(int64_t regd, const char *name, int upgrade)
{
    struct reg_request rq;
    struct reg_reply rp;
    int found = 0;
    for (uint32_t i = 0;; i++) {
        memset(&rq, 0, sizeof(rq));
        rq.op = REG_LIST;
        rq.index = i;
        if (sys_call((uint64_t)regd, &rq, sizeof(rq), &rp, sizeof(rp)) < 0 || rp.status < 0)
            break;
        if (!strcmp(rp.entry.name, name))
            continue;
        char path[REG_PATH_MAX + 16];
        rat_snprintf(path, sizeof path, "%s/manifest.json", rp.entry.mount);
        struct fs_stat st;
        int64_t h = fs_open(path, FS_READ_ACCESS, 0, &st);
        if (h < 0)
            continue;
        uint32_t n = st.size < sizeof(manifest) - 1 ? (uint32_t)st.size : (uint32_t)sizeof(manifest) - 1;
        int64_t got = bread(h, 0, manifest, n);
        fs_close((uint32_t)h);
        manifest[got > 0 ? got : 0] = '\0';
        static struct need needs[NEEDS_MAX];
        int nn = needs_parse(manifest, needs, NEEDS_MAX);
        for (int k = 0; k < nn; k++) {
            char lp[NEED_LIB_MAX + 8];
            rat_snprintf(lp, sizeof lp, "/lib/%s", needs[k].lib);
            if (is_owned(lp) && !(upgrade && is_planned(lp))) {
                rat_printf("pkg: %s needs %s, which %s installed\n", rp.entry.name, lp, name);
                found = 1;
            }
        }
    }
    return found;
}

static int install_checked(int64_t regd, const char *path, const char *pack, const char *name,
                           const char *version, const char *type, int verified);

static int cmd_install(int64_t regd, const char *path, int allow_untrusted)
{
    char name[REG_NAME_MAX], version[REG_VERSION_MAX], type[REG_TYPE_MAX];
    int verified = check_pack(path, name, version, type);
    if (verified < 0)
        return check_exit(verified);    /* check_pack already explained */
    if (signer.status != SIG_TRUSTED) {
        explain_signature(allow_untrusted ? "pkg: warning: " : "pkg: ");
        if (!allow_untrusted) {
            print("pkg: refusing to install it (pkg install --allow-untrusted installs it anyway)\n");
            return signature_exit();
        }
        print("pkg: installing it anyway (--allow-untrusted)\n");
    }
    if (strlen(name) > 10) {
        print("pkg: pack names are limited to 10 characters\n");
        return 1;
    }
    for (const char *c = name; *c; c++)
        if (*c == '/') {
            print("pkg: a pack name may not contain '/'\n");
            return 1;
        }

    char pack[REG_PATH_MAX], copy[REG_PATH_MAX];
    rat_snprintf(pack, sizeof pack, "/var/lib/pkg/%s.lapp", name);
    if (!strcmp(path, pack))
        return install_checked(regd, path, pack, name, version, type, verified);

    /* The file may be a user's, who can change it at any time: what is
       installed is a copy only root can change, checked as that. */
    rat_snprintf(copy, sizeof copy, "/var/lib/pkg/%s.chk", name);
    int64_t cp = copy_file(path, copy);
    if (cp < 0) {
        fs_delete(copy);
        rat_printf("pkg: cannot copy the pack into place: %s\n", rat_strerror(cp));
        return 1;
    }
    char cname[REG_NAME_MAX];
    int trusted = signer.status == SIG_TRUSTED, r;
    verified = check_pack(copy, cname, version, type);
    if (verified < 0) {
        r = check_exit(verified);
    } else if (strcmp(cname, name) || (trusted && signer.status != SIG_TRUSTED)) {
        print("pkg: the file changed while it was read: not installed\n");
        r = 1;
    } else {
        r = install_checked(regd, copy, pack, name, version, type, verified);
    }
    fs_delete(copy);                    /* gone already if it was installed */
    return r;
}

/* The pack `path` has been checked: into place as `pack`, and on record. */
static int install_checked(int64_t regd, const char *path, const char *pack, const char *name,
                           const char *version, const char *type, int verified)
{
    int library = !strcmp(type, "library");
    int bad = check_needs(name, library);
    if (bad)
        return bad;
    if (library) {
        uint32_t uid, gid;
        sys_getcred(&uid, &gid);
        if (uid != 0) {
            print("pkg: install needs root\n");
            return 1;
        }
        struct fs_stat pst;
        int64_t ph = fs_open(path, FS_READ_ACCESS, 0, &pst);
        if (ph < 0)
            return 1;
        bad = parse_index(ph, pst.size) < 0 ? PKG_ERROR : lib_plan(ph, name);
        fs_close((uint32_t)ph);
        if (bad)
            return bad;
        if (needed_by_others(regd, name, 1)) {
            rat_printf("pkg: not installing %s %s: it has no longer what these packs need: "
                       "update or remove them first\n", name, version);
            return PKG_NEEDS;
        }
    }

    struct reg_request rq;
    struct reg_reply rp;
    memset(&rq, 0, sizeof(rq));
    rq.op = REG_RECORD;
    rat_snprintf(rq.entry.name, sizeof(rq.entry.name), "%s", name);
    rat_snprintf(rq.entry.version, sizeof(rq.entry.version), "%s", version);
    rat_snprintf(rq.entry.type, sizeof(rq.entry.type), "%s", type);
    rat_snprintf(rq.entry.mount, sizeof(rq.entry.mount), "/apps/%s", name);
    rat_snprintf(rq.entry.pack, sizeof(rq.entry.pack), "%s", pack);

    if (strcmp(path, rq.entry.pack) != 0) {
        int64_t cp = fs_rename(path, rq.entry.pack);
        if (cp < 0) {
            rat_printf("pkg: cannot put the pack into place: %s\n", rat_strerror(cp));
            return 1;
        }
    }

    if (sys_call((uint64_t)regd, &rq, sizeof(rq), &rp, sizeof(rp)) < 0 || rp.status < 0) {
        rat_printf("pkg: the registry refused '%s': %s%s\n", name, rat_strerror(rp.status),
                   rp.status == RAT_EPERM ? " -- install needs root" : "");
        return 1;
    }
    rat_printf("installed %s %s (%s) at /apps/%s [%d file(s) verified%s%s]\n",
               name, version, type, name, verified,
               signer.status == SIG_TRUSTED ? ", signed by " : ", NOT signed by a trusted key",
               signer.status == SIG_TRUSTED ? signer.keyid : "");
    if (library) {
        if (lib_install(rq.entry.pack, name) < 0) {
            rat_printf("pkg: %s's libraries are not all in /lib\n", name);
            return 1;
        }
        rat_printf("%s: %d file(s) and link(s) in /lib\n", name, nlib_files);
    }
    if (is_daemon(type))
        service_install(name);
    return 0;
}

/* pkg verify <file>: what install would check, without installing.
   Exit 0 only for a pack install would take. */
static int cmd_verify(const char *path)
{
    char name[REG_NAME_MAX], version[REG_VERSION_MAX], type[REG_TYPE_MAX];
    int verified = check_pack(path, name, version, type);
    if (verified < 0)
        return check_exit(verified);
    char title[64] = "";
    get_field(manifest, "title", title, sizeof(title));
    rat_printf("%s %s (%s)%s%s\n", name, version, type, title[0] ? ": " : "", title);
    rat_printf("%d file(s) match SHA256SUMS\n", verified);
    explain_signature("");
    if (signer.trusted[0])
        rat_printf("trusted comment: %s\n", signer.trusted);
    return signature_exit();
}

/* pkg keys: the keys packs may be signed with. */
static int cmd_keys(void)
{
    struct fs_stat st;
    int64_t d = fs_open(KEYS_DIR, FS_READ_ACCESS, 0, &st);
    if (d < 0) {
        print("no trusted keys (" KEYS_DIR " is missing)\n");
        return PKG_ERROR;
    }
    int printed = 0;
    for (uint64_t i = 0;;) {
        char nm[FS_NAME_MAX];
        struct fs_stat es;
        int64_t r = fs_list((uint32_t)d, i, nm, &es);
        if (r < 0)
            break;
        i = (uint64_t)r + 1;
        char path[160];
        rat_snprintf(path, sizeof(path), "%s/%s", KEYS_DIR, nm);
        int64_t k = fs_open(path, FS_READ_ACCESS, 0, &es);
        if (k < 0)
            continue;
        int64_t n = bread(k, 0, keytext, es.size < sizeof(keytext) ? (uint32_t)es.size : sizeof(keytext) - 1);
        fs_close((uint32_t)k);
        struct minisig_pub pub;
        if (n <= 0 || minisig_parse_pub(keytext, (size_t)n, &pub) != MINISIG_OK) {
            char q[24];
            rat_printf("%s %s (not a minisign public key: ignored)\n", padded(q, sizeof q, "?", 17), path);
            continue;
        }
        char hex[17];
        minisig_keyid_hex(pub.keyid, hex);
        rat_printf("%s  %s\n", hex, path);
        printed++;
    }
    fs_close((uint32_t)d);
    if (!printed) {
        print("no trusted keys\n");
        return PKG_ERROR;
    }
    return PKG_OK;
}

static int cmd_remove(int64_t regd, const char *name)
{
    struct reg_request rq;
    struct reg_reply rp;

    memset(&rq, 0, sizeof(rq));
    rq.op = REG_LOOKUP;
    rat_snprintf(rq.name, sizeof(rq.name), "%s", name);
    char pack[REG_PATH_MAX] = { 0 };
    int library = 0;
    if (sys_call((uint64_t)regd, &rq, sizeof(rq), &rp, sizeof(rp)) >= 0 && rp.status >= 0) {
        rat_snprintf(pack, sizeof(pack), "%s", rp.entry.pack);
        library = !strcmp(rp.entry.type, "library");
        if (library) {
            uint32_t uid, gid;
            sys_getcred(&uid, &gid);
            if (uid != 0) {
                print("pkg: remove needs root\n");
                return 1;
            }
            read_owned(name);
            if (needed_by_others(regd, name, 0)) {
                rat_printf("pkg: not removing %s: remove the packs that need it first\n", name);
                return PKG_NEEDS;
            }
        }
        if (is_daemon(rp.entry.type)) {
            uint32_t uid, gid;
            sys_getcred(&uid, &gid);
            if (uid != 0) {
                print("pkg: remove needs root\n");
                return 1;
            }
            service_remove(name);
        }
    }

    memset(&rq, 0, sizeof(rq));
    rq.op = REG_REMOVE;
    rat_snprintf(rq.name, sizeof(rq.name), "%s", name);
    if (sys_call((uint64_t)regd, &rq, sizeof(rq), &rp, sizeof(rp)) < 0 || rp.status < 0) {
        rat_printf("pkg: cannot remove '%s': %s%s\n", name, rat_strerror(rp.status),
                   rp.status == RAT_EPERM ? " -- remove needs root" : "");
        return 1;
    }
    if (pack[0])
        fs_delete(pack);            /* best effort: the pack file is gone now */
    if (library) {
        delete_owned();             /* (owned was read above) */
        char op[64];
        owned_path(op, sizeof op, name);
        fs_delete(op);
    }
    rat_printf("removed %s\n", name);
    return 0;
}

/* A pack's path from the command line: a relative one is from the working
   directory, which a POSIX parent (the shell) passes on as RAT_CWD
   (posix/posix.c), or leaves out when it is /. */
static const char *full_path(const char *path)
{
    static char full[FS_PATH_MAX];
    const char *cwd = "/";
    if (path[0] == '/')
        return path;
    for (char **e = rat_environ(); e && *e; e++) {
        static const char var[] = "RAT_CWD=";
        size_t i = 0;
        while (var[i] && (*e)[i] == var[i])
            i++;
        if (!var[i])
            cwd = *e + i;
    }
    if (cwd[0] != '/' || strlen(cwd) + 1 + strlen(path) >= sizeof full)
        return path;
    size_t n = strlen(cwd);
    memcpy(full, cwd, n);
    if (full[n - 1] != '/')
        full[n++] = '/';
    memcpy(full + n, path, strlen(path) + 1);
    return full;
}

int main(uint64_t arg0, uint64_t arg1)
{
    cmd_output(1);
    uint64_t argc = arg0;
    char **argv = (char **)arg1;
    static const char usage[] =
        "usage: pkg list | pkg install [--key <file.pub> | --allow-untrusted] <file.lapp>\n"
        "       pkg remove <name> | pkg verify [--key <file.pub>] <file.lapp> | pkg keys\n";
    if (argc < 2) {
        print(usage);
        return 1;
    }
    if (argc >= 5 && strcmp(argv[2], "--key") == 0) {
        static char key[FS_PATH_MAX];
        rat_snprintf(key, sizeof(key), "%s", full_path(argv[3]));
        only_key = key;
        argv[3] = argv[1];                  /* as if it had not been there */
        argv += 2;
        argc -= 2;
    }
    /* These two read files only: no registry needed. */
    if (strcmp(argv[1], "verify") == 0 && argc >= 3)
        return cmd_verify(full_path(argv[2]));
    if (strcmp(argv[1], "keys") == 0)
        return cmd_keys();
    int64_t regd = regd_pid();
    if (regd < 0) {
        print("pkg: the registry service (regd) is not running\n");
        return 1;
    }
    if (strcmp(argv[1], "list") == 0)
        return cmd_list(regd);
    if (strcmp(argv[1], "install") == 0 && argc >= 3) {
        int allow = !only_key && strcmp(argv[2], "--allow-untrusted") == 0;
        if (argc >= (uint64_t)(3 + allow))
            return cmd_install(regd, full_path(argv[2 + allow]), allow);
    }
    if (strcmp(argv[1], "remove") == 0 && argc >= 3)
        return cmd_remove(regd, argv[2]);
    print(usage);
    return 1;
}
