/*
 * lpatch - applies system patches (.lpatch, docs/patching.md). Root only.
 *
 *   lpatch info <file> [--lang <ll>]   check it, then say what it is: "key:
 *                                      value" lines, the description last
 *   lpatch apply <file> [--force]      check everything, then apply it
 *   lpatch history                     the patches applied (and undone)
 *   lpatch rollback                    undo the last patch, from its backup
 *   lpatch recover                     finish what was cut off (init runs it
 *                                      at every boot, before anything else)
 *   lpatch keys [list]                 the keys patches may be signed with
 *   lpatch keys add <file.pub>
 *   lpatch keys remove <key id>
 *
 *   --root <dir>   work on the system tree at <dir> instead of / (its
 *                  /etc/os-release, /etc/patch/keys and /var/lib/patch):
 *                  for the tests, and for a system mounted elsewhere
 *   --key <file.pub>   info and apply: only this key will do, whatever is in
 *                  /etc/patch/keys (the Software Center: the system key of
 *                  the source that the patch comes from)
 *
 * Applying runs in four phases, and nothing on the system changes until
 * the fourth:
 *   1 check   the zip: mimetype first; every entry listed in SHA256SUMS
 *             with its hash; the signature by a key in /etc/patch/keys,
 *             its trusted comment "leptos-patch <id> <from> <to>" naming
 *             the manifest's; VERSION_ID is <from>; every file to replace
 *             or remove still has its old hash (else the list, refused
 *             unless --force); room for the staged files and backups
 *   2 stage   every new file out of the zip into /var/lib/patch/stage/<id>,
 *             its hash checked again
 *   3 back up what will be replaced or removed, and what each path was,
 *             to /var/lib/patch/backup/<id> (for rollback)
 *   4 commit  the journal /var/lib/patch/journal, then each file written
 *             beside its place and renamed over it, links, removals, the
 *             os-release lines, a line in the history; the journal and the
 *             stage go. Doing it twice does no harm: recovery runs it again.
 *
 * Rollback puts back what the backup recorded for each path (the file, the
 * link, or nothing), the os-release lines the patch changed, and records
 * it in the history; under the journal too ("rollback <id>"). Recovery
 * reads the journal: "<id>" finishes applying from the stage, "rollback
 * <id>" finishes undoing. If a patch cannot be finished, `rollback` undoes
 * the half of it that is there. --stop-after <n> (for the tests) stops after n
 * files, as a power cut would.
 *
 * Programs run from a copy in memory (posix_spawn reads the file whole),
 * so replacing one on disk does not disturb it running: the new one runs
 * from its next start, services from the next boot.
 *
 * Exit codes, for the System Update window (as pkg's for the App Manager):
 *   0 done   1 other   2 contents do not match SHA256SUMS   3 not signed
 *   4 signed by a key not trusted   5 bad signature
 *   6 signed for another patch (trusted comment)   7 the system is not the
 *   version the patch is from   8 files changed here   9 not root
 *   10 not enough room   11 the boot partition: none (from RAM or the
 *   ISO), not LeptOS's, or without the version the patch is from
 *
 * A patch with boot modules (the kernel among them) also writes the boot
 * partition, LEPTBOOT (partition 3 of the system's disk; lpatch serves and
 * mounts it while it runs, or --boot <dir> for the tests): /boot/<to>/ from
 * /boot/<from>/ and the patch's modules, grub.cfg with both, <to> the
 * default. Rollback makes <from> the only entry again.
 */
#include <dirent.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>

#include <spawn.h>
#include <fs.h>

#include "cJSON.h"
#include "install/install.h"
#include "minisig.h"
#include "miniz.h"
#include "monocypher.h"
#include "rat.h"
#include "sha256.h"

enum {
    E_OK = 0, E_OTHER = 1, E_CONTENTS = 2, E_UNSIGNED = 3, E_UNKNOWN_KEY = 4, E_BAD_SIG = 5,
    E_WRONG_PATCH = 6, E_VERSION = 7, E_CHANGED = 8, E_NOT_ROOT = 9, E_SPACE = 10, E_BOOT = 11,
};

#define MIMETYPE "application/x-leptos-patch"
#define MAX_SUMS 4096
#define PATHLEN  1024

static char root[PATHLEN] = "";             /* "" is / */
static int force;
static int stop_after = -1;                 /* --stop-after: the tests' power cut */
static char lang[16] = "";                  /* info --lang */
static int ops;

static int fail(int code, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fputs("lpatch: ", stderr);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
    return code;
}

/* A path into out: a path that does not fit stops lpatch (better than
   working on a cut-off one). */
static void pathf(char *out, size_t cap, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(out, cap, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= cap) {
        fprintf(stderr, "lpatch: a path is too long: %s...\n", out);
        exit(E_OTHER);
    }
}

/* A path of the system tree, under --root. */
static void at(char *out, const char *path)
{
    pathf(out, PATHLEN, "%s%s", root, path);
}

static void hex(const uint8_t *b, size_t n, char *out)
{
    for (size_t i = 0; i < n; i++)
        sprintf(out + 2 * i, "%02x", b[i]);
}

static void sha256_hex(const void *data, size_t len, char out[65])
{
    uint8_t h[SHA256_SIZE];
    sha256(data, len, h);
    hex(h, sizeof h, out);
}

/* A file's SHA-256, or 0 if it cannot be read. */
static int file_sha256(const char *path, char out[65])
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return 0;
    struct sha256 s;
    sha256_init(&s);
    static char buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0)
        sha256_update(&s, buf, n);
    int bad = ferror(f);                /* not its end: a disk error */
    fclose(f);
    if (bad)
        return 0;
    uint8_t h[SHA256_SIZE];
    sha256_final(&s, h);
    hex(h, sizeof h, out);
    return 1;
}

static char *read_text(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    size_t cap = 4096, n = 0;
    char *b = malloc(cap);
    size_t k;
    while (b && (k = fread(b + n, 1, cap - n - 1, f)) > 0) {
        n += k;
        if (cap - n - 1 == 0) {
            char *nb = realloc(b, cap *= 2);
            if (!nb) { free(b); b = NULL; }
            b = nb;
        }
    }
    int bad = ferror(f);                /* not its end: a disk error */
    fclose(f);
    if (bad) {
        free(b);
        b = NULL;
        errno = EIO;
    }
    if (!b)
        return NULL;
    b[n] = 0;
    if (len)
        *len = n;
    return b;
}

/* A directory there: made, or one already (a mount point, such as
   /mnt/LEPTBOOT, may answer mkdir with another error than EEXIST). */
static int have_dir(const char *p)
{
    struct stat st;
    return mkdir(p, 0755) == 0 || errno == EEXIST || (stat(p, &st) == 0 && S_ISDIR(st.st_mode));
}

static int mkdirs(const char *path, int include_last)
{
    char p[PATHLEN];
    pathf(p, sizeof p, "%s", path);
    for (char *s = p + 1; *s; s++) {
        if (*s != '/')
            continue;
        *s = 0;
        if (!have_dir(p))
            return -1;
        *s = '/';
    }
    if (include_last && !have_dir(p))
        return -1;
    return 0;
}

/* Write data to path, durably: path.new, fsync, rename. */
static int write_file(const char *path, const void *data, size_t len, int mode, int uid, int gid)
{
    char tmp[PATHLEN + 16];
    pathf(tmp, sizeof tmp, "%s.lpatch-new", path);
    if (mkdirs(path, 0) < 0)
        return -1;
    FILE *f = fopen(tmp, "wb");
    if (!f)
        return -1;
    int ok = fwrite(data, 1, len, f) == len && fflush(f) == 0 && fsync(fileno(f)) == 0;
    ok = (fclose(f) == 0) && ok;
    /* The owner first: giving a file away clears its setuid bit. */
    if (ok && uid >= 0)
        ok = chown(tmp, (uid_t)uid, (gid_t)gid) == 0;
    if (ok && mode >= 0)
        ok = chmod(tmp, (mode_t)mode) == 0;
    if (ok)
        ok = rename(tmp, path) == 0;
    if (!ok)
        unlink(tmp);
    return ok ? 0 : -1;
}

/* Copy a file. want: the SHA-256 it must have, or NULL: a copy that reads
   back wrong is not put in anything's place. got (or NULL): the hash. */
static int copy_sum(const char *from, const char *to, int mode, int uid, int gid, const char *want, char *got)
{
    size_t n;
    char *data = read_text(from, &n), sum[65];
    if (!data)
        return -1;
    sha256_hex(data, n, sum);
    int r = -1;
    if (want && strcmp(sum, want) != 0)
        fprintf(stderr, "lpatch: %s is damaged: not what it was when it was written\n", from);
    else
        r = write_file(to, data, n, mode, uid, gid);
    if (got)
        memcpy(got, sum, sizeof sum);
    free(data);
    return r;
}

static int copy_file(const char *from, const char *to, int mode, int uid, int gid)
{
    return copy_sum(from, to, mode, uid, gid, NULL, NULL);
}

/* rm -r */
static void remove_tree(const char *path)
{
    struct stat st;
    if (lstat(path, &st) != 0)
        return;
    if (S_ISDIR(st.st_mode)) {
        DIR *d = opendir(path);
        struct dirent *e;
        while (d && (e = readdir(d)) != NULL) {
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
                continue;
            char sub[PATHLEN];
            pathf(sub, sizeof sub, "%s/%s", path, e->d_name);
            remove_tree(sub);
        }
        if (d)
            closedir(d);
        rmdir(path);
    } else {
        unlink(path);
    }
}

