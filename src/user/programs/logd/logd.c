/*
 * logd - the log service.
 *
 * Collects two kinds of log lines into the file system.log on the drive:
 *   - LOG_WRITE messages from programs: printed and appended as
 *     "pid N: text", then answered with LOG_ACK;
 *   - the kernel log: the kernel sends a RAT_MSG_KLOG notice when it has
 *     logged something; logd reads the new text with klog_read and appends
 *     it as "kernel: text" (not printed: it is on the console already).
 *
 * Dependencies only go one way: logd calls fs, fs calls drive, and
 * neither ever calls logd. A cycle (A waits for B, B waits for A) would be
 * a deadlock, because call() blocks until the other side replies.
 */

#include "rat.h"
#include "fs.h"
#include <rat/log.h>

#define LOG_FILE "system.log"

static int64_t file = -1;

static void append(const char *text, size_t len)
{
    if (file >= 0)
        fs_append((uint32_t)file, text, len);
}

/* ------------------------------------------------------------------------ */
/* The kernel log                                                           */
/* ------------------------------------------------------------------------ */

static uint64_t klog_offset;            /* how far we have read */
static char kline[160] = "kernel: ";
#define KPREFIX 8
static size_t klen = KPREFIX;

static void kernel_char(char c)
{
    if (c == '\r')
        return;
    kline[klen++] = c;
    if (c == '\n' || klen == sizeof(kline)) {
        if (klen > KPREFIX + 1 || c != '\n')    /* skip empty lines */
            append(kline, klen);
        klen = KPREFIX;
    }
}

/* Copy everything new from the kernel log into the file. */
static void read_kernel_log(void)
{
    char buf[512];
    for (;;) {
        struct rat_klog_read req = {
            .offset = klog_offset, .buffer = (uint64_t)buf, .length = sizeof(buf),
        };
        int64_t n = sys_klog_read(&req);
        if (n < 0)
            return;
        klog_offset = req.next_offset;
        if (req.lost) {
            char note[80];
            int len = rat_snprintf(note, sizeof(note),
                                   "kernel: [... %lu bytes of kernel log lost ...]\n", req.lost);
            append(note, (size_t)len);
        }
        if (n == 0)
            return;
        for (int64_t i = 0; i < n; i++)
            kernel_char(buf[i]);
    }
}

/* ------------------------------------------------------------------------ */
/* Main loop                                                                */
/* ------------------------------------------------------------------------ */

int main(uint64_t arg0, uint64_t arg1)
{
    (void)arg0;
    (void)arg1;

    if (sys_register("log") < 0) {
        print("cannot register the name 'log'\n");
        return 1;
    }
    int64_t sub = sys_klog_subscribe();

    /* The filesystem may start after us; fs_open waits for it a while. */
    /* 0600: only root may read it. It holds the kernel log, which not
       every program may read. */
    file = fs_open(LOG_FILE, FS_CREATE | FS_WRITE_ACCESS, 0600, NULL);
    if (file < 0)
        rat_printf("cannot open %s (%ld): logging to the console only\n", LOG_FILE, file);
    else
        rat_printf("log service ready, writing to %s%s\n", LOG_FILE,
                   sub < 0 ? " (no kernel log: subscribe failed)" : " (with the kernel log)");

    /* Everything the kernel logged since boot, before we existed. */
    if (sub >= 0)
        read_kernel_log();

    for (;;) {
        struct rat_message msg;
        int64_t from = sys_receive(&msg);      /* sleeps until a message arrives */
        if (from < 0)
            continue;

        if (from == RAT_KERNEL_PID && msg.type == RAT_MSG_KLOG) {
            read_kernel_log();
        } else if (msg.type == LOG_WRITE) {
            /* Never trust a client to 0-terminate its text. */
            msg.data[RAT_MESSAGE_DATA - 1] = '\0';

            /* `from` was filled in by the kernel: the client cannot fake it. */
            char line[96];
            int n = rat_snprintf(line, sizeof(line), "pid %ld: %s\n",
                                 from, (const char *)msg.data);
            if (n > (int)sizeof(line) - 1)
                n = sizeof(line) - 1;
            sys_write(line, (size_t)n);
            append(line, (size_t)n);

            struct rat_message ack = { .type = LOG_ACK };
            sys_send((uint64_t)from, &ack);
        }
    }
}
