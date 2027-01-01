#include "automount.h"
#include "fs.h"
#include "rat.h"

/* The name a volume gets, before any -2 for a clash. */
static void base_name(char *out, size_t n, const char *label, size_t label_len,
                      const uint8_t uuid[16], const char *device)
{
    size_t len = 0;
    if (label)
        while (len < label_len && label[len])
            len++;
    if (len) {
        if (len >= n)
            len = n - 1;
        for (size_t i = 0; i < len; i++) {
            char c = label[i];
            out[i] = (c == '/' || (unsigned char)c < ' ' || c == 127 || (i == 0 && c == '.'))
                   ? '_' : c;
        }
        out[len] = '\0';
        return;
    }
    int any = 0;
    for (int i = 0; uuid && i < 16; i++)
        any |= uuid[i];
    if (any && n >= 37) {
        static const char hex[] = "0123456789abcdef";
        size_t o = 0;
        for (int i = 0; i < 16; i++) {
            if (i == 4 || i == 6 || i == 8 || i == 10)
                out[o++] = '-';
            out[o++] = hex[uuid[i] >> 4];
            out[o++] = hex[uuid[i] & 15];
        }
        out[o] = '\0';
        return;
    }
    rat_snprintf(out, n, "%s", device);
}

/* Is something mounted at `at` already? */
static int taken(const char *at)
{
    static struct mount_entry table[MOUNT_MAX];
    int64_t count = fs_mount_list(table, MOUNT_MAX);
    for (int64_t i = 0; i < count && i < MOUNT_MAX; i++)
        if (!strcmp(table[i].at, at))
            return 1;
    return 0;
}

int64_t automount(const char *server, const char *label, size_t label_len,
                  const uint8_t uuid[16], const char *device, char *at, size_t n)
{
    char name[40];
    base_name(name, sizeof name, label, label_len, uuid, device);
    rat_snprintf(at, n, "/mnt/%s", name);
    for (int k = 2; taken(at); k++) {
        if (k > 99)
            return RAT_EEXIST;
        rat_snprintf(at, n, "/mnt/%s-%d", name, k);
    }
    int64_t r = fs_mkdir("/mnt", 0755);
    if (r < 0 && r != RAT_EEXIST)
        return r;
    r = fs_mkdir(at, 0755);
    if (r < 0 && r != RAT_EEXIST)
        return r;
    return fs_mount(at, server);
}
