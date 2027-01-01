/*
 * hdad - driver for Intel High Definition Audio (VirtualBox's "Intel HD
 * Audio": an ICH6 controller, PCI 8086:2668, with a SigmaTel codec).
 *
 * Like AC'97 it is a controller (DMA, on PCI) plus one or more codecs
 * (converters, mixers, jacks), but both halves are far more general:
 *
 * The codec is not a fixed set of registers. It is a graph of numbered
 * nodes ("widgets"): output converters (DACs), mixers, selectors, pin
 * complexes (the jacks), each with a list of the nodes it takes input from.
 * We talk to it with "verbs" -- 32-bit commands: codec address, node id,
 * what to do -- and it answers each with a 32-bit response. To make sound
 * we must explore the graph, find a path from a DAC to an output pin, and
 * switch on everything along it.
 *
 * The verbs travel through two rings in memory that the controller moves
 * by DMA: the CORB (Command Outbound Ring Buffer) carries commands to the
 * codec, the RIRB (Response Inbound Ring Buffer) carries the answers back.
 *
 * Playback is a "stream descriptor": a BDL (here 4 entries, 4 buffers of
 * one period each) that the controller plays in a circle by itself -- no
 * last-valid-index chasing as on AC'97 -- tagged with a stream number. The
 * DAC is told to listen for that number on the link between the chips.
 *
 * Recording is the same thing backwards: a path from an input converter (an
 * ADC) to the microphone's pin, and a stream of the other direction. It runs
 * only while audiod says that somebody listens.
 *
 * The kernel mapped the controller's registers (BAR0) at arg0:
 *   main(arg0, arg1): arg0 = where the registers are, arg1 = IRQ.
 */

#include "rat.h"
#include "snddrv.h"

/* ---- Controller registers (offsets in BAR0) ------------------------------ */
#define GCAP        0x00    /* 16: stream counts: 15..12 output, 11..8 input; bit 0: 64-bit OK */
#define GCTL        0x08    /* 32: bit 0 CRST: 0 = in reset, 1 = running */
#define STATESTS    0x0E    /* 16: bit n = a codec answered at address n */
#define INTCTL      0x20    /* 32: bit 31 global enable, bit n stream n enable */
#define INTSTS      0x24
#define CORBLBASE   0x40
#define CORBUBASE   0x44
#define CORBWP      0x48    /* 16: last entry we wrote */
#define CORBRP      0x4A    /* 16: last entry the controller sent; bit 15 = reset */
#define CORBCTL     0x4C    /* 8: bit 1 = DMA run */
#define CORBSIZE    0x4E    /* 8: 1..0 size code, 7..4 sizes supported */
#define RIRBLBASE   0x50
#define RIRBUBASE   0x54
#define RIRBWP      0x58    /* 16: last entry the controller wrote; bit 15 = reset */
#define RINTCNT     0x5A    /* 16: responses per RIRB interrupt (must not be 0) */
#define RIRBCTL     0x5C    /* 8: bit 1 = DMA run */
#define RIRBSTS     0x5D
#define RIRBSIZE    0x5E

/* Stream descriptor registers (the descriptor is at 0x80 + 0x20 * index;
   input streams come first, so the first output stream's index is ISS). */
#define SD_CTL0     0x00    /* 8: bit 0 reset, 1 run, 2 IOC int, 3 FIFO err int, 4 desc err int */
#define SD_CTL2     0x02    /* 8: bits 7..4 the stream number (tag) */
#define SD_STS      0x03    /* 8: bit 2 buffer complete, 3 FIFO error, 4 descriptor error */
#define SD_LPIB     0x04    /* 32: link position: bytes played in the cyclic buffer */
#define SD_CBL      0x08    /* 32: cyclic buffer length, bytes */
#define SD_LVI      0x0C    /* 16: last valid BDL index */
#define SD_FMT      0x12    /* 16: sample format */
#define SD_BDPL     0x18
#define SD_BDPU     0x1C

#define SD_RUN      0x02
#define SD_IOCE     0x04
#define SD_FEIE     0x08
#define SD_DEIE     0x10
#define SD_BCIS     0x04
#define SD_FIFOE    0x08
#define SD_DESE     0x10