/* ---- The patch file ------------------------------------------------------ */

struct sum {
    char name[512];
    char hash[65];
};

struct patch {
    FILE *f;
    mz_zip_archive zip;
    struct sum *sums;
    int nsums;
    cJSON *manifest;
    const char *id, *from, *to, *title;
    char signer[17], keyfile[PATHLEN];
    uint64_t bytes;                         /* the new files, unpacked */
    int nfiles, nboot;
};

static size_t zread(void *opaque, mz_uint64 ofs, void *buf, size_t n)
{
    FILE *f = opaque;
    if (fseek(f, (long)ofs, SEEK_SET) != 0)
        return 0;
    return fread(buf, 1, n, f);
}

static void *entry(struct patch *p, const char *name, size_t *len)
{
    int i = mz_zip_reader_locate_file(&p->zip, name, NULL, MZ_ZIP_FLAG_CASE_SENSITIVE);
    if (i < 0)
        return NULL;
    return mz_zip_reader_extract_to_heap(&p->zip, (mz_uint)i, len, 0);
}

static const char *sum_of(struct patch *p, const char *name)
{
    for (int i = 0; i < p->nsums; i++)
        if (!strcmp(p->sums[i].name, name))
            return p->sums[i].hash;
    return NULL;
}

static const char *str(const cJSON *o, const char *k)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsString(v) ? v->valuestring : NULL;
}

/* --key: the one key that counts; "": those in the keys directory. */
static char only_key[PATHLEN];

/* A public key file: 1 (pub and file filled) if it is the one with this id. */
static int key_file(const char *path, const uint8_t keyid[MINISIG_KEYID_SIZE], struct minisig_pub *pub, char *file)
{
    size_t n;
    char *text = read_text(path, &n);
    int found = text && minisig_parse_pub(text, n, pub) == MINISIG_OK && !memcmp(pub->keyid, keyid, MINISIG_KEYID_SIZE);
    if (found)
        pathf(file, PATHLEN, "%s", path);
    free(text);
    return found;
}

/* Which key signed it: the key in the keys directory with the signature's
   key id. 1 (pub filled), or 0. */
static int find_key(const char *dir, const uint8_t keyid[MINISIG_KEYID_SIZE], struct minisig_pub *pub, char *file)
{
    if (only_key[0])
        return key_file(only_key, keyid, pub, file);
    DIR *d = opendir(dir);
    if (!d)
        return 0;
    struct dirent *e;
    int found = 0;
    while (!found && (e = readdir(d)) != NULL) {
        size_t l = strlen(e->d_name);
        if (l < 5 || strcmp(e->d_name + l - 4, ".pub") != 0)
            continue;
        char path[PATHLEN];
        pathf(path, sizeof path, "%s/%s", dir, e->d_name);
        found = key_file(path, keyid, pub, file);
    }
    closedir(d);
    return found;
}

static void patch_close(struct patch *p)
{
    if (p->f) {
        mz_zip_reader_end(&p->zip);
        fclose(p->f);
    }
    cJSON_Delete(p->manifest);
    free(p->sums);
    memset(p, 0, sizeof *p);
}

/* Paths a patch may touch: absolute, plain, and not the users' files or
   lpatch's own state. */
static int path_ok(const char *path)
{
    static const char *const never[] = { "/home/", "/tmp/", "/trash/", "/var/lib/patch/", "/proc/", "/dev/",
                                         "/mnt/", "/apps/", NULL };
    size_t n = strlen(path);
    if (path[0] != '/' || n < 2 || n > 900 || path[n - 1] == '/' || strstr(path, "//") ||
        strstr(path, "/../") || strstr(path, "/./") || (n >= 3 && !strcmp(path + n - 3, "/..")))
        return 0;
    for (int i = 0; never[i]; i++)
        if (!strncmp(path, never[i], strlen(never[i])))
            return 0;
    return 1;
}

/* Open and check the file: everything in phase 1 that is about the patch
   itself (the system comes after). */
/* A boot module's name: a file name, short. */
static int name_ok(const char *n)
{
    return n[0] && n[0] != '.' && !strchr(n, '/') && strlen(n) < 32;
}

static int patch_open(struct patch *p, const char *path)
{
    memset(p, 0, sizeof *p);
    p->f = fopen(path, "rb");
    if (!p->f)
        return fail(E_OTHER, "cannot read %s", path);
    fseek(p->f, 0, SEEK_END);
    long size = ftell(p->f);
    p->zip.m_pRead = zread;
    p->zip.m_pIO_opaque = p->f;
    if (size <= 0 || !mz_zip_reader_init(&p->zip, (mz_uint64)size, 0)) {
        fclose(p->f);
        p->f = NULL;
        return fail(E_CONTENTS, "%s is not a zip", path);
    }

    /* mimetype first, stored. */
    mz_zip_archive_file_stat st;
    size_t n;
    char *mt = mz_zip_reader_get_num_files(&p->zip) > 0 && mz_zip_reader_file_stat(&p->zip, 0, &st) &&
               !strcmp(st.m_filename, "mimetype") && st.m_method == 0 ? entry(p, "mimetype", &n) : NULL;
    int mime_ok = mt && n == strlen(MIMETYPE) && !memcmp(mt, MIMETYPE, n);
    mz_free(mt);
    if (!mime_ok)
        return fail(E_CONTENTS, "%s is not a system patch (no mimetype " MIMETYPE " first)", path);

    /* SHA256SUMS: every other entry listed, with its hash. */
    char *sums = entry(p, "SHA256SUMS", &n);
    if (!sums)
        return fail(E_UNSIGNED, "the patch has no SHA256SUMS: not signed");
    size_t sums_len = n;
    char *s = malloc(n + 1);
    memcpy(s, sums, n);
    s[n] = 0;
    p->sums = calloc(MAX_SUMS, sizeof *p->sums);
    for (char *line = strtok(s, "\n"); line && p->nsums < MAX_SUMS; line = strtok(NULL, "\n")) {
        if (strlen(line) < 67 || line[64] != ' ' || line[65] != ' ')
            continue;
        memcpy(p->sums[p->nsums].hash, line, 64);
        snprintf(p->sums[p->nsums].name, sizeof p->sums[0].name, "%s", line + 66);
        p->nsums++;
    }
    free(s);
    int count = (int)mz_zip_reader_get_num_files(&p->zip);
    for (int i = 0; i < count; i++) {
        mz_zip_reader_file_stat(&p->zip, (mz_uint)i, &st);
        if (!strcmp(st.m_filename, "SHA256SUMS") || !strcmp(st.m_filename, "SHA256SUMS.minisig"))
            continue;
        const char *want = sum_of(p, st.m_filename);
        if (!want) {
            mz_free(sums);
            return fail(E_CONTENTS, "%s is in the patch but not in SHA256SUMS", st.m_filename);
        }
        size_t len;
        void *data = mz_zip_reader_extract_to_heap(&p->zip, (mz_uint)i, &len, 0);
        char got[65];
        if (data)
            sha256_hex(data, len, got);
        mz_free(data);
        if (!data || strcmp(got, want) != 0) {
            mz_free(sums);
            return fail(E_CONTENTS, "%s does not match SHA256SUMS", st.m_filename);
        }
    }
    for (int i = 0; i < p->nsums; i++)
        if (mz_zip_reader_locate_file(&p->zip, p->sums[i].name, NULL, MZ_ZIP_FLAG_CASE_SENSITIVE) < 0) {
            mz_free(sums);
            return fail(E_CONTENTS, "SHA256SUMS lists %s, which is not in the patch", p->sums[i].name);
        }

    /* The manifest: these very bytes are checked, for the file may have been
       written to since the loop above read them. */
    char *m = entry(p, "manifest.json", &n);
    const char *msum = sum_of(p, "manifest.json");
    char mgot[65] = "";
    if (m)
        sha256_hex(m, n, mgot);
    if (m && (!msum || strcmp(mgot, msum) != 0)) {
        mz_free(m);
        mz_free(sums);
        return fail(E_CONTENTS, "manifest.json does not match SHA256SUMS");
    }
    if (m) {
        char *t = malloc(n + 1);
        memcpy(t, m, n);
        t[n] = 0;
        p->manifest = cJSON_Parse(t);
        free(t);
    }
    mz_free(m);
    const cJSON *fmt = cJSON_GetObjectItemCaseSensitive(p->manifest, "format");
    p->id = str(p->manifest, "id");
    p->from = str(p->manifest, "from");
    p->to = str(p->manifest, "to");
    p->title = str(p->manifest, "title");
    if (!p->manifest || !cJSON_IsNumber(fmt) || fmt->valueint != 1 || !p->id || !p->from || !p->to) {
        mz_free(sums);
        return fail(E_CONTENTS, "the manifest is missing or not format 1 (id, from, to)");
    }
    if (!p->title)
        p->title = p->id;

    /* The signature. */
    char *sig_text = entry(p, "SHA256SUMS.minisig", &n);
    struct minisig_sig sig;
    if (!sig_text || minisig_parse_sig(sig_text, n, &sig) != MINISIG_OK) {
        mz_free(sig_text);
        mz_free(sums);
        return fail(E_UNSIGNED, "the patch is not signed (no SHA256SUMS.minisig)");
    }
    minisig_keyid_hex(sig.keyid, p->signer);
    char keys[PATHLEN];
    at(keys, "/etc/patch/keys");
    struct minisig_pub pub;
    if (!find_key(keys, sig.keyid, &pub, p->keyfile)) {
        mz_free(sig_text);
        mz_free(sums);
        if (only_key[0])
            return fail(E_UNKNOWN_KEY, "signed by key %s, not by the one in %s", p->signer, only_key);
        return fail(E_UNKNOWN_KEY, "signed by key %s, which is not trusted: no key in %s has that id", p->signer, keys);
    }
    uint8_t hash[64];
    crypto_blake2b(hash, sizeof hash, (const uint8_t *)sums, sums_len);
    int vr = minisig_verify(&pub, &sig, hash, sizeof hash, 0);
    char want[300], got[300];
    snprintf(want, sizeof want, "leptos-patch %s %s %s", p->id, p->from, p->to);
    size_t tl = sig.trusted_len < sizeof got - 1 ? sig.trusted_len : sizeof got - 1;
    memcpy(got, sig.trusted, tl);
    got[tl] = 0;
    mz_free(sig_text);
    mz_free(sums);
    if (vr != MINISIG_OK)
        return fail(E_BAD_SIG, "the signature by key %s does not match: %s", p->signer, minisig_error(vr));
    if (strcmp(want, got) != 0)
        return fail(E_WRONG_PATCH, "signed for another patch: \"%s\", not \"%s\"", got, want);

    /* Each file: a path it may touch, its new contents in the patch. */
    const cJSON *files = cJSON_GetObjectItemCaseSensitive(p->manifest, "files");
    const cJSON *e;
    cJSON_ArrayForEach(e, files) {
        const char *fp = str(e, "path"), *act = str(e, "action");
        if (!fp || !act || !path_ok(fp))
            return fail(E_CONTENTS, "the manifest names a path a patch may not touch: %s", fp ? fp : "(none)");
        if (!strcmp(act, "add") || !strcmp(act, "replace")) {
            char name[PATHLEN + 8];
            pathf(name, sizeof name, "files%s", fp);
            const char *h = sum_of(p, name), *mh = str(e, "sha256");
            if (!h || !mh || strcmp(h, mh) != 0)
                return fail(E_CONTENTS, "%s: its contents are not in the patch, or not those the manifest names", fp);
            const cJSON *sz = cJSON_GetObjectItemCaseSensitive(e, "size");
            if (cJSON_IsNumber(sz))
                p->bytes += (uint64_t)sz->valuedouble;
        } else if (!strcmp(act, "link")) {
            if (!str(e, "target"))
                return fail(E_CONTENTS, "%s: a link with no target", fp);
        } else if (strcmp(act, "remove") != 0) {
            return fail(E_CONTENTS, "%s: an action lpatch does not know: %s", fp, act);
        }
        p->nfiles++;
    }
    cJSON_ArrayForEach(e, cJSON_GetObjectItemCaseSensitive(p->manifest, "boot")) {
        const char *m = str(e, "module"), *act = str(e, "action");
        if (!m || !act || !name_ok(m))
            return fail(E_CONTENTS, "the manifest names a boot module lpatch cannot take: %s", m ? m : "(none)");
        if (!strcmp(act, "add") || !strcmp(act, "replace")) {
            char name[PATHLEN];
            pathf(name, sizeof name, "boot/%s", m);
            const char *h = sum_of(p, name), *mh = str(e, "sha256");
            if (!h || !mh || strcmp(h, mh) != 0)
                return fail(E_CONTENTS, "boot module %s: its contents are not in the patch, or not those the manifest names", m);
        } else if (strcmp(act, "remove") != 0) {
            return fail(E_CONTENTS, "boot module %s: an action lpatch does not know: %s", m, act);
        }
        p->nboot++;
    }
    return E_OK;
}

