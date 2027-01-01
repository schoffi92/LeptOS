/*
 * users.c - the accounts, read and changed (see users.h).
 */
#include "users.h"
#include "auth.h"
#include "fs.h"
#include "rat.h"
#include "sha256.h"

#define ITERATIONS 100000               /* as mkshadow: about a second to check */

static char pw_text[USERS_FILE_MAX + 1], gr_text[USERS_FILE_MAX + 1], sh_text[USERS_FILE_MAX + 1];
static char pw_new[USERS_FILE_MAX + 1], gr_new[USERS_FILE_MAX + 1], sh_new[USERS_FILE_MAX + 1];

/* ---- text --------------------------------------------------------------- */

struct out {
    char *p;
    size_t len, cap;
    int over;
};

static void put_n(struct out *o, const char *s, size_t n)
{
    if (o->len + n >= o->cap) {
        o->over = 1;
        return;
    }
    memcpy(o->p + o->len, s, n);
    o->len += n;
    o->p[o->len] = '\0';
}

static void put(struct out *o, const char *s) { put_n(o, s, strlen(s)); }

static void put_u(struct out *o, uint32_t v)
{
    char b[12];
    int n = 0;
    do b[n++] = (char)('0' + v % 10); while ((v /= 10) && n < 11);
    while (n) put_n(o, &b[--n], 1);
}

/* The line starting at p: its length (without the line break). */
static size_t line_len(const char *p)
{
    size_t n = 0;
    while (p[n] && p[n] != '\n') n++;
    return n;
}

/* Field i (0-based, ':'-separated) of the line at p, into out. 1 if there. */
static int field(const char *p, size_t n, int i, char *out, size_t cap)
{
    size_t at = 0;
    for (; i > 0; i--) {
        while (at < n && p[at] != ':') at++;
        if (at == n) return 0;
        at++;
    }
    size_t k = 0;
    while (at < n && p[at] != ':' && k + 1 < cap) out[k++] = p[at++];
    out[k] = '\0';
    return 1;
}

static uint32_t number(const char *s)
{
    uint32_t v = 0;
    for (; *s >= '0' && *s <= '9'; s++) v = v * 10 + (uint32_t)(*s - '0');
    return v;
}

/* Is the line at p (length n) name's? */
static int line_is(const char *p, size_t n, const char *name)
{
    size_t k = strlen(name);
    return n > k && !memcmp(p, name, k) && p[k] == ':';
}

/* ---- files -------------------------------------------------------------- */

/* path into buf; a missing file reads as empty (shadow, at first). */
static int64_t load(const char *path, char *buf)
{
    struct fs_stat st;
    buf[0] = '\0';
    int64_t h = fs_open(path, FS_READ_ACCESS, 0, &st);
    if (h == RAT_ENOENT)
        return 0;
    if (h < 0)
        return h;
    if (st.size > USERS_FILE_MAX) {
        fs_close((uint32_t)h);
        return RAT_ENOSPC;
    }
    uint64_t done = 0;
    while (done < st.size) {
        int64_t n = fs_read((uint32_t)h, done, buf + done, st.size - done);
        if (n <= 0) {
            fs_close((uint32_t)h);
            return n < 0 ? n : RAT_EIO;
        }
        done += (uint64_t)n;
    }
    fs_close((uint32_t)h);
    buf[done] = '\0';
    return (int64_t)done;
}

static int64_t load_all(void)
{
    int64_t r = load("/etc/passwd", pw_text);
    if (r >= 0) r = load("/etc/group", gr_text);
    return r < 0 ? r : 0;
}

/* text as the new path: path.new written, then renamed over path. */
static int64_t store(const char *path, const char *text, uint32_t mode)
{
    char tmp[64];
    size_t n = strlen(path);
    memcpy(tmp, path, n);
    memcpy(tmp + n, ".new", 5);
    int64_t h = fs_open(tmp, FS_WRITE_ACCESS | FS_CREATE, mode, NULL);
    if (h < 0)
        return h;
    int64_t r = fs_truncate((uint32_t)h);
    size_t len = strlen(text), done = 0;
    while (r >= 0 && done < len) {
        size_t piece = len - done < FS_DATA_MAX ? len - done : FS_DATA_MAX;
        r = fs_write((uint32_t)h, done, text + done, piece);
        if (r > 0) done += (size_t)r;
        else if (r == 0) r = RAT_EIO;
    }
    fs_close((uint32_t)h);
    if (r >= 0) r = fs_chmod(tmp, mode);
    if (r >= 0) r = fs_chown(tmp, 0, 0);
    if (r >= 0) r = fs_rename(tmp, path);
    if (r < 0)
        fs_delete(tmp);
    return r < 0 ? r : 0;
}

