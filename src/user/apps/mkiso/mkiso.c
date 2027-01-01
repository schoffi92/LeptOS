/*
 * mkiso - make an ISO 9660 image (a CD/DVD's filesystem) of a folder.
 *
 *   mkiso [-V LABEL] [-no-rock] [-q] -o IMAGE.iso FOLDER
 *
 * The image has three sets of names for the same files, as discs made on
 * any system do, so every reader finds the ones it knows:
 *
 *   ISO 9660     the primary tree: short upper-case names (A-Z 0-9 _, up
 *                to 31 characters with one dot and ";1" after a file's: level
 *                2), made unique in each folder;
 *   Rock Ridge   on the same records (SUSP entries): the real names (NM),
 *                modes and owners (PX), symbolic links (SL), times (TF) --
 *                what Unix-like systems read, LeptOS first;
 *   Joliet       a second tree (a supplementary volume descriptor): the
 *                names in UCS-2, up to 64 characters -- what Windows reads.
 *
 * -no-rock leaves Rock Ridge out (a reader then takes Joliet's names).
 *
 * The layout, in 2048-byte sectors: 0-15 empty (the "system area"); 16 the
 * primary volume descriptor, 17 Joliet's, 18 the terminator; the path
 * tables (every folder with its parent's number, both byte orders, for each
 * tree); the folders of the primary tree, then Joliet's; then the files'
 * data, which both trees share. A directory record never crosses a sector
 * boundary: the rest of the sector is left empty.
 *
 * Not done: files of 4 GiB and more (one extent each), more than 8 levels
 * of folders on readers that keep ISO 9660's old limit (Rock Ridge readers,
 * LeptOS's isofs among them, do not), hard links (each name is a file of
 * its own).
 *
 * The image is written to a file; burn writes it to a disc.
 */

#include <dirent.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define SECTOR 2048
/* The longest name NM can hold here: a record is at most 255 bytes (254, as
   its length is even), its ISO name, PX and TF included. */
#define RR_ROOM(iso_len) (254 - (33 + (iso_len) + !((iso_len) & 1)) - 44 - 12 - 5)
#define JOLIET_MAX 64            /* UCS-2 characters of a Joliet name */

struct node {
    char *name;                  /* the real name (UTF-8) */
    char *path;                  /* where it is read from */
    char iso[32];                /* the primary tree's name (";1" on a file) */
    uint16_t jname[JOLIET_MAX];  /* Joliet's name, UCS-2 */
    int jlen;
    int is_dir, is_link;
    char *link;                  /* a symbolic link's target */
    uint32_t mode, uid, gid;
    uint64_t size;               /* a file's bytes */
    time_t mtime;
    uint32_t ino;
    struct node *parent;
    struct node **kids;          /* sorted by real name */
    int nkids;
    struct node **iso_order, **j_order;    /* the kids as each tree sorts them */
    uint32_t extent;             /* a file's data, or the primary tree's folder */
    uint32_t dir_bytes;          /* the primary tree's folder size (whole sectors) */
    uint32_t jextent, jdir_bytes;
    uint16_t number, jnumber;    /* in the path tables (1: the root) */
};

static int rock = 1, quiet;
static uint32_t next_ino = 1;
static time_t now;
static struct node **dirs;       /* the folders, breadth first: path table order */
static int ndirs;
static uint64_t files, file_bytes;

static void *xmalloc(size_t n)
{
    void *p = calloc(1, n ? n : 1);
    if (!p) {
        fprintf(stderr, "mkiso: out of memory\n");
        exit(1);
    }
    return p;
}

static char *xstrdup(const char *s)
{
    char *p = xmalloc(strlen(s) + 1);
    strcpy(p, s);
    return p;
}

/* ---- reading the folder ---- */

static int by_name(const void *a, const void *b)
{
    return strcmp((*(struct node *const *)a)->name, (*(struct node *const *)b)->name);
}

