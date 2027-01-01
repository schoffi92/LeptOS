/*
 * sound.c: USB sound cards: headsets, speakers, DACs, webcams' microphones
 * only with a speaker (USB Audio Class 1.0 and 2.0).
 *
 * What such a device says of itself, in its configuration descriptor:
 *
 *   - One AudioControl interface describes the inside as a graph: input and
 *     output terminals (a USB stream, a speaker, a microphone), feature units
 *     (volume, mute) between them, and in class 2 the clocks.
 *   - An AudioStreaming interface for each direction. Setting 0 of it is
 *     silence, without an endpoint; each other setting is one format: so many
 *     channels, so many bits, these rates. It has an isochronous endpoint.
 *
 * Isochronous transfers go out at every interval (1 ms at full speed, down to
 * 125 us at high speed), are never repeated and never waited for. So there must
 * always be some queued. We keep a few groups of 4 ms, and fill the next one
 * from audiod's ring as each is played: that is the card's clock for audiod.
 *
 * 44100 Hz does not divide into packets, and the device's crystal is not the
 * computer's: the number of samples in a packet varies. We carry a 16.16
 * fraction from packet to packet. A device with a clock of its own
 * ("asynchronous") tells us the exact number on a feedback endpoint.
 *
 * One sound card at a time. It takes over from the built-in one while it is
 * plugged in (rat/audio.h, AUDIO_PLUGGED).
 */

#include "sound.h"
#include "snddrv.h"
#include "xhc.h"

#define GROUP_US     4000       /* what one interrupt is worth */
#define AHEAD_US     24000      /* queued ahead, with interrupts, */
#define AHEAD_POLL   60000      /* ... and without: we may look every 20 ms only */
#define SLOTS_US     64000

#define DESC_CONFIG     2
#define DESC_INTERFACE  4
#define DESC_ENDPOINT   5
#define DESC_CS_INTERFACE 0x24

/* AudioControl descriptors' subtypes. */
#define AC_INPUT_TERMINAL  2
#define AC_OUTPUT_TERMINAL 3
#define AC_FEATURE_UNIT    6
#define AC_CLOCK_SOURCE    0x0A /* class 2 */
#define AC_CLOCK_SELECTOR  0x0B
/* AudioStreaming ones. */
#define AS_GENERAL     1
#define AS_FORMAT_TYPE 2

#define REQ_CUR    0x01
#define REQ_RANGE  0x02         /* class 2 */
#define REQ_GET    0x80         /* class 1: GET_CUR 81, GET_MIN 82, GET_MAX 83 */
#define FU_MUTE    1
#define FU_VOLUME  2
#define TO_INTERFACE 0x21
#define TO_ENDPOINT  0x22
#define SET_INTERFACE 11

#define ALTS_MAX  32
#define RATES_MAX 12

/* One setting of a streaming interface. */
struct alt {
    uint8_t iface, setting, terminal;
    uint8_t channels, bytes, bits;
    uint8_t ep, interval, mult, async;
    uint16_t mps;
    uint8_t back_ep, back_interval;     /* the feedback endpoint, or 0 */
    uint16_t back_mps;
    uint8_t pcm, rates;
    uint32_t rate[RATES_MAX];
    uint32_t low, high;                 /* any rate between these (0: only those listed) */
};

/* One direction, as it is used. */
struct stream {
    const struct alt *alt;              /* 0: none */
    struct iso iso;
    int running;
};

static struct {
    int dev;                            /* -1: no sound card */
    int class2;
    uint8_t control;                    /* the AudioControl interface */
    uint8_t config[4096];
    int config_len;
    struct alt alts[ALTS_MAX];
    int nalts;
    uint32_t rate;
    uint32_t per_second;                /* packets, when playing */
    struct stream play, mic;
    struct iso back;                    /* feedback */
    uint32_t step, usual, part;         /* 16.16: samples in a packet, as they
                                           should be, and the fraction carried */
    int64_t moved;                      /* when a packet last went out */
    int started;                        /* the card's name is in the log */
    struct snd_link link;
} card = { .dev = -1 };

