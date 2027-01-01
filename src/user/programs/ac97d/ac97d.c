/*
 * ac97d - driver for the Intel ICH AC'97 audio controller (VirtualBox's
 * "ICH AC97"; PCI 8086:2415).
 *
 * An AC'97 sound system is two chips:
 *
 *   the controller (on PCI)  moves samples from memory to the AC-link by
 *                            DMA. Its registers are the "native audio bus
 *                            master" (NABM) block, I/O BAR1.
 *   the codec                turns them into sound: DACs, mixer, volumes.
 *                            Its registers are the "native audio mixer"
 *                            (NAM) block, I/O BAR0; the controller passes
 *                            each access over the AC-link.
 *
 * Playback DMA reads a Buffer Descriptor List (BDL): 32 entries, each "a
 * buffer at this physical address, this many samples, interrupt when done".
 * The controller walks it in a circle: CIV is the entry it is playing,
 * LVI the last entry we have marked valid. We keep LVI just behind CIV,
 * so it never runs out and never stops. The 32 entries point at only 4
 * real buffers (entry i -> buffer i % 4), which keeps latency to about 3
 * periods: when a buffer finishes, we refill it from audiod's device ring,
 * and it plays again 3 periods later.
 *
 * Each "buffer complete" interrupt is one period played: we refill what
 * finished and send audiod AUDIO_MSG_CONSUMED, which makes it mix more.
 *
 * Recording is the same machine a second time (the "PCM in" box, with a list
 * and buffers of its own), filled by the codec's ADC, which hears the
 * microphone. It runs only while audiod says that somebody listens.
 *
 * The kernel found the controller, turned on its I/O decoding and bus
 * mastering, and granted us its two port ranges and its IRQ:
 *   main(arg0, arg1): arg0 = NAM base | NABM base << 16, arg1 = IRQ.
 */

#include "rat.h"
#include "io.h"
#include "snddrv.h"

/* ---- Codec (NAM) registers, 16-bit --------------------------------------- */
#define NAM_RESET          0x00     /* write: reset the codec's registers */
#define NAM_MASTER_VOL     0x02     /* bit 15 mute, 13..8 left, 5..0 right attenuation */
#define NAM_PCM_OUT_VOL    0x18     /* bit 15 mute, 12..8 left, 4..0 right gain (8 = 0 dB) */
#define NAM_RECORD_SELECT  0x1A     /* 10..8 left, 2..0 right source: 0 = microphone */
#define NAM_RECORD_GAIN    0x1C     /* bit 15 mute, 11..8 left, 3..0 right gain, 1.5 dB steps */
#define NAM_POWERDOWN      0x26     /* bits 3..0: reference, analog, DAC, ADC ready */
#define NAM_EXT_AUDIO_ID   0x28     /* bit 0: variable rate audio supported */
#define NAM_EXT_AUDIO_CTRL 0x2A     /* bit 0: variable rate audio on */
#define NAM_FRONT_DAC_RATE 0x2C     /* with variable rate: the DAC's rate in Hz */
#define NAM_ADC_RATE       0x32     /* ... and the ADC's */

/* ---- Controller (NABM) registers ----------------------------------------- */
#define BOX_IN      0x00    /* PCM in: this box's registers, */
#define BOX_OUT     0x10    /* ... and PCM out's. In each: */
#define X_BDBAR     0x00    /* BDL physical address (32-bit) */
#define X_CIV       0x04    /* current index value (8-bit) */
#define X_LVI       0x05    /* last valid index (8-bit) */
#define X_SR        0x06    /* status (16-bit) */
#define X_CR        0x0B    /* control (8-bit) */
#define GLOB_CNT    0x2C    /* global control (32-bit) */
#define GLOB_STA    0x30    /* global status (32-bit) */

#define SR_DCH      0x01    /* DMA controller halted */
#define SR_LVBCI    0x04    /* last valid buffer completed (write 1 to clear) */
#define SR_BCIS     0x08    /* buffer completed: the IOC interrupt (write 1 to clear) */
#define SR_FIFOE    0x10    /* FIFO error (write 1 to clear) */