/* ---- The system ---------------------------------------------------------- */

/* VERSION_ID from the tree's /etc/os-release. */
static int system_version(char *out, size_t cap)
{
    char path[PATHLEN];
    at(path, "/etc/os-release");
    char *t = read_text(path, NULL);
    if (!t)
        return 0;
    int found = 0;
    for (char *line = strtok(t, "\n"); line; line = strtok(NULL, "\n")) {
        if (strncmp(line, "VERSION_ID=", 11) != 0)
            continue;
        char *v = line + 11;
        size_t n = strlen(v);
        if (n && v[n - 1] == '\r') v[--n] = 0;
        if (n >= 2 && v[0] == '"' && v[n - 1] == '"') { v[n - 1] = 0; v++; }
        snprintf(out, cap, "%s", v);
        found = 1;
    }
    free(t);
    return found;
}

/* The os-release lines the patch names, rewritten in place (quoted as they
   were, or when the value has a space); the others kept; new keys added. */
static int write_os_release(const cJSON *changes)
{
    char path[PATHLEN];
    at(path, "/etc/os-release");
    char *t = read_text(path, NULL);
    if (!t)
        return -1;
    size_t cap = strlen(t) + 4096, n = 0;
    char *out = malloc(cap);
    int done[64] = { 0 };
    char *save = t;
    for (char *line = t; line && *line;) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = 0;
        int k = 0, replaced = 0;
        const cJSON *c;
        cJSON_ArrayForEach(c, changes) {
            size_t kl = strlen(c->string);
            if (k < 64 && line[0] != '#' && !strncmp(line, c->string, kl) && line[kl] == '=' && cJSON_IsString(c)) {
                int quoted = line[kl + 1] == '"' || strchr(c->valuestring, ' ') != NULL;
                n += (size_t)snprintf(out + n, cap - n, quoted ? "%s=\"%s\"\n" : "%s=%s\n", c->string, c->valuestring);
                done[k] = replaced = 1;
            }
            k++;
        }
        if (!replaced)
            n += (size_t)snprintf(out + n, cap - n, "%s\n", line);
        line = nl ? nl + 1 : NULL;
    }
    int k = 0;
    const cJSON *c;
    cJSON_ArrayForEach(c, changes) {
        if (k < 64 && !done[k] && cJSON_IsString(c))
            n += (size_t)snprintf(out + n, cap - n, strchr(c->valuestring, ' ') ? "%s=\"%s\"\n" : "%s=%s\n",
                                  c->string, c->valuestring);
        k++;
    }
    free(save);
    struct stat st;
    int mode = stat(path, &st) == 0 ? (int)(st.st_mode & 07777) : 0644;
    int r = write_file(path, out, n, mode, 0, 0);
    free(out);
    return r;
}

static void state_path(char *out, const char *rest)
{
    char s[PATHLEN];
    pathf(s, sizeof s, "/var/lib/patch%s", rest);
    at(out, s);
}

/* One file done: the tests' power cut comes here. */
static void op_done(void)
{
    if (stop_after >= 0 && ++ops >= stop_after) {
        fprintf(stderr, "lpatch: stopped after %d files (--stop-after, a test): lpatch recover finishes it\n", ops);
        exit(E_OTHER);
    }
}

/* The history: "<date> <id> <from> <to> <title>" for a patch applied,
   "<date> undo <id> <to> <from>" for one undone. A line is added only if
   the last one is not the same already (recovery may come by twice). */
static void history_add(const char *body)
{
    char hist[PATHLEN];
    state_path(hist, "/history");
    char *old = read_text(hist, NULL);
    size_t ol = old ? strlen(old) : 0;
    const char *last = old ? old + ol : NULL;
    if (last && last > old && last[-1] == '\n') last--;
    while (last && last > old && last[-1] != '\n') last--;
    const char *sp = last ? strchr(last, ' ') : NULL;
    size_t bl = strlen(body);
    if (!(sp && !strncmp(sp + 1, body, bl) && sp[1 + bl] == '\n')) {
        time_t now = time(NULL);
        char date[32];
        strftime(date, sizeof date, "%Y-%m-%dT%H:%M:%SZ", gmtime(&now));
        size_t cap = ol + bl + 64;
        char *t = malloc(cap);
        memcpy(t, old ? old : "", ol);
        snprintf(t + ol, cap - ol, "%s %s\n", date, body);
        mkdirs(hist, 0);
        write_file(hist, t, strlen(t), 0644, 0, 0);
        free(t);
    }
    free(old);
}

/* The last patch applied and not undone: its id, or 0. */
static int last_applied(char *id, size_t cap)
{
    char hist[PATHLEN];
    state_path(hist, "/history");
    char *t = read_text(hist, NULL);
    char stack[32][64];
    int n = 0;
    for (char *line = t ? strtok(t, "\n") : NULL; line; line = strtok(NULL, "\n")) {
        char date[40], a[64], b[64];
        if (sscanf(line, "%39s %63s %63s", date, a, b) < 2)
            continue;
        if (!strcmp(a, "undo")) {
            if (n > 0) n--;
        } else if (n < 32) {
            snprintf(stack[n++], sizeof stack[0], "%s", a);
        } else {
            memmove(stack[0], stack[1], sizeof stack[0] * 31);
            snprintf(stack[31], sizeof stack[0], "%s", a);
        }
    }
    free(t);
    if (n == 0)
        return 0;
    snprintf(id, cap, "%s", stack[n - 1]);
    return 1;
}

/* ---- The boot partition (LEPTBOOT) --------------------------------------- */
/*
 * Each version in /boot/<version>/ (its modules, named as the kernel names
 * them, and "modules": their names in order, written last). A disk from
 * before has them straight in /boot (the flat layout); its first patch with
 * boot modules moves them into /boot/<from>/. grub.cfg gets two entries:
 * <to>, the default, and <from> "(previous)"; anything else goes.
 * install.c writes grub.cfg (inst_grub_cfg_versions), as for leptinstall.
 */