/* Stream format: base 48 kHz (bit 14 = 0), x1 /1, 16 bits (6..4 = 1), 2 channels (3..0 = 1). */
#define FMT_48K_16_STEREO 0x0011

/* ---- Codec verbs ----------------------------------------------------------- */
#define V_GET_PARAM     0xF00
#define V_GET_CONN      0xF02   /* connection list entries, from an index */
#define V_SET_CONN_SEL  0x701
#define V_SET_POWER     0x705   /* 0 = D0, fully on */
#define V_SET_STREAM    0x706   /* stream tag << 4 | first channel */
#define V_SET_PIN_CTL   0x707   /* bit 7 headphone amp, 6 output enable, 5 input enable,
                                   2..0 voltage for a microphone */
#define V_SET_EAPD      0x70C   /* bit 1: external amplifier on */
#define V_GET_CONFIG    0xF1C   /* the pin's default configuration (what jack it is) */
#define V4_SET_FORMAT   0x2     /* 4-bit verbs carry a 16-bit payload */
#define V4_SET_AMP      0x3

#define P_NODE_COUNT    0x04    /* 23..16 first sub-node, 7..0 how many */
#define P_FG_TYPE       0x05    /* 1 = audio function group */
#define P_WIDGET_CAPS   0x09    /* 23..20 type; bit 9 digital, 8 has a connection list,
                                   2 output amplifier, 1 input amplifier */
#define P_PIN_CAPS      0x0C    /* bit 4 output capable, 5 input capable, 16 EAPD,
                                   12 can give 80% voltage, 9 can give 50% */
#define P_CONN_LEN      0x0E    /* 6..0 entries; bit 7 long form (16-bit entries) */
#define P_OUT_AMP_CAPS  0x12    /* 6..0 the step that means 0 dB */
#define P_IN_AMP_CAPS   0x0D

enum { W_OUTPUT = 0, W_INPUT = 1, W_MIXER = 2, W_SELECTOR = 3, W_PIN = 4 };

/* ---- Buffers --------------------------------------------------------------- */
#define NBUF        4
#define REC_NBUF    8                   /* recording: more cost no delay, and we may be late */
#define PERIOD      256                 /* frames: 5.3 ms at 48 kHz */
#define POLL_PERIOD 1536                /* when we must look ourselves: 32 ms */
#define POLL_RING   8192                /* ... and audiod's ring: it keeps half full */
#define FRAME_BYTES 4                   /* 16-bit stereo */
#define RATE        48000
#define STREAM_TAG  1
#define RECORD_TAG  2

struct bdl_entry {
    uint64_t addr;
    uint32_t length;        /* bytes */
    uint32_t flags;         /* bit 0: interrupt on completion */
} __attribute__((packed));

static volatile uint8_t *regs;
static uint8_t irq;

#define POLL_MS 10      /* checking the controller while no interrupt has come */
#define SPINS   10000   /* looks for an answer before command() sleeps */
static uint32_t cad;                    /* the codec's address on the link */

/* A stream: buffers of a period each that go round. */
struct dma {
    uint32_t index;                     /* its descriptor's number, */
    uint32_t sd;                        /* ... and where that is */
    uint32_t tag;
    struct bdl_entry *bdl;
    uint64_t bdl_paddr;
    uint32_t nbuf;                      /* NBUF or REC_NBUF */
    int16_t *buf[REC_NBUF];
    uint32_t last;                      /* the buffer that was in work at the last look */
};
static struct dma play, rec;
static uint32_t period = PERIOD;        /* frames per buffer now (POLL_PERIOD when polling) */

static volatile uint32_t *corb;
static volatile uint32_t *rirb;         /* pairs: response, extended (bit 4 = unsolicited) */
static uint32_t corb_entries, rirb_entries, rirb_rp;

static struct snd_link link;