#define CR_RPBM     0x01    /* run */
#define CR_RR       0x02    /* reset this box's registers */
#define CR_LVBIE    0x04    /* interrupt on last valid buffer */
#define CR_FEIE     0x08    /* interrupt on FIFO error */
#define CR_IOCE     0x10    /* interrupt on completion (an entry with IOC set) */

#define GLOB_CNT_COLD   0x02    /* 1 = take the AC-link out of cold reset */
#define GLOB_STA_PCR    0x100   /* primary codec ready */

/* ---- The BDL --------------------------------------------------------------- */
struct bdl_entry {
    uint32_t addr;          /* physical address of the buffer */
    uint16_t samples;       /* its length in samples (not frames, not bytes) */
    uint16_t flags;
} __attribute__((packed));

#define BDL_IOC     0x8000  /* interrupt when this buffer is done */

#define BDL_ENTRIES 32      /* fixed by the hardware */
#define NBUF        4       /* real buffers the entries cycle over */
#define REC_NBUF    8       /* ... for recording: more cost no delay, and we may be late */
#define PERIOD      256     /* frames per buffer: 5.3 ms at 48 kHz */
#define RATE        48000

static uint16_t nam, nabm;
static uint8_t  irq;

#define POLL_MS 10      /* checking the card while no interrupt has come */
#define POLL_PERIOD 1536            /* frames per buffer then: 32 ms */
#define POLL_RING   8192            /* and audiod's ring: it keeps half full */

/* One direction: its box, its list, its buffers. */
struct dma {
    uint16_t box;                   /* the port of its registers */
    struct bdl_entry *bdl;
    uint32_t bdl_phys;
    int16_t *buf[REC_NBUF];         /* our mapping of each DMA buffer */
    uint8_t  last_civ;              /* the entry that was in work at the last interrupt */
};
static struct dma play, rec;
static uint32_t period = PERIOD;    /* frames per buffer now (POLL_PERIOD when polling) */

static struct snd_link link;        /* to audiod (lib/snddrv.c) */

static void msleep(uint64_t ms) { sys_sleep(ms); }

/* ---- Bring-up -------------------------------------------------------------- */

static int codec_init(void)
{
    /* Cold reset of the AC-link: hold it in reset, then let go. The codec
       then says hello by setting "primary codec ready". */
    outl(nabm + GLOB_CNT, 0);
    msleep(1);
    outl(nabm + GLOB_CNT, GLOB_CNT_COLD);
    int ready = 0;
    for (int i = 0; i < 100 && !ready; i++) {
        ready = (inl(nabm + GLOB_STA) & GLOB_STA_PCR) != 0;
        if (!ready)
            msleep(10);
    }
    if (!ready) {
        print("ac97d: the codec never became ready\n");
        return -1;
    }

    outw(nam + NAM_RESET, 1);               /* any value resets the mixer */
    for (int i = 0; i < 100 && (inw(nam + NAM_POWERDOWN) & 0xF) != 0xF; i++)
        msleep(10);                         /* wait for DAC, ADC, analog, reference */

    /* Volumes at 0 dB, unmuted: audiod does the volume in software, so the
       codec just passes the samples through. */
    outw(nam + NAM_MASTER_VOL, 0x0000);
    outw(nam + NAM_PCM_OUT_VOL, 0x0808);
    outw(nam + NAM_RECORD_SELECT, 0x0000);
    outw(nam + NAM_RECORD_GAIN, 0x0808);    /* +12 dB: microphones are quiet (and QEMU takes 0 for silence) */

    /* 48 kHz is every AC'97 codec's fixed rate. With variable rate audio
       (VRA) it could do others, but audiod resamples anyway. */
    if (inw(nam + NAM_EXT_AUDIO_ID) & 1) {
        outw(nam + NAM_EXT_AUDIO_CTRL, inw(nam + NAM_EXT_AUDIO_CTRL) | 1);
        outw(nam + NAM_FRONT_DAC_RATE, RATE);
        outw(nam + NAM_ADC_RATE, RATE);
    }
    return 0;
}