#define MAX_MODS   96
#define BOOT_DEV   "lpatchbootdev"
#define BOOT_FS    "lpatchboot"

static char bootdir[PATHLEN] = "";          /* --boot, or where LEPTBOOT is mounted */
static int boot_given;                      /* --boot <dir> (the tests) */
static int64_t boot_dp = -1, boot_fs = -1;  /* our diskpart and ext2fs */

struct bset {
    char dir[96];                           /* "/boot/2027.1", or "/boot" (flat) */
    char names[MAX_MODS][32];
    int n;
};

/* kernel.elf (a release's file name) -> kernel (the kernel's name for it) */
static void modname(const char *file, char out[32])
{
    snprintf(out, 32, "%s", file);
    char *dot = strrchr(out, '.');
    if (dot && dot != out)
        *dot = 0;
}

static void boot_at(char *out, const char *rest)
{
    pathf(out, PATHLEN, "%s%s", bootdir, rest);
}

static void boot_close(void)
{
    if (boot_fs >= 0) {
        sys_sleep(2600);                    /* ext2fs marks its volume clean after 2 s */
        if (bootdir[0])
            fs_umount(bootdir);
        sys_kill((uint64_t)boot_fs);
        sys_wait((uint64_t)boot_fs);
    }
    if (boot_dp >= 0) {
        sys_kill((uint64_t)boot_dp);
        sys_wait((uint64_t)boot_dp);
    }
    boot_fs = boot_dp = -1;
}

static int64_t spawn(char *const argv[])
{
    pid_t pid;
    return posix_spawn(&pid, argv[0], NULL, NULL, argv, NULL) == 0 ? (int64_t)pid : -1;
}

/* The boot partition, ready at bootdir: --boot's directory, or this disk's
   partition 3 served and mounted (until lpatch ends). */
static int boot_open(void)
{
    if (bootdir[0])
        return E_OK;
    if (boot_given)
        return E_OK;
    if (root[0])
        return fail(E_BOOT, "with --root, the boot partition is --boot <dir>");
    char *cmd = read_text("/proc/boot/cmdline", NULL);
    int disk = cmd && strstr(cmd, "root=") && !strstr(cmd, "root=ram");
    free(cmd);
    if (!disk)
        return fail(E_BOOT, "this system does not start from a disk (from RAM, or the ISO): no boot partition to patch");
    if (sys_lookup(BOOT_DEV) >= 0)
        return fail(E_BOOT, "another lpatch is using the boot partition");
    char *dpa[] = { "/sbin/diskpart", "disk", "3", BOOT_DEV, NULL };
    boot_dp = spawn(dpa);
    for (int i = 0; boot_dp >= 0 && i < 300 && sys_lookup(BOOT_DEV) < 0; i++)
        sys_sleep(10);
    if (sys_lookup(BOOT_DEV) < 0) {
        boot_close();
        return fail(E_BOOT, "cannot serve the boot partition (partition 3 of this disk)");
    }
    /* Put right first what a power cut left (nothing to do if it is clean):
       writing on a volume with wrong bitmaps could give a kernel's blocks
       away. */
    char *cka[] = { "/sbin/fsck.ext2", "-p", BOOT_DEV, NULL };
    int64_t ck = spawn(cka), code = ck < 0 ? -1 : sys_wait((uint64_t)ck);
    if (code != 0 && code != 1) {
        boot_close();
        return fail(E_BOOT, "the boot partition is damaged (fsck.ext2: %d)", (int)code);
    }
    char *fsa[] = { "/sbin/ext2fs", BOOT_DEV, BOOT_FS, NULL };
    boot_fs = spawn(fsa);
    atexit(boot_close);
    static struct mount_entry m[MOUNT_MAX];
    for (int i = 0; boot_fs >= 0 && i < 300 && !bootdir[0]; i++) {
        int64_t n = fs_mount_list(m, MOUNT_MAX);
        for (int64_t k = 0; k < n; k++)
            if (!strcmp(m[k].server, BOOT_FS))
                pathf(bootdir, sizeof bootdir, "%s", m[k].at);
        if (!bootdir[0])
            sys_sleep(10);
    }
    if (!bootdir[0])
        return fail(E_BOOT, "the boot partition does not mount");
    return E_OK;
}

/* root=<signature> from grub.cfg, and whether it loads the RAM drive. */
static int boot_signature(uint32_t *sig, int *drive)
{
    char cfg[PATHLEN];
    boot_at(cfg, "/boot/grub/grub.cfg");
    char *t = read_text(cfg, NULL);
    char *r = t ? strstr(t, "root=") : NULL;
    if (!r || sscanf(r + 5, "%8x", sig) != 1) {
        free(t);
        return 0;
    }
    *drive = strstr(t, " drive\n") != NULL;
    free(t);
    return 1;
}

/* /boot/<ver>/modules into s: 1, or 0 (no such complete directory). */
static int read_set(const char *ver, struct bset *s)
{
    char p[PATHLEN];
    pathf(s->dir, sizeof s->dir, "/boot/%s", ver);
    boot_at(p, s->dir);
    pathf(p + strlen(p), PATHLEN - strlen(p), "/modules");
    char *t = read_text(p, NULL);
    s->n = 0;
    for (char *line = t ? strtok(t, "\n") : NULL; line; line = strtok(NULL, "\n"))
        if (name_ok(line) && s->n < MAX_MODS)
            snprintf(s->names[s->n++], 32, "%s", line);
    free(t);
    return t && s->n > 0;
}

/* The flat layout's modules, from grub.cfg's "module2 /boot/<x> <name>". */
static int read_flat(struct bset *s)
{
    char p[PATHLEN];
    boot_at(p, "/boot/grub/grub.cfg");
    char *t = read_text(p, NULL);
    snprintf(s->dir, sizeof s->dir, "/boot");
    s->n = 0;
    for (char *line = t ? strtok(t, "\n") : NULL; line; line = strtok(NULL, "\n")) {
        char file[PATHLEN], name[32];
        if (sscanf(line, " module2 /boot/%1000s %31s", file, name) != 2 || strchr(file, '/') || !name_ok(name))
            continue;
        int dup = 0;
        for (int i = 0; i < s->n; i++)
            dup |= !strcmp(s->names[i], name);
        if (!dup && s->n < MAX_MODS)
            snprintf(s->names[s->n++], 32, "%s", name);
    }
    free(t);
    return s->n > 0;
}

/* The set <from> is: its directory, or (a disk from before) the flat one. */
/* The set grub.cfg starts, as "/boot/<version>": its first entry that is not
   <to>'s (a commit cut off after grub.cfg has <to> first, then <from>). */
static int read_started(const char *to, struct bset *s)
{
    char p[PATHLEN], ver[64], found[64] = "";
    boot_at(p, "/boot/grub/grub.cfg");
    char *t = read_text(p, NULL);
    for (char *line = t ? strtok(t, "\n") : NULL; line && !found[0]; line = strtok(NULL, "\n"))
        if (sscanf(line, " multiboot2 /boot/%63[^/ ]/kernel", ver) == 1 && strcmp(ver, to) != 0 && name_ok(ver))
            snprintf(found, sizeof found, "%s", ver);
    free(t);
    return found[0] && read_set(found, s);
}

/* The boot files of <from>. A patch without boot modules leaves them under
   the name of the version before it: then they are what grub.cfg starts. */
static int from_set(const char *from, const char *to, struct bset *s)
{
    return read_set(from, s) || read_flat(s) || read_started(to, s);
}

static int in_set(const struct bset *s, const char *name)
{
    for (int i = 0; i < s->n; i++)
        if (!strcmp(s->names[i], name))
            return 1;
    return 0;
}

/* The patch's boot entry for module <name> (kernel), or NULL. */
static const cJSON *boot_entry(const cJSON *manifest, const char *name)
{
    const cJSON *e;
    cJSON_ArrayForEach(e, cJSON_GetObjectItemCaseSensitive(manifest, "boot")) {
        char n[32];
        modname(str(e, "module") ? str(e, "module") : "", n);
        if (!strcmp(n, name))
            return e;
    }
    return NULL;
}

static int write_cfg(const struct bset *a, const char *ta, const struct bset *b, const char *tb, uint32_t sig)
{
    static char text[16384];
    struct inst_boot_entry e[2] = {
        { ta, a->dir, (const char (*)[32])a->names, a->n },
        { tb, b ? b->dir : NULL, b ? (const char (*)[32])b->names : NULL, b ? b->n : 0 },
    };
    int64_t len = inst_grub_cfg_versions(text, sizeof text, e, b ? 2 : 1, sig);
    char p[PATHLEN];
    boot_at(p, "/boot/grub/grub.cfg");
    return len < 0 ? -1 : write_file(p, text, (size_t)len, 0644, -1, -1);
}

/* Phase 1 for the boot modules: the partition is there and holds <from>,
   each module to replace or remove is as <from> left it, every module of
   <to> comes from the patch or from <from>, and there is room. */