static uint8_t  r8(uint32_t o)  { return *(volatile uint8_t *)(regs + o); }
static uint16_t r16(uint32_t o) { return *(volatile uint16_t *)(regs + o); }
static uint32_t r32(uint32_t o) { return *(volatile uint32_t *)(regs + o); }
static void w8(uint32_t o, uint8_t v)   { *(volatile uint8_t *)(regs + o) = v; }
static void w16(uint32_t o, uint16_t v) { *(volatile uint16_t *)(regs + o) = v; }
static void w32(uint32_t o, uint32_t v) { *(volatile uint32_t *)(regs + o) = v; }

/* Wait up to ~1 s for (reg & mask) == want. */
static int wait8(uint32_t o, uint8_t mask, uint8_t want)
{
    for (int i = 0; i < 100; i++) {
        if ((r8(o) & mask) == want)
            return 0;
        sys_sleep(10);
    }
    return -1;
}

/* ---- Controller and command rings ----------------------------------------- */

static int controller_reset(void)
{
    w32(GCTL, r32(GCTL) & ~1u);                 /* enter reset */
    if (wait8(GCTL, 1, 0) < 0)
        return -1;
    sys_sleep(1);
    w32(GCTL, r32(GCTL) | 1u);                  /* leave reset */
    if (wait8(GCTL, 1, 1) < 0)
        return -1;
    sys_sleep(10);          /* codecs announce themselves within 521 us */
    return 0;
}

/* Pick the biggest ring the controller offers: code 2 = 256, 1 = 16, 0 = 2. */
static uint32_t ring_size(uint32_t reg)
{
    uint8_t caps = r8(reg) >> 4;
    uint8_t code = (caps & 4) ? 2 : (caps & 2) ? 1 : 0;
    w8(reg, (uint8_t)((r8(reg) & ~3) | code));
    return code == 2 ? 256 : code == 1 ? 16 : 2;
}

static int rings_init(uint64_t vaddr, uint64_t paddr)
{
    w8(CORBCTL, 0);
    w8(RIRBCTL, 0);
    wait8(CORBCTL, 2, 0);
    wait8(RIRBCTL, 2, 0);

    /* CORB at the start of the page (256 * 4 bytes), RIRB after it (256 * 8). */
    corb = (volatile uint32_t *)vaddr;
    rirb = (volatile uint32_t *)(vaddr + 0x400);
    corb_entries = ring_size(CORBSIZE);
    rirb_entries = ring_size(RIRBSIZE);

    w32(CORBLBASE, (uint32_t)paddr);
    w32(CORBUBASE, (uint32_t)(paddr >> 32));
    w16(CORBRP, 0x8000);                        /* reset the read pointer... */
    for (int i = 0; i < 1000 && !(r16(CORBRP) & 0x8000); i++)
        ;
    w16(CORBRP, 0);                             /* ...and let go */
    for (int i = 0; i < 1000 && (r16(CORBRP) & 0x8000); i++)
        ;
    w16(CORBWP, 0);

    w32(RIRBLBASE, (uint32_t)(paddr + 0x400));
    w32(RIRBUBASE, (uint32_t)((paddr + 0x400) >> 32));
    w16(RIRBWP, 0x8000);                        /* reset the write pointer */
    w16(RINTCNT, 1);
    rirb_rp = 0;

    /* Run both. Bit 0 of RIRBCTL marks each answer in RIRBSTS, and command()
       clears the mark: QEMU's controller sends no second answer without it.
       It causes no interrupt: INTCTL leaves the controller's own ones off. */
    w8(RIRBCTL, 0x03);
    w8(CORBCTL, 0x02);
    return 0;
}

static int codec_silent;                /* it left a verb unanswered: we give up */