static uint32_t le16(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8; }
static uint32_t le24(const uint8_t *p) { return le16(p) | (uint32_t)p[2] << 16; }
static uint32_t le32(const uint8_t *p) { return le16(p) | le16(p + 2) << 16; }

static void put_le(uint8_t *p, uint32_t v, int bytes)
{
    for (int i = 0; i < bytes; i++)
        p[i] = (uint8_t)(v >> (8 * i));
}

/* ---- The descriptors ---------------------------------------------------------- */

/* The next descriptor after d (0: the first), or 0 at the end. */
static const uint8_t *next_desc(const uint8_t *d)
{
    const uint8_t *end = card.config + card.config_len;
    d = d ? d + d[0] : card.config;
    return d + 2 <= end && d[0] >= 2 && d + d[0] <= end ? d : 0;
}

/* The AudioControl descriptor of this subtype with this id. */
static const uint8_t *find_unit(int subtype, uint8_t id)
{
    int in_control = 0;
    for (const uint8_t *d = 0; (d = next_desc(d)) != 0;) {
        if (d[1] == DESC_INTERFACE && d[0] >= 9)
            in_control = d[2] == card.control && d[5] == 1;
        else if (in_control && d[1] == DESC_CS_INTERFACE && d[0] >= 4 && d[2] == subtype && d[3] == id)
            return d;
    }
    return 0;
}

static void add_rate(struct alt *a, uint32_t rate)
{
    if (rate >= AUDIO_RATE_MIN && a->rates < RATES_MAX)
        a->rate[a->rates++] = rate;
}

/* AS_GENERAL and FORMAT_TYPE I, class 1 and 2. */
static void read_format(struct alt *a, const uint8_t *d)
{
    int len = d[0];
    if (d[2] == AS_GENERAL && !card.class2 && len >= 7) {
        a->terminal = d[3];
        a->pcm = le16(d + 5) == 1;
    } else if (d[2] == AS_GENERAL && card.class2 && len >= 16) {
        a->terminal = d[3];
        a->pcm = d[5] == 1 && (d[6] & 1);
        a->channels = d[10];
    } else if (d[2] == AS_FORMAT_TYPE && !card.class2 && len >= 8 && d[3] == 1) {
        a->channels = d[4], a->bytes = d[5], a->bits = d[6];
        if (d[7] == 0 && len >= 14)
            a->low = le24(d + 8), a->high = le24(d + 11);
        for (int i = 0; i < d[7] && 11 + 3 * i <= len; i++)
            add_rate(a, le24(d + 8 + 3 * i));
    } else if (d[2] == AS_FORMAT_TYPE && card.class2 && len >= 6 && d[3] == 1) {
        a->bytes = d[4], a->bits = d[5];
    }
}

static void read_endpoint(struct alt *a, const uint8_t *d)
{
    if ((d[3] & 3) != 1 || d[0] < 7)
        return;                             /* not isochronous */
    uint32_t mps = le16(d + 4);
    int feedback = (d[3] >> 4 & 3) == 1 || (a->ep && (d[2] & 0x80) != (a->ep & 0x80));
    if (feedback) {
        if ((d[2] & 0x80) && a->ep && !(a->ep & 0x80))
            a->back_ep = d[2], a->back_interval = d[6], a->back_mps = (uint16_t)(mps & 0x7FF);
        return;
    }
    a->ep = d[2];
    a->async = (d[3] >> 2 & 3) == 1;
    a->interval = d[6] ? d[6] : 1;
    a->mps = (uint16_t)(mps & 0x7FF);
    a->mult = xhc_speed(card.dev) == 3 ? mps >> 11 & 3 : 0;
}

