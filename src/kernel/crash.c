/*
 * crash.c - the panic screen and the crash record (crash.h).
 *
 * The record: 16 KiB of text with a magic word, its length and a checksum,
 * written at two fixed places in the middle of RAM, in case something
 * uses one of them on the way back up: the first two of 256 MiB, 512 MiB,
 * 1, 2 and 3 GiB that are RAM and free at boot (not under a boot module),
 * taken from the allocator before anything else is. Not at the top of RAM
 * nor in the low megabytes: GRUB uses those on the next boot, before the
 * kernel can look (tried with SeaBIOS and OVMF; the middle survived).
 *
 * A warm reset leaves RAM as it was on most PCs and in VirtualBox and
 * QEMU; switching off loses it. A record found at boot stays offered
 * (SYS_CRASH) until crashsave has written it to /var/log and forgets it.
 *
 * The backtrace follows the frame pointers (the kernel is built with
 * -fno-omit-frame-pointer) and names each return address from the symbol
 * table of the kernel's own file, which GRUB loads once more as the boot
 * module "kernel" (for the installer).
 */

#include "crash.h"
#include "kernel.h"
#include "console.h"
#include "klog.h"
#include "boot_modules.h"
#include "memory/pmm.h"
#include "memory/vmm.h"
#include "hardware/timer.h"
#include "hardware/pit.h"
#include "hardware/power.h"
#include "hardware/io.h"

#define REC_SIZE    (16 * 1024)
#define REC_PAGES   (REC_SIZE / 4096)
#define REC_MAGIC   0x48535243u         /* "CRSH" */
#define REC_VERSION 1
#define REC_TEXT    (REC_SIZE - 16)

struct record {
    uint32_t magic, version, len, sum;
    char text[REC_TEXT];
};

static int ready;                       /* crash_init has run (the direct map is there) */
#define PLACES_MAX 2
static uint64_t places[PLACES_MAX];     /* physical addresses we may write */
static int nplaces;
static char saved[REC_TEXT];            /* the last boot's record */
static uint64_t saved_len;
static unsigned restart_s;              /* panic=<s>; 0: stay */

/* ---- The record ----------------------------------------------------------- */

static uint32_t checksum(const char *p, uint32_t len)
{
    uint32_t h = 2166136261u;           /* FNV-1a */
    for (uint32_t i = 0; i < len; i++) {
        h ^= (uint8_t)p[i];
        h *= 16777619u;
    }
    return h ^ len;
}

static int record_valid(const struct record *r)
{
    return r->magic == REC_MAGIC && r->version == REC_VERSION && r->len <= REC_TEXT &&
           r->sum == checksum(r->text, r->len);
}

void crash_claim(void)
{
    static const uint64_t candidates[] = { 0x10000000ull, 0x20000000ull, 0x40000000ull,
                                           0x80000000ull, 0xC0000000ull };
    for (unsigned i = 0; i < sizeof candidates / sizeof candidates[0] && nplaces < PLACES_MAX; i++) {
        uint64_t at = candidates[i];
        if (pmm_is_ram(at) && pmm_is_ram(at + REC_SIZE - 1) && pmm_claim(at, REC_PAGES) == 0)
            places[nplaces++] = at;
    }
}

static unsigned parse_seconds(const char *cmdline)
{
    for (const char *h = cmdline; *h; h++) {
        if (h != cmdline && h[-1] != ' ')
            continue;
        const char *a = h, *k = "panic=";
        while (*k && *a == *k) {
            a++;
            k++;
        }
        if (*k)
            continue;
        unsigned v = 0;
        while (*a >= '0' && *a <= '9' && v < 3600)
            v = v * 10 + (unsigned)(*a++ - '0');
        return v;
    }
    return 0;
}

void crash_init(const char *cmdline)
{
    restart_s = parse_seconds(cmdline);
    ready = 1;
    for (int i = 0; i < nplaces && !saved_len; i++) {
        const struct record *r = phys_to_virt(places[i]);
        if (record_valid(r)) {
            memcpy(saved, r->text, r->len);
            saved_len = r->len;
        }
    }
    if (nplaces == 2)
        kprintf("Crash record: at %lx and %lx; ", places[0], places[1]);
    else if (nplaces == 1)
        kprintf("Crash record: at %lx only; ", places[0]);
    else
        kprintf("Crash record: no room in RAM this boot; ");
    if (saved_len) {
        /* Its second line is "message: ...". */
        const char *m = saved;
        while (m < saved + saved_len && *m != '\n')
            m++;
        const char *end = m + 1;
        while (end < saved + saved_len && *end != '\n')
            end++;
        kprintf("one from the last boot (%lu bytes), kept for crashsave:\n  ", saved_len);
        for (const char *c = m + 1; c < end && c < saved + saved_len; c++)
            kprintf("%c", *c);
        kprintf("\n");
    } else {
        kprintf("none from the last boot\n");
    }
    if (restart_s)
        kprintf("Crash record: a panic restarts the machine after %u s (panic=)\n", restart_s);
}