static struct node *scan(const char *path, const char *name, struct node *parent)
{
    struct stat st;
    if (lstat(path, &st) < 0) {
        fprintf(stderr, "mkiso: %s: %s\n", path, strerror(errno));
        return NULL;
    }
    struct node *n = xmalloc(sizeof *n);
    n->name = xstrdup(name);
    n->path = xstrdup(path);
    n->parent = parent;
    n->mode = st.st_mode;
    n->uid = st.st_uid;
    n->gid = st.st_gid;
    n->mtime = st.st_mtime ? st.st_mtime : now;
    n->ino = next_ino++;
    if (S_ISLNK(st.st_mode)) {
        char t[1024];
        ssize_t k = readlink(path, t, sizeof t - 1);
        if (k < 0) {
            fprintf(stderr, "mkiso: %s: %s\n", path, strerror(errno));
            return NULL;
        }
        t[k] = '\0';
        n->is_link = 1;
        n->link = xstrdup(t);
        return n;
    }
    if (S_ISREG(st.st_mode)) {
        if ((uint64_t)st.st_size >= 0xFFFFFFFFull) {
            fprintf(stderr, "mkiso: %s: 4 GiB or more: left out\n", path);
            return NULL;
        }
        n->size = (uint64_t)st.st_size;
        files++;
        file_bytes += n->size;
        return n;
    }
    if (!S_ISDIR(st.st_mode)) {
        fprintf(stderr, "mkiso: %s: not a file, folder or link: left out\n", path);
        return NULL;
    }
    n->is_dir = 1;
    DIR *d = opendir(path);
    if (!d) {
        fprintf(stderr, "mkiso: %s: %s\n", path, strerror(errno));
        return n;
    }
    int cap = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
            continue;
        size_t pl = strlen(path), el = strlen(e->d_name);
        char *sub = xmalloc(pl + el + 2);
        memcpy(sub, path, pl);
        sub[pl] = '/';
        memcpy(sub + pl + 1, e->d_name, el + 1);
        struct node *k = scan(sub, e->d_name, n);
        free(sub);
        if (!k)
            continue;
        if (n->nkids == cap) {
            cap = cap ? cap * 2 : 16;
            struct node **nk = realloc(n->kids, (size_t)cap * sizeof *nk);
            if (!nk) {
                fprintf(stderr, "mkiso: out of memory\n");
                exit(1);
            }
            n->kids = nk;
        }
        n->kids[n->nkids++] = k;
    }
    closedir(d);
    qsort(n->kids, (size_t)n->nkids, sizeof *n->kids, by_name);
    return n;
}

/* ---- names ---- */

