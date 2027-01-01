/*
 * console.c - the kernel console: boot messages, kprintf, panic.
 *
 * Output goes to the serial port COM1 and to the screen. The screen is one
 * of two kinds, chosen at boot from what GRUB set up:
 *
 *   text mode    VGA text memory at 0xB8000: the card draws the characters
 *   framebuffer  a linear framebuffer in a VBE graphics mode (Multiboot2
 *                framebuffer tag): we draw every character ourselves, pixel
 *                by pixel, with the 4x8 font
 *
 * Both are character grids with the same 16 colours, so everything above
 * the two cell-drawing backends is shared.
 */

#include <stdarg.h>
#include "console.h"
#include "kernel.h"
#include "klog.h"
#include "crash.h"
#include <rat/font4x8.h>
#include "hardware/io.h"
#include "hardware/cpu.h"
#include "hardware/smp.h"
#include "memory/vmm.h"
#include <rat/svga.h>
#include <rat/abi.h>

/* ------------------------------------------------------------------------ */
/* Serial console (COM1)                                                    */
/* ------------------------------------------------------------------------ */

#define COM1 0x3F8

static void serial_init(void)
{
    outb(COM1 + 1, 0x00); /* disable interrupts */
    outb(COM1 + 3, 0x80); /* DLAB on */
    outb(COM1 + 0, 0x01); /* divisor 1 = 115200 baud */
    outb(COM1 + 1, 0x00);
    outb(COM1 + 3, 0x03); /* 8N1, DLAB off */
    outb(COM1 + 2, 0xC7); /* FIFO on, clear, 14-byte threshold */
    outb(COM1 + 4, 0x03); /* DTR + RTS */
}

static void serial_putc(char c)
{
    if (c == '\n')
        serial_putc('\r');
    while (!(inb(COM1 + 5) & 0x20))
        ;
    outb(COM1, (uint8_t)c);
}

static void serial_puts(const char *s)
{
    while (*s)
        serial_putc(*s++);
}

/* ------------------------------------------------------------------------ */
/* Screen state, shared by both backends                                    */
/* ------------------------------------------------------------------------ */

/* SCREEN_NONE: a framebuffer that is not mapped yet (above 4 GiB, until
   console_map_framebuffer); output goes to serial only. */
static enum { SCREEN_TEXT, SCREEN_FB, SCREEN_NONE } screen = SCREEN_TEXT;
static int handed_over;                     /* the display server owns the screen */
static size_t cols = 80, rows = 25;         /* character grid */
static size_t row, col;                     /* where the next character goes */
static uint8_t attr = COLOR_LIGHT_GREY | (COLOR_BLACK << 4);

/* ------------------------------------------------------------------------ */
/* Backend 1: VGA text mode                                                 */
/* ------------------------------------------------------------------------ */

#define VGA_PHYS 0xB8000

/* Physical memory: through start.asm's identity map before paging is set
   up, through the direct map afterwards. */
static inline volatile uint16_t *vga_mem(void)
{
    return (volatile uint16_t *)phys_to_virt(VGA_PHYS);
}

static void vga_cell(size_t r, size_t c, char ch, uint8_t a)
{
    vga_mem()[r * cols + c] = (uint16_t)((uint8_t)ch | (a << 8));
}

static void vga_scroll(void)
{
    for (size_t i = 0; i < cols * (rows - 1); i++)
        vga_mem()[i] = vga_mem()[i + cols];
}

static void vga_update_cursor(void)
{
    uint16_t pos = (uint16_t)(row * cols + col);
    outb(0x3D4, 0x0F);
    outb(0x3D5, (uint8_t)(pos & 0xFF));
    outb(0x3D4, 0x0E);
    outb(0x3D5, (uint8_t)(pos >> 8));
}

/* ------------------------------------------------------------------------ */
/* Backend 2: linear framebuffer, 32 bits per pixel                         */
/* ------------------------------------------------------------------------ */