/* ---- reading ------------------------------------------------------------ */

static void entry_of(const char *p, size_t n, struct users_entry *u)
{
    char num[16];
    field(p, n, 0, u->name, sizeof u->name);
    u->uid = field(p, n, 2, num, sizeof num) ? number(num) : 0;
    u->gid = field(p, n, 3, num, sizeof num) ? number(num) : 0;
    if (!field(p, n, 4, u->full, sizeof u->full)) u->full[0] = '\0';
    if (!field(p, n, 5, u->home, sizeof u->home)) u->home[0] = '\0';
}

int users_list(struct users_entry *out, int max)
{
    int64_t r = load("/etc/passwd", pw_text);
    if (r < 0)
        return (int)r;
    int count = 0;
    for (const char *p = pw_text; *p && count < max; ) {
        size_t n = line_len(p);
        if (n && *p != '#')
            entry_of(p, n, &out[count++]);
        p += n + (p[n] ? 1 : 0);
    }
    return count;
}

/* name's line in text: its start, or NULL. */
static const char *find_line(const char *text, const char *name, size_t *len)
{
    for (const char *p = text; *p; ) {
        size_t n = line_len(p);
        if (line_is(p, n, name)) {
            *len = n;
            return p;
        }
        p += n + (p[n] ? 1 : 0);
    }
    return NULL;
}

int users_get(const char *name, struct users_entry *u)
{
    if (load("/etc/passwd", pw_text) < 0)
        return RAT_ENOENT;
    size_t n;
    const char *p = find_line(pw_text, name, &n);
    if (!p)
        return RAT_ENOENT;
    entry_of(p, n, u);
    return 0;
}

/* Is name in the member list of group's line in text? */
static int member_in(const char *text, const char *group, const char *name)
{
    size_t n;
    const char *p = find_line(text, group, &n);
    char members[USERS_FILE_MAX];
    if (!p || !field(p, n, 3, members, sizeof members))
        return 0;
    size_t k = strlen(name);
    for (const char *m = members; *m; ) {
        size_t len = 0;
        while (m[len] && m[len] != ',') len++;
        if (len == k && !memcmp(m, name, k))
            return 1;
        m += len + (m[len] ? 1 : 0);
    }
    return 0;
}

int users_member(const char *group, const char *name)
{
    return load("/etc/group", gr_text) >= 0 && member_in(gr_text, group, name);
}

/* How many members group has. */
static int members(const char *text, const char *group)
{
    size_t n;
    const char *p = find_line(text, group, &n);
    char list[USERS_FILE_MAX];
    if (!p || !field(p, n, 3, list, sizeof list) || !list[0])
        return 0;
    int c = 1;
    for (const char *m = list; *m; m++) c += *m == ',';
    return c;
}

/* ---- checks ------------------------------------------------------------- */

int users_name_ok(const char *s)
{
    size_t n = strlen(s);
    if (n == 0 || n >= USERS_NAME_MAX)
        return 0;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        int ok = (c >= 'a' && c <= 'z') || c == '_' || (i && ((c >= '0' && c <= '9') || c == '-'));
        if (!ok)
            return 0;
    }
    return 1;
}

int users_full_ok(const char *s)
{
    size_t n = strlen(s);
    for (size_t i = 0; i < n; i++)
        if (s[i] == ':' || s[i] == '\n' || s[i] == '\r')
            return 0;
    return n < USERS_FULL_MAX;
}

int users_password_ok(const char *s)
{
    size_t n = strlen(s);
    for (size_t i = 0; i < n; i++)
        if (s[i] == '\n' || s[i] == '\r')
            return 0;
    return n >= 1 && n <= USERS_PASSWORD_MAX;
}