static int boot_check(const struct patch *p, int *changed)
{
    int r = boot_open();
    if (r != E_OK)
        return r;
    uint32_t sig;
    int drive = 0;
    if (!boot_signature(&sig, &drive))
        return fail(E_BOOT, "the boot partition has no grub.cfg with root=: is LeptOS installed here?");
    if (drive)
        return fail(E_BOOT, "this disk loads its RAM drive (made by make disk): reinstall it with leptinstall to patch it");
    struct bset *from = malloc(sizeof *from);
    if (!from_set(p->from, p->to, from)) {
        free(from);
        return fail(E_BOOT, "the boot partition has no LeptOS %s", p->from);
    }
    const cJSON *order = cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(p->manifest, "boot_order"), "to");
    const cJSON *e;
    uint64_t need = 65536;
    char path[PATHLEN];
    if (cJSON_GetArraySize(order) == 0) {
        free(from);
        return fail(E_CONTENTS, "the manifest has boot modules but no boot_order");
    }
    cJSON_ArrayForEach(e, cJSON_GetObjectItemCaseSensitive(p->manifest, "boot")) {
        const char *old = str(e, "old_sha256"), *act = str(e, "action");
        char n[32], have[65];
        modname(str(e, "module"), n);
        if (!old || !strcmp(act, "add"))
            continue;
        pathf(path, sizeof path, "%s%s/%s", bootdir, from->dir, n);
        int exists = file_sha256(path, have);
        if (!exists || strcmp(have, old) != 0) {
            if (!*changed)
                fprintf(stderr, "lpatch: these files are not as LeptOS %s left them:\n", p->from);
            fprintf(stderr, "  (boot) %s/%s%s\n", from->dir, n, exists ? "" : " (missing)");
            (*changed)++;
        }
    }
    cJSON_ArrayForEach(e, order) {
        char n[32];
        modname(cJSON_IsString(e) ? e->valuestring : "", n);
        if (!name_ok(n)) {
            free(from);
            return fail(E_CONTENTS, "boot_order names a module lpatch cannot take");
        }
        const cJSON *be = boot_entry(p->manifest, n);
        struct stat st;
        pathf(path, sizeof path, "%s%s/%s", bootdir, from->dir, n);
        if (be && str(be, "sha256")) {
            const cJSON *sz = cJSON_GetObjectItemCaseSensitive(be, "size");
            need += cJSON_IsNumber(sz) ? (uint64_t)sz->valuedouble : 0;
        } else if (in_set(from, n) && stat(path, &st) == 0) {
            need += (uint64_t)st.st_size;
        } else {
            r = fail(E_BOOT, "LeptOS %s needs boot module %s, which neither the patch nor %s has", p->to, n, from->dir);
            free(from);
            return r;
        }
    }
    if (!strcmp(from->dir, "/boot"))
        need *= 2;                              /* the flat files are copied to /boot/<from> too */
    free(from);
    struct statvfs vs;
    if (statvfs(bootdir, &vs) == 0 && (uint64_t)vs.f_bavail * vs.f_frsize < need)
        return fail(E_SPACE, "not enough room on the boot partition: it needs %llu KiB",
                    (unsigned long long)(need / 1024));
    return E_OK;
}

/* Phase 4 for the boot modules (can run again): <from> into its own
   directory if it was flat; /boot/<to> from the stage and <from>; grub.cfg
   with both; the rest of /boot removed. */
static int boot_commit(const cJSON *manifest, const char *stage)
{
    const char *fromv = str(manifest, "from"), *tov = str(manifest, "to");
    uint32_t sig;
    int drive;
    if (!boot_signature(&sig, &drive))
        return fail(E_BOOT, "the boot partition has no grub.cfg with root=");
    struct bset *from = malloc(sizeof *from), *to = malloc(sizeof *to);
    char src[PATHLEN], dst[PATHLEN];
    int r = E_OK;
    if (!from_set(fromv, tov, from)) {
        r = fail(E_BOOT, "the boot partition has no LeptOS %s", fromv);
        goto out;
    }
    if (!strcmp(from->dir, "/boot")) {          /* a disk from before: move it in */
        char dir[96];
        pathf(dir, sizeof dir, "/boot/%s", fromv);
        for (int i = 0; i < from->n; i++) {
            pathf(src, sizeof src, "%s/boot/%s", bootdir, from->names[i]);
            pathf(dst, sizeof dst, "%s%s/%s", bootdir, dir, from->names[i]);
            if (copy_file(src, dst, 0644, -1, -1) < 0) {
                r = fail(E_OTHER, "cannot copy %s to %s", src, dst);
                goto out;
            }
            op_done();
        }
        size_t cap = (size_t)from->n * 33 + 1, n = 0;
        char *list = malloc(cap);
        for (int i = 0; i < from->n; i++)
            n += (size_t)snprintf(list + n, cap - n, "%s\n", from->names[i]);
        pathf(dst, sizeof dst, "%s%s/modules", bootdir, dir);
        int w = write_file(dst, list, n, 0644, -1, -1);
        free(list);
        if (w < 0) {
            r = fail(E_OTHER, "cannot write %s", dst);
            goto out;
        }
        snprintf(from->dir, sizeof from->dir, "%s", dir);
    }

    if (!read_set(tov, to)) {
        const cJSON *order = cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(manifest, "boot_order"), "to");
        const cJSON *e;
        pathf(to->dir, sizeof to->dir, "/boot/%s", tov);
        to->n = 0;
        cJSON_ArrayForEach(e, order) {
            char n[32];
            modname(cJSON_IsString(e) ? e->valuestring : "", n);
            const cJSON *be = boot_entry(manifest, n);
            if (be && str(be, "sha256"))
                pathf(src, sizeof src, "%s/boot/%s", stage, str(be, "module"));
            else
                pathf(src, sizeof src, "%s%s/%s", bootdir, from->dir, n);
            pathf(dst, sizeof dst, "%s%s/%s", bootdir, to->dir, n);
            if (to->n >= MAX_MODS ||
                copy_sum(src, dst, 0644, -1, -1, be ? str(be, "sha256") : NULL, NULL) < 0) {
                r = fail(E_OTHER, "cannot write %s", dst);
                goto out;
            }
            snprintf(to->names[to->n++], 32, "%s", n);
            op_done();
        }
        size_t cap = (size_t)to->n * 33 + 1, n = 0;
        char *list = malloc(cap);
        for (int i = 0; i < to->n; i++)
            n += (size_t)snprintf(list + n, cap - n, "%s\n", to->names[i]);
        pathf(dst, sizeof dst, "%s%s/modules", bootdir, to->dir);
        int w = write_file(dst, list, n, 0644, -1, -1);
        free(list);
        if (w < 0) {
            r = fail(E_OTHER, "cannot write %s", dst);
            goto out;
        }
    }

    char ta[64], tb[80];
    snprintf(ta, sizeof ta, "LeptOS %s", tov);
    snprintf(tb, sizeof tb, "LeptOS %s (previous)", fromv);
    if (write_cfg(to, ta, from, tb, sig) < 0) {
        r = fail(E_OTHER, "cannot write grub.cfg");
        goto out;
    }

    /* At most two versions: the files of the flat layout and any other
       directory go. */
    boot_at(src, "/boot");
    DIR *d = opendir(src);
    struct dirent *de;
    while (d && (de = readdir(d)) != NULL) {
        const char *n = de->d_name;
        if (!strcmp(n, ".") || !strcmp(n, "..") || !strcmp(n, "grub") || !strcmp(n, tov) ||
            !strcmp(n, strrchr(from->dir, '/') + 1))
            continue;
        pathf(dst, sizeof dst, "%s/%s", src, n);
        remove_tree(dst);
    }
    if (d)
        closedir(d);
out:
    free(from);
    free(to);
    return r;
}

/* Undo it (can run again): grub.cfg with <from> alone, /boot/<to> gone. */
static int boot_undo(const cJSON *manifest)
{
    const char *fromv = str(manifest, "from"), *tov = str(manifest, "to");
    uint32_t sig;
    int drive;
    if (!boot_signature(&sig, &drive))
        return fail(E_BOOT, "the boot partition has no grub.cfg with root=");
    struct bset *from = malloc(sizeof *from);
    if (!from_set(fromv, tov, from)) {
        free(from);
        return fail(E_BOOT, "the boot partition no longer has the boot files of LeptOS %s", fromv);
    }
    char t[64], dir[PATHLEN];
    snprintf(t, sizeof t, "LeptOS %s", fromv);
    /* (Flat: cut off before grub.cfg was written, which is <from>'s still.) */
    int w = strcmp(from->dir, "/boot") ? write_cfg(from, t, NULL, NULL, sig) : 0;
    free(from);
    if (w < 0)
        return fail(E_OTHER, "cannot write grub.cfg");
    pathf(dir, sizeof dir, "%s/boot/%s", bootdir, tov);
    remove_tree(dir);
    return E_OK;
}

static int has_boot(const cJSON *manifest)
{
    return cJSON_GetArraySize(cJSON_GetObjectItemCaseSensitive(manifest, "boot")) > 0;
}