static struct {
    uint64_t phys;
    uint32_t pitch, width, height;
    uint8_t red_pos, green_pos, blue_pos;
} fb;
static uint8_t *fb_virt;            /* where it is mapped, if not in the direct map */
static int fb_map_pending;          /* console_map_framebuffer has work to do */

static uint32_t scale = 2;          /* each font pixel becomes scale x scale */
static uint32_t cell_w, cell_h;     /* character cell on screen, in pixels */

/* The 16 text-mode colours (the classic CGA palette), as 0xRRGGBB. */
static const uint32_t palette[16] = {
    0x000000, 0x0000AA, 0x00AA00, 0x00AAAA, 0xAA0000, 0xAA00AA, 0xAA5500, 0xAAAAAA,
    0x555555, 0x5555FF, 0x55FF55, 0x55FFFF, 0xFF5555, 0xFF55FF, 0xFFFF55, 0xFFFFFF,
};

/* 0xRRGGBB -> the framebuffer's own pixel layout (GRUB tells us where red,
   green and blue sit; usually blue in the low byte). */
static uint32_t pixel(uint32_t rgb)
{
    return ((rgb >> 16) & 0xFF) << fb.red_pos |
           ((rgb >> 8) & 0xFF) << fb.green_pos |
           (rgb & 0xFF) << fb.blue_pos;
}

static inline uint32_t *fb_line(uint32_t y)
{
    uint8_t *base = fb_virt ? fb_virt : (uint8_t *)phys_to_virt(fb.phys);
    return (uint32_t *)(base + (uint64_t)y * fb.pitch);
}

static void fb_cell(size_t r, size_t c, char ch, uint8_t a)
{
    uint32_t fg = pixel(palette[a & 0x0F]);
    uint32_t bg = pixel(palette[(a >> 4) & 0x0F]);
    uint32_t x0 = (uint32_t)c * cell_w, y0 = (uint32_t)r * cell_h;

    for (uint32_t fy = 0; fy < FONT_HEIGHT; fy++) {
        uint8_t bits = font4x8_row(ch, (int)fy);
        for (uint32_t sy = 0; sy < scale; sy++) {
            uint32_t *line = fb_line(y0 + fy * scale + sy) + x0;
            for (uint32_t fx = 0; fx < FONT_WIDTH; fx++) {
                uint32_t color = (bits & (0x8 >> fx)) ? fg : bg;
                for (uint32_t sx = 0; sx < scale; sx++)
                    line[fx * scale + sx] = color;
            }
        }
    }
}

/* Move everything up one character line. 64 bits at a time: this copies
   almost the whole screen (3 MiB at 1024x768) for every new line. */
static void fb_scroll(void)
{
    uint64_t *dst = (uint64_t *)fb_line(0);
    uint64_t *src = (uint64_t *)fb_line(cell_h);
    uint64_t n = (uint64_t)(rows - 1) * cell_h * fb.pitch / 8;
    for (uint64_t i = 0; i < n; i++)
        dst[i] = src[i];
}

/* ------------------------------------------------------------------------ */
/* The character grid on top of either backend                              */
/* ------------------------------------------------------------------------ */

static void cell(size_t r, size_t c, char ch, uint8_t a)
{
    if (screen == SCREEN_NONE)
        return;
    if (screen == SCREEN_FB)
        fb_cell(r, c, ch, a);
    else
        vga_cell(r, c, ch, a);
}

static void clear_line(size_t r)
{
    for (size_t c = 0; c < cols; c++)
        cell(r, c, ' ', attr);
}

static void scroll(void)
{
    if (screen == SCREEN_FB)
        fb_scroll();
    else if (screen == SCREEN_TEXT)
        vga_scroll();
    clear_line(rows - 1);
    row = rows - 1;
}

static void screen_putc(char c)
{
    if (c == '\n') {
        col = 0;
        row++;
    } else if (c == '\r') {
        col = 0;
    } else if (c == '\t') {
        col = (col + 8) & ~(size_t)7;
    } else {
        cell(row, col, c, attr);
        col++;
    }
    if (col >= cols) {
        col = 0;
        row++;
    }
    if (row >= rows)
        scroll();
}