/* Send one verb and return the codec's answer (0xFFFFFFFF if none). */
static uint32_t command(uint32_t verb)
{
    if (codec_silent)
        return 0xFFFFFFFF;
    uint32_t wp = (uint32_t)((r16(CORBWP) & 0xFF) + 1) % corb_entries;
    corb[wp] = verb;
    w16(CORBWP, (uint16_t)wp);

    /* Answers take microseconds; spin first, then sleep, a second or so. */
    int64_t end = sys_clock() + 1000000000LL;
    for (int i = 0; i < SPINS || sys_clock() < end; i++) {
        uint32_t hw = r16(RIRBWP) & 0xFF;
        if (hw == rirb_rp) {
            if (i >= SPINS)
                sys_sleep(1);
            continue;
        }
        rirb_rp = (rirb_rp + 1) % rirb_entries;
        uint32_t resp = rirb[rirb_rp * 2];
        uint32_t ext  = rirb[rirb_rp * 2 + 1];
        w8(RIRBSTS, 0x05);                      /* clear "response came" */
        if (ext & 0x10)
            continue;                           /* unsolicited (a jack event): not ours */
        return resp;
    }
    rat_printf("hdad: no answer to verb %x\n", verb);
    codec_silent = 1;
    return 0xFFFFFFFF;
}

static uint32_t verb(uint32_t nid, uint32_t v, uint32_t payload)
{
    return command(cad << 28 | nid << 20 | v << 8 | (payload & 0xFF));
}

static uint32_t verb4(uint32_t nid, uint32_t v, uint32_t payload)
{
    return command(cad << 28 | nid << 20 | v << 16 | (payload & 0xFFFF));
}

static uint32_t param(uint32_t nid, uint32_t p)
{
    return verb(nid, V_GET_PARAM, p);
}

/* ---- The codec graph ------------------------------------------------------- */

#define MAX_NODES 128
#define MAX_CONN  16

static uint32_t afg;                            /* the audio function group node */
static uint32_t first_nid, node_count;
static uint32_t caps[MAX_NODES];
static uint8_t  conns[MAX_NODES][MAX_CONN];     /* input nodes of each widget */
static uint8_t  nconn[MAX_NODES];

static uint32_t wtype(uint32_t nid) { return (caps[nid] >> 20) & 0xF; }

static void read_connections(uint32_t nid)
{
    nconn[nid] = 0;
    if (!(caps[nid] & (1 << 8)))
        return;
    uint32_t len = param(nid, P_CONN_LEN);
    int longform = (len >> 7) & 1;
    uint32_t n = len & 0x7F;
    uint32_t per = longform ? 2 : 4;            /* entries per answer */
    uint32_t prev = 0;
    for (uint32_t i = 0; i < n; i += per) {
        uint32_t r = verb(nid, V_GET_CONN, i);
        for (uint32_t k = 0; k < per && i + k < n; k++) {
            uint32_t e = longform ? (r >> (16 * k)) & 0xFFFF : (r >> (8 * k)) & 0xFF;
            uint32_t range = longform ? (e & 0x8000) : (e & 0x80);
            uint32_t id = longform ? (e & 0x7FFF) : (e & 0x7F);
            /* A "range" entry means: every node from the previous one to this. */
            uint32_t from = (range && prev) ? prev + 1 : id;
            for (uint32_t x = from; x <= id && nconn[nid] < MAX_CONN; x++)
                conns[nid][nconn[nid]++] = (uint8_t)x;
            prev = id;
        }
    }
}

static int explore(void)
{
    afg = 0;                                    /* (the codec before had one, perhaps) */
    uint32_t sub = param(0, P_NODE_COUNT);      /* the root's children: function groups */
    for (uint32_t i = 0; i < (sub & 0xFF); i++) {
        uint32_t fg = ((sub >> 16) & 0xFF) + i;
        if ((param(fg, P_FG_TYPE) & 0xFF) == 1)
            afg = fg;
    }
    if (!afg) {
        print("hdad: the codec has no audio function group\n");
        return -1;
    }
    verb(afg, V_SET_POWER, 0);

    sub = param(afg, P_NODE_COUNT);
    first_nid = (sub >> 16) & 0xFF;
    node_count = sub & 0xFF;
    if (first_nid + node_count > MAX_NODES)
        node_count = MAX_NODES - first_nid;
    for (uint32_t n = first_nid; n < first_nid + node_count; n++) {
        caps[n] = param(n, P_WIDGET_CAPS);
        read_connections(n);
    }
    rat_printf("hdad: codec %x, audio function group %u, nodes %u..%u\n",
               param(0, 0), afg, first_nid, first_nid + node_count - 1);
    return 0;
}

