/* needs - a manifest's "needs" and whether /lib meets them (needs.h). */
#include "needs.h"
#include "rat.h"
#include "fs.h"

static const char *skip_ws(const char *p)
{
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
        p++;
    return p;
}

/* A JSON string at p (after its opening quote) into out: past its end, or
   NULL. Escapes are taken as the character after the backslash. */
static const char *read_string(const char *p, char *out, size_t cap)
{
    size_t n = 0;
    for (; *p && *p != '"'; p++) {
        if (*p == '\\' && p[1])
            p++;
        if (n + 1 >= cap)
            return NULL;
        out[n++] = *p;
    }
    if (*p != '"')
        return NULL;
    out[n] = '\0';
    return p + 1;
}

/* A plain path under /lib: letters, digits, ._+- and /, no "..", no
   leading or doubled /. */
static int plain_lib(const char *s)
{
    if (!s[0] || s[0] == '/')
        return 0;
    for (const char *p = s; *p; p++) {
        char c = *p;
        int ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                 c == '.' || c == '_' || c == '+' || c == '-' || c == '/';
        if (!ok || (c == '/' && (p[1] == '/' || p[1] == '\0')))
            return 0;
        if (c == '.' && p[1] == '.')
            return 0;
    }
    return 1;
}

static int plain_version(const char *s)
{
    if (!s[0])
        return 0;
    for (; *s; s++)
        if (!((*s >= '0' && *s <= '9') || *s == '.'))
            return 0;
    return 1;
}

int needs_parse(const char *manifest, struct need *out, int max)
{
    const char *p = manifest;
    for (;;) {                                  /* the key "needs" */
        while (*p && *p != '"')
            p++;
        if (!*p)
            return 0;
        if (!memcmp(p, "\"needs\"", 7)) {
            p = skip_ws(p + 7);
            if (*p == ':')
                break;
        }
        p++;
    }
    p = skip_ws(p + 1);
    if (*p++ != '[')
        return -1;
    int n = 0;
    for (;;) {
        p = skip_ws(p);
        if (*p == ']')
            return n;
        if (n >= max)
            return -1;
        struct need *e = &out[n];
        e->lib[0] = e->min[0] = '\0';
        if (*p == '"') {                        /* "libfoo.so.1" */
            p = read_string(p + 1, e->lib, sizeof e->lib);
            if (!p)
                return -1;
        } else if (*p == '{') {                 /* { "lib": ..., "min": ... } */
            p = skip_ws(p + 1);
            while (*p != '}') {
                char key[16], val[NEED_LIB_MAX];
                if (*p != '"' || !(p = read_string(p + 1, key, sizeof key)))
                    return -1;
                p = skip_ws(p);
                if (*p++ != ':')
                    return -1;
                p = skip_ws(p);
                if (*p == '"') {
                    if (!(p = read_string(p + 1, val, sizeof val)))
                        return -1;
                } else {                        /* a bare number: "min": 1.2 */
                    size_t k = 0;
                    while ((*p >= '0' && *p <= '9') || *p == '.')
                        if (k + 1 < sizeof val)
                            val[k++] = *p++;
                        else
                            return -1;
                    if (!k)
                        return -1;
                    val[k] = '\0';
                }
                if (!strcmp(key, "lib")) {
                    if (strlen(val) >= sizeof e->lib)
                        return -1;
                    memcpy(e->lib, val, strlen(val) + 1);
                } else if (!strcmp(key, "min")) {
                    if (strlen(val) >= sizeof e->min || !plain_version(val))
                        return -1;
                    memcpy(e->min, val, strlen(val) + 1);
                }                               /* other keys: for later */
                p = skip_ws(p);
                if (*p == ',')
                    p = skip_ws(p + 1);
                else if (*p != '}')
                    return -1;
            }
            p++;
        } else {
            return -1;
        }
        if (!plain_lib(e->lib))
            return -1;
        n++;
        p = skip_ws(p);
        if (*p == ',')
            p++;
        else if (*p != ']')
            return -1;
    }
}