/* All settings of the streaming interfaces that we can play or record. */
static void read_alts(void)
{
    struct alt *a = 0, none = { 0 };
    card.nalts = 0;
    for (const uint8_t *d = 0; (d = next_desc(d)) != 0;) {
        if (d[1] == DESC_INTERFACE && d[0] >= 9) {
            if (a && a->ep && a->pcm && a->channels && a->bytes >= 2 && a->bytes <= 4)
                card.nalts++;
            a = 0;
            if (d[5] == 1 && d[6] == 2 && d[3] != 0 && card.nalts < ALTS_MAX) {
                a = &card.alts[card.nalts];
                *a = none;
                a->iface = d[2], a->setting = d[3];
            }
        } else if (a && d[1] == DESC_CS_INTERFACE && d[0] >= 4) {
            read_format(a, d);
        } else if (a && d[1] == DESC_ENDPOINT) {
            read_endpoint(a, d);
        }
    }
    if (a && a->ep && a->pcm && a->channels && a->bytes >= 2 && a->bytes <= 4)
        card.nalts++;
}

/* ---- Requests --------------------------------------------------------------------- */

/* The clock (class 2) that a stream's terminal runs on: a clock source's id,
   through a selector to the one selected; 0: not found. */
static uint8_t clock_of(const struct alt *a)
{
    const uint8_t *t = find_unit(AC_INPUT_TERMINAL, a->terminal);
    uint8_t id = 0;
    if (t && t[0] >= 8)
        id = t[7];
    else if ((t = find_unit(AC_OUTPUT_TERMINAL, a->terminal)) != 0 && t[0] >= 9)
        id = t[8];
    const uint8_t *s = find_unit(AC_CLOCK_SELECTOR, id);
    if (s && s[0] >= 6) {
        uint8_t pin = 1;
        xhc_control(card.dev, 0xA1, REQ_CUR, 1 << 8, (uint16_t)(id << 8 | card.control), &pin, 1);
        if (pin < 1 || pin > s[4] || 4 + pin >= s[0])
            pin = 1;
        id = s[4 + pin];
    }
    return find_unit(AC_CLOCK_SOURCE, id) ? id : 0;
}

/* Class 2: the rates are the clock's to say. */
static void ask_rates(struct alt *a)
{
    uint8_t got[2 + 12 * RATES_MAX] = { 0 }, id = clock_of(a);
    int n = id ? xhc_control(card.dev, 0xA1, REQ_RANGE, 1 << 8, (uint16_t)(id << 8 | card.control),
                             got, sizeof got) : -1;
    for (uint32_t i = 0; n >= 2 && i < le16(got) && 14 + 12 * (int)i <= n; i++) {
        const uint8_t *r = got + 2 + 12 * i;
        if (le32(r) == le32(r + 4))
            add_rate(a, le32(r));
        else if (!a->low || le32(r + 4) > a->high)
            a->low = le32(r), a->high = le32(r + 4);
    }
    if (n < 2 && id) {                      /* only what it runs at now */
        uint8_t now[4] = { 0 };
        if (xhc_control(card.dev, 0xA1, REQ_CUR, 1 << 8, (uint16_t)(id << 8 | card.control), now, 4) == 4)
            add_rate(a, le32(now));
    }
}

static void set_rate(const struct alt *a)
{
    uint8_t v[4];
    put_le(v, card.rate, 4);
    if (card.class2) {
        uint8_t id = clock_of(a);
        if (id)                             /* (a clock with one rate may refuse) */
            xhc_control(card.dev, TO_INTERFACE, REQ_CUR, 1 << 8, (uint16_t)(id << 8 | card.control), v, 4);
    } else if (a->rates != 1 || a->low) {
        xhc_control(card.dev, TO_ENDPOINT, REQ_CUR, 1 << 8, a->ep, v, 3);
    }
}