/*
 * Depth-first search from `nid` towards a DAC along the connection lists.
 * On success path[0..len) holds the nodes from nid to the DAC, and sel[i]
 * the connection index that leads from path[i] to path[i + 1].
 */
#define MAX_DEPTH 6
static uint32_t path[MAX_DEPTH], sel[MAX_DEPTH], path_len;

static int find_dac(uint32_t nid, uint32_t depth)
{
    if (depth >= MAX_DEPTH || nid < first_nid || nid >= first_nid + node_count)
        return 0;
    path[depth] = nid;
    if (wtype(nid) == W_OUTPUT) {
        if (caps[nid] & (1 << 9))
            return 0;                           /* digital: it feeds HDMI or S/PDIF */
        path_len = depth + 1;
        return 1;
    }
    if (depth > 0 && wtype(nid) != W_MIXER && wtype(nid) != W_SELECTOR)
        return 0;                               /* only mixers and selectors pass sound on */
    for (uint32_t i = 0; i < nconn[nid]; i++) {
        sel[depth] = i;
        if (find_dac(conns[nid][i], depth + 1))
            return 1;
    }
    return 0;
}

/* Unmute a widget's output amplifier at 0 dB (its "offset" step). */
static void amp_out_on(uint32_t nid)
{
    uint32_t c = param(nid, P_OUT_AMP_CAPS);
    if (!c)
        c = param(afg, P_OUT_AMP_CAPS);         /* the group's defaults */
    /* 15 output, 13 left, 12 right; mute bit 7 clear; gain 6..0 */
    verb4(nid, V4_SET_AMP, 0xB000 | (c & 0x7F));
}

/* Unmute input number `index` of a mixer at 0 dB. */
static void amp_in_on(uint32_t nid, uint32_t index)
{
    uint32_t c = param(nid, P_IN_AMP_CAPS);
    if (!c)
        c = param(afg, P_IN_AMP_CAPS);
    /* 14 input, 13 left, 12 right, 11..8 which input */
    verb4(nid, V4_SET_AMP, 0x7000 | (index & 0xF) << 8 | (c & 0x7F));
}

/* Switch on the path found by find_dac. */
static void enable_path(void)
{
    for (uint32_t i = 0; i < path_len; i++) {
        uint32_t n = path[i];
        verb(n, V_SET_POWER, 0);
        amp_out_on(n);
        if (i + 1 < path_len) {
            if (wtype(n) == W_MIXER)
                amp_in_on(n, sel[i]);           /* a mixer sums: unmute our input */
            else if (nconn[n] > 1)
                verb(n, V_SET_CONN_SEL, sel[i]);/* pins and selectors pick one input */
        }
    }
    uint32_t dac = path[path_len - 1];
    verb(dac, V_SET_STREAM, STREAM_TAG << 4);   /* listen for our stream, channels 0-1 */
    verb4(dac, V4_SET_FORMAT, FMT_48K_16_STEREO);
}

/* Enable every output jack that has a path to a DAC. Each gets its own
   path; several DACs on one stream tag all convert the same samples. */
static int setup_outputs(void)
{
    int found = 0;
    for (uint32_t n = first_nid; n < first_nid + node_count; n++) {
        if (wtype(n) != W_PIN)
            continue;
        if (caps[n] & (1 << 9))
            continue;                           /* digital: a monitor (HDMI), or S/PDIF */
        uint32_t pincaps = param(n, P_PIN_CAPS);
        uint32_t config = verb(n, V_GET_CONFIG, 0);
        uint32_t device = (config >> 20) & 0xF; /* 0 line out, 1 speaker, 2 headphones */
        if (!(pincaps & (1 << 4)) || (config >> 30) == 1)
            continue;                           /* cannot output, or not connected */
        if (device >= 8 && device <= 0xD)
            continue;                           /* meant for input: line in, microphone, ... */
        if (!find_dac(n, 0))
            continue;
        enable_path();
        verb(n, V_SET_PIN_CTL, 0x40 | (device == 2 ? 0x80 : 0));
        if (pincaps & (1 << 16))
            verb(n, V_SET_EAPD, 0x02);
        rat_printf("hdad: output pin %u (device %u) <- DAC %u, %u hops\n",
                   n, device, path[path_len - 1], path_len - 1);
        found++;
    }
    if (!found)
        print("hdad: no loudspeaker or jack on this codec\n");
    return found ? 0 : -1;
}