const char *users_error(int64_t err)
{
    switch (err) {
    case 0:            return "done";
    case RAT_EINVAL:   return "not a valid name, full name or password";
    case RAT_EEXIST:   return "that name is taken";
    case RAT_ENOENT:   return "no such user";
    case RAT_EPERM:    return "not a person's account (root and the system's are left alone)";
    case RAT_EBUSY:    return "it is the last administrator: nobody could use sudo any more";
    case RAT_ENOSPC:   return "too many accounts (the files are full)";
    case RAT_EACCES:   return "only root may change the accounts";
    default:           return "the files could not be written";
    }
}

/* ---- rewriting ---------------------------------------------------------- */

/* text without name's line, into o. */
static void without_line(const char *text, const char *name, struct out *o)
{
    for (const char *p = text; *p; ) {
        size_t n = line_len(p);
        if (!line_is(p, n, name)) {
            put_n(o, p, n);
            put(o, "\n");
        }
        p += n + (p[n] ? 1 : 0);
    }
}

/* /etc/group with name added to (add) or taken out of group's members;
   group "" means every group (taking out only). */
static void group_edit(const char *text, const char *group, const char *name, int add, struct out *o)
{
    for (const char *p = text; *p; ) {
        size_t n = line_len(p);
        char gname[USERS_NAME_MAX];
        int mine = n && *p != '#' && field(p, n, 0, gname, sizeof gname) &&
                   (group[0] ? !strcmp(gname, group) : 1);
        if (!mine) {
            put_n(o, p, n);
            put(o, "\n");
            p += n + (p[n] ? 1 : 0);
            continue;
        }
        /* name:x:gid: then the members, rebuilt */
        size_t colons = 0, at = 0;
        while (at < n && colons < 3) colons += p[at++] == ':';
        put_n(o, p, at);
        if (colons < 3) put(o, ":");
        int first = 1;
        size_t k = strlen(name);
        for (size_t m = at; m < n; ) {
            size_t len = 0;
            while (m + len < n && p[m + len] != ',') len++;
            if (len && !(len == k && !memcmp(p + m, name, k))) {
                if (!first) put(o, ",");
                put_n(o, p + m, len);
                first = 0;
            }
            m += len + 1;
        }
        if (add) {
            if (!first) put(o, ",");
            put(o, name);
        }
        put(o, "\n");
        p += n + (p[n] ? 1 : 0);
    }
}

static void hex(struct out *o, const uint8_t *b, size_t n)
{
    static const char d[] = "0123456789abcdef";
    for (size_t i = 0; i < n; i++) {
        char two[2] = { d[b[i] >> 4], d[b[i] & 15] };
        put_n(o, two, 2);
    }
}

/* shadow with name's line set to its new hash (or "!"), into o. */
static int64_t shadow_with(const char *text, const char *name, const char *password, struct out *o)
{
    without_line(text, name, o);
    put(o, name);
    put(o, ":");
    if (!password) {
        put(o, "!\n");
        return 0;
    }
    uint8_t salt[16], hash[SHA256_SIZE];
    if (sys_getrandom(salt, sizeof salt) != (int64_t)sizeof salt)
        return RAT_EIO;
    pbkdf2_sha256(password, strlen(password), salt, sizeof salt, ITERATIONS, hash, sizeof hash);
    put(o, "pbkdf2-sha256$");
    put_u(o, ITERATIONS);
    put(o, "$");
    hex(o, salt, sizeof salt);
    put(o, "$");
    hex(o, hash, sizeof hash);
    put(o, "\n");
    sha256_wipe(hash, sizeof hash);
    return 0;
}

static void wipe_shadow(void)
{
    sha256_wipe(sh_text, sizeof sh_text);
    sha256_wipe(sh_new, sizeof sh_new);
}

/* A person's account: there, and uid 1000 or more. */
static int64_t person(const char *name, struct users_entry *u)
{
    size_t n;
    const char *p = find_line(pw_text, name, &n);
    if (!p)
        return RAT_ENOENT;
    entry_of(p, n, u);
    return u->uid >= USERS_FIRST_UID ? 0 : RAT_EPERM;
}