int needs_version_cmp(const char *a, const char *b)
{
    while (*a || *b) {
        unsigned long x = 0, y = 0;
        while (*a >= '0' && *a <= '9')
            x = x * 10 + (unsigned long)(*a++ - '0');
        while (*b >= '0' && *b <= '9')
            y = y * 10 + (unsigned long)(*b++ - '0');
        if (x != y)
            return x < y ? -1 : 1;
        if (*a == '.')
            a++;
        if (*b == '.')
            b++;
        if ((*a && (*a < '0' || *a > '9')) || (*b && (*b < '0' || *b > '9')))
            break;                              /* not a release: stop */
    }
    return 0;
}

int need_check(const struct need *n, char *have, size_t cap)
{
    char path[NEED_LIB_MAX + 8];
    size_t ll = strlen(n->lib);
    memcpy(path, "/lib/", 5);
    memcpy(path + 5, n->lib, ll + 1);
    if (cap)
        have[0] = '\0';
    struct fs_stat st;
    int64_t h = fs_open(path, FS_READ_ACCESS, 0, &st);
    if (h < 0)
        return NEED_MISSING;
    fs_close((uint32_t)h);
    if (!n->min[0])
        return NEED_MET;

    /* Its release: the highest of the files <lib>.<release> beside it. */
    const char *slash = NULL;
    for (const char *p = path; *p; p++)
        if (*p == '/')
            slash = p;
    char dir[NEED_LIB_MAX + 8];
    size_t dl = (size_t)(slash - path);
    memcpy(dir, path, dl);
    dir[dl] = '\0';
    const char *base = slash + 1;
    size_t bl = strlen(base);
    char best[NEED_VERSION_MAX] = "";
    int64_t d = fs_open(dir, FS_READ_ACCESS, 0, &st);
    if (d >= 0) {
        for (uint64_t i = 0;;) {
            char nm[FS_NAME_MAX];
            struct fs_stat es;
            int64_t r = fs_list((uint32_t)d, i, nm, &es);
            if (r < 0)
                break;
            i = (uint64_t)r + 1;
            const char *rel = nm + bl + 1;
            if (strlen(nm) > bl + 1 && !memcmp(nm, base, bl) && nm[bl] == '.' && plain_version(rel) &&
                strlen(rel) < sizeof best && (!best[0] || needs_version_cmp(rel, best) > 0))
                memcpy(best, rel, strlen(rel) + 1);
        }
        fs_close((uint32_t)d);
    }
    /* libfoo.so.1.4.0 for a need of libfoo.so.1: 1.4.0 is the whole
       release, the 1 included (the soname's number is its first part). */
    char rel[NEED_VERSION_MAX * 2] = "";
    if (best[0]) {
        const char *num = base + bl;            /* the soname's own number */
        while (num > base && ((num[-1] >= '0' && num[-1] <= '9') || num[-1] == '.'))
            num--;
        if (*num == '.')
            num++;
        size_t nl = strlen(base + (num - base));
        if (nl && nl + 1 + strlen(best) < sizeof rel) {
            memcpy(rel, num, nl);
            rel[nl] = '.';
            memcpy(rel + nl + 1, best, strlen(best) + 1);
        } else if (strlen(best) < sizeof rel) {
            memcpy(rel, best, strlen(best) + 1);
        }
    }
    if (cap) {
        size_t k = strlen(rel) < cap - 1 ? strlen(rel) : cap - 1;
        memcpy(have, rel, k);
        have[k] = '\0';
    }
    if (!rel[0] || needs_version_cmp(rel, n->min) < 0)
        return NEED_OLD;
    return NEED_MET;
}

int needs_first_unmet(const char *manifest, struct need out[NEEDS_MAX], int *why, char *have,
                      size_t cap)
{
    int n = needs_parse(manifest, out, NEEDS_MAX);
    if (n < 0)
        return -2;
    for (int i = 0; i < n; i++) {
        int r = need_check(&out[i], have, cap);
        if (r != NEED_MET) {
            *why = r;
            return i;
        }
    }
    return -1;
}