/* ---- The microphone ---------------------------------------------------------- */

/* How good a pin is to record from; 0: not at all. */
static uint32_t pin_rank(uint32_t nid)
{
    if (wtype(nid) != W_PIN || (caps[nid] & (1 << 9)) || !(param(nid, P_PIN_CAPS) & (1 << 5)))
        return 0;
    uint32_t config = verb(nid, V_GET_CONFIG, 0);
    uint32_t place = config >> 30, device = (config >> 20) & 0xF;
    if (place == 1)
        return 0;                               /* nothing is connected to it */
    if (device == 0xA)
        return place == 2 ? 3 : 2;              /* a microphone: built in, or a jack */
    return device == 8 ? 1 : 0;                 /* line in */
}

static uint32_t mic_pin;                        /* the pin we want to record from */

/*
 * The path from the recorder to the microphone: depth-first, like find_dac
 * above, and into the same path[], sel[] and path_len, but the other way
 * round. It starts at an ADC and must arrive at mic_pin; enable_mic() then
 * switches on what it found.
 */
static int find_mic(uint32_t nid, uint32_t depth)
{
    if (depth >= MAX_DEPTH || nid < first_nid || nid >= first_nid + node_count)
        return 0;
    path[depth] = nid;
    if (nid == mic_pin) {
        path_len = depth + 1;
        return 1;
    }
    if (depth > 0 && wtype(nid) != W_MIXER && wtype(nid) != W_SELECTOR)
        return 0;
    for (uint32_t i = 0; i < nconn[nid]; i++) {
        sel[depth] = i;
        if (find_mic(conns[nid][i], depth + 1))
            return 1;
    }
    return 0;
}

/* Switch on the path found by find_mic: path[0] is the ADC, the last the pin. */
static void enable_mic(void)
{
    for (uint32_t i = 0; i < path_len; i++) {
        uint32_t n = path[i], in = i + 1 < path_len ? sel[i] : 0;
        verb(n, V_SET_POWER, 0);
        if (wtype(n) != W_PIN && (caps[n] & (1 << 2)))
            amp_out_on(n);
        if (caps[n] & (1 << 1))
            amp_in_on(n, in);
        if (i + 1 < path_len && wtype(n) != W_MIXER && nconn[n] > 1)
            verb(n, V_SET_CONN_SEL, in);
    }
    uint32_t pincaps = param(mic_pin, P_PIN_CAPS), voltage = 0;
    if (pin_rank(mic_pin) >= 2)                 /* small microphones need some */
        voltage = pincaps & (1 << 12) ? 4 : pincaps & (1 << 9) ? 1 : 0;
    verb(mic_pin, V_SET_PIN_CTL, 0x20 | voltage);
    verb(path[0], V_SET_STREAM, RECORD_TAG << 4);
    verb4(path[0], V4_SET_FORMAT, FMT_48K_16_STEREO);
}

/* The best pin that some ADC can hear. 0: there is one. */
static int setup_mic(void)
{
    for (uint32_t rank = 3; rank > 0; rank--)
        for (uint32_t pin = first_nid; pin < first_nid + node_count; pin++) {
            if (pin_rank(pin) != rank)
                continue;
            mic_pin = pin;
            for (uint32_t adc = first_nid; adc < first_nid + node_count; adc++) {
                if (wtype(adc) != W_INPUT || (caps[adc] & (1 << 9)))
                    continue;                   /* a digital one hears no microphone */
                if (!find_mic(adc, 0))
                    continue;
                enable_mic();
                rat_printf("hdad: %s pin %u -> ADC %u, %u hops\n",
                           rank == 1 ? "line in" : "microphone", pin, adc, path_len - 1);
                return codec_silent ? -1 : 0;
            }
        }
    print("hdad: no microphone\n");
    return -1;
}