/* ---- a new home --------------------------------------------------------- */

#define SKEL "/etc/skel"

static int join(char *out, size_t cap, const char *dir, const char *name)
{
    size_t a = strlen(dir), b = strlen(name);
    if (a + b + 2 > cap)
        return 0;
    memcpy(out, dir, a);
    out[a] = '/';
    memcpy(out + a + 1, name, b + 1);
    return 1;
}

/* The files and folders in from, copied into to and given to uid. What is
   there already stays; a file that cannot be copied is left out: icons are
   no reason to refuse an account. */
static void copy_tree(const char *from, const char *to, uint32_t uid, int depth)
{
    static char data[FS_DATA_MAX];
    int64_t d = fs_open(from, FS_READ_ACCESS, 0, NULL);
    if (d < 0)
        return;
    char name[FS_NAME_MAX], src[256], dst[256];
    struct fs_stat st;
    for (int64_t i = 0; (i = fs_list((uint32_t)d, (uint64_t)i, name, &st)) >= 0; i++) {
        if (!join(src, sizeof src, from, name) || !join(dst, sizeof dst, to, name))
            continue;
        if (st.type == FS_TYPE_DIR) {
            if (depth < 4 && fs_mkdir(dst, st.mode & 0777) >= 0) {
                copy_tree(src, dst, uid, depth + 1);
                fs_chown(dst, uid, USERS_GID);
            }
            continue;
        }
        struct fs_stat have;
        if (st.type != FS_TYPE_FILE || fs_lstat(dst, &have) >= 0)
            continue;
        int64_t in = fs_open(src, FS_READ_ACCESS, 0, NULL);
        int64_t out = in < 0 ? in : fs_open(dst, FS_WRITE_ACCESS | FS_CREATE, st.mode & 0777, NULL);
        uint64_t at = 0;
        int64_t n = 0;
        while (out >= 0 && (n = fs_read((uint32_t)in, at, data, sizeof data)) > 0 &&
               (n = fs_write((uint32_t)out, at, data, (size_t)n)) > 0)
            at += (uint64_t)n;
        if (in >= 0) fs_close((uint32_t)in);
        if (out >= 0) {
            fs_close((uint32_t)out);
            fs_chown(dst, uid, USERS_GID);
            if (n < 0) fs_delete(dst);
        }
    }
    fs_close((uint32_t)d);
}

/* ---- the changes -------------------------------------------------------- */

int64_t users_add(const char *name, const char *full, int admin, const char *password)
{
    if (!users_name_ok(name) || !users_full_ok(full) || (password && !users_password_ok(password)))
        return RAT_EINVAL;
    int64_t r = load_all();
    if (r < 0)
        return r;
    size_t n;
    if (find_line(pw_text, name, &n) || find_line(gr_text, name, &n))
        return RAT_EEXIST;
    uint32_t uid = USERS_FIRST_UID;
    int people = 0;
    for (const char *p = pw_text; *p; ) {
        size_t len = line_len(p);
        struct users_entry u;
        if (len && *p != '#') {
            entry_of(p, len, &u);
            if (u.uid >= USERS_FIRST_UID && u.uid < 60000) {
                people++;
                if (u.uid >= uid) uid = u.uid + 1;
            }
        }
        p += len + (p[len] ? 1 : 0);
    }
    if (people >= USERS_MAX || uid >= 60000)
        return RAT_ENOSPC;

    struct out pw = { pw_new, 0, sizeof pw_new, 0 }, gr = { gr_new, 0, sizeof gr_new, 0 };
    struct out sh = { sh_new, 0, sizeof sh_new, 0 };
    pw_new[0] = gr_new[0] = sh_new[0] = '\0';
    put(&pw, pw_text);
    if (pw.len && pw_new[pw.len - 1] != '\n') put(&pw, "\n");
    put(&pw, name); put(&pw, ":x:"); put_u(&pw, uid); put(&pw, ":"); put_u(&pw, USERS_GID);
    put(&pw, ":"); put(&pw, full); put(&pw, ":/home/"); put(&pw, name); put(&pw, ":/bin/sh\n");
    if (admin) {
        static char mid[USERS_FILE_MAX + 1];
        struct out m = { mid, 0, sizeof mid, 0 };
        mid[0] = '\0';
        group_edit(gr_text, "users", name, 1, &m);
        group_edit(mid, "wheel", name, 1, &gr);
        gr.over |= m.over;
    } else {
        group_edit(gr_text, "users", name, 1, &gr);
    }
    r = load("/etc/shadow", sh_text);
    if (r >= 0)
        r = shadow_with(sh_text, name, password, &sh);
    if (r >= 0 && (pw.over || gr.over || sh.over))
        r = RAT_ENOSPC;
    if (r >= 0) r = store("/etc/shadow", sh_new, 0600);
    wipe_shadow();
    if (r >= 0) r = store("/etc/group", gr_new, 0644);
    if (r >= 0) r = store("/etc/passwd", pw_new, 0644);
    if (r < 0)
        return r;
    char home[USERS_NAME_MAX + 8];
    size_t k = strlen(name);
    memcpy(home, "/home/", 6);
    memcpy(home + 6, name, k + 1);
    if (fs_mkdir(home, 0755) >= 0)      /* already there (an old home): kept as it is */
        copy_tree(SKEL, home, uid, 0);
    fs_chown(home, uid, USERS_GID);
    return people ? 0 : users_set_audio(name, 1);   /* the first one: may use the sound graph */
}

