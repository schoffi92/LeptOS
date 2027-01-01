/*
 * sb16d - driver for the Creative Sound Blaster 16 (VirtualBox's
 * "SoundBlaster 16": base port 0x220, IRQ 5, 16-bit DMA channel 5).
 *
 * An ISA card from 1992, so everything is older and more manual than on PCI:
 *
 *  - Nothing announces it. We find it by resetting its DSP (the card's
 *    little processor) and waiting for the answer 0xAA.
 *  - It cannot do DMA by itself. The motherboard's 8237 DMA controller
 *    moves the bytes; the card only asks for them. So we program two
 *    things: the 8237 (where the buffer is, how long, and "auto-init":
 *    start over at the end), and the DSP (sample rate, format, and how
 *    many samples between interrupts).
 *  - The 8237 has 24 address lines and counts within one 128 KiB block,
 *    so the buffer must lie below 16 MiB and not cross such a block:
 *    RAT_DMA_ISA memory.
 *
 * The 8237 plays the whole buffer (NBUF periods) in a circle; the DSP
 * interrupts after every period. The 8237's count register says where it
 * is, so each interrupt refills every period that has finished since the
 * last one (one interrupt may stand for two), and tells audiod.
 *
 * The kernel granted us the card's ports (0x220-0x22F), the second
 * 8237 (0xC0-0xDF), channel 5's page register (0x8B) and IRQ 5. If the
 * probe finds no card we end quietly, without registering "sound", and
 * the null driver takes over.
 */

#include "rat.h"
#include "io.h"
#include "snddrv.h"

/* ---- The card --------------------------------------------------------------- */
#define SB_BASE     0x220
#define SB_MIX_ADDR (SB_BASE + 0x4)     /* mixer register select */
#define SB_MIX_DATA (SB_BASE + 0x5)
#define SB_RESET    (SB_BASE + 0x6)
#define SB_READ     (SB_BASE + 0xA)     /* DSP data out */
#define SB_WRITE    (SB_BASE + 0xC)     /* DSP commands in; bit 7 when read = busy */
#define SB_RSTATUS  (SB_BASE + 0xE)     /* bit 7 = data waiting; reading acks an 8-bit IRQ */
#define SB_ACK16    (SB_BASE + 0xF)     /* reading acks a 16-bit IRQ */

#define DSP_SET_OUT_RATE  0x41          /* then rate high, rate low */
#define DSP_OUT16_AUTO    0xB6          /* 16-bit, D/A, auto-init, FIFO on */
#define DSP_MODE_S16_STEREO 0x30        /* signed, stereo */
#define DSP_SPEAKER_ON    0xD1
#define DSP_STOP16        0xD5
#define DSP_VERSION       0xE1

#define MIX_IRQ_SELECT    0x80          /* bit 1 = IRQ 5 */
#define MIX_DMA_SELECT    0x81          /* bit 5 = 16-bit channel 5 */
#define MIX_IRQ_STATUS    0x82          /* bit 1 = a 16-bit interrupt is pending */
#define MIX_MASTER_L      0x30
#define MIX_MASTER_R      0x31
#define MIX_VOICE_L       0x32          /* the DAC's volume */
#define MIX_VOICE_R       0x33

/* ---- The second 8237 (16-bit channels 4-7); channel 5 is its channel 1 --- */
#define DMA2_CH5_ADDR   0xC4            /* address in WORDS, low byte then high */
#define DMA2_CH5_COUNT  0xC6            /* words - 1, low then high */
#define DMA2_MASK       0xD4            /* bit 2 = mask, bits 1..0 = channel */
#define DMA2_MODE       0xD6
#define DMA2_FLIPFLOP   0xD8            /* any write: next byte is the low one */
#define DMA_PAGE_CH5    0x8B            /* address bits 23..16 */

#define DMA_MODE_SINGLE   0x40
#define DMA_MODE_AUTO     0x10          /* start over at the end */
#define DMA_MODE_READ     0x08          /* memory -> device ("read" from memory) */

/* ---- Buffers --------------------------------------------------------------- */
#define NBUF        4
#define PERIOD      512                 /* frames: 11.6 ms at 44.1 kHz */
#define PERIOD_BYTES (PERIOD * 4)
#define RATE        44100               /* the SB16's top rate; audiod resamples */
#define IRQ         5

static int16_t *buf[NBUF];
static uint32_t next_buf;               /* the period whose interrupt comes next */
static struct snd_link link;

static void spin_us(int us)
{
    /* A read of an unused-looking port takes about 1 us on ISA timing. */
    for (int i = 0; i < us; i++)
        inb(SB_RSTATUS);
}

static int dsp_write(uint8_t v)
{
    for (int i = 0; i < 100000; i++) {
        if (!(inb(SB_WRITE) & 0x80)) {
            outb(SB_WRITE, v);
            return 0;
        }
    }
    return -1;
}

static int dsp_read(void)
{
    for (int i = 0; i < 100000; i++)
        if (inb(SB_RSTATUS) & 0x80)
            return inb(SB_READ);
    return -1;
}

static uint8_t mixer_read(uint8_t reg)
{
    outb(SB_MIX_ADDR, reg);
    return inb(SB_MIX_DATA);
}

static void mixer_write(uint8_t reg, uint8_t v)
{
    outb(SB_MIX_ADDR, reg);
    outb(SB_MIX_DATA, v);
}

/* Reset the DSP: 1 to the reset port, wait 3 us, 0; it answers 0xAA. */
static int probe(void)
{
    outb(SB_RESET, 1);
    spin_us(5);
    outb(SB_RESET, 0);
    for (int i = 0; i < 100; i++) {
        if (dsp_read() == 0xAA)
            return 0;
    }
    return -1;
}