/* ---- The streams ------------------------------------------------------------ */

/* Memory for a stream of descriptor `index`; its list goes to `at` in `page`. */
static int stream_init(struct dma *d, uint32_t index, uint32_t tag, uint32_t nbuf,
                       struct rat_dma page, uint32_t at)
{
    struct rat_dma b;
    if (sys_dma_alloc(nbuf * POLL_PERIOD * FRAME_BYTES, &b) < 0)
        return -1;
    d->index = index;
    d->sd = 0x80 + 0x20 * index;
    d->tag = tag;
    d->nbuf = nbuf;
    d->bdl = (struct bdl_entry *)(page.vaddr + at);
    d->bdl_paddr = page.paddr + at;
    for (uint32_t i = 0; i < nbuf; i++) {
        d->buf[i] = (int16_t *)(b.vaddr + (uint64_t)i * POLL_PERIOD * FRAME_BYTES);
        d->bdl[i].addr = b.paddr + (uint64_t)i * POLL_PERIOD * FRAME_BYTES;
        d->bdl[i].flags = 1;                    /* interrupt when done */
        memset(d->buf[i], 0, POLL_PERIOD * FRAME_BYTES);
    }
    return 0;
}

static void stream_stop(struct dma *d)
{
    w32(INTCTL, r32(INTCTL) & ~(1u << d->index));
    w8(d->sd + SD_CTL0, 0);
    wait8(d->sd + SD_CTL0, SD_RUN, 0);
    w8(d->sd + SD_STS, SD_BCIS | SD_FIFOE | SD_DESE);
}

static void stream_start(struct dma *d)
{
    uint32_t sd = d->sd;
    w8(sd + SD_CTL0, 1);                        /* reset the descriptor */
    wait8(sd + SD_CTL0, 1, 1);
    w8(sd + SD_CTL0, 0);
    wait8(sd + SD_CTL0, 1, 0);

    w32(sd + SD_BDPL, (uint32_t)d->bdl_paddr);
    w32(sd + SD_BDPU, (uint32_t)(d->bdl_paddr >> 32));
    for (uint32_t i = 0; i < d->nbuf; i++)
        d->bdl[i].length = period * FRAME_BYTES;
    w32(sd + SD_CBL, d->nbuf * period * FRAME_BYTES);
    w16(sd + SD_LVI, (uint16_t)(d->nbuf - 1));
    w16(sd + SD_FMT, FMT_48K_16_STEREO);
    w8(sd + SD_CTL2, (uint8_t)(d->tag << 4));
    w8(sd + SD_STS, SD_BCIS | SD_FIFOE | SD_DESE);
    w32(INTCTL, r32(INTCTL) | (1u << 31) | (1u << d->index));
    d->last = 0;
    w8(sd + SD_CTL0, SD_RUN | SD_IOCE | SD_FEIE | SD_DEIE);
}

/* Has the stream finished buffers since the last look? *cur: the one it is at.
   The ones before that, back to d->last, are done. */
static int stream_moved(struct dma *d, uint32_t *cur)
{
    uint8_t sts = r8(d->sd + SD_STS);
    w8(d->sd + SD_STS, sts & (SD_BCIS | SD_FIFOE | SD_DESE));   /* clear what we saw */
    if (!(sts & SD_BCIS))
        return 0;                               /* not this one: the line is shared */
    *cur = (r32(d->sd + SD_LPIB) / (period * FRAME_BYTES)) % d->nbuf;
    return d->last != *cur;
}

/* The IRQ. What was played is filled again, what was recorded goes to audiod:
   first, so that it is there when audiod makes the next block. */
static int on_irq(void)
{
    uint32_t cur;
    int found = 0;
    if (link.recording && stream_moved(&rec, &cur))
        for (; rec.last != cur; rec.last = (rec.last + 1) % REC_NBUF)
            snd_mic(&link, rec.buf[rec.last], period);
    if (stream_moved(&play, &cur)) {
        for (; play.last != cur; play.last = (play.last + 1) % NBUF)
            snd_fill(&link, play.buf[play.last], period);
        snd_consumed(&link);
        found = 1;
    }
    return found;
}