/* Delete path and everything under it. */
static void remove_tree(const char *path)
{
    for (int guard = 0; guard < 100000; guard++) {
        struct fs_stat st;
        int64_t h = fs_open(path, FS_READ_ACCESS, 0, &st);
        if (h < 0)
            return;
        if (st.type != FS_TYPE_DIR) {
            fs_close((uint32_t)h);
            fs_delete(path);
            return;
        }
        char name[FS_NAME_MAX];
        int64_t r = fs_list((uint32_t)h, 0, name, &st);
        fs_close((uint32_t)h);
        if (r < 0) {                    /* empty: the directory itself */
            fs_delete(path);
            return;
        }
        char child[512];
        size_t a = strlen(path), b = strlen(name);
        if (a + b + 2 > sizeof child)
            return;
        memcpy(child, path, a);
        child[a] = '/';
        memcpy(child + a + 1, name, b + 1);
        if (st.type == FS_TYPE_DIR)
            remove_tree(child);
        else if (fs_delete(child) < 0)
            return;                     /* cannot: do not loop */
    }
}

int64_t users_remove(const char *name, int remove_home)
{
    int64_t r = load_all();
    if (r < 0)
        return r;
    struct users_entry u;
    if ((r = person(name, &u)) < 0)
        return r;
    if (member_in(gr_text, "wheel", name) && members(gr_text, "wheel") <= 1)
        return RAT_EBUSY;
    struct out pw = { pw_new, 0, sizeof pw_new, 0 }, gr = { gr_new, 0, sizeof gr_new, 0 };
    struct out sh = { sh_new, 0, sizeof sh_new, 0 };
    pw_new[0] = gr_new[0] = sh_new[0] = '\0';
    without_line(pw_text, name, &pw);
    group_edit(gr_text, "", name, 0, &gr);
    r = load("/etc/shadow", sh_text);
    if (r >= 0)
        without_line(sh_text, name, &sh);
    if (r >= 0 && (pw.over || gr.over || sh.over))
        r = RAT_ENOSPC;
    if (r >= 0) r = store("/etc/passwd", pw_new, 0644);     /* gone first */
    if (r >= 0) r = store("/etc/group", gr_new, 0644);
    if (r >= 0) r = store("/etc/shadow", sh_new, 0600);
    wipe_shadow();
    if (r < 0)
        return r;
    /* Only its own home, never a shared place (guest's is /tmp). */
    if (remove_home && !memcmp(u.home, "/home/", 6) && !strcmp(u.home + 6, name))
        remove_tree(u.home);
    return 0;
}