uint64_t crash_saved(char *out, uint64_t len)
{
    if (out)
        memcpy(out, saved, len < saved_len ? len : saved_len);
    return saved_len;
}

void crash_forget(void)
{
    saved_len = 0;
    for (int i = 0; i < nplaces; i++) {
        struct record *r = phys_to_virt(places[i]);
        r->magic = 0;
    }
}

/* ---- Text into a buffer (the kernel has no snprintf) ---------------------- */

struct out {
    char *p;
    uint32_t len, cap;
};

static void put_c(struct out *o, char c)
{
    if (o->len < o->cap)
        o->p[o->len++] = c;
}

static void put_s(struct out *o, const char *s)
{
    while (*s)
        put_c(o, *s++);
}

static void put_n(struct out *o, const char *s, uint64_t n)
{
    for (uint64_t i = 0; i < n; i++)
        put_c(o, s[i]);
}

static void put_u(struct out *o, uint64_t v, unsigned base, int width)
{
    char d[24];
    int n = 0;
    do {
        d[n++] = "0123456789abcdef"[v % base];
        v /= base;
    } while (v && n < 24);
    while (n < width && n < 24)
        d[n++] = '0';
    while (n)
        put_c(o, d[--n]);
}

/* ---- Symbols, from the kernel's own ELF file ------------------------------- */

static uint64_t rd(const uint8_t *p, int bytes)
{
    uint64_t v = 0;
    for (int i = bytes - 1; i >= 0; i--)
        v = v << 8 | p[i];
    return v;
}

/* The function `addr` is in, and the offset into it; NULL if unknown. */
static const char *symbol(uint64_t addr, uint64_t *off)
{
    const struct boot_module *m = boot_module_find("kernel");
    if (!m)
        return 0;
    const uint8_t *f = boot_module_data(m);
    uint64_t size = boot_module_size(m);
    if (size < 64 || f[0] != 0x7F || f[1] != 'E' || f[2] != 'L' || f[3] != 'F' || f[4] != 2)
        return 0;
    uint64_t shoff = rd(f + 0x28, 8), shentsize = rd(f + 0x3A, 2), shnum = rd(f + 0x3C, 2);
    if (shentsize < 64 || shoff > size || shnum > (size - shoff) / shentsize)
        return 0;
    for (uint64_t i = 0; i < shnum; i++) {
        const uint8_t *sh = f + shoff + i * shentsize;
        if (rd(sh + 4, 4) != 2)                     /* SHT_SYMTAB */
            continue;
        uint64_t sym_off = rd(sh + 24, 8), sym_size = rd(sh + 32, 8), link = rd(sh + 40, 4);
        if (link >= shnum || sym_off > size || sym_size > size - sym_off)
            return 0;
        const uint8_t *strsh = f + shoff + link * shentsize;
        uint64_t str_off = rd(strsh + 24, 8), str_size = rd(strsh + 32, 8);
        if (str_off > size || str_size > size - str_off)
            return 0;
        /* A function whose extent holds addr; else the nearest start
           below it (a symbol without a size, as assembly ones are). */
        const char *best = 0;
        uint64_t best_value = 0;
        for (uint64_t s = 0; s + 24 <= sym_size; s += 24) {
            const uint8_t *sym = f + sym_off + s;
            uint8_t type = sym[4] & 0xF;
            if (type != 2 && type != 0)             /* STT_FUNC, STT_NOTYPE */
                continue;
            uint64_t value = rd(sym + 8, 8), len = rd(sym + 16, 8), name = rd(sym, 4);
            if (value < KERNEL_VMA || addr < value || name == 0 || name >= str_size)
                continue;
            if (len && addr < value + len) {
                best = (const char *)f + str_off + name;
                best_value = value;
                break;
            }
            if (!len && value >= best_value) {     /* an assembly label, say */
                best = (const char *)f + str_off + name;
                best_value = value;
            }
        }
        if (best) {
            /* The name must end inside the string table. */
            uint64_t n = 0;
            while ((uint64_t)(best - (const char *)f) + n < str_off + str_size && best[n])
                n++;
            if ((uint64_t)(best - (const char *)f) + n >= str_off + str_size)
                return 0;
            *off = addr - best_value;
            return best;
        }
        return 0;
    }
    return 0;
}