/* No interrupts, or late ones: longer buffers. VirtualBox's HD Audio goes on
   to the next buffer only once the driver has seen the last one finish, as
   its AC'97 does (ac97d.c): one buffer per look, and the looks are 10 to 20
   ms apart. */
static void poll_mode(void)
{
    period = POLL_PERIOD;
    link.want_frames = POLL_RING;       /* from the next attaching on */
    stream_stop(&play);
    for (int i = 0; i < NBUF; i++)
        memset(play.buf[i], 0, POLL_PERIOD * FRAME_BYTES);
    stream_start(&play);
    if (link.recording) {
        stream_stop(&rec);
        stream_start(&rec);
    }
}

/* audiod: somebody wants to hear the microphone, or nobody any more. */
static void record(int on)
{
    if (on)
        stream_start(&rec);
    else
        stream_stop(&rec);
}

int main(uint64_t arg0, uint64_t arg1)
{
    regs = (volatile uint8_t *)arg0;
    irq = (uint8_t)arg1;
    snd_init(&link, "hda", RATE);

    if (controller_reset() < 0) {
        print("hdad: the controller did not come out of reset\n");
        return 1;
    }
    uint16_t codecs = r16(STATESTS);
    if (!codecs) {
        print("hdad: no codec answered\n");
        return 1;
    }
    /* One page for the CORB, the RIRB and the BDL (128-byte aligned). */
    struct rat_dma page;
    if (sys_dma_alloc(4096, &page) < 0)
        return 1;
    rings_init(page.vaddr, page.paddr);
    /* The first codec with something to hear it by: one may be a modem, or
       only the monitor's sound. */
    int found = 0;
    for (cad = 0; cad < 15; cad++) {
        codec_silent = 0;
        if ((codecs & (1u << cad)) && explore() == 0 && setup_outputs() == 0 && !codec_silent) {
            found = 1;
            break;
        }
    }
    if (!found)
        return 1;
    uint32_t inputs = (r16(GCAP) >> 8) & 0xF, outputs = (r16(GCAP) >> 12) & 0xF;
    if (!outputs) {
        print("hdad: the controller has no output streams\n");
        return 1;
    }
    if (stream_init(&play, inputs, STREAM_TAG, NBUF, page, 0xC00) < 0)    /* the first output stream */
        return 1;
    if (inputs && setup_mic() == 0 && stream_init(&rec, 0, RECORD_TAG, REC_NBUF, page, 0xC80) == 0)
        link.record = record;
    stream_start(&play);
    rat_printf("hdad: playing silence at %u Hz (codec %u, stream %u, IRQ %u)\n",
               RATE, cad, play.index, irq);

    /* When no interrupt comes for POLL_MS, look at the card anyway. A
       UEFI firmware may leave the chipset's PCI interrupt router unset
       (VirtualBox with ICH9 does, and real PCs that expect the system to
       route through the I/O APIC may too): without MSI (nomsi, or a
       controller with none), the IRQ line then never fires, and playback
       would stop at the first buffer. And a virtual machine may hold
       interrupts back while its processor is busy. */
    int irq_seen = 0, polls = 0, polling = 0;
    for (;;) {
        struct rat_message m;
        int64_t from = snd_wait_ms(&link, &m, POLL_MS);
        if (from == RAT_ETIMEOUT) {
            int found = on_irq();
            if (!polling && (irq_seen ? found && snd_missed(&link) : ++polls == 1000 / POLL_MS)) {
                polling = 1;
                poll_mode();
                rat_printf("hdad: %s (IRQ %u); checking the controller every %d ms, %u-frame buffers\n",
                           irq_seen ? "interrupts come late" : "no interrupt in a second", irq, POLL_MS, POLL_PERIOD);
            }
            continue;
        }
        if (from == RAT_KERNEL_PID && m.type == RAT_MSG_IRQ) {
            if (!irq_seen && polling)
                rat_printf("hdad: interrupts arrive after all\n");
            irq_seen = 1;
            on_irq();
            sys_irq_ack(irq);
        }
    }
}