int64_t users_set_admin(const char *name, int admin)
{
    int64_t r = load_all();
    if (r < 0)
        return r;
    struct users_entry u;
    if ((r = person(name, &u)) < 0)
        return r;
    int now = member_in(gr_text, "wheel", name);
    if (now == !!admin)
        return 0;
    if (!admin && members(gr_text, "wheel") <= 1)
        return RAT_EBUSY;
    struct out gr = { gr_new, 0, sizeof gr_new, 0 };
    gr_new[0] = '\0';
    group_edit(gr_text, "wheel", name, admin, &gr);
    return gr.over ? RAT_ENOSPC : store("/etc/group", gr_new, 0644);
}

/* Into or out of a group; `line` is its line without members, for a file from
   before there was such a group. */
static int64_t set_member(const char *group, const char *line, const char *name, int member)
{
    int64_t r = load_all();
    if (r < 0)
        return r;
    struct users_entry u;
    if ((r = person(name, &u)) < 0)
        return r;
    if (member_in(gr_text, group, name) == !!member)
        return 0;
    struct out gr = { gr_new, 0, sizeof gr_new, 0 };
    gr_new[0] = '\0';
    group_edit(gr_text, group, name, member, &gr);
    size_t n;
    if (member && !find_line(gr_text, group, &n)) {
        if (gr.len && gr_new[gr.len - 1] != '\n') put(&gr, "\n");
        put(&gr, line);
        put(&gr, name);
        put(&gr, "\n");
    }
    return gr.over ? RAT_ENOSPC : store("/etc/group", gr_new, 0644);
}

int64_t users_set_virt(const char *name, int member)
{
    return set_member("virt", "virt:x:36:", name, member);
}

int64_t users_set_audio(const char *name, int member)
{
    return set_member("audio", "audio:x:37:", name, member);
}

int64_t users_set_password(const char *name, const char *password)
{
    if (password && !users_password_ok(password))
        return RAT_EINVAL;
    int64_t r = load("/etc/passwd", pw_text);
    if (r < 0)
        return r;
    size_t n;
    if (!find_line(pw_text, name, &n))
        return RAT_ENOENT;
    struct out sh = { sh_new, 0, sizeof sh_new, 0 };
    sh_new[0] = '\0';
    r = load("/etc/shadow", sh_text);
    if (r >= 0)
        r = shadow_with(sh_text, name, password, &sh);
    if (r >= 0)
        r = sh.over ? RAT_ENOSPC : store("/etc/shadow", sh_new, 0600);
    wipe_shadow();
    return r < 0 ? r : 0;
}

/* ---- the first start ---------------------------------------------------- */

int users_disc_password(const char *name)
{
    /* The RAM drive's server runs only on a system started from the disc. */
    return !strcmp(name, USERS_DISC) && sys_lookup("drive") >= 0 && auth_check(USERS_DISC, USERS_DISC);
}

/* /etc/login.conf without its autologin. */
static int64_t no_autologin(void)
{
    static const char key[] = "autologin";
    int64_t r = load("/etc/login.conf", pw_text);
    if (r <= 0)
        return r;
    struct out o = { pw_new, 0, sizeof pw_new, 0 };
    pw_new[0] = '\0';
    int found = 0;
    for (const char *p = pw_text; *p; ) {
        size_t n = line_len(p), at = 0;
        while (at < n && (p[at] == ' ' || p[at] == '\t')) at++;
        if (n - at >= sizeof key - 1 && !memcmp(p + at, key, sizeof key - 1)) {
            found = 1;
        } else {
            put_n(&o, p, n);
            put(&o, "\n");
        }
        p += n + (p[n] ? 1 : 0);
    }
    return !found ? 0 : o.over ? RAT_ENOSPC : store("/etc/login.conf", pw_new, 0644);
}