/* Does the sound in unit `id` come from the terminal `from`? */
static int comes_from(uint8_t id, uint8_t from)
{
    for (int steps = 0; id && steps < 16; steps++) {
        if (id == from)
            return 1;
        const uint8_t *u = 0;
        for (const uint8_t *d = 0; !u && (d = next_desc(d)) != 0;)
            if (d[1] == DESC_CS_INTERFACE && d[0] >= 6 && d[3] == id && d[2] >= 4 && d[2] <= 8 &&
                find_unit(d[2], id) == d)
                u = d;
        if (!u)
            return 0;
        /* Its (first) source: a feature unit has one; a mixer or a selector a
           list after its length, and so do the others, after a type. */
        id = u[2] == AC_FEATURE_UNIT ? u[4] : u[2] < AC_FEATURE_UNIT ? u[5] : u[0] >= 8 ? u[7] : 0;
    }
    return 0;
}

/* One control of a feature unit's channel: mute off, volume to 0 dB, or as
   near as it gets. audiod does the volume. */
static void open_up(uint8_t unit, int channel, int volume)
{
    uint16_t index = (uint16_t)(unit << 8 | card.control);
    uint16_t value = (uint16_t)((volume ? FU_VOLUME : FU_MUTE) << 8 | channel);
    uint8_t v[8] = { 0 };
    if (!volume) {
        xhc_control(card.dev, TO_INTERFACE, REQ_CUR, value, index, v, 1);
        return;
    }
    int16_t low, high, level = 0;           /* in 1/256 dB */
    if (card.class2) {
        if (xhc_control(card.dev, 0xA1, REQ_RANGE, value, index, v, 8) < 8 || !le16(v))
            return;
        low = (int16_t)le16(v + 2), high = (int16_t)le16(v + 4);
    } else {
        if (xhc_control(card.dev, 0xA1, REQ_GET | 2, value, index, v, 2) < 2 ||
            xhc_control(card.dev, 0xA1, REQ_GET | 3, value, index, v + 2, 2) < 2)
            return;
        low = (int16_t)le16(v), high = (int16_t)le16(v + 2);
    }
    if (low >= high)
        return;
    level = high < 0 ? high : low > 0 ? low : 0;
    put_le(v, (uint16_t)level, 2);
    xhc_control(card.dev, TO_INTERFACE, REQ_CUR, value, index, v, 2);
}

/* The feature units on the way from (or to) a stream's terminal. The
   microphone's volume stays as the device has it. */
static void open_way(const struct alt *a, int volume)
{
    int in_control = 0;
    uint8_t out = 0;                        /* recording: what feeds the stream */
    const uint8_t *t = find_unit(AC_OUTPUT_TERMINAL, a->terminal);
    if (t && t[0] >= 8)
        out = t[7];
    for (const uint8_t *d = 0; (d = next_desc(d)) != 0;) {
        if (d[1] == DESC_INTERFACE && d[0] >= 9)
            in_control = d[2] == card.control && d[5] == 1;
        if (!in_control || d[1] != DESC_CS_INTERFACE || d[0] < 7 || d[2] != AC_FEATURE_UNIT)
            continue;
        if (out ? !comes_from(out, d[3]) : !comes_from(d[3], a->terminal))
            continue;
        int size = card.class2 ? 4 : d[5], first = card.class2 ? 5 : 6;
        if (size < 1)
            continue;
        for (int ch = 0; first + size * (ch + 1) <= d[0] - 1 && ch <= 8; ch++) {
            uint8_t has = d[first + size * ch];
            /* Class 1: a bit each; class 2: two, 3 = we may set it. */
            if (card.class2 ? (has & 3) == 3 : has & 1)
                open_up(d[3], ch, 0);
            if (volume && (card.class2 ? (has >> 2 & 3) == 3 : has >> 1 & 1))
                open_up(d[3], ch, 1);
        }
    }
}

/* ---- Which format -------------------------------------------------------------------- */

/* Packets a second: one every 2^(interval-1) frames of 1 ms, or microframes. */
static uint32_t packets(const struct alt *a)
{
    uint32_t shift = a->interval > 16 ? 15 : a->interval - 1u;
    return (xhc_speed(card.dev) >= 3 ? 8000u : 1000u) >> shift;
}

