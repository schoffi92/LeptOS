/* auth_check: verify a password against /etc/shadow. See auth.h. */

#include "auth.h"
#include "rat.h"
#include "fs.h"
#include "sha256.h"

#define SHADOW_MAX 4096
static char shadow[SHADOW_MAX + 1];

static const char *next_line(const char *p)
{
    while (*p && *p != '\n')
        p++;
    return *p ? p + 1 : (const char *)0;
}

/* Field `index` (0-based, ':'-separated) of `line`, into out; 0 if absent. */
static int field(const char *line, int index, char *out, size_t size)
{
    for (; index > 0; index--) {
        while (*line && *line != ':' && *line != '\n')
            line++;
        if (*line != ':')
            return 0;
        line++;
    }
    size_t n = 0;
    while (line[n] && line[n] != ':' && line[n] != '\n' && n + 1 < size) {
        out[n] = line[n];
        n++;
    }
    out[n] = '\0';
    return 1;
}

static uint64_t to_number(const char *s, int *ok)
{
    uint64_t v = 0;
    *ok = *s != '\0';
    for (; *s; s++) {
        if (*s < '0' || *s > '9')
            *ok = 0;
        else
            v = v * 10 + (uint64_t)(*s - '0');
    }
    return v;
}

static int hex_value(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

/* Hex text -> bytes; the byte count, or -1. */
static int from_hex(const char *s, uint8_t *out, int max)
{
    int n = 0;
    for (; s[0] && s[1]; s += 2) {
        int hi = hex_value(s[0]), lo = hex_value(s[1]);
        if (hi < 0 || lo < 0 || n == max)
            return -1;
        out[n++] = (uint8_t)(hi << 4 | lo);
    }
    return s[0] ? -1 : n;
}

int auth_has_password(const char *user)
{
    struct fs_stat st;
    int64_t h = fs_open("/etc/shadow", FS_READ_ACCESS, 0, &st);
    if (h < 0)
        return 0;
    int64_t n = st.size < SHADOW_MAX ? fs_read((uint32_t)h, 0, shadow, st.size) : -1;
    fs_close((uint32_t)h);
    if (n < 0)
        return 0;
    shadow[n] = '\0';

    int ok = 0;
    for (const char *l = shadow; l; l = next_line(l)) {
        char name[32], entry[160];
        if (!field(l, 0, name, sizeof name) || strcmp(name, user) != 0 ||
            !field(l, 1, entry, sizeof entry))
            continue;
        /* A real hash begins "pbkdf2-sha256$"; "!" (locked) or empty does not. */
        const char *tag = "pbkdf2-sha256$";
        ok = !memcmp(entry, tag, strlen(tag));
        break;
    }
    sha256_wipe(shadow, sizeof shadow);
    return ok;
}

int auth_check(const char *user, const char *password)
{
    struct fs_stat st;
    int64_t h = fs_open("/etc/shadow", FS_READ_ACCESS, 0, &st);
    if (h < 0)
        return 0;
    int64_t n = st.size < SHADOW_MAX ? fs_read((uint32_t)h, 0, shadow, st.size) : -1;
    fs_close((uint32_t)h);
    if (n < 0)
        return 0;
    shadow[n] = '\0';

    int result = 0;
    for (const char *l = shadow; l; l = next_line(l)) {
        char name[32], entry[160];
        if (!field(l, 0, name, sizeof name) || strcmp(name, user) != 0 ||
            !field(l, 1, entry, sizeof entry))
            continue;

        /* pbkdf2-sha256$iterations$salt$hash */
        char *part[4];
        int parts = 0;
        part[parts++] = entry;
        for (char *p = entry; *p && parts < 4; p++)
            if (*p == '$') {
                *p = '\0';
                part[parts++] = p + 1;
            }
        int ok;
        uint64_t iterations = parts == 4 ? to_number(part[1], &ok) : 0;
        uint8_t salt[64], want[SHA256_SIZE], got[SHA256_SIZE];
        int salt_len = parts == 4 ? from_hex(part[2], salt, sizeof salt) : -1;
        if (parts != 4 || strcmp(part[0], "pbkdf2-sha256") != 0 || !ok || iterations == 0 ||
            iterations > 10000000 || salt_len <= 0 ||
            from_hex(part[3], want, sizeof want) != SHA256_SIZE)
            break;                          /* locked or damaged: no match */
        pbkdf2_sha256(password, strlen(password), salt, (size_t)salt_len,
                      (uint32_t)iterations, got, sizeof got);
        result = sha256_equal(got, want, SHA256_SIZE);
        sha256_wipe(got, sizeof got);
        break;
    }
    sha256_wipe(shadow, sizeof shadow);     /* do not leave the hashes around */
    return result;
}
