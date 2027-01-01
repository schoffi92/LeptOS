/*
 * hostname.c - the computer's name, for native programs (see hostname.h).
 */
#include "hostname.h"
#include "fs.h"

void hostname_read(char out[HOSTNAME_LEN + 1])
{
    char text[HOSTNAME_FILE];
    struct fs_stat st;
    int64_t n = 0, h = fs_open(HOSTNAME_PATH, FS_READ_ACCESS, 0, &st);
    if (h >= 0) {
        n = fs_read((uint32_t)h, 0, text, sizeof text - 1);
        fs_close((uint32_t)h);
    }
    text[n > 0 ? n : 0] = '\0';
    hostname_parse(text, out);
}