/* How well this setting serves at this rate; 0: not at all. */
static int serves(const struct alt *a, int in, uint32_t rate)
{
    if (!(a->ep & 0x80) != !in)
        return 0;
    int has = rate >= a->low && rate <= a->high;
    for (int i = 0; i < a->rates; i++)
        has |= a->rate[i] == rate;
    uint32_t pps = packets(a);
    if (!has || pps < 125)
        return 0;
    if ((rate + pps - 1) / pps * a->channels * a->bytes > (uint32_t)a->mps * (a->mult + 1u))
        return 0;                           /* does not fit into its packets */
    int channels = a->channels == 2 ? 300 : a->channels == 1 ? 100 : 200 - a->channels;
    return channels + (a->bytes == 2 ? 30 : a->bytes == 3 ? 20 : 10);
}

static const struct alt *best(int in, uint32_t rate)
{
    const struct alt *found = 0;
    int most = 0;
    for (int i = 0; i < card.nalts; i++) {
        int s = serves(&card.alts[i], in, rate);
        if (s > most)
            most = s, found = &card.alts[i];
    }
    return found;
}

/* The rate: audiod works at one, so the microphone must have the speaker's.
   One that both have, of the two good ones; else the best for playing. */
static int choose(void)
{
    static const uint32_t liked[] = { 48000, 44100, 96000, 88200, 32000, 24000, 22050, 16000, 11025, 8000 };
    card.play.alt = card.mic.alt = 0;
    for (int both = 1; both >= 0; both--)
        for (unsigned i = 0; i < (both ? 2 : sizeof liked / sizeof liked[0]); i++) {
            const struct alt *p = best(0, liked[i]), *m = best(1, liked[i]);
            if (p && (m || !both)) {
                card.play.alt = p, card.mic.alt = m;
                card.rate = liked[i];
                return 0;
            }
        }
    return -1;
}

/* ---- Playing --------------------------------------------------------------------------- */

static uint32_t round_up2(uint32_t v)
{
    uint32_t p = 1;
    while (p < v)
        p <<= 1;
    return p;
}

/* How many transfers of this endpoint are `us` microseconds, at least 1. */
static uint32_t transfers(const struct alt *a, uint32_t us)
{
    uint32_t n = packets(a) * (us / 1000) / 1000;
    return n ? n : 1;
}

static uint32_t ahead_us(void) { return xhc_interrupts() ? AHEAD_US : AHEAD_POLL; }

static uint32_t slots(const struct alt *a)
{
    uint32_t n = round_up2(transfers(a, SLOTS_US));
    return n < 16 ? 16 : n;
}

/* 16-bit stereo to what the device wants. */
static void to_device(uint8_t *to, const int16_t *from, uint32_t frames, const struct alt *a)
{
    for (uint32_t i = 0; i < frames; i++, from += 2)
        for (int c = 0; c < a->channels; c++, to += a->bytes) {
            int v = a->channels == 1 ? (from[0] + from[1]) / 2 : c < 2 ? from[c] : 0;
            for (int b = 0; b < a->bytes - 2; b++)
                to[b] = 0;
            to[a->bytes - 2] = (uint8_t)v;
            to[a->bytes - 1] = (uint8_t)(v >> 8);
        }
}

/* One more group of packets, from audiod's ring. */
static void play_group(uint32_t count)
{
    static int16_t sound[2 * 2048];
    static uint32_t frames[64];
    const struct alt *a = card.play.alt;
    uint32_t size = (uint32_t)a->channels * a->bytes, most = a->mps * (a->mult + 1u) / size, all = 0;
    if (count > 64)
        count = 64;
    for (uint32_t i = 0; i < count; i++) {
        card.part += card.step;
        frames[i] = card.part >> 16;
        card.part &= 0xFFFF;
        if (frames[i] > most)
            frames[i] = most;
        if (all + frames[i] > 2048)
            frames[i] = 0;
        all += frames[i];
    }
    snd_fill(&card.link, sound, all);
    const int16_t *from = sound;
    for (uint32_t i = 0; i < count; i++) {
        to_device(xhc_iso_next(&card.play.iso), from, frames[i], a);
        xhc_iso_queue(&card.play.iso, frames[i] * size, i == count - 1);
        from += 2 * frames[i];
    }
}