/* The account old as name: passwd, group and shadow lines, and the home. */
static int64_t become(const char *old, const char *name, const char *full, const char *password)
{
    int64_t r = load_all();
    if (r < 0)
        return r;
    struct users_entry u;
    if ((r = person(old, &u)) < 0)
        return r;
    size_t n;
    int same = !strcmp(old, name);
    if (!same && (find_line(pw_text, name, &n) || find_line(gr_text, name, &n)))
        return RAT_EEXIST;

    static char mid[USERS_FILE_MAX + 1];
    struct out pw = { pw_new, 0, sizeof pw_new, 0 }, sh = { sh_new, 0, sizeof sh_new, 0 };
    pw_new[0] = sh_new[0] = '\0';
    without_line(pw_text, old, &pw);
    put(&pw, name); put(&pw, ":x:"); put_u(&pw, u.uid); put(&pw, ":"); put_u(&pw, u.gid);
    put(&pw, ":"); put(&pw, full); put(&pw, ":/home/"); put(&pw, name); put(&pw, ":/bin/sh\n");

    /* Each group old is in: name in, then old out of all of them. */
    int over = 0;
    for (const char *p = gr_text; !same && *p; ) {
        size_t len = line_len(p);
        char group[USERS_NAME_MAX];
        size_t skip = len + (p[len] ? 1 : 0);
        if (len && *p != '#' && field(p, len, 0, group, sizeof group) &&
            member_in(gr_text, group, old) && !member_in(gr_text, group, name)) {
            struct out m = { mid, 0, sizeof mid, 0 };
            mid[0] = '\0';
            group_edit(gr_text, group, name, 1, &m);
            over |= m.over;
            size_t at = (size_t)(p - gr_text);
            if (!m.over)
                memcpy(gr_text, mid, m.len + 1);    /* the lines before p are as they were */
            p = gr_text + at;
            skip = line_len(p) + 1;
        }
        p += skip;
    }
    struct out gr = { gr_new, 0, sizeof gr_new, 0 };
    gr_new[0] = '\0';
    if (same)
        put(&gr, gr_text);
    else
        group_edit(gr_text, "", old, 0, &gr);

    r = load("/etc/shadow", sh_text);
    if (r >= 0 && !same) {
        struct out m = { mid, 0, sizeof mid, 0 };
        mid[0] = '\0';
        without_line(sh_text, old, &m);
        over |= m.over;
        memcpy(sh_text, mid, m.len + 1);
        sha256_wipe(mid, sizeof mid);
    }
    if (r >= 0)
        r = shadow_with(sh_text, name, password, &sh);
    if (r >= 0 && (over || pw.over || gr.over || sh.over))
        r = RAT_ENOSPC;

    /* The home first: were it cut off after it, the old name still stands
       and the next try finds the home where it should go. */
    char home[USERS_NAME_MAX + 8];
    memcpy(home, "/home/", 6);
    memcpy(home + 6, name, strlen(name) + 1);
    if (r >= 0 && !same) {
        struct fs_stat st;
        if (fs_lstat(u.home, &st) >= 0) {
            fs_delete(home);                        /* goes only if it is empty */
            r = fs_lstat(home, &st) >= 0 ? RAT_EEXIST : fs_rename(u.home, home);
        }
    }
    if (r >= 0) r = store("/etc/shadow", sh_new, 0600);
    wipe_shadow();
    if (r >= 0) r = store("/etc/group", gr_new, 0644);
    if (r >= 0) r = store("/etc/passwd", pw_new, 0644);
    return r < 0 ? r : 0;
}

int64_t users_first(const char *name, const char *full, const char *password)
{
    if (!users_name_ok(name) || !users_full_ok(full) || !password || !users_password_ok(password))
        return RAT_EINVAL;
    int64_t r = load_all();
    if (r < 0)
        return r;
    /* A name of the system's (root, wheel) is refused before anything is
       changed; the disc's other people may lend theirs. */
    size_t n;
    struct users_entry u;
    if (find_line(gr_text, name, &n) || person(name, &u) == RAT_EPERM)
        return RAT_EEXIST;

    /* The disc's other accounts. Their homes stay if anything is in them. */
    static const char *const others[] = { "guest", "daisy" };
    int disc = person(USERS_DISC, &u) == 0;
    for (int i = 0; disc && i < 2; i++) {
        r = users_remove(others[i], 0);
        if (r < 0 && r != RAT_ENOENT)
            return r;
    }
    if (disc) {
        r = become(USERS_DISC, name, full, password);
    } else {                                    /* cut off after passwd was written */
        r = users_add(name, full, 1, password);
        if (r == RAT_EEXIST)
            r = users_set_password(name, password);
    }
    if (r >= 0) r = no_autologin();
    if (r >= 0) r = fs_delete(USERS_FIRSTRUN);
    return r < 0 ? r : 0;
}