/* ---- The backtrace ---------------------------------------------------------- */

#define FRAMES_MAX 16

static int mapped(uint64_t va)
{
    return va >= DIRECT_MAP_BASE && vmm_translate(va) != VMM_NOT_MAPPED &&
           vmm_translate(va + 15) != VMM_NOT_MAPPED;
}

static int backtrace(uint64_t rip, uint64_t rbp, uint64_t *pcs)
{
    int n = 0;
    if (rip >= KERNEL_VMA)
        pcs[n++] = rip;
    for (int guard = 0; n < FRAMES_MAX && guard < 64; guard++) {
        if (!rbp || rbp % 8 || !mapped(rbp))
            break;
        const uint64_t *frame = (const uint64_t *)rbp;
        uint64_t ret = frame[1];
        if (ret < KERNEL_VMA)
            break;                          /* left the kernel (or garbage) */
        pcs[n++] = ret - 1;                 /* inside the call, not after it */
        if (frame[0] <= rbp)
            break;                          /* stacks grow down: frames go up */
        rbp = frame[0];
    }
    return n;
}

/* ---- The clock in the CMOS (read directly: nothing else runs now) ---------- */

static uint8_t cmos(uint8_t reg)
{
    outb(0x70, reg);
    return inb(0x71);
}

static void rtc_now(struct out *o)
{
    for (int i = 0; i < 100000 && (cmos(0x0A) & 0x80); i++)
        ;                                   /* an update under way */
    uint8_t sec = cmos(0x00), min = cmos(0x02), hour = cmos(0x04);
    uint8_t day = cmos(0x07), mon = cmos(0x08), year = cmos(0x09), b = cmos(0x0B);
    int pm = hour & 0x80;
    hour &= 0x7F;
    if (!(b & 0x04)) {                      /* BCD */
        sec = (uint8_t)((sec & 0xF) + (sec >> 4) * 10);
        min = (uint8_t)((min & 0xF) + (min >> 4) * 10);
        hour = (uint8_t)((hour & 0xF) + (hour >> 4) * 10);
        day = (uint8_t)((day & 0xF) + (day >> 4) * 10);
        mon = (uint8_t)((mon & 0xF) + (mon >> 4) * 10);
        year = (uint8_t)((year & 0xF) + (year >> 4) * 10);
    }
    if (!(b & 0x02) && pm)                  /* 12-hour clock */
        hour = (uint8_t)(hour % 12 + 12);
    put_s(o, "20");
    put_u(o, year, 10, 2);
    put_c(o, '-');
    put_u(o, mon, 10, 2);
    put_c(o, '-');
    put_u(o, day, 10, 2);
    put_c(o, ' ');
    put_u(o, hour, 10, 2);
    put_c(o, ':');
    put_u(o, min, 10, 2);
    put_c(o, ':');
    put_u(o, sec, 10, 2);
}

/* ---- The panic --------------------------------------------------------------- */

#define TAIL_MAX (10 * 1024)                /* kernel messages kept in the record */
#define SCREEN_LINES 20                     /* ... and shown */

static char tail[TAIL_MAX];
static struct record scratch;
static char line[96];

/* Wait about a second with interrupts off. */
static void wait_one_second(void)
{
    if (timer_clock_runs_alone()) {
        uint64_t t0 = timer_ns();
        while (timer_ns() - t0 < 1000000000ull)
            __asm__ volatile("pause");
        return;
    }
    for (int i = 0; i < 1000; i++)
        if (!pit_wait_us(1000)) {           /* no PIT either: roughly */
            for (volatile uint64_t n = 0; n < 2000000000ull / 1000 / 4; n++)
                ;
        }
}