static void dma_program(uint64_t phys, uint32_t bytes)
{
    uint32_t words = bytes / 2;
    uint32_t addr = (uint32_t)(phys >> 1) & 0xFFFF;     /* 16-bit channels count words */
    outb(DMA2_MASK, 0x04 | 1);                          /* mask channel 5 while we set it */
    outb(DMA2_FLIPFLOP, 0);
    outb(DMA2_MODE, DMA_MODE_SINGLE | DMA_MODE_AUTO | DMA_MODE_READ | 1);
    outb(DMA2_CH5_ADDR, (uint8_t)addr);
    outb(DMA2_CH5_ADDR, (uint8_t)(addr >> 8));
    outb(DMA_PAGE_CH5, (uint8_t)(phys >> 16));
    outb(DMA2_CH5_COUNT, (uint8_t)(words - 1));
    outb(DMA2_CH5_COUNT, (uint8_t)((words - 1) >> 8));
    outb(DMA2_MASK, 1);                                 /* unmask: ready */
}

static int start(void)
{
    struct rat_dma b;
    if (sys_dma_alloc_flags(NBUF * PERIOD_BYTES, RAT_DMA_ISA, &b) < 0) {
        print("sb16d: no ISA DMA memory (below 16 MiB, one 64 KiB block)\n");
        return -1;
    }
    for (int i = 0; i < NBUF; i++) {
        buf[i] = (int16_t *)(b.vaddr + (uint64_t)i * PERIOD_BYTES);
        snd_fill(&link, buf[i], PERIOD);        /* silence: not attached yet */
    }
    next_buf = 0;

    dma_program(b.paddr, NBUF * PERIOD_BYTES);

    /* Master and voice (DAC) volume to the top (0 dB; bits 7..3, left and
       right): audiod does the volume, the card should pass samples through. */
    static const uint8_t vol_regs[] = { MIX_MASTER_L, MIX_MASTER_R, MIX_VOICE_L, MIX_VOICE_R };
    for (unsigned i = 0; i < sizeof vol_regs; i++)
        mixer_write(vol_regs[i], 0xF8);

    dsp_write(DSP_SPEAKER_ON);
    dsp_write(DSP_SET_OUT_RATE);
    dsp_write((uint8_t)(RATE >> 8));
    dsp_write((uint8_t)RATE);
    /* Interrupt every PERIOD frames: the DSP counts samples (2 per frame) - 1. */
    uint32_t samples = PERIOD * 2 - 1;
    dsp_write(DSP_OUT16_AUTO);
    dsp_write(DSP_MODE_S16_STEREO);
    dsp_write((uint8_t)samples);
    dsp_write((uint8_t)(samples >> 8));
    return 0;
}

/* Where the 8237 is in the buffer, in bytes: its current count register
   holds the words still to go, minus one. */
static uint32_t dma_position(void)
{
    outb(DMA2_FLIPFLOP, 0);
    uint32_t lo = inb(DMA2_CH5_COUNT);
    uint32_t hi = inb(DMA2_CH5_COUNT);
    uint32_t left = ((hi << 8) | lo) + 1;               /* words to go (wraps to 0x10000) */
    uint32_t total = NBUF * PERIOD_BYTES / 2;
    if (left > total)
        left = total;
    return (total - left) * 2;
}

static void on_irq(void)
{
    if (!(mixer_read(MIX_IRQ_STATUS) & 0x02))
        return;                                 /* not a 16-bit DMA interrupt */
    inb(SB_ACK16);                              /* acknowledge it at the card */

    /* One interrupt does not mean one period: if two end before we get
       here, the card still raises just one (its interrupt is a level, not
       a queue). So ask the 8237 where it is, and refill every period
       before that, like the other drivers do with their position registers. */
    uint32_t cur = (dma_position() / PERIOD_BYTES) % NBUF;
    int done = 0;
    while (next_buf != cur) {
        snd_fill(&link, buf[next_buf], PERIOD); /* that period has played: refill it */
        next_buf = (next_buf + 1) % NBUF;
        done++;
    }
    if (done)
        snd_consumed(&link);
}

int main(void)
{
    if (probe() < 0)
        return 0;                               /* no card: the null driver will do */

    dsp_write(DSP_VERSION);
    int major = dsp_read(), minor = dsp_read();
    uint8_t irqsel = mixer_read(MIX_IRQ_SELECT), dmasel = mixer_read(MIX_DMA_SELECT);
    rat_printf("sb16d: DSP version %d.%02d, IRQ select %x, DMA select %x\n",
               major, minor, irqsel, dmasel);
    if (major < 4) {
        print("sb16d: not a Sound Blaster 16 (needs DSP 4.x for 16-bit sound)\n");
        return 0;
    }
    if (!(irqsel & 0x02) || !(dmasel & 0x20)) {
        print("sb16d: the card is not set to IRQ 5 / DMA 5\n");
        return 0;
    }

    snd_init(&link, "sb16", RATE);              /* a card is here: registers "sound" */
    if (start() < 0)
        return 1;
    rat_printf("sb16d: playing silence at %u Hz (16-bit stereo, DMA 5, IRQ %u)\n", RATE, IRQ);

    for (;;) {
        struct rat_message m;
        int64_t from = snd_wait(&link, &m);
        if (from == RAT_KERNEL_PID && m.type == RAT_MSG_IRQ) {
            on_irq();
            sys_irq_ack(IRQ);
        }
    }
}