static void keep_playing(void)
{
    struct iso *iso = &card.play.iso;
    uint32_t group = transfers(card.play.alt, GROUP_US), want = transfers(card.play.alt, ahead_us());
    int some = 0;
    while (iso->queued - iso->done + group <= want || iso->queued == iso->done) {
        play_group(group);
        some = 1;
    }
    if (some) {
        xhc_iso_go(card.dev, iso);
        snd_consumed(&card.link);
    }
}

/* ---- The feedback -------------------------------------------------------------------------- */

/* Samples in a frame (full speed: 10.14 in 3 bytes) or a microframe (high
   speed: 16.16 in 4). Some devices mix the two up: what is near a power of two
   times the right number is taken for that. */
static void feedback(const uint8_t *p, uint32_t bytes)
{
    if (bytes < 3)
        return;
    uint32_t v = bytes == 3 ? le24(p) << 2 : le32(p), usual = card.usual >> (card.play.alt->interval - 1);
    if (!v)
        return;
    for (int i = 0; i < 8 && v < usual - usual / 4; i++)
        v <<= 1;
    for (int i = 0; i < 8 && v > usual + usual / 4; i++)
        v >>= 1;
    if (v >= usual - usual / 8 && v <= usual + usual / 8)
        card.step = v << (card.play.alt->interval - 1);
}

static void keep_asking(void)
{
    int some = 0;
    while (card.back.queued - card.back.done < card.back.slots / 2) {
        xhc_iso_queue(&card.back, card.back.mps, 0);    /* (more than a packet is an error) */
        some = 1;
    }
    if (some)
        xhc_iso_go(card.dev, &card.back);
}

/* ---- The microphone -------------------------------------------------------------------------- */

static int16_t heard[2 * AUDIO_BLOCK];
static uint32_t heard_frames;

static void from_device(const uint8_t *from, uint32_t bytes)
{
    const struct alt *a = card.mic.alt;
    uint32_t size = (uint32_t)a->channels * a->bytes;
    for (; bytes >= size; bytes -= size, from += size) {
        const uint8_t *l = from + a->bytes - 2, *r = a->channels > 1 ? l + a->bytes : l;
        heard[2 * heard_frames] = (int16_t)le16(l);
        heard[2 * heard_frames + 1] = (int16_t)le16(r);
        if (++heard_frames == AUDIO_BLOCK) {
            snd_mic(&card.link, heard, AUDIO_BLOCK);
            heard_frames = 0;
        }
    }
}

static void keep_listening(void)
{
    struct iso *iso = &card.mic.iso;
    uint32_t want = transfers(card.mic.alt, ahead_us()), group = transfers(card.mic.alt, GROUP_US);
    int some = 0;
    while (iso->queued - iso->done < want) {
        xhc_iso_queue(iso, (uint32_t)card.mic.alt->mps * (card.mic.alt->mult + 1u),
                      (iso->queued + 1) % group == 0);
        some = 1;
    }
    if (some)
        xhc_iso_go(card.dev, iso);
}

/* ---- Starting and stopping ---------------------------------------------------------------------- */

static void set_endpoint(struct iso *iso, uint8_t ep, uint8_t interval, uint16_t mps, uint8_t mult)
{
    iso->ep = ep, iso->interval = interval, iso->mps = mps, iso->mult = mult;
}