/* Fill DMA buffer b with the next period from audiod's ring. */
static void fill(int b)
{
    snd_fill(&link, play.buf[b], period);
}

static void run(struct dma *d)
{
    /* Reset the box, give it the list, and run. */
    outb(d->box + X_CR, CR_RR);
    for (int i = 0; i < 100 && (inb(d->box + X_CR) & CR_RR); i++)
        msleep(1);
    outl(d->box + X_BDBAR, d->bdl_phys);
    outb(d->box + X_LVI, BDL_ENTRIES - 1);
    d->last_civ = 0;
    outb(d->box + X_CR, CR_RPBM | CR_IOCE | CR_FEIE);
}

/* audiod: somebody wants to hear the microphone, or nobody any more. */
static void record(int on)
{
    if (on) {
        for (int i = 0; i < BDL_ENTRIES; i++)
            rec.bdl[i].samples = (uint16_t)(period * 2);
        run(&rec);
    } else {
        outb(rec.box + X_CR, 0);
        outw(rec.box + X_SR, SR_LVBCI | SR_BCIS | SR_FIFOE);
    }
}

/* No interrupts, or late ones: longer buffers. VirtualBox's AC'97 goes on to
   the next buffer only once the driver has seen the last one finish, so polled
   every 10 to 20 ms (two timer ticks at most) it would play one 5.3 ms
   buffer per look: half speed. A buffer longer than the gap between looks
   keeps up (on any card: the gap is all it has to bridge). The buffers
   not yet played get their new length; what they lack is silence. */
static void poll_mode(void)
{
    period = POLL_PERIOD;
    /* Late for a look (the CPU busy elsewhere), two buffers want filling
       at once: 3072 frames, more than the 2048 audiod keeps in its usual
       4096-frame ring. Ask for twice that when attaching. */
    link.want_frames = POLL_RING;
    for (int i = 0; i < NBUF; i++)
        memset(play.buf[i] + PERIOD * 2, 0, (POLL_PERIOD - PERIOD) * 2 * sizeof(int16_t));
    for (int i = 0; i < BDL_ENTRIES; i++)
        play.bdl[i].samples = (uint16_t)(POLL_PERIOD * 2);
    if (link.recording)
        record(1);                          /* from the start, with the longer ones */
}

static int dma_init(struct dma *d, uint32_t box, uint32_t nbuf)
{
    struct rat_dma l, b;
    if (sys_dma_alloc(BDL_ENTRIES * sizeof(struct bdl_entry), &l) < 0 ||
        sys_dma_alloc(nbuf * POLL_PERIOD * 2 * sizeof(int16_t), &b) < 0)
        return -1;
    if ((l.paddr | b.paddr) >= 0x100000000ull) {
        print("ac97d: DMA memory above 4 GiB; the controller cannot reach it\n");
        return -1;
    }
    d->box = (uint16_t)(nabm + box);
    d->bdl = (struct bdl_entry *)l.vaddr;
    d->bdl_phys = (uint32_t)l.paddr;
    for (uint32_t i = 0; i < nbuf; i++) {
        d->buf[i] = (int16_t *)(b.vaddr + (uint64_t)i * POLL_PERIOD * 4);
        memset(d->buf[i], 0, POLL_PERIOD * 4);
    }
    for (uint32_t i = 0; i < BDL_ENTRIES; i++) {
        d->bdl[i].addr = (uint32_t)(b.paddr + (uint64_t)(i % nbuf) * POLL_PERIOD * 4);
        d->bdl[i].samples = PERIOD * 2;     /* stereo: two samples per frame */
        d->bdl[i].flags = BDL_IOC;
    }
    return 0;
}

/* ---- Running --------------------------------------------------------------- */

/* Have entries of this box finished since the last look? *civ: the one in
   work; those before it, back to d->last_civ, are done. */