/* Phase 4: from the stage, onto the system. Safe to run again. */
static int commit(const cJSON *manifest, const char *stage)
{
    const cJSON *e;
    cJSON_ArrayForEach(e, cJSON_GetObjectItemCaseSensitive(manifest, "files")) {
        const char *fp = str(e, "path"), *act = str(e, "action");
        char dst[PATHLEN];
        at(dst, fp);
        if (!strcmp(act, "add") || !strcmp(act, "replace")) {
            char src[PATHLEN];
            pathf(src, sizeof src, "%s/files%s", stage, fp);
            const char *mode = str(e, "mode");
            const cJSON *uid = cJSON_GetObjectItemCaseSensitive(e, "uid");
            const cJSON *gid = cJSON_GetObjectItemCaseSensitive(e, "gid");
            char have[65];
            if (file_sha256(dst, have) && !strcmp(have, str(e, "sha256")) && access(src, F_OK) != 0)
                continue;                       /* done before (recovery) */
            if (copy_sum(src, dst, mode ? (int)strtol(mode, NULL, 8) : 0644, cJSON_IsNumber(uid) ? uid->valueint : 0,
                         cJSON_IsNumber(gid) ? gid->valueint : 0, str(e, "sha256"), NULL) < 0)
                return fail(E_OTHER, "cannot write %s", fp);
        } else if (!strcmp(act, "remove")) {
            if (unlink(dst) != 0 && errno != ENOENT)
                return fail(E_OTHER, "cannot remove %s", fp);
        } else if (!strcmp(act, "link")) {
            char tmp[PATHLEN + 16];
            pathf(tmp, sizeof tmp, "%s.lpatch-new", dst);
            unlink(tmp);
            mkdirs(dst, 0);
            if (symlink(str(e, "target"), tmp) != 0 || rename(tmp, dst) != 0) {
                unlink(tmp);
                return fail(E_OTHER, "cannot link %s", fp);
            }
        }
        op_done();
    }
    if (has_boot(manifest)) {
        int r = boot_open();
        if (r == E_OK)
            r = boot_commit(manifest, stage);
        if (r != E_OK)
            return r;
    }
    const cJSON *osr = cJSON_GetObjectItemCaseSensitive(manifest, "os_release");
    if (cJSON_GetArraySize(osr) > 0 && write_os_release(osr) < 0)
        return fail(E_OTHER, "cannot write /etc/os-release");

    const char *id = str(manifest, "id");
    char body[600];
    snprintf(body, sizeof body, "%s %s %s %s", id, str(manifest, "from"), str(manifest, "to"),
             str(manifest, "title") ? str(manifest, "title") : id);
    history_add(body);
    return E_OK;
}

/* Undo patch id from its backup: each path back as restore.txt says, the
   os-release lines the patch changed back to their old values, a history
   line. Safe to run again. half: the patch was never finished; then a boot
   partition that cannot be used does not stop it (that may be why). */
static int undo(const char *id, int half)
{
    char rest[PATHLEN], backup[PATHLEN], path[PATHLEN + 32];
    pathf(rest, sizeof rest, "/backup/%s", id);
    state_path(backup, rest);
    pathf(path, sizeof path, "%s/manifest.json", backup);
    char *mt = read_text(path, NULL);
    cJSON *manifest = mt ? cJSON_Parse(mt) : NULL;
    free(mt);
    pathf(path, sizeof path, "%s/restore.txt", backup);
    char *restore = read_text(path, NULL);
    if (!manifest || !restore) {
        cJSON_Delete(manifest);
        free(restore);
        return fail(E_OTHER, "no backup of patch %s (%s)", id, backup);
    }
    for (char *line = strtok(restore, "\n"); line; line = strtok(NULL, "\n")) {
        char *f[6] = { 0 };
        int nf = 0;
        for (char *t = line; t && nf < 6; nf++) {
            f[nf] = t;
            t = strchr(t, '\t');
            if (t) *t++ = 0;
        }
        if (nf < 2 || !path_ok(f[1]))
            continue;
        char dst[PATHLEN];
        at(dst, f[1]);
        if (!strcmp(f[0], "none")) {
            if (unlink(dst) != 0 && errno != ENOENT) {
                free(restore);
                cJSON_Delete(manifest);
                return fail(E_OTHER, "cannot remove %s", f[1]);
            }
        } else if (!strcmp(f[0], "link") && nf >= 3) {
            char tmp[PATHLEN + 16];
            pathf(tmp, sizeof tmp, "%s.lpatch-new", dst);
            unlink(tmp);
            mkdirs(dst, 0);
            if (symlink(f[2], tmp) != 0 || rename(tmp, dst) != 0) {
                unlink(tmp);
                free(restore);
                cJSON_Delete(manifest);
                return fail(E_OTHER, "cannot link %s", f[1]);
            }
        } else if (!strcmp(f[0], "file") && nf >= 5) {
            char src[PATHLEN + 16];
            pathf(src, sizeof src, "%s/files%s", backup, f[1]);
            if (copy_sum(src, dst, (int)strtol(f[2], NULL, 8), atoi(f[3]), atoi(f[4]), f[5], NULL) < 0) {
                free(restore);
                cJSON_Delete(manifest);
                return fail(E_OTHER, "cannot put back %s", f[1]);
            }
        }
        op_done();
    }
    free(restore);

    if (has_boot(manifest)) {
        int b = boot_open();
        if (b == E_OK)
            b = boot_undo(manifest);
        if (b != E_OK && half) {
            fprintf(stderr, "lpatch: the boot partition stays as it is\n");
            b = E_OK;
        }
        if (b != E_OK) {
            cJSON_Delete(manifest);
            return b;
        }
    }

    /* The os-release lines the patch changed, as they were before it. */
    const cJSON *osr = cJSON_GetObjectItemCaseSensitive(manifest, "os_release"), *c;
    pathf(path, sizeof path, "%s/os-release", backup);
    char *old = read_text(path, NULL);
    cJSON *back = cJSON_CreateObject();
    cJSON_ArrayForEach(c, osr) {
        size_t kl = strlen(c->string);
        for (char *line = old ? strtok(old, "\n") : NULL; line; line = strtok(NULL, "\n")) {
            if (line[0] == '#' || strncmp(line, c->string, kl) != 0 || line[kl] != '=')
                continue;
            char *v = line + kl + 1;
            size_t n = strlen(v);
            if (n >= 2 && v[0] == '"' && v[n - 1] == '"') { v[n - 1] = 0; v++; }
            cJSON_AddStringToObject(back, c->string, v);
        }
        free(old);
        old = read_text(path, NULL);                /* strtok cut it up */
    }
    free(old);
    int r = cJSON_GetArraySize(back) > 0 ? write_os_release(back) : 0;
    cJSON_Delete(back);
    if (r < 0) {
        cJSON_Delete(manifest);
        return fail(E_OTHER, "cannot write /etc/os-release");
    }
    /* (A patch cut off has no line of its own to undo, unless the cut came
       right after it.) */
    char body[300], last[64];
    snprintf(body, sizeof body, "undo %s %s %s", id, str(manifest, "to"), str(manifest, "from"));
    if (last_applied(last, sizeof last) && !strcmp(last, id))
        history_add(body);
    cJSON_Delete(manifest);
    return E_OK;
}

/* lpatch rollback: the last patch applied (and not undone), undone. */
/* The journal <text> replaced by "rollback <id>", the patch undone, what it
   left removed. */
static int undo_now(const char *id, int half)
{
    char journal[PATHLEN], rest[PATHLEN], path[PATHLEN], jtext[128];
    state_path(journal, "/journal");
    snprintf(jtext, sizeof jtext, "rollback %s%s\n", id, half ? " half" : "");
    if (write_file(journal, jtext, strlen(jtext), 0600, -1, -1) < 0)
        return fail(E_OTHER, "cannot write the journal %s", journal);
    int r = undo(id, half);
    if (r != E_OK)
        return fail(r, "the undo is half done: lpatch recover finishes it");
    unlink(journal);
    static const char *const left[] = { "/backup/%s", "/stage/%s" };
    for (int i = 0; i < 2; i++) {
        pathf(rest, sizeof rest, left[i], id);
        state_path(path, rest);
        remove_tree(path);
    }
    return E_OK;
}

/* Undo the patch the journal names, which was cut off and never finished
   (recover cannot, or the user does not want it). */
static int rollback_half(const char *id)
{
    char rest[PATHLEN], path[PATHLEN];
    pathf(rest, sizeof rest, "/backup/%s/restore.txt", id);
    state_path(path, rest);
    if (access(path, F_OK) != 0)
        return fail(E_OTHER, "patch %s was left half done, and its backup is gone: lpatch recover finishes it", id);
    printf("lpatch: undoing %s, which was left half done\n", id);
    int r = undo_now(id, 1);
    if (r == E_OK)
        printf("lpatch: undone; restart for all of it to take effect\n");
    return r;
}

static int cmd_rollback(void)
{
    if (geteuid() != 0)
        return fail(E_NOT_ROOT, "only root undoes patches (sudo /sbin/lpatch rollback)");
    char id[64], journal[PATHLEN], rest[PATHLEN], path[PATHLEN + 32];
    state_path(journal, "/journal");
    char *j = read_text(journal, NULL);
    if (j) {
        char what[64] = "";
        sscanf(j, "%63s", what);
        free(j);
        if (!strcmp(what, "rollback") || !name_ok(what))
            return fail(E_OTHER, "an undo was left half done (%s): lpatch recover finishes it", journal);
        return rollback_half(what);
    }
    if (!last_applied(id, sizeof id))
        return fail(E_OTHER, "no patch to undo");
    pathf(rest, sizeof rest, "/backup/%s/manifest.json", id);
    state_path(path, rest);
    char *mt = read_text(path, NULL);
    cJSON *m = mt ? cJSON_Parse(mt) : NULL;
    free(mt);
    char ver[64] = "";
    system_version(ver, sizeof ver);
    if (!m || !str(m, "to") || strcmp(ver, str(m, "to")) != 0) {
        int r = fail(E_VERSION, "patch %s took LeptOS to %s, but this system is %s: not undoing it", id,
                     m && str(m, "to") ? str(m, "to") : "?", ver);
        cJSON_Delete(m);
        return r;
    }
    if (has_boot(m)) {
        struct bset *s = malloc(sizeof *s);
        int ok = boot_open() == E_OK && from_set(str(m, "from"), str(m, "to"), s) && strcmp(s->dir, "/boot") != 0;
        free(s);
        if (!ok) {
            int r = fail(E_BOOT, "the boot partition no longer has LeptOS %s: cannot undo %s", str(m, "from"), id);
            cJSON_Delete(m);
            return r;
        }
    }
    printf("lpatch: undoing %s: LeptOS %s back to %s\n", id, str(m, "to"), str(m, "from"));
    int reboot = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(m, "reboot"));
    int r = undo_now(id, 0);
    if (r != E_OK) {
        cJSON_Delete(m);
        return r;
    }
    printf("lpatch: LeptOS is %s again%s\n", str(m, "from"), reboot ? "; restart for all of it to take effect" : "");
    cJSON_Delete(m);
    return E_OK;
}