static int start(struct stream *s, uint32_t bytes)
{
    const struct alt *a = s->alt;
    set_endpoint(&s->iso, a->ep, a->interval, a->mps, a->mult);
    if (xhc_iso_open(card.dev, &s->iso, bytes, slots(a)) < 0)
        return -1;
    if (card.class2)
        set_rate(a);
    if (xhc_control(card.dev, 0x01, SET_INTERFACE, a->setting, a->iface, 0, 0) < 0)
        return -1;
    if (!card.class2)
        set_rate(a);
    open_way(a, s == &card.play);
    s->running = 1;
    return 0;
}

static void stop(struct stream *s)
{
    if (!s->running)
        return;
    s->running = 0;
    xhc_iso_close(card.dev, &s->iso);
    xhc_control(card.dev, 0x01, SET_INTERFACE, 0, s->alt->iface, 0, 0);
}

static void start_playing(void)
{
    const struct alt *a = card.play.alt;
    card.per_second = packets(a);
    card.usual = card.step = (uint32_t)(((uint64_t)card.rate << 16) / card.per_second);
    card.part = 0;
    if (start(&card.play, (uint32_t)a->mps * (a->mult + 1u)) < 0) {
        rat_printf("usbsnd: %s: the device does not start\n", xhc_where(card.dev));
        stop(&card.play);
        snd_leave(&card.link);
        card.play.alt = 0;                  /* not again */
        return;
    }
    if (a->async && a->back_ep) {
        set_endpoint(&card.back, a->back_ep, a->back_interval ? a->back_interval : 1, a->back_mps, 0);
        if (xhc_iso_open(card.dev, &card.back, a->back_mps, 16) == 0)
            keep_asking();
    }
    card.moved = sys_clock();
    keep_playing();
}

static void stop_playing(void)
{
    if (card.back.open)
        xhc_iso_close(card.dev, &card.back);
    stop(&card.play);
}

/* audiod: somebody listens to the microphone, or nobody any more. */
static void record(int on)
{
    heard_frames = 0;
    if (!on)
        stop(&card.mic);
    else if (start(&card.mic, (uint32_t)card.mic.alt->mps * (card.mic.alt->mult + 1u)) < 0)
        rat_printf("usbsnd: %s: the microphone does not start\n", xhc_where(card.dev));
    else
        keep_listening();
}

/* ---- xhcid.c's side --------------------------------------------------------------------------------- */

int usbsnd_busy(void) { return card.dev >= 0; }

static int cannot(const char *why)
{
    rat_printf("usbsnd: %s: cannot use this sound device: %s\n", xhc_where(card.dev), why);
    card.dev = -1;
    return -1;
}

int usbsnd_attach(int dev)
{
    if (card.dev >= 0)
        return 0;
    card.dev = dev;
    if (xhc_speed(dev) > 3)
        return cannot("SuperSpeed");

    /* The whole configuration once more, to keep. */
    card.config_len = 0;
    int n = xhc_control(dev, 0x80, 6, DESC_CONFIG << 8, 0, card.config, 9);
    if (n == 9) {
        uint32_t all = le16(card.config + 2);
        n = xhc_control(dev, 0x80, 6, DESC_CONFIG << 8, 0, card.config,
                        (uint16_t)(all > sizeof card.config ? sizeof card.config : all));
    }
    if (n < 9)
        return cannot("no descriptors");
    card.config_len = n;

    int found = 0;
    for (const uint8_t *d = 0; !found && (d = next_desc(d)) != 0;)
        if (d[1] == DESC_INTERFACE && d[0] >= 9 && d[5] == 1 && d[6] == 1) {
            card.control = d[2];
            card.class2 = d[7] == 0x20;
            found = d[7] == 0x20 || d[7] == 0;
        }
    if (!found)
        return cannot("not USB Audio Class 1 or 2");
    read_alts();
    for (int i = 0; card.class2 && i < card.nalts; i++)
        ask_rates(&card.alts[i]);
    if (choose() < 0)
        return cannot(card.nalts ? "it does not play, or in no format we know" : "no format we know");

    card.play.running = card.mic.running = 0;
    card.started = 0;
    snd_link_init(&card.link, "usb", card.rate);
    card.link.plugged = 1;
    card.link.record = card.mic.alt ? record : 0;
    const struct alt *p = card.play.alt, *m = card.mic.alt;
    rat_printf("usbsnd: %s: USB Audio Class %d, %u Hz, %u channels, %u bits%s%s\n", xhc_where(dev),
               card.class2 ? 2 : 1, card.rate, p->channels, p->bits,
               p->async ? p->back_ep ? ", its own clock (feedback)" : ", its own clock" : "",
               m ? "; a microphone" : "");
    sys_procctl(RAT_PROC_SETRT, 0, AUDIO_RT_DRIVER);    /* as any sound driver (lib/snddrv.c) */
    return 1;
}