static int moved(struct dma *d, uint16_t *sr, uint8_t *civ)
{
    *sr = inw(d->box + X_SR);
    outw(d->box + X_SR, *sr & (SR_LVBCI | SR_BCIS | SR_FIFOE));  /* clear what we saw */
    if (!(*sr & (SR_BCIS | SR_FIFOE)))
        return 0;                           /* not this one (the line may be shared) */
    *civ = inb(d->box + X_CIV) & (BDL_ENTRIES - 1);
    return 1;
}

/* Keep the end of the list just behind the entry in work now. */
static void go_on(struct dma *d, uint16_t sr, uint8_t civ)
{
    outb(d->box + X_LVI, (uint8_t)((civ + BDL_ENTRIES - 1) & (BDL_ENTRIES - 1)));
    if (sr & SR_DCH)                        /* it stopped anyway: start it again */
        outb(d->box + X_CR, CR_RPBM | CR_IOCE | CR_FEIE);
}

/* The IRQ. What was recorded goes to audiod first, so that it is there when
   audiod makes the next block; what was played is filled again. */
static int on_irq(void)
{
    uint16_t sr;
    uint8_t civ;
    if (link.recording && moved(&rec, &sr, &civ)) {
        for (; rec.last_civ != civ; rec.last_civ = (uint8_t)((rec.last_civ + 1) & (BDL_ENTRIES - 1)))
            snd_mic(&link, rec.buf[rec.last_civ % REC_NBUF], period);
        go_on(&rec, sr, civ);
    }

    if (!moved(&play, &sr, &civ))
        return 0;
    int done = 0;
    while (play.last_civ != civ) {
        /* More than one to catch up on: audiod keeps half its ring full
           (2048 frames), less than two 32 ms buffers; let it top up first. */
        if (done) {
            snd_consumed(&link);
            sys_sleep(0);
        }
        fill(play.last_civ % NBUF);
        play.last_civ = (uint8_t)((play.last_civ + 1) & (BDL_ENTRIES - 1));
        done++;
    }
    go_on(&play, sr, civ);
    if (done)
        snd_consumed(&link);
    return done > 0;
}

int main(uint64_t arg0, uint64_t arg1)
{
    nam  = (uint16_t)(arg0 & 0xFFFF);
    nabm = (uint16_t)((arg0 >> 16) & 0xFFFF);
    irq  = (uint8_t)arg1;

    /* Registers "sound": the null driver then knows a real card is here. */
    snd_init(&link, "ac97", RATE);

    if (codec_init() < 0 || dma_init(&play, BOX_OUT, NBUF) < 0)
        return 1;
    if (dma_init(&rec, BOX_IN, REC_NBUF) == 0)
        link.record = record;
    run(&play);                             /* silence: not attached yet */
    rat_printf("ac97d: codec ready, playing silence at %u Hz (NAM %x, NABM %x, IRQ %u)\n",
               RATE, nam, nabm, irq);

    /* When no interrupt comes for POLL_MS, look at the card anyway. A
       UEFI firmware may leave the chipset's PCI interrupt router unset
       (VirtualBox with ICH9 does, and real PCs that expect the system to
       route through the I/O APIC may too): with no MSI, the IRQ line then
       never fires, and playback would stop at the first buffer. And a
       virtual machine may hold interrupts back while its processor is
       busy. */
    int irq_seen = 0, polls = 0, polling = 0;
    for (;;) {
        struct rat_message m;
        int64_t from = snd_wait_ms(&link, &m, POLL_MS);
        if (from == RAT_ETIMEOUT) {
            int found = on_irq();
            if (!polling && (irq_seen ? found && snd_missed(&link) : ++polls == 1000 / POLL_MS)) {
                polling = 1;
                poll_mode();
                rat_printf("ac97d: %s (IRQ %u); checking the card every %d ms, %u-frame buffers\n",
                           irq_seen ? "interrupts come late" : "no interrupt in a second", irq, POLL_MS, POLL_PERIOD);
            }
            continue;
        }
        if (from == RAT_KERNEL_PID && m.type == RAT_MSG_IRQ) {
            if (!irq_seen && polling)
                rat_printf("ac97d: interrupts arrive after all\n");
            irq_seen = 1;
            on_irq();
            sys_irq_ack(irq);
        }
    }
}