static int d_char(int c)
{
    return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

/* The primary tree's name: upper case, A-Z 0-9 _, "NAME.EXT;1" for a file
   (the last dot kept), "NAME" for a folder; `tag` (when > 0) replaces the
   end of NAME with "~tag" to make it unique. */
static void iso_name(const struct node *n, int tag, char *out)
{
    char base[32], ext[32];
    int bl = 0, el = 0;
    const char *dot = n->is_dir ? NULL : strrchr(n->name, '.');
    if (dot == n->name)
        dot = NULL;                     /* ".profile": all name, no extension */
    for (const char *p = n->name; *p && p != dot && bl < 31; p++) {
        int c = *p >= 'a' && *p <= 'z' ? *p - 32 : (unsigned char)*p;
        base[bl++] = d_char(c) ? (char)c : '_';
    }
    for (const char *p = dot ? dot + 1 : ""; *p && el < 8; p++) {
        int c = *p >= 'a' && *p <= 'z' ? *p - 32 : (unsigned char)*p;
        ext[el++] = d_char(c) ? (char)c : '_';
    }
    if (!bl)
        base[bl++] = '_';
    int room = n->is_dir ? 31 : 28 - el;    /* level 2: 31 bytes, ".EXT;1" included */
    if (bl > room)
        bl = room;
    if (tag > 0) {
        char t[12];
        int tl = snprintf(t, sizeof t, "~%d", tag);
        if (bl + tl > room)
            bl = room - tl;
        memcpy(base + bl, t, (size_t)tl);
        bl += tl;
    }
    /* bl + 1 + el + 2 <= 31 by `room`, and the 0 after it fits */
    memcpy(out, base, (size_t)bl);
    if (!n->is_dir) {
        out[bl] = '.';
        memcpy(out + bl + 1, ext, (size_t)el);
        memcpy(out + bl + 1 + el, ";1", 2);
        bl += el + 3;
    }
    out[bl] = '\0';
}

/* UTF-8 to UCS-2 (characters past U+FFFF become '_'), Joliet's forbidden
   * / : ; ? \ too. */
static void joliet_name(struct node *n, int tag)
{
    const unsigned char *p = (const unsigned char *)n->name;
    int l = 0;
    while (*p && l < JOLIET_MAX) {
        uint32_t c = *p++;
        if (c >= 0xC0) {
            int more = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : 1;
            c &= 0x3F >> more;
            while (more-- && (*p & 0xC0) == 0x80)
                c = c << 6 | (*p++ & 0x3F);
        }
        if (c > 0xFFFF || c < 32 || strchr("*/:;?\\", (int)c))
            c = '_';
        n->jname[l++] = (uint16_t)c;
    }
    if (tag > 0) {
        char t[12];
        int tl = snprintf(t, sizeof t, "~%d", tag);
        if (l + tl > JOLIET_MAX)
            l = JOLIET_MAX - tl;
        for (int i = 0; i < tl; i++)
            n->jname[l++] = (uint16_t)t[i];
    }
    n->jlen = l;
}

static int iso_cmp(const void *a, const void *b)
{
    return strcmp((*(struct node *const *)a)->iso, (*(struct node *const *)b)->iso);
}

static int j_cmp(const void *a, const void *b)
{
    const struct node *x = *(struct node *const *)a, *y = *(struct node *const *)b;
    for (int i = 0; i < x->jlen && i < y->jlen; i++)
        if (x->jname[i] != y->jname[i])
            return x->jname[i] < y->jname[i] ? -1 : 1;
    return x->jlen - y->jlen;
}

/* Names for every child of n, unique in n, and each tree's order. */
static void name_kids(struct node *n)
{
    n->iso_order = xmalloc((size_t)n->nkids * sizeof *n->iso_order);
    n->j_order = xmalloc((size_t)n->nkids * sizeof *n->j_order);
    for (int i = 0; i < n->nkids; i++) {
        struct node *k = n->kids[i];
        for (int tag = 0;; tag++) {
            iso_name(k, tag, k->iso);
            int dup = 0;
            for (int j = 0; j < i && !dup; j++)
                dup = !strcmp(n->kids[j]->iso, k->iso);
            if (!dup)
                break;
        }
        for (int tag = 0;; tag++) {
            joliet_name(k, tag);
            int dup = 0;
            for (int j = 0; j < i && !dup; j++)
                dup = n->kids[j]->jlen == k->jlen &&
                      !memcmp(n->kids[j]->jname, k->jname, (size_t)k->jlen * 2);
            if (!dup)
                break;
        }
        if (rock && strlen(k->name) > (size_t)RR_ROOM((int)strlen(k->iso)))
            fprintf(stderr, "mkiso: %s: a name of more than %d bytes: cut short\n", k->path,
                    RR_ROOM((int)strlen(k->iso)));
        n->iso_order[i] = n->j_order[i] = k;
    }
    qsort(n->iso_order, (size_t)n->nkids, sizeof *n->iso_order, iso_cmp);
    qsort(n->j_order, (size_t)n->nkids, sizeof *n->j_order, j_cmp);
    for (int i = 0; i < n->nkids; i++)
        if (n->kids[i]->is_dir)
            name_kids(n->kids[i]);
}

/* ---- byte layouts ---- */

static void le16(uint8_t *b, uint32_t v) { b[0] = (uint8_t)v; b[1] = (uint8_t)(v >> 8); }
static void be16(uint8_t *b, uint32_t v) { b[0] = (uint8_t)(v >> 8); b[1] = (uint8_t)v; }
static void le32(uint8_t *b, uint32_t v) { for (int i = 0; i < 4; i++) b[i] = (uint8_t)(v >> (8 * i)); }
static void be32(uint8_t *b, uint32_t v) { for (int i = 0; i < 4; i++) b[i] = (uint8_t)(v >> (24 - 8 * i)); }
static void both16(uint8_t *b, uint32_t v) { le16(b, v); be16(b + 2, v); }
static void both32(uint8_t *b, uint32_t v) { le32(b, v); be32(b + 4, v); }

/* A directory record's 7-byte time (UTC). */
static void rec_time(uint8_t *b, time_t t)
{
    struct tm *tm = gmtime(&t);
    b[0] = (uint8_t)tm->tm_year;
    b[1] = (uint8_t)(tm->tm_mon + 1);
    b[2] = (uint8_t)tm->tm_mday;
    b[3] = (uint8_t)tm->tm_hour;
    b[4] = (uint8_t)tm->tm_min;
    b[5] = (uint8_t)tm->tm_sec;
    b[6] = 0;
}

/* A volume descriptor's 17-byte time: "YYYYMMDDHHMMSScc" and the zone. */
static void vd_time(uint8_t *b, time_t t)
{
    char s[64];
    struct tm *tm = gmtime(&t);
    snprintf(s, sizeof s, "%04d%02d%02d%02d%02d%02d00", tm->tm_year + 1900, tm->tm_mon + 1,
             tm->tm_mday, tm->tm_hour, tm->tm_min, tm->tm_sec);
    memcpy(b, s, 16);
    b[16] = 0;
}

/* Rock Ridge SL: a link's target as components (at most 255 bytes of
   entry). 0 if it does not fit: the link is then left without SL. */
static int sl_entry(uint8_t *e, const char *target)
{
    int o = 5;
    const char *p = target;
    if (*p == '/') {
        e[o++] = 8;                     /* the root */
        e[o++] = 0;
        while (*p == '/')
            p++;
    }
    while (*p) {
        const char *s = strchr(p, '/');
        int len = s ? (int)(s - p) : (int)strlen(p);
        if (o + 2 + len > 250)
            return 0;
        if (len == 1 && p[0] == '.') {
            e[o++] = 2;
            e[o++] = 0;
        } else if (len == 2 && p[0] == '.' && p[1] == '.') {
            e[o++] = 4;
            e[o++] = 0;
        } else {
            e[o++] = 0;
            e[o++] = (uint8_t)len;
            memcpy(e + o, p, (size_t)len);
            o += len;
        }
        p += len;
        while (*p == '/')
            p++;
    }
    e[0] = 'S';
    e[1] = 'L';
    e[2] = (uint8_t)o;
    e[3] = 1;
    e[4] = 0;
    return o;
}

enum { CHILD, DOT, DOTDOT };

static int writing;     /* the records go to the image now (they are only counted before) */

/* The directory record in folder `dir` for `n` (a child, or the folder
   itself as "." / its parent as ".."), in tree `j` (1: Joliet). Its
   length; the bytes in out (at least 256). */
static int record(uint8_t *out, const struct node *dir, const struct node *n, int kind, int j)
{
    memset(out, 0, 256);
    const struct node *target = kind == DOT ? dir : kind == DOTDOT ? (dir->parent ? dir->parent : dir) : n;
    int nl;
    if (kind != CHILD) {
        nl = 1;
        out[33] = kind == DOT ? 0 : 1;
    } else if (j) {
        nl = n->jlen * 2;
        for (int i = 0; i < n->jlen; i++)
            be16(out + 33 + 2 * i, n->jname[i]);
    } else {
        nl = (int)strlen(n->iso);
        memcpy(out + 33, n->iso, (size_t)nl);
    }
    int o = 33 + nl + !(nl & 1);
    uint32_t extent = target->is_dir ? (j ? target->jextent : target->extent) : target->extent;
    uint32_t size = target->is_dir ? (j ? target->jdir_bytes : target->dir_bytes)
                                   : (uint32_t)target->size;
    if (target->is_link)
        extent = size = 0;
    both32(out + 2, extent);
    both32(out + 10, size);
    rec_time(out + 18, target->mtime);
    out[25] = target->is_dir ? 2 : 0;
    both16(out + 28, 1);
    out[32] = (uint8_t)nl;

    if (rock && !j) {
        if (kind == DOT && !dir->parent) {          /* the root's ".": SUSP is here */
            uint8_t sp[7] = { 'S', 'P', 7, 1, 0xBE, 0xEF, 0 };
            memcpy(out + o, sp, 7);
            o += 7;
            /* ER: which extension the entries are -- Rock Ridge 1.09
               (readers such as Linux and libisofs look for it) */
            static const char id[] = "RRIP_1991A", des[] = "THE ROCK RIDGE INTERCHANGE PROTOCOL",
                              src_[] = "LEPTOS MKISO";
            uint8_t *er = out + o;
            int il = sizeof id - 1, dl = sizeof des - 1, sl = sizeof src_ - 1;
            er[0] = 'E';
            er[1] = 'R';
            er[2] = (uint8_t)(8 + il + dl + sl);
            er[3] = 1;
            er[4] = (uint8_t)il;
            er[5] = (uint8_t)dl;
            er[6] = (uint8_t)sl;
            er[7] = 1;
            memcpy(er + 8, id, (size_t)il);
            memcpy(er + 8 + il, des, (size_t)dl);
            memcpy(er + 8 + il + dl, src_, (size_t)sl);
            o += 8 + il + dl + sl;
        }
        uint8_t *px = out + o;                      /* PX: mode, links, owner, inode */
        px[0] = 'P';
        px[1] = 'X';
        px[2] = 44;
        px[3] = 1;
        both32(px + 4, target->mode);
        both32(px + 12, target->is_dir ? 2 : 1);
        both32(px + 20, target->uid);
        both32(px + 28, target->gid);
        both32(px + 36, target->ino);
        o += 44;
        uint8_t *tf = out + o;                      /* TF: the modification time */
        tf[0] = 'T';
        tf[1] = 'F';
        tf[2] = 12;
        tf[3] = 1;
        tf[4] = 0x02;
        rec_time(tf + 5, target->mtime);
        o += 12;
        if (kind == CHILD) {
            size_t len = strlen(n->name);
            if (len > (size_t)RR_ROOM(nl))
                for (len = (size_t)RR_ROOM(nl); len && (n->name[len] & 0xC0) == 0x80; len--)
                    ;                               /* (not in the middle of a character) */
            uint8_t *nm = out + o;                  /* NM: the real name */
            nm[0] = 'N';
            nm[1] = 'M';
            nm[2] = (uint8_t)(5 + len);
            nm[3] = 1;
            nm[4] = 0;
            memcpy(nm + 5, n->name, len);
            o += 5 + (int)len;
            if (n->is_link) {
                uint8_t sl[256];
                int sl_len = sl_entry(sl, n->link);
                if (sl_len && o + sl_len <= 254) {
                    memcpy(out + o, sl, (size_t)sl_len);
                    o += sl_len;
                } else {
                    /* A link without a target makes readers refuse the
                       disc: it must say it is a file. */
                    both32(px + 4, S_IFREG | 0644);
                    if (writing)
                        fprintf(stderr, "mkiso: %s: its target is too long: left as an empty file\n",
                                n->path);
                }
            }
        }
    }
    if (o & 1)
        o++;
    out[0] = (uint8_t)o;
    return o;
}

/* Lay out folder d's records in tree j: its size in whole sectors (a
   record never crosses a sector). With `w`, write them too. */
static uint32_t dir_records(const struct node *d, int j, FILE *w)
{
    static uint8_t sec[SECTOR];
    uint8_t rec[256];
    uint32_t used = 0, total = 0;
    struct node **order = j ? d->j_order : d->iso_order;
    writing = w != NULL;
    memset(sec, 0, SECTOR);
    for (int i = -2; i < d->nkids; i++) {
        if (i >= 0 && !rock && order[i]->is_link)
            continue;                   /* a link means nothing without Rock Ridge */
        if (i >= 0 && j && order[i]->is_link && !rock)
            continue;
        int len = record(rec, d, i >= 0 ? order[i] : NULL, i == -2 ? DOT : i == -1 ? DOTDOT : CHILD, j);
        if (used + (uint32_t)len > SECTOR) {
            if (w)
                fwrite(sec, 1, SECTOR, w);
            memset(sec, 0, SECTOR);
            total += SECTOR;
            used = 0;
        }
        memcpy(sec + used, rec, (size_t)len);
        used += (uint32_t)len;
    }
    if (w)
        fwrite(sec, 1, SECTOR, w);
    return total + SECTOR;
}

/* ---- the folders, breadth first ---- */

static void list_dirs(struct node *root)
{
    int cap = 64;
    dirs = xmalloc((size_t)cap * sizeof *dirs);
    dirs[ndirs++] = root;
    for (int i = 0; i < ndirs; i++) {
        struct node *d = dirs[i];
        for (int k = 0; k < d->nkids; k++) {
            if (!d->iso_order[k]->is_dir)
                continue;
            if (ndirs == 65535) {
                fprintf(stderr, "mkiso: more than 65535 folders\n");
                exit(1);
            }
            if (ndirs == cap) {
                cap *= 2;
                struct node **nd = realloc(dirs, (size_t)cap * sizeof *nd);
                if (!nd) {
                    fprintf(stderr, "mkiso: out of memory\n");
                    exit(1);
                }
                dirs = nd;
            }
            dirs[ndirs++] = d->iso_order[k];
        }
    }
    for (int i = 0; i < ndirs; i++)
        dirs[i]->number = dirs[i]->jnumber = (uint16_t)(i + 1);
}

/* One tree's path table, in either byte order: its size; with `w`, written
   (padded to whole sectors). */
static uint32_t path_table(int j, int big, FILE *w)
{
    static uint8_t buf[1 << 20];
    uint32_t o = 0;
    for (int i = 0; i < ndirs; i++) {
        const struct node *d = dirs[i];
        int nl;
        uint8_t name[2 * JOLIET_MAX];
        if (!d->parent) {
            nl = 1;
            name[0] = 0;
        } else if (j) {
            nl = d->jlen * 2;
            for (int k = 0; k < d->jlen; k++)
                be16(name + 2 * k, d->jname[k]);
        } else {
            nl = (int)strlen(d->iso);
            memcpy(name, d->iso, (size_t)nl);
        }
        uint32_t need = 8 + (uint32_t)nl + (nl & 1);
        if (o + need > sizeof buf) {
            fprintf(stderr, "mkiso: the path table is too big\n");
            exit(1);
        }
        uint8_t *e = buf + o;
        memset(e, 0, need);
        e[0] = (uint8_t)nl;
        uint32_t ext = j ? d->jextent : d->extent;
        uint16_t parent = d->parent ? (j ? d->parent->jnumber : d->parent->number) : 1;
        if (big) {
            be32(e + 2, ext);
            be16(e + 6, parent);
        } else {
            le32(e + 2, ext);
            le16(e + 6, parent);
        }
        memcpy(e + 8, name, (size_t)nl);
        o += need;
    }
    if (w) {
        fwrite(buf, 1, o, w);
        static const uint8_t zero[SECTOR];
        if (o % SECTOR)
            fwrite(zero, 1, SECTOR - o % SECTOR, w);
    }
    return o;
}

static uint32_t sectors(uint64_t bytes)
{
    return (uint32_t)((bytes + SECTOR - 1) / SECTOR);
}

/* Files' data: each its extent, in folder order. */
static uint32_t place_files(uint32_t at)
{
    for (int i = 0; i < ndirs; i++)
        for (int k = 0; k < dirs[i]->nkids; k++) {
            struct node *f = dirs[i]->iso_order[k];
            if (f->is_dir || f->is_link)
                continue;
            f->extent = at;
            at += sectors(f->size);
        }
    return at;
}

static int write_files(FILE *w)
{
    static uint8_t buf[64 * 1024];
    for (int i = 0; i < ndirs; i++)
        for (int k = 0; k < dirs[i]->nkids; k++) {
            struct node *f = dirs[i]->iso_order[k];
            if (f->is_dir || f->is_link)
                continue;
            FILE *r = fopen(f->path, "rb");
            if (!r) {
                fprintf(stderr, "mkiso: %s: %s\n", f->path, strerror(errno));
                return -1;
            }
            uint64_t done = 0;
            while (done < f->size) {
                size_t want = f->size - done < sizeof buf ? (size_t)(f->size - done) : sizeof buf;
                size_t got = fread(buf, 1, want, r);
                if (!got) {
                    fprintf(stderr, "mkiso: %s: it got shorter while being read\n", f->path);
                    fclose(r);
                    return -1;
                }
                fwrite(buf, 1, got, w);
                done += got;
            }
            fclose(r);
            if (f->size % SECTOR) {
                memset(buf, 0, SECTOR);
                fwrite(buf, 1, SECTOR - f->size % SECTOR, w);
            }
        }
    return 0;
}

/* A string field: padded with spaces (d-characters for the primary). */
static void field(uint8_t *b, int n, const char *s)
{
    memset(b, ' ', (size_t)n);
    memcpy(b, s, strlen(s) < (size_t)n ? strlen(s) : (size_t)n);
}

/* The same in UCS-2 for Joliet (n bytes). */
static void jfield(uint8_t *b, int n, const char *s)
{
    for (int i = 0; i + 1 < n; i += 2)
        be16(b + i, ' ');
    for (int i = 0; s[i] && 2 * i + 1 < n; i++)
        be16(b + 2 * i, (unsigned char)s[i]);
}

static void volume_descriptor(uint8_t *v, int j, const char *label, uint32_t total,
                              uint32_t pt_size, uint32_t l_pt, uint32_t m_pt,
                              const struct node *root)
{
    memset(v, 0, SECTOR);
    v[0] = j ? 2 : 1;
    memcpy(v + 1, "CD001", 5);
    v[6] = 1;
    if (j) {
        jfield(v + 8, 32, "LEPTOS");
        jfield(v + 40, 32, label);
        v[88] = '%';                    /* UCS-2 level 3 */
        v[89] = '/';
        v[90] = 'E';
    } else {
        field(v + 8, 32, "LEPTOS");
        field(v + 40, 32, label);
    }
    both32(v + 80, total);
    both16(v + 120, 1);
    both16(v + 124, 1);
    both16(v + 128, SECTOR);
    both32(v + 132, pt_size);
    le32(v + 140, l_pt);
    be32(v + 148, m_pt);
    uint8_t rec[256];
    record(rec, root, NULL, DOT, j);
    memcpy(v + 156, rec, 34);           /* the root's record, without SUSP */
    v[156] = 34;
    if (j) {
        jfield(v + 190, 128, "");
        jfield(v + 318, 128, "");
        jfield(v + 446, 128, "");
        jfield(v + 574, 128, "LEPTOS MKISO");
        jfield(v + 702, 37, "");
        jfield(v + 739, 37, "");
        jfield(v + 776, 37, "");
    } else {
        field(v + 190, 128, "");
        field(v + 318, 128, "");
        field(v + 446, 128, "");
        field(v + 574, 128, "LEPTOS MKISO");
        field(v + 702, 37, "");
        field(v + 739, 37, "");
        field(v + 776, 37, "");
    }
    vd_time(v + 813, now);
    vd_time(v + 830, now);
    memset(v + 847, '0', 16);           /* never expires */
    memset(v + 864, '0', 16);           /* effective now */
    v[881] = 1;
}

static void usage(void)
{
    fprintf(stderr, "usage: mkiso [-V LABEL] [-no-rock] [-q] -o IMAGE.iso FOLDER\n");
    exit(2);
}

int main(int argc, char **argv)
{
    const char *out = NULL, *folder = NULL, *label_arg = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-o") && i + 1 < argc)
            out = argv[++i];
        else if (!strcmp(argv[i], "-V") && i + 1 < argc)
            label_arg = argv[++i];
        else if (!strcmp(argv[i], "-no-rock"))
            rock = 0;
        else if (!strcmp(argv[i], "-q"))
            quiet = 1;
        else if (argv[i][0] == '-' || folder)
            usage();
        else
            folder = argv[i];
    }
    if (!out || !folder)
        usage();
    now = time(NULL);

    struct node *root = scan(folder, "", NULL);
    if (!root || !root->is_dir) {
        fprintf(stderr, "mkiso: %s: not a folder\n", folder);
        return 1;
    }
    name_kids(root);
    list_dirs(root);

    /* The label: d-characters, 32 at most; the folder's name if none. */
    char label[33];
    const char *src = label_arg;
    if (!src) {
        src = strrchr(folder, '/');
        src = src && src[1] ? src + 1 : folder;
    }
    int ll = 0;
    for (const char *p = src; *p && ll < 32; p++) {
        int c = *p >= 'a' && *p <= 'z' ? *p - 32 : (unsigned char)*p;
        label[ll++] = d_char(c) ? (char)c : '_';
    }
    label[ll] = '\0';
    if (!ll)
        strcpy(label, "CDROM");

    /* Where everything goes. */
    uint32_t pt = path_table(0, 0, NULL), jpt = path_table(1, 0, NULL);
    uint32_t at = 19;
    uint32_t l_pt = at;  at += sectors(pt);
    uint32_t m_pt = at;  at += sectors(pt);
    uint32_t jl_pt = at; at += sectors(jpt);
    uint32_t jm_pt = at; at += sectors(jpt);
    /* Folder sizes do not depend on extents: two passes settle them. */
    for (int i = 0; i < ndirs; i++) {
        dirs[i]->dir_bytes = dir_records(dirs[i], 0, NULL);
        dirs[i]->jdir_bytes = dir_records(dirs[i], 1, NULL);
    }
    for (int i = 0; i < ndirs; i++) {
        dirs[i]->extent = at;
        at += dirs[i]->dir_bytes / SECTOR;
    }
    for (int i = 0; i < ndirs; i++) {
        dirs[i]->jextent = at;
        at += dirs[i]->jdir_bytes / SECTOR;
    }
    uint32_t total = place_files(at);

    FILE *w = fopen(out, "wb");
    if (!w) {
        fprintf(stderr, "mkiso: %s: %s\n", out, strerror(errno));
        return 1;
    }
    static uint8_t sec[SECTOR];
    memset(sec, 0, SECTOR);
    for (int i = 0; i < 16; i++)
        fwrite(sec, 1, SECTOR, w);
    volume_descriptor(sec, 0, label, total, pt, l_pt, m_pt, root);
    fwrite(sec, 1, SECTOR, w);
    volume_descriptor(sec, 1, label, total, jpt, jl_pt, jm_pt, root);
    fwrite(sec, 1, SECTOR, w);
    memset(sec, 0, SECTOR);
    sec[0] = 255;
    memcpy(sec + 1, "CD001", 5);
    sec[6] = 1;
    fwrite(sec, 1, SECTOR, w);
    path_table(0, 0, w);
    path_table(0, 1, w);
    path_table(1, 0, w);
    path_table(1, 1, w);
    for (int i = 0; i < ndirs; i++)
        dir_records(dirs[i], 0, w);
    for (int i = 0; i < ndirs; i++)
        dir_records(dirs[i], 1, w);
    int r = write_files(w);
    if (fclose(w) != 0 || r < 0) {
        fprintf(stderr, "mkiso: %s: could not be written whole\n", out);
        unlink(out);
        return 1;
    }
    if (!quiet)
        printf("mkiso: %s: '%s', %llu files (%llu KiB) in %d folders, %u KiB\n", out, label,
               (unsigned long long)files, (unsigned long long)(file_bytes / 1024), ndirs,
               total * 2);
    return 0;
}