static void update_cursor(void)
{
    if (screen == SCREEN_TEXT)
        vga_update_cursor();    /* the framebuffer has no hardware cursor */
}

void console_set_color(uint8_t fg, uint8_t bg)
{
    attr = (uint8_t)(fg | (bg << 4));
}

void console_clear(void)
{
    for (size_t r = 0; r < rows; r++)
        clear_line(r);
    row = col = 0;
    update_cursor();
}

/* A status field in the top-right corner of the screen, drawn in inverse
   colours: not part of the scrolling console, not sent to serial, not
   logged. Scrolling moves it up a line; the caller redraws it regularly. */
void console_status(const char *s)
{
    if (handed_over)
        return;
    size_t len = 0;
    while (s[len])
        len++;
    if (len > cols)
        len = cols;

    uint64_t flags = irq_save();
    uint8_t inverse = COLOR_BLACK | (COLOR_LIGHT_GREY << 4);
    for (size_t i = 0; i < len; i++)
        cell(0, cols - len + i, s[i], inverse);
    irq_restore(flags);
}

/* ------------------------------------------------------------------------ */
/* Choosing the screen                                                      */
/* ------------------------------------------------------------------------ */

static int contains(const char *haystack, const char *needle)
{
    for (; *haystack; haystack++) {
        const char *h = haystack, *n = needle;
        while (*n && *h == *n) {
            h++;
            n++;
        }
        if (!*n)
            return 1;
    }
    return 0;
}

void console_init(const struct mb2_info *mbi)
{
    serial_init();
    if (!mbi)
        return;

    const struct mb2_tag_framebuffer *t = NULL;
    const char *cmdline = "";
    mb2_for_each_tag(tag, mbi) {
        if (tag->type == MB2_TAG_FRAMEBUFFER && tag->size >= sizeof(struct mb2_tag_framebuffer))
            t = (const void *)tag;
        if (tag->type == MB2_TAG_CMDLINE)
            cmdline = ((const struct mb2_tag_string *)tag)->string;
    }

    /* Use the framebuffer only if we understand it: direct colour, 32 bits
       per pixel with 8-bit colour fields. Otherwise: text mode. */
    if (!t || t->fb_type != MB2_FB_RGB || t->bpp != 32 ||
        t->red_size != 8 || t->green_size != 8 || t->blue_size != 8 ||
        (uint64_t)t->pitch < (uint64_t)t->width * 4 || t->addr % 4096)
        return;

    fb.phys = t->addr;
    fb.pitch = t->pitch;
    fb.width = t->width;
    fb.height = t->height;
    fb.red_pos = t->red_pos;
    fb.green_pos = t->green_pos;
    fb.blue_pos = t->blue_pos;

    if (contains(cmdline, "font=1"))
        scale = 1;              /* tiny but dense: 256 x 96 at 1024x768 */
    cell_w = FONT_WIDTH * scale;
    cell_h = FONT_HEIGHT * scale;
    cols = fb.width / cell_w;
    rows = fb.height / cell_h;
    screen = SCREEN_FB;

    /* Above 4 GiB (newer UEFI machines put graphics memory there) it is
       outside start.asm's identity map and the direct map: it gets its own
       mapping once the page tables exist, and until then the console
       writes to serial only. A UEFI machine has no text mode to fall back
       to. "fbmap" does the same below 4 GiB, to test it. */
    if (t->addr + (uint64_t)t->pitch * t->height > DIRECT_MAP_LOW || contains(cmdline, "fbmap")) {
        screen = SCREEN_NONE;
        fb_map_pending = 1;
    }
}

