/* user_home: find the current user's home in /etc/passwd. See userdir.h. */

#include "userdir.h"
#include "rat.h"
#include "fs.h"

int user_home(char *out, size_t sz)
{
    uint32_t uid, gid;
    sys_getcred(&uid, &gid);

    struct fs_stat st;
    int64_t h = fs_open("/etc/passwd", FS_READ_ACCESS, 0, &st);
    if (h < 0)
        return 0;
    char buf[1024];
    uint64_t got = 0;
    while (got < sizeof buf) {
        int64_t n = fs_read((uint32_t)h, got, buf + got, sizeof buf - got);
        if (n <= 0) break;
        got += (uint64_t)n;
    }
    fs_close((uint32_t)h);

    /* Each line: name:x:uid:gid:gecos:home:shell */
    size_t i = 0;
    while (i < got) {
        size_t start = i;
        while (i < got && buf[i] != '\n') i++;
        size_t end = i;
        if (i < got) i++;

        const char *field[7];
        size_t flen[7];
        int nf = 0;
        size_t fstart = start;
        for (size_t j = start; j <= end && nf < 7; j++)
            if (j == end || buf[j] == ':') {
                field[nf] = buf + fstart;
                flen[nf] = j - fstart;
                nf++;
                fstart = j + 1;
            }
        if (nf < 6)
            continue;

        uint32_t u = 0;
        int ok = flen[2] > 0;
        for (size_t j = 0; j < flen[2]; j++) {
            char c = field[2][j];
            if (c < '0' || c > '9') { ok = 0; break; }
            u = u * 10 + (uint32_t)(c - '0');
        }
        if (ok && u == uid) {
            size_t take = flen[5] < sz - 1 ? flen[5] : sz - 1;
            memcpy(out, field[5], take);
            out[take] = '\0';
            return take > 0;
        }
    }
    return 0;
}

/* ---- Languages (see userdir.h) ------------------------------------------ */

static int64_t read_small(const char *path, char *buf, size_t max)
{
    struct fs_stat st;
    int64_t h = fs_open(path, FS_READ_ACCESS, 0, &st);
    if (h < 0)
        return h;
    uint64_t got = 0;
    while (got < max - 1) {
        int64_t n = fs_read((uint32_t)h, got, buf + got, max - 1 - got);
        if (n <= 0) break;
        got += (uint64_t)n;
    }
    fs_close((uint32_t)h);
    buf[got] = '\0';
    return (int64_t)got;
}

/* The value of `key=` in text (key at a line's start), into out. */
static int line_value(const char *text, const char *key, char *out, size_t sz)
{
    size_t k = strlen(key);
    for (const char *p = text; *p; ) {
        size_t m = 0;
        while (m < k && p[m] == key[m]) m++;          /* stops at the text's end too */
        if (m == k && p[k] == '=') {
            p += k + 1;
            size_t n = 0;
            while (p[n] && p[n] != '\n' && p[n] != '\r') n++;
            while (n && (p[n - 1] == ' ' || p[n - 1] == '\t')) n--;
            if (n >= sz) n = sz - 1;
            memcpy(out, p, n);
            out[n] = '\0';
            return 1;
        }
        while (*p && *p != '\n') p++;
        if (*p) p++;
    }
    return 0;
}

int lang_code_ok(const char *code)
{
    size_t n = 0;
    for (; code[n]; n++) {
        char c = code[n];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'))
            return 0;
    }
    return n > 0 && n < LANG_CODE_MAX;
}

int lang_code_of(const char *lang, char *out, size_t sz)
{
    if (!lang)
        return 0;
    size_t n = 0;
    while (lang[n] && lang[n] != '.' && lang[n] != '@') n++;
    if (n == 0 || n >= sz || n >= LANG_CODE_MAX)
        return 0;
    memcpy(out, lang, n);
    out[n] = '\0';
    if (!strcmp(out, "C") || !strcmp(out, "POSIX") || !lang_code_ok(out)) {
        out[0] = '\0';
        return 0;
    }
    return 1;
}

int lang_list(void (*fn)(const char *code, const char *name, void *arg), void *arg)
{
    struct fs_stat st;
    int64_t d = fs_open(LANG_DIR, FS_READ_ACCESS, 0, &st);
    if (d < 0)
        return (int)d;
    int count = 0;
    char file[FS_NAME_MAX];
    for (int64_t i = 0; (i = fs_list((uint32_t)d, (uint64_t)i, file, &st)) >= 0; i++) {
        size_t n = strlen(file);
        if (st.type != FS_TYPE_FILE || n <= 4 || strcmp(file + n - 4, ".txt"))
            continue;
        file[n - 4] = '\0';
        if (!lang_code_ok(file))
            continue;
        char path[FS_NAME_MAX + sizeof LANG_DIR + 8], text[512], name[LANG_NAME_MAX];
        size_t pl = strlen(LANG_DIR);
        memcpy(path, LANG_DIR, pl);
        path[pl] = '/';
        memcpy(path + pl + 1, file, n - 4);
        memcpy(path + pl + 1 + n - 4, ".txt", 5);
        if (read_small(path, text, sizeof text) < 0 || !line_value(text, "name", name, sizeof name) || !name[0]) {
            size_t c = strlen(file);
            memcpy(name, file, c + 1);
        }
        count++;
        if (fn) fn(file, name, arg);
    }
    fs_close((uint32_t)d);
    return count;
}

