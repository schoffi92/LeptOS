/*
 * drvtest - a driver that ends leaves its device stopped (K6 of the kernel
 * review).
 *
 * There is no IOMMU: a device with bus mastering on writes into physical
 * memory wherever its driver told it to. When the driver ends, its DMA
 * pages are freed and handed out again, so the kernel must first stop the
 * device: bus mastering off, interrupts off.
 *
 * It kills the network driver (e1000d: its receive ring is live DMA), waits
 * until it is gone, and looks in the kernel log for the kernel's line
 * "driver 'e1000d' (pid N) ended: PCI bb:dd.f stopped". Run last, after
 * every other test (the network is gone afterwards); needs root (kill, log).
 * SKIP without e1000d.
 */

#include <rat/abi.h>

#include "rat.h"

#define DRIVER "e1000d"
#define MAX_PROCS 256

static struct rat_procinfo procs[MAX_PROCS];
static char log[8192 + 1];

static int64_t find(const char *name)
{
    struct rat_procstat req = { .buffer = (uint64_t)procs, .max = MAX_PROCS };
    int64_t n = sys_procstat(&req);
    for (int64_t i = 0; i < n; i++)
        if (!strcmp(procs[i].name, name) && procs[i].state == 0)
            return (int64_t)procs[i].pid;
    return -1;
}

/* The last 8 KiB of the kernel log, 0-terminated. */
static void read_log_tail(void)
{
    struct rat_klog_read r = { .offset = ~(uint64_t)0, .buffer = (uint64_t)log, .length = 1 };
    sys_klog_read(&r);                  /* just for next_offset: the end */
    uint64_t end = r.next_offset;
    uint64_t pos = end > 8192 ? end - 8192 : 0, got = 0;
    while (pos < end && got < 8192) {
        r = (struct rat_klog_read){ .offset = pos, .buffer = (uint64_t)(log + got),
                                    .length = 8192 - got < RAT_KLOG_READ_MAX ? 8192 - got
                                                                             : RAT_KLOG_READ_MAX };
        int64_t n = sys_klog_read(&r);
        if (n <= 0)
            break;
        got += (uint64_t)n;
        pos = r.next_offset;
    }
    log[got] = 0;
}

static const char *find_text(const char *hay, const char *needle)
{
    size_t n = strlen(needle);
    for (; *hay; hay++)
        if (!memcmp(hay, needle, n))
            return hay;
    return 0;
}

int main(void)
{
    int64_t pid = find(DRIVER);
    if (pid < 0) {
        rat_printf("drvtest: SKIP no %s running\n", DRIVER);
        return 0;
    }
    sys_watch((uint64_t)pid);
    int64_t r = sys_kill((uint64_t)pid);
    if (r < 0) {
        rat_printf("drvtest: FAIL kill %s (pid %ld): %ld\n", DRIVER, (long)pid, (long)r);
        return 1;
    }
    for (int tries = 0; tries < 50; tries++) {
        struct rat_message msg;
        if (sys_receive_timeout(&msg, 100) == RAT_KERNEL_PID && msg.type == RAT_MSG_EXITED)
            break;
    }

    char want[64];
    rat_snprintf(want, sizeof want, "driver '%s' (pid %ld) ended: PCI ", DRIVER, (long)pid);
    read_log_tail();
    const char *line = find_text(log, want);
    const char *nl = line ? find_text(line, "\n") : 0;
    if (line && nl && find_text(line, " stopped") && find_text(line, " stopped") < nl) {
        char shown[96];
        size_t n = (size_t)(nl - line) < sizeof shown - 1 ? (size_t)(nl - line) : sizeof shown - 1;
        memcpy(shown, line, n);
        shown[n] = 0;
        rat_printf("drvtest: PASS the kernel stopped the device: \"%s\"\n", shown);
        rat_printf("drvtest: all passed\n");
        return 0;
    }
    rat_printf("drvtest: FAIL %s (pid %ld) ended, but the kernel did not stop its device (no \"%sbb:dd.f stopped\" in its log)\n",
               DRIVER, (long)pid, want);
    return 1;
}