void console_map_framebuffer(void)
{
    if (!fb_map_pending)
        return;
    fb_map_pending = 0;
    uint64_t size = ((uint64_t)fb.pitch * fb.height + 4095) & ~(uint64_t)4095;
    for (uint64_t off = 0; off < size; off += 4096)
        if (vmm_map_page(FB_MAP_BASE + off, fb.phys + off, PTE_WRITABLE | PTE_NX | vmm_wc_flags()))
            panic("console: out of memory mapping the framebuffer");   /* at boot */
    fb_virt = (uint8_t *)FB_MAP_BASE;
    screen = SCREEN_FB;
    console_clear();
    kprintf("Console: framebuffer at %lx mapped at %lx (outside the direct map)\n",
            fb.phys, FB_MAP_BASE);
}

int console_framebuffer(struct console_fb *out)
{
    if (screen != SCREEN_FB || fb.red_pos != 16 || fb.green_pos != 8 || fb.blue_pos != 0)
        return 0;
    out->phys = fb.phys;
    out->width = fb.width;
    out->height = fb.height;
    out->pitch = fb.pitch;
    return 1;
}

void console_handover(void)
{
    handed_over = 1;
}

/* A VMware SVGA II card (rat/svga.h): its index port, 0 = none. */
static uint16_t svga_port;

void console_set_svga(uint16_t index_port)
{
    svga_port = index_port;
}

/* The display server, and the picture's size it last reported (0: the
   boot framebuffer's own). */
static uint64_t display_pid;
static uint32_t geo_width, geo_height, geo_pitch;

void console_set_display(uint64_t pid)
{
    display_pid = pid;
}

int64_t console_set_geometry(uint64_t caller, uint32_t width, uint32_t height, uint32_t pitch)
{
    if (!display_pid || caller != display_pid)
        return RAT_EPERM;
    /* In 64 bits: width * 4 must not wrap round to a small number. At least
       one character cell: the panic screen draws rows and cols of them (0
       rows: scroll() writes line -1, above the framebuffer). */
    if (screen != SCREEN_FB || width < cell_w || height < cell_h ||
        (uint64_t)pitch < (uint64_t)width * 4 ||
        (uint64_t)pitch * height > (uint64_t)fb.pitch * fb.height)
        return RAT_EINVAL;
    geo_width = width;
    geo_height = height;
    geo_pitch = pitch;
    return 0;
}

void console_reclaim(void)
{
    if (!handed_over)
        return;
    handed_over = 0;
    if (geo_width) {                    /* a scaled mode: draw at its size */
        fb.width = geo_width;
        fb.height = geo_height;
        fb.pitch = geo_pitch;
        cols = fb.width / cell_w;
        rows = fb.height / cell_h;
    }
    /* The display server may have put an SVGA card into SVGA mode, at
       another size, showing only what it is told to. Turning SVGA mode off
       brings back the VBE mode GRUB set, which shows the framebuffer we
       write to as it is. */
    if (svga_port) {
        outl(svga_port + SVGA_INDEX_PORT, SVGA_REG_ENABLE);
        outl(svga_port + SVGA_VALUE_PORT, 0);
    }
    console_set_color(COLOR_LIGHT_GREY, COLOR_BLACK);
    console_clear();
    kprintf("[the kernel took the screen back from the display server]\n");
}

void console_describe(void)
{
    if (screen == SCREEN_NONE)
        kprintf("Console: framebuffer %ux%u at %lx, shown once it is mapped\n",
                fb.width, fb.height, fb.phys);
    else if (screen == SCREEN_FB)
        kprintf("Console: framebuffer %ux%u, 32 bpp at %lx, %lux%lu characters "
                "(4x8 font, scale %u)\n",
                fb.width, fb.height, fb.phys, cols, rows, scale);
    else
        kprintf("Console: VGA text mode, %lux%lu characters\n", cols, rows);
}

/* ------------------------------------------------------------------------ */
/* kprintf and friends                                                      */
/* ------------------------------------------------------------------------ */

/* Set while kprintf runs: kernel messages go into the kernel log too.
   Program output (console_write) does not: the journal prints the log
   through console_write, and would otherwise read its own output back. */
static int logging;

static void kputc(char c)
{
    if (!handed_over)
        screen_putc(c);
    serial_putc(c);
    if (logging)
        klog_putc(c);
}

static void kputs(const char *s)
{
    while (*s)
        kputc(*s++);
}