/* <appdata>/locale, or ~/.config/locale. */
static int locale_path(const char *appdata, char *out, size_t sz)
{
    char home[256];
    const char *dir = appdata;
    size_t n;
    if (!dir || !dir[0]) {
        if (!user_home(home, sizeof home))
            return 0;
        n = strlen(home);
        if (n + 8 >= sizeof home) return 0;
        memcpy(home + n, "/.config", 9);
        dir = home;
    }
    n = strlen(dir);
    if (n + 8 >= sz)
        return 0;
    memcpy(out, dir, n);
    memcpy(out + n, "/locale", 8);
    return 1;
}

int user_lang(const char *appdata, const char *lang_env, char *out, size_t sz)
{
    char path[320], text[256], value[64];
    if (locale_path(appdata, path, sizeof path) && read_small(path, text, sizeof text) >= 0 &&
        line_value(text, "LANG", value, sizeof value) && lang_code_of(value, out, sz))
        return 1;
    if (lang_code_of(lang_env, out, sz))
        return 1;
    size_t n = sizeof LANG_DEFAULT;
    if (n > sz) n = sz;
    memcpy(out, LANG_DEFAULT, n - 1);
    out[n - 1] = '\0';
    return 0;
}

int user_lang_save(const char *appdata, const char *code)
{
    char value[LANG_CODE_MAX + 8];
    if (!lang_code_ok(code))
        return RAT_EINVAL;
    size_t n = strlen(code);
    memcpy(value, code, n);
    memcpy(value + n, ".UTF-8", 7);
    return user_locale_set(appdata, "LANG", value);
}

int user_locale_get(const char *appdata, const char *key, char *out, size_t sz)
{
    char path[320], text[USER_LOCALE_MAX];
    return locale_path(appdata, path, sizeof path) && read_small(path, text, sizeof text) >= 0 &&
           line_value(text, key, out, sz);
}

/* The file is rewritten whole: a comment, the other keys as they were, then
   this one. */
int user_locale_set(const char *appdata, const char *key, const char *value)
{
    char path[320], old[USER_LOCALE_MAX], text[USER_LOCALE_MAX];
    size_t k = strlen(key), v = value ? strlen(value) : 0;
    for (size_t i = 0; i < k; i++)
        if (key[i] == '=' || key[i] == '\n')
            return RAT_EINVAL;
    for (size_t i = 0; i < v; i++)
        if (value[i] == '\n')
            return RAT_EINVAL;
    if (!k)
        return RAT_EINVAL;
    if (!locale_path(appdata, path, sizeof path))
        return RAT_ENOENT;
    if (read_small(path, old, sizeof old) < 0)
        old[0] = '\0';
    static const char head[] = "# The user's locale: LANG (Appearance), HOURS=12|24 (Date and Time).\n"
                               "# Read at login; the clocks follow it at once.\n";
    size_t len = sizeof head - 1;
    memcpy(text, head, len);
    for (const char *p = old; *p; ) {
        const char *e = p;
        while (*e && *e != '\n')
            e++;
        size_t n = (size_t)(e - p);
        int mine = n > k && p[k] == '=' && memcmp(p, key, k) == 0;
        if (n && p[0] != '#' && !mine) {
            if (len + n + 1 >= sizeof text)
                return RAT_ENOSPC;
            memcpy(text + len, p, n);
            len += n;
            text[len++] = '\n';
        }
        p = *e ? e + 1 : e;
    }
    if (v) {                            /* an empty value drops the key */
        if (len + k + v + 2 >= sizeof text)
            return RAT_ENOSPC;
        memcpy(text + len, key, k);
        len += k;
        text[len++] = '=';
        memcpy(text + len, value, v);
        len += v;
        text[len++] = '\n';
    }
    int64_t h = fs_open(path, FS_CREATE | FS_WRITE_ACCESS, 0600, NULL);
    if (h < 0)
        return (int)h;
    fs_truncate((uint32_t)h);
    int64_t w = fs_write((uint32_t)h, 0, text, len);
    fs_close((uint32_t)h);
    return w == (int64_t)len ? 0 : RAT_EIO;
}