void usbsnd_detach(int dev)
{
    if (card.dev != dev)
        return;
    card.play.running = card.mic.running = 0;
    card.play.iso.open = card.mic.iso.open = card.back.open = 0;
    card.link.recording = 0;
    snd_leave(&card.link);
    card.dev = -1;
    sys_procctl(RAT_PROC_SETRT, 0, 0);
}

/* The transfer at TRB `trb` is finished, and so are those before it. */
static uint32_t finished(struct iso *iso, uint64_t trb)
{
    uint64_t at = (trb - iso->ring.phys) / 16;
    if (trb < iso->ring.phys || at >= iso->ring.size - 1)
        return iso->done;
    uint32_t n = iso->nth[at];
    if ((int32_t)(n + 1 - iso->done) <= 0 || (int32_t)(iso->queued - n) <= 0)
        return iso->done;                   /* an old one */
    iso->done = n + 1;
    return n + 1;
}

static int is(const struct iso *iso, int dci)
{
    return iso->open && 2 * (iso->ep & 15) + (iso->ep >> 7) == dci;
}

int usbsnd_event(int dev, int dci, uint64_t trb, int code, uint32_t residue)
{
    if (dev != card.dev)
        return 0;
    int good = code == 1 || code == 13;     /* success, a short packet */
    if (is(&card.play.iso, dci)) {
        uint32_t before = card.play.iso.done;
        if (finished(&card.play.iso, trb) != before) {
            card.moved = sys_clock();
            if (card.play.running)
                keep_playing();
        }
        return 1;
    }
    struct iso *in = is(&card.mic.iso, dci) ? &card.mic.iso : is(&card.back, dci) ? &card.back : 0;
    if (!in)
        return 0;
    uint32_t before = in->done, now = finished(in, trb);
    if (now == before)
        return 1;
    uint32_t slot = (now - 1) & (in->slots - 1), asked = in->len[slot];
    const uint8_t *data = xhc_iso_slot(in, slot);
    if (good && residue <= asked) {
        if (in == &card.back)
            feedback(data, asked - residue);
        else
            from_device(data, asked - residue);
    }
    if (in == &card.back)
        keep_asking();
    else if (card.mic.running)
        keep_listening();
    return 1;
}

void usbsnd_tick(void)
{
    if (card.dev < 0 || !card.play.alt)
        return;
    snd_look(&card.link);
    int wanted = card.link.ring != 0;       /* audiod has us as its card */
    if (wanted && !card.play.running)
        start_playing();
    else if (!wanted && card.play.running)
        stop_playing();
    if (!card.play.running)
        return;
    /* Events may get lost (a packet missed): if nothing moves any more, what
       was queued is over. */
    int64_t now = sys_clock();
    if (now - card.moved > (int64_t)(ahead_us() + 100000) * 1000) {
        card.play.iso.done = card.play.iso.queued;
        card.back.done = card.back.queued;
        card.mic.iso.done = card.mic.iso.queued;
        card.moved = now;
        if (card.back.open)
            keep_asking();
        if (card.mic.running)
            keep_listening();
    }
    keep_playing();
}

int usbsnd_message(int64_t from, const struct rat_message *m)
{
    return card.dev >= 0 && snd_handle(&card.link, from, m);
}