void console_write(const char *s, size_t n)
{
    uint64_t flags = irq_save();
    for (size_t i = 0; i < n; i++)
        kputc(s[i]);
    update_cursor();
    irq_restore(flags);
}

static void kput_uint(uint64_t v, unsigned base, int width, char pad)
{
    char buf[32];
    int i = 0;
    do {
        unsigned d = (unsigned)(v % base);
        buf[i++] = (char)(d < 10 ? '0' + d : 'a' + d - 10);
        v /= base;
    } while (v);
    while (i < width && i < (int)sizeof(buf))
        buf[i++] = pad;
    while (i--)
        kputc(buf[i]);
}

/* Supports %c %s %d %i %u %x %p %%, the 'l'/'ll' modifiers and a 0-padded width. */
void kprintf(const char *fmt, ...)
{
    /* One message at a time: without this, a task switch in the middle of
       a line lets another task's output cut into it, and the console
       position (row/col) can be updated by two tasks at once. */
    uint64_t irq_flags = irq_save();
    logging = 1;
    va_list ap;
    va_start(ap, fmt);

    for (; *fmt; fmt++) {
        if (*fmt != '%') {
            kputc(*fmt);
            continue;
        }
        fmt++;

        char pad = ' ';
        int width = 0, longs = 0;
        if (*fmt == '0') {
            pad = '0';
            fmt++;
        }
        while (*fmt >= '0' && *fmt <= '9')
            width = width * 10 + (*fmt++ - '0');
        while (*fmt == 'l') {
            longs++;
            fmt++;
        }

        switch (*fmt) {
        case 'c':
            kputc((char)va_arg(ap, int));
            break;
        case 's': {
            const char *s = va_arg(ap, const char *);
            if (!s)
                s = "(null)";
            while (*s)
                kputc(*s++);
            break;
        }
        case 'd':
        case 'i': {
            int64_t v = longs ? va_arg(ap, int64_t) : va_arg(ap, int);
            if (v < 0) {
                kputc('-');
                v = -v;
            }
            kput_uint((uint64_t)v, 10, width, pad);
            break;
        }
        case 'u':
            kput_uint(longs ? va_arg(ap, uint64_t) : va_arg(ap, unsigned), 10, width, pad);
            break;
        case 'x':
            kput_uint(longs ? va_arg(ap, uint64_t) : va_arg(ap, unsigned), 16, width, pad);
            break;
        case 'p':
            kputs("0x");
            kput_uint((uint64_t)va_arg(ap, void *), 16, 16, '0');
            break;
        case '%':
            kputc('%');
            break;
        case '\0':
            fmt--;
            break;
        default:
            kputc('%');
            kputc(*fmt);
            break;
        }
    }

    va_end(ap);
    update_cursor();
    logging = 0;
    klog_notify();      /* tell the log service there is new text */
    irq_restore(irq_flags);
}

__attribute__((noreturn)) static void halt_forever(void)
{
    for (;;)
        __asm__ volatile("cli; hlt");
}

/*
 * The kernel is broken. Interrupts off: nothing switches tasks under us. A
 * panic inside the panic (the screen work below faulted) writes to the
 * serial port only, and stops: it must not fault again and bury the first
 * message.
 */
__attribute__((noreturn)) void panic_at(const char *msg, uint64_t rip, uint64_t rbp)
{
    static int panicking = 0;
    __asm__ volatile("cli");
    if (!smp_stop_others())
        halt_forever();                 /* another processor is panicking */
    panicking++;

    if (panicking <= 1) {
        /* The kernel may be in any state now: no more messages to processes. */
        klog_stop_notify();
        crash_panic(msg, rip, rbp);     /* the panic screen (crash.c) */
    } else {
        serial_puts("\nKERNEL PANIC (again): ");
        serial_puts(msg);
        serial_putc('\n');
    }
    halt_forever();
}

__attribute__((noreturn)) void panic(const char *msg)
{
    panic_at(msg, 0, (uint64_t)__builtin_frame_address(0));
}