__attribute__((noreturn)) void crash_panic(const char *msg, uint64_t rip, uint64_t rbp)
{
    /* 1. What the kernel said last, before the panic says anything. */
    uint64_t total = klog_total(), next, lost;
    uint64_t from = total > TAIL_MAX ? total - TAIL_MAX : 0;
    uint64_t tail_len = klog_read(from, tail, TAIL_MAX, &next, &lost);

    uint64_t pcs[FRAMES_MAX];
    int frames = ready ? backtrace(rip, rbp, pcs) : 0;
    uint64_t up_ns = timer_ns();

    /* 2. The record. */
    struct out o = { scratch.text, 0, REC_TEXT };
    put_s(&o, "LeptOS crash record\nmessage: ");
    put_s(&o, msg);
    put_c(&o, '\n');
    uint32_t when_at = o.len;
    put_s(&o, "when: ");
    rtc_now(&o);
    put_s(&o, " (the PC's clock), ");
    put_u(&o, up_ns / 1000000000ull, 10, 1);
    put_c(&o, '.');
    put_u(&o, up_ns / 1000000ull % 1000, 10, 3);
    put_s(&o, " s after the boot\nbacktrace:\n");
    for (int i = 0; i < frames; i++) {
        uint64_t off = 0;
        const char *name = symbol(pcs[i], &off);
        put_s(&o, "  ");
        put_u(&o, pcs[i], 16, 16);
        put_s(&o, "  ");
        if (name) {
            put_s(&o, name);
            put_s(&o, "+0x");
            put_u(&o, off, 16, 1);
        } else {
            put_s(&o, "?");
        }
        put_c(&o, '\n');
    }
    if (!frames)
        put_s(&o, "  (none)\n");
    uint32_t msgs_at = o.len;
    put_s(&o, "kernel messages before it:\n");
    /* Start at a line boundary. */
    uint64_t t0 = 0;
    if (from)
        while (t0 < tail_len && tail[t0++] != '\n')
            ;
    put_n(&o, tail + t0, tail_len - t0);
    scratch.magic = REC_MAGIC;
    scratch.version = REC_VERSION;
    scratch.len = o.len;
    scratch.sum = checksum(scratch.text, o.len);
    for (int i = 0; ready && i < nplaces; i++)
        memcpy(phys_to_virt(places[i]), &scratch, 16 + o.len);

    /* 3. The screen: the record's head, then the last lines it holds. */
    console_reclaim();
    console_set_color(COLOR_WHITE, COLOR_BLUE);
    console_clear();
    kprintf("\n  LeptOS has stopped: the kernel met an error it cannot recover from.\n\n");
    console_set_color(COLOR_YELLOW, COLOR_BLUE);
    kprintf("  KERNEL PANIC: %s\n\n", msg);
    console_set_color(COLOR_WHITE, COLOR_BLUE);
    /* The record from "when:" down to the messages, as it is. */
    kprintf("  ");
    for (uint32_t c = when_at; c < msgs_at; c++) {
        kprintf("%c", scratch.text[c]);
        if (scratch.text[c] == '\n' && c + 1 < msgs_at)
            kprintf("  ");
    }
    kprintf("\n");
    console_set_color(COLOR_LIGHT_GREY, COLOR_BLUE);
    kprintf("  The last kernel messages:\n");
    uint64_t start = tail_len, lines = 0;
    while (start > t0 && lines <= SCREEN_LINES)
        if (tail[--start] == '\n')
            lines++;
    if (start > t0 || tail[start] == '\n')
        start++;
    while (start < tail_len) {
        uint64_t n = 0;
        while (start + n < tail_len && tail[start + n] != '\n' && n < sizeof line - 1) {
            line[n] = tail[start + n];
            n++;
        }
        line[n] = '\0';
        kprintf("    %s\n", line);
        while (start < tail_len && tail[start] != '\n')
            start++;
        start++;
    }
    console_set_color(COLOR_WHITE, COLOR_BLUE);
    kprintf("\n  %s",
            nplaces && ready ? "A crash record is kept in memory: after a restart (not switching off),\n"
                      "  crashsave writes it to /var/log/crash-*.txt.\n"
                    : "There is no room for a crash record this boot: take a photo of this screen.\n");

    if (!restart_s) {
        kprintf("  Restart the PC with its reset button (or hold the power button).\n");
        for (;;)
            __asm__ volatile("cli; hlt");
    }
    kprintf("  Restarting in %u s (panic=%u) ...\n", restart_s, restart_s);
    for (unsigned s = restart_s; s > 0; s--)
        wait_one_second();
    power_reboot();
    for (;;)
        __asm__ volatile("cli; hlt");
}

/* Not inlined, so the backtrace shows it under the system call. */
__attribute__((noinline)) void crash_test_fault(void)
{
    /* 8 TiB into the direct map: past any RAM, below the heap (16 TiB
       in), so not mapped; a canonical address, so a page fault, not a
       general protection fault. */
    volatile uint64_t *nowhere = (volatile uint64_t *)(DIRECT_MAP_BASE + (8ull << 40));
    (void)*nowhere;
}

void crash_places(uint64_t out[2])
{
    out[0] = nplaces > 0 ? places[0] : 0;
    out[1] = nplaces > 1 ? places[1] : 0;
}
