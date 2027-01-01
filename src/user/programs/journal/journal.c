/*
 * journal - shows the kernel log.
 *
 * Arguments (from the kernel, until there is a real command line):
 *   follow  0 = print and exit; 1 = keep printing new lines as they appear
 *   tail    0 = the whole log; N = only the last N lines
 *
 * Text mode for now. When the window manager exists, the same reading code
 * will feed a window instead of the console.
 */

#include "rat.h"

#define CHUNK 512
#define POLL_MS 100

/* Lines are collected and written one at a time: the kernel puts the
   "[journal]" prefix in front of every write, so a write must not stop in
   the middle of a line. */
static char line[160];
static size_t line_len;

static void flush_line(void)
{
    if (line_len) {
        sys_write(line, line_len);
        line_len = 0;
    }
}

static void put(char c)
{
    if (c == '\r')
        return;                 /* the console's "back to column 0" */
    line[line_len++] = c;
    if (c == '\n' || line_len == sizeof(line))
        flush_line();
}

/* Read the next chunk of the log; advances *offset. */
static int64_t read_chunk(uint64_t *offset, char *buf, uint64_t *lost)
{
    struct rat_klog_read req = {
        .offset = *offset,
        .buffer = (uint64_t)buf,
        .length = CHUNK,
    };
    int64_t n = sys_klog_read(&req);
    if (n >= 0) {
        *offset = req.next_offset;
        *lost = req.lost;
    }
    return n;
}

int main(uint64_t follow, uint64_t tail)
{
    char buf[CHUNK];
    uint64_t offset = 0, lost = 0;
    int64_t n;

    /* Pass 1: count the lines, to know where the last `tail` start. */
    uint64_t total_lines = 0;
    while ((n = read_chunk(&offset, buf, &lost)) > 0)
        for (int64_t i = 0; i < n; i++)
            if (buf[i] == '\n')
                total_lines++;
    if (n < 0) {
        rat_printf("cannot read the kernel log (error %ld)\n", n);
        return 1;
    }

    uint64_t skip = (tail && total_lines > tail) ? total_lines - tail : 0;
    rat_printf("--- kernel log: %lu lines, showing the last %lu%s ---\n",
               total_lines, total_lines - skip, follow ? ", following" : "");

    /* Pass 2: print, skipping the first `skip` lines. */
    offset = 0;
    uint64_t line_number = 0;
    for (;;) {
        n = read_chunk(&offset, buf, &lost);
        if (n < 0)
            return 1;
        if (lost) {
            flush_line();
            rat_printf("[... %lu bytes lost: overwritten before they were read ...]\n", lost);
        }
        if (n == 0) {
            if (!follow)
                break;
            flush_line();
            sys_sleep(POLL_MS);     /* nothing new: check again later */
            continue;
        }
        for (int64_t i = 0; i < n; i++) {
            if (line_number >= skip)
                put(buf[i]);
            if (buf[i] == '\n')
                line_number++;
        }
    }

    flush_line();
    print("--- end of kernel log ---\n");
    return 0;
}