/* lpatch recover: a journal means a patch (or an undo) was cut off after
   its checks; finish it. Nothing to do is the usual case. */
static int cmd_recover(void)
{
    char journal[PATHLEN];
    state_path(journal, "/journal");
    char *j = read_text(journal, NULL);
    if (!j)
        return E_OK;
    if (geteuid() != 0) {
        free(j);
        return fail(E_NOT_ROOT, "a patch was left half done; only root finishes it (sudo /sbin/lpatch recover)");
    }
    char a[64] = "", b[64] = "", c[16] = "";
    sscanf(j, "%63s %63s %15s", a, b, c);
    free(j);
    char rest[PATHLEN], dir[PATHLEN], path[PATHLEN + 32];
    if (!strcmp(a, "rollback") && *b) {
        printf("lpatch: finishing the undo of %s, cut off before\n", b);
        int r = undo_now(b, !strcmp(c, "half"));
        if (r != E_OK)
            return r;
        printf("lpatch: undone\n");
        return E_OK;
    }
    pathf(rest, sizeof rest, "/stage/%s", a);
    state_path(dir, rest);
    pathf(path, sizeof path, "%s/manifest.json", dir);
    char *mt = read_text(path, NULL);
    cJSON *m = mt ? cJSON_Parse(mt) : NULL;
    free(mt);
    if (!m)
        return fail(E_OTHER, "the journal names patch %s, but its stage %s is gone (lpatch rollback undoes the patch)",
                    a, dir);
    printf("lpatch: finishing patch %s, cut off before\n", a);
    int r = commit(m, dir);
    if (r == E_OK) {
        unlink(journal);
        remove_tree(dir);
        printf("lpatch: LeptOS is now %s\n", str(m, "to"));
    } else {
        fprintf(stderr, "lpatch: patch %s is still half done: lpatch recover tries again, lpatch rollback undoes it\n",
                a);
    }
    cJSON_Delete(m);
    return r;
}

static int cmd_apply(const char *file)
{
    if (geteuid() != 0)
        return fail(E_NOT_ROOT, "only root applies patches (sudo /sbin/lpatch apply ...)");
    struct patch p;
    int r = patch_open(&p, file);
    if (r != E_OK) {
        patch_close(&p);
        return r;
    }
    char journal[PATHLEN];
    state_path(journal, "/journal");
    if (access(journal, F_OK) == 0) {
        patch_close(&p);
        return fail(E_OTHER, "a patch was left half done (%s): lpatch recover finishes it, lpatch rollback undoes it",
                    journal);
    }
    char ver[64];
    if (!system_version(ver, sizeof ver)) {
        patch_close(&p);
        return fail(E_VERSION, "this system says no version (VERSION_ID in /etc/os-release)");
    }
    if (strcmp(ver, p.from) != 0) {
        r = fail(E_VERSION, "this patch takes LeptOS %s to %s; this system is %s", p.from, p.to, ver);
        patch_close(&p);
        return r;
    }
    int changed = 0;
    if (p.nboot > 0 && (r = boot_check(&p, &changed)) != E_OK) {
        patch_close(&p);
        return r;
    }

    /* Every file still as the release left it. */
    const cJSON *files = cJSON_GetObjectItemCaseSensitive(p.manifest, "files"), *e;
    cJSON_ArrayForEach(e, files) {
        const char *fp = str(e, "path"), *act = str(e, "action"), *old = str(e, "old_sha256");
        char dst[PATHLEN], have[65];
        at(dst, fp);
        int exists = file_sha256(dst, have);
        int bad = 0;
        if (old && (!strcmp(act, "replace") || !strcmp(act, "remove") || !strcmp(act, "link")))
            bad = exists ? strcmp(have, old) != 0 : !strcmp(act, "replace");
        else if (!strcmp(act, "add") && exists)
            bad = strcmp(have, str(e, "sha256")) != 0;
        if (bad) {
            if (!changed)
                fprintf(stderr, "lpatch: these files are not as LeptOS %s left them:\n", p.from);
            fprintf(stderr, "  %s%s\n", fp, exists ? "" : " (missing)");
            changed++;
        }
    }
    if (changed && !force) {
        patch_close(&p);
        return fail(E_CHANGED, "refusing: the patch would overwrite them (--force applies it anyway)");
    }
    if (changed)
        fprintf(stderr, "lpatch: applying anyway (--force)\n");

    char state[PATHLEN], stage[PATHLEN], backup[PATHLEN];
    state_path(state, "");
    char rest[PATHLEN];
    pathf(rest, sizeof rest, "/stage/%s", p.id);
    state_path(stage, rest);
    pathf(rest, sizeof rest, "/backup/%s", p.id);
    state_path(backup, rest);

    /* Room: the staged files and as much again for backups and copies (what
       a try before this one left goes first). */
    mkdirs(state, 1);
    remove_tree(stage);
    remove_tree(backup);
    struct statvfs vs;
    if (statvfs(state, &vs) == 0) {
        uint64_t free_b = (uint64_t)vs.f_bavail * vs.f_frsize, need = 3 * p.bytes + 65536;
        if (free_b < need) {
            r = fail(E_SPACE, "not enough room: it needs %llu KiB, there are %llu KiB free",
                     (unsigned long long)(need / 1024), (unsigned long long)(free_b / 1024));
            patch_close(&p);
            return r;
        }
    }

    /* 2: stage. */
    printf("lpatch: %s: LeptOS %s to %s, %d files\n", p.title, p.from, p.to, p.nfiles);
    mkdirs(stage, 1);
    cJSON_ArrayForEach(e, files) {
        const char *fp = str(e, "path"), *act = str(e, "action");
        if (strcmp(act, "add") && strcmp(act, "replace"))
            continue;
        char name[PATHLEN + 8], dst[PATHLEN + 16];
        pathf(name, sizeof name, "files%s", fp);
        pathf(dst, sizeof dst, "%s/%s", stage, name);
        size_t len;
        void *data = entry(&p, name, &len);
        char got[65];
        if (data)
            sha256_hex(data, len, got);
        int ok = data && !strcmp(got, str(e, "sha256")) && write_file(dst, data, len, 0600, -1, -1) == 0;
        mz_free(data);
        if (!ok) {
            remove_tree(stage);
            patch_close(&p);
            return fail(E_OTHER, "cannot stage %s", fp);
        }
    }
    cJSON_ArrayForEach(e, cJSON_GetObjectItemCaseSensitive(p.manifest, "boot")) {
        if (!str(e, "sha256"))
            continue;
        char name[PATHLEN + 8], dst[PATHLEN + 16];
        pathf(name, sizeof name, "boot/%s", str(e, "module"));
        pathf(dst, sizeof dst, "%s/%s", stage, name);
        size_t len;
        void *data = entry(&p, name, &len);
        char got[65];
        if (data)
            sha256_hex(data, len, got);
        int ok = data && !strcmp(got, str(e, "sha256")) && write_file(dst, data, len, 0600, -1, -1) == 0;
        mz_free(data);
        if (!ok) {
            remove_tree(stage);
            patch_close(&p);
            return fail(E_OTHER, "cannot stage boot module %s", str(e, "module"));
        }
    }
    char *mtext = cJSON_Print(p.manifest);
    char mpath[PATHLEN + 16];
    pathf(mpath, sizeof mpath, "%s/manifest.json", stage);
    int state_ok = write_file(mpath, mtext, strlen(mtext), 0644, -1, -1) == 0;

    /* 3: back up: what each path is now (restore.txt) and the files. */
    mkdirs(backup, 1);
    size_t cap = 65536, n = 0;
    char *restore = malloc(cap);
    cJSON_ArrayForEach(e, files) {
        const char *fp = str(e, "path");
        char dst[PATHLEN];
        at(dst, fp);
        struct stat st;
        if (n + 2048 > cap)
            restore = realloc(restore, cap *= 2);
        if (lstat(dst, &st) != 0) {
            n += (size_t)snprintf(restore + n, cap - n, "none\t%s\n", fp);
        } else if (S_ISLNK(st.st_mode)) {
            char target[PATHLEN];
            ssize_t tl = readlink(dst, target, sizeof target - 1);
            target[tl > 0 ? tl : 0] = 0;
            n += (size_t)snprintf(restore + n, cap - n, "link\t%s\t%s\n", fp, target);
        } else {
            char bk[PATHLEN + 16];
            pathf(bk, sizeof bk, "%s/files%s", backup, fp);
            char sum[65];
            if (copy_sum(dst, bk, 0600, -1, -1, NULL, sum) < 0) {
                free(restore);
                free(mtext);
                remove_tree(stage);
                remove_tree(backup);
                patch_close(&p);
                return fail(E_OTHER, "cannot back up %s", fp);
            }
            n += (size_t)snprintf(restore + n, cap - n, "file\t%s\t%04o\t%d\t%d\t%s\n", fp,
                                  (unsigned)(st.st_mode & 07777), (int)st.st_uid, (int)st.st_gid, sum);
        }
    }
    char rp[PATHLEN + 16], osr[PATHLEN], osb[PATHLEN + 16];
    pathf(rp, sizeof rp, "%s/restore.txt", backup);
    state_ok &= write_file(rp, restore, n, 0600, -1, -1) == 0;
    free(restore);
    at(osr, "/etc/os-release");
    pathf(osb, sizeof osb, "%s/os-release", backup);
    state_ok &= copy_file(osr, osb, 0644, -1, -1) == 0;
    pathf(mpath, sizeof mpath, "%s/manifest.json", backup);
    state_ok &= write_file(mpath, mtext, strlen(mtext), 0644, -1, -1) == 0;
    free(mtext);
    if (!state_ok) {                    /* without them there is no way on or back */
        remove_tree(stage);
        remove_tree(backup);
        patch_close(&p);
        return fail(E_OTHER, "cannot write the backup in %s", backup);
    }

    /* 4: commit, under the journal. */
    char jtext[PATHLEN];
    snprintf(jtext, sizeof jtext, "%s\n", p.id);
    if (write_file(journal, jtext, strlen(jtext), 0600, -1, -1) < 0) {
        remove_tree(stage);
        patch_close(&p);
        return fail(E_OTHER, "cannot write the journal %s", journal);
    }
    r = commit(p.manifest, stage);
    if (r != E_OK) {
        patch_close(&p);
        return fail(r, "the patch is half applied: lpatch recover finishes it, lpatch rollback undoes it");
    }
    unlink(journal);
    remove_tree(stage);
    snprintf(rest, sizeof rest, "/stage");
    state_path(stage, rest);
    rmdir(stage);
    int reboot = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(p.manifest, "reboot"));
    printf("lpatch: LeptOS is now %s%s\n", p.to, reboot ? "; restart for all of it to take effect" : "");
    patch_close(&p);
    return E_OK;
}

