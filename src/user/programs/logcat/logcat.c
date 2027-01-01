/*
 * logcat - prints the log file from the drive, line by line.
 *
 * Argument: tail  0 = the whole file; N = only the last N lines
 */

#include "rat.h"
#include "fs.h"

static char line[160];
static size_t line_len;

static void put(char c)
{
    line[line_len++] = c;
    if (c == '\n' || line_len == sizeof(line)) {
        sys_write(line, line_len);
        line_len = 0;
    }
}

int main(uint64_t tail, uint64_t arg1)
{
    (void)arg1;

    struct fs_stat st;
    int64_t file = fs_open("system.log", FS_READ_ACCESS, 0, &st);
    uint64_t size = st.size;
    if (file < 0) {
        rat_printf("no system.log on the drive (%ld)\n", file);
        return 1;
    }

    /* Pass 1: count the lines, to know where the last `tail` start. */
    char buf[512];
    uint64_t offset = 0, total_lines = 0;
    int64_t n;
    while ((n = fs_read((uint32_t)file, offset, buf, sizeof(buf))) > 0) {
        for (int64_t i = 0; i < n; i++)
            total_lines += buf[i] == '\n';
        offset += (uint64_t)n;
    }
    uint64_t skip = (tail && total_lines > tail) ? total_lines - tail : 0;
    rat_printf("--- system.log on the drive: %lu bytes, %lu lines, showing the last %lu ---\n",
               size, total_lines, total_lines - skip);

    /* Pass 2: print. */
    offset = 0;
    uint64_t line_number = 0;
    while ((n = fs_read((uint32_t)file, offset, buf, sizeof(buf))) > 0) {
        for (int64_t i = 0; i < n; i++) {
            if (line_number >= skip)
                put(buf[i]);
            line_number += buf[i] == '\n';
        }
        offset += (uint64_t)n;
    }
    if (line_len)
        put('\n');
    print("--- end of system.log ---\n");
    return n < 0 ? 2 : 0;
}