static int cmd_info(const char *file)
{
    struct patch p;
    int r = patch_open(&p, file);
    if (r != E_OK) {
        patch_close(&p);
        return r;
    }
    char ver[64] = "?";
    system_version(ver, sizeof ver);
    /* One "key: value" a line (the System Update window reads them), the
       description last, to the end. */
    printf("title: %s\n", p.title);
    printf("id: %s\n", p.id);
    printf("from: %s\n", p.from);
    printf("to: %s\n", p.to);
    printf("system: %s%s\n", ver, strcmp(ver, p.from) ? " (not the version it is for)" : "");
    printf("signer: %s\n", p.signer);
    printf("key: %s\n", p.keyfile);
    printf("files: %d\n", p.nfiles);
    printf("bytes: %llu\n", (unsigned long long)p.bytes);
    printf("boot: %d\n", p.nboot);
    printf("kind: %s\n", str(p.manifest, "kind") ? str(p.manifest, "kind") : "other");
    printf("restart: %s\n", cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(p.manifest, "reboot")) ? "yes" : "no");
    /* The description in --lang's language (hu_HU: "hu_HU", then "hu"),
       if the patch has it ("descriptions"), else the plain one. */
    const char *d = NULL;
    const cJSON *ds = cJSON_GetObjectItemCaseSensitive(p.manifest, "descriptions");
    if (lang[0] && cJSON_IsObject(ds)) {
        char l2[16];
        snprintf(l2, sizeof l2, "%s", lang);
        d = str(ds, l2);
        char *u = strchr(l2, '_');
        if (!d && u) {
            *u = 0;
            d = str(ds, l2);
        }
    }
    if (!d)
        d = str(p.manifest, "description");
    printf("description:\n%s\n", d ? d : "");
    patch_close(&p);
    return E_OK;
}

static int cmd_history(void)
{
    char hist[PATHLEN];
    state_path(hist, "/history");
    char *t = read_text(hist, NULL);
    if (!t || !*t) {
        printf("no patches applied\n");
        free(t);
        return E_OK;
    }
    fputs(t, stdout);
    free(t);
    return E_OK;
}

static int cmd_keys(int argc, char **argv)
{
    char dir[PATHLEN];
    at(dir, "/etc/patch/keys");
    if (argc == 0 || !strcmp(argv[0], "list")) {
        DIR *d = opendir(dir);
        if (!d) {
            printf("no trusted keys (%s is missing)\n", dir);
            return E_OK;
        }
        struct dirent *e;
        while ((e = readdir(d)) != NULL) {
            size_t l = strlen(e->d_name);
            if (l < 5 || strcmp(e->d_name + l - 4, ".pub") != 0)
                continue;
            char path[PATHLEN];
            pathf(path, sizeof path, "%s/%s", dir, e->d_name);
            size_t n;
            char *text = read_text(path, &n);
            struct minisig_pub pub;
            char id[17] = "(not a key)";
            if (text && minisig_parse_pub(text, n, &pub) == MINISIG_OK)
                minisig_keyid_hex(pub.keyid, id);
            printf("%s  %s\n", id, e->d_name);
            free(text);
        }
        closedir(d);
        return E_OK;
    }
    if (geteuid() != 0)
        return fail(E_NOT_ROOT, "only root changes the trusted keys");
    if (!strcmp(argv[0], "add") && argc == 2) {
        size_t n;
        char *text = read_text(argv[1], &n);
        struct minisig_pub pub;
        if (!text || minisig_parse_pub(text, n, &pub) != MINISIG_OK) {
            free(text);
            return fail(E_OTHER, "%s is not a minisign public key", argv[1]);
        }
        char id[17], path[PATHLEN + 32];
        minisig_keyid_hex(pub.keyid, id);
        pathf(path, sizeof path, "%s/%s.pub", dir, id);
        mkdirs(dir, 1);
        int r = write_file(path, text, n, 0644, 0, 0);
        free(text);
        if (r < 0)
            return fail(E_OTHER, "cannot write %s", path);
        printf("lpatch: patches signed by key %s are trusted now (%s)\n", id, path);
        return E_OK;
    }
    if (!strcmp(argv[0], "remove") && argc == 2) {
        DIR *d = opendir(dir);
        struct dirent *e;
        int gone = 0;
        while (d && (e = readdir(d)) != NULL) {
            char path[PATHLEN];
            pathf(path, sizeof path, "%s/%s", dir, e->d_name);
            size_t n;
            char *text = read_text(path, &n);
            struct minisig_pub pub;
            char id[17] = "";
            if (text && minisig_parse_pub(text, n, &pub) == MINISIG_OK)
                minisig_keyid_hex(pub.keyid, id);
            free(text);
            if ((*id && !strcasecmp(id, argv[1])) || !strcmp(e->d_name, argv[1])) {
                if (unlink(path) == 0)
                    gone++;
            }
        }
        if (d)
            closedir(d);
        if (!gone)
            return fail(E_OTHER, "no trusted key %s", argv[1]);
        printf("lpatch: key %s is not trusted any more\n", argv[1]);
        return E_OK;
    }
    return fail(E_OTHER, "usage: lpatch keys [list | add <file.pub> | remove <key id>]");
}

static int usage(void)
{
    fprintf(stderr, "usage: lpatch info <file.lpatch> [--lang <ll>]\n"
                    "       lpatch apply <file.lpatch> [--force]\n"
                    "       lpatch history\n"
                    "       lpatch rollback\n"
                    "       lpatch recover\n"
                    "       lpatch keys [list | add <file.pub> | remove <key id>]\n"
                    "       (info and apply with --key <file.pub>: only that key will do)\n"
                    "       (any of them with --root <dir>: the system tree at <dir>;\n"
                    "        --boot <dir>: the boot partition's files at <dir>)\n");
    return E_OTHER;
}

int main(int argc, char **argv)
{
    /* Whole lines to the log: stderr is unbuffered, each piece a write. */
    static char errbuf[1024];
    setvbuf(stderr, errbuf, _IOLBF, sizeof errbuf);
    char *args[16];
    int n = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--force"))
            force = 1;
        else if (!strcmp(argv[i], "--lang") && i + 1 < argc)
            snprintf(lang, sizeof lang, "%s", argv[++i]);
        else if (!strcmp(argv[i], "--key") && i + 1 < argc)
            pathf(only_key, sizeof only_key, "%s", argv[++i]);
        else if (!strcmp(argv[i], "--stop-after") && i + 1 < argc)
            stop_after = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--boot") && i + 1 < argc) {
            pathf(bootdir, sizeof bootdir, "%s", argv[++i]);
            boot_given = 1;
        } else if (!strcmp(argv[i], "--root") && i + 1 < argc) {
            pathf(root, sizeof root, "%s", argv[++i]);
            size_t l = strlen(root);
            while (l > 0 && root[l - 1] == '/')
                root[--l] = 0;
        } else if (n < 16)
            args[n++] = argv[i];
    }
    if (n == 0)
        return usage();
    if (!strcmp(args[0], "info") && n == 2)
        return cmd_info(args[1]);
    if (!strcmp(args[0], "apply") && n == 2)
        return cmd_apply(args[1]);
    if (!strcmp(args[0], "history") && n == 1)
        return cmd_history();
    if (!strcmp(args[0], "rollback") && n == 1)
        return cmd_rollback();
    if (!strcmp(args[0], "recover") && n == 1)
        return cmd_recover();
    if (!strcmp(args[0], "keys"))
        return cmd_keys(n - 1, args + 1);
    return usage();
}
