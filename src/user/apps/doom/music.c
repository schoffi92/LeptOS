/*
 * Doom's music on LeptOS: the engine's music module (DG_music_module).
 *
 * Doom's songs are MUS lumps: a compact cousin of a MIDI file. It holds no
 * sound at all, only a score -- "on channel 3, start note 60 at volume 100;
 * wait 35 ticks; stop it" -- for an instrument set the player supplies. On
 * a 1993 PC that was the sound card's FM chip or a MIDI synthesizer. Here it
 * is a SoundFont, a bank of recorded instrument samples (TimGM6mb, General
 * MIDI), played by TinySoundFont (tsf.h): it picks the sample for each
 * note, re-pitches it, shapes it with the instrument's envelope and mixes
 * all the voices.
 *
 * This file is the sequencer between the two: it reads the score's events
 * one by one, hands each to the synthesizer as the equivalent MIDI message,
 * and renders the audio between events -- so many samples per tick, at 140
 * ticks a second (MUS's clock). The result goes to the playback service on
 * a stream of its own, 22050 Hz stereo; audiod mixes it with the effects.
 *
 * The engine calls Poll once a tic (35 times a second); each time we render
 * until the stream holds about 200 ms. Music is not urgent the way a
 * gunshot is, so it can run further ahead than the effects (sound.c).
 *
 * The MUS format (all numbers little-endian):
 *   header: "MUS" 0x1A, score length, score start, primary channels,
 *           secondary channels, instrument count, 0, instrument list
 *   events: one byte, bit 7 = "a delay follows", bits 6-4 the event type,
 *           bits 3-0 the channel; then the type's data bytes; then, if
 *           bit 7 was set, the delay in ticks as a variable-length number
 *           (7 bits a byte, high bit = "more bytes follow").
 *     0 release note   note
 *     1 play note      note (bit 7: a volume byte follows; else the
 *                      channel's last volume)
 *     2 pitch bend     0..255, 128 = none
 *     3 system event   10 all sounds off, 11 all notes off, 14 reset
 *     4 controller     number, value (0 = change instrument, 3 volume,
 *                      4 pan, 5 expression, 8 sustain ...)
 *     5 end of measure (nothing)
 *     6 end of score
 *   Channel 15 is percussion: MIDI channel 9, the drum kit.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "audio.h"

#include "doomtype.h"
#include "i_sound.h"
#include "m_argv.h"

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wmisleading-indentation"
#define TSF_IMPLEMENTATION
#include "tsf.h"
#pragma GCC diagnostic pop

#define RATE        22050
#define TICK_RATE   140                     /* MUS ticks a second */
#define AHEAD       (RATE / 5)              /* keep ~200 ms in the stream */
#define FONT_NAME   "TimGM6mb.sf2"

struct song {
    uint8_t *data;
    int len;
    int start;                              /* where the events begin */
    int valid;                              /* a MUS score we can play */
};

static tsf *font;
static struct audio_stream stream;
static int have_stream;

static struct song *current;
static int playing, looping, paused;
static int pos;                             /* the next event, in current->data */
static double wait_frames;                  /* frames until the next event */
static uint8_t last_volume[16];             /* per MUS channel: the last note volume */

/* ---- Finding the SoundFont ---------------------------------------------- */

/* The font travels in the pack, next to the program: bin/doom ->
   share/doom/TimGM6mb.sf2. DOOM_SOUNDFONT overrides it. */
static tsf *load_font(void)
{
    const char *env = getenv("DOOM_SOUNDFONT");
    if (env)
        return tsf_load_filename(env);

    char path[512];
    const char *self = myargc > 0 ? myargv[0] : "";
    const char *slash = strrchr(self, '/');
    if (slash) {
        int dir = (int)(slash - self);
        snprintf(path, sizeof path, "%.*s/../share/doom/" FONT_NAME, dir, self);
        tsf *f = tsf_load_filename(path);
        if (f)
            return f;
    }
    return tsf_load_filename("/apps/doom/share/doom/" FONT_NAME);
}

/* ---- The sequencer --------------------------------------------------------- */

/* MUS channel -> MIDI channel: 15 is percussion (MIDI 9), and MIDI 9 is
   skipped for the others. */
static int midi_channel(int c)
{
    if (c == 15)
        return 9;
    return c < 9 ? c : c + 1;
}

/* The next score byte, or -1 past the end (a damaged lump). */
static int next_byte(void)
{
    return pos < current->len ? current->data[pos++] : -1;
}

static void reset_channels(void)
{
    tsf_reset(font);                        /* every voice off, channels default */
    for (int c = 0; c < 16; c++) {
        int m = midi_channel(c);
        tsf_channel_set_presetnumber(font, m, 0, m == 9);
        tsf_channel_midi_control(font, m, 7, 100);     /* channel volume */
        last_volume[c] = 100;
    }
}

static void stop_playing(void)
{
    playing = 0;
    if (font)
        tsf_note_off_all(font);
}

/* Do every event up to and including the next one that carries a delay;
   add that delay to wait_frames. */
static void run_events(void)
{
    int restarts = 0;
    for (;;) {
        int ev = next_byte();
        if (ev < 0) {
            stop_playing();                 /* ran off the end: damaged */
            return;
        }
        int type = (ev >> 4) & 7, mus = ev & 15, ch = midi_channel(mus);
        int a, b;
        switch (type) {
        case 0:                                         /* release note */
            if ((a = next_byte()) < 0) { stop_playing(); return; }
            tsf_channel_note_off(font, ch, a & 0x7F);
            break;
        case 1:                                         /* play note */
            if ((a = next_byte()) < 0) { stop_playing(); return; }
            if (a & 0x80) {
                if ((b = next_byte()) < 0) { stop_playing(); return; }
                last_volume[mus] = (uint8_t)(b & 0x7F);
            }
            tsf_channel_note_on(font, ch, a & 0x7F, last_volume[mus] / 127.0f);
            break;
        case 2:                                         /* pitch bend */
            if ((a = next_byte()) < 0) { stop_playing(); return; }
            tsf_channel_set_pitchwheel(font, ch, a * 64);   /* 0..255 -> 0..16320 */
            break;
        case 3: {                                       /* system event */
            static const int cc[16] = { [10] = 120, [11] = 123, [12] = 126,
                                        [13] = 127, [14] = 121 };
            if ((a = next_byte()) < 0) { stop_playing(); return; }
            if (a < 16 && cc[a])
                tsf_channel_midi_control(font, ch, cc[a], 0);
            break;
        }
        case 4: {                                       /* controller */
            static const int cc[10] = { -1, 0, 1, 7, 10, 11, 91, 93, 64, 67 };
            if ((a = next_byte()) < 0 || (b = next_byte()) < 0) { stop_playing(); return; }
            b &= 0x7F;
            if (a == 0)
                tsf_channel_set_presetnumber(font, ch, b, ch == 9);
            else if (a < 10)
                tsf_channel_midi_control(font, ch, cc[a], b);
            break;
        }
        case 5:                                         /* end of measure */
            break;
        case 6:                                         /* end of score */
            if (looping && ++restarts < 2) {    /* twice with no delay: a broken score */
                pos = current->start;
                continue;
            }
            stop_playing();
            return;
        default:                                        /* 7: not in the format */
            stop_playing();
            return;
        }

        if (ev & 0x80) {                                /* a delay follows */
            uint32_t ticks = 0;
            int c;
            do {
                if ((c = next_byte()) < 0) { stop_playing(); return; }
                ticks = ticks * 128 + (c & 0x7F);
            } while (c & 0x80);
            wait_frames += ticks * (double)RATE / TICK_RATE;
            if (wait_frames > 0)
                return;
        }
    }
}

/* ---- The module -------------------------------------------------------------- */

static boolean MusInit(void)
{
    font = load_font();
    if (!font) {
        fprintf(stderr, "doom: no SoundFont (%s): music is off\n", FONT_NAME);
        return true;                    /* the game goes on without music */
    }
    tsf_set_output(font, TSF_STEREO_INTERLEAVED, RATE, -4.0f);
    tsf_set_max_voices(font, 48);       /* allocate now, not while playing */
    have_stream = audio_open(&stream, RATE, 2, "doom-music") == 0;
    return true;
}

static void MusShutdown(void)
{
    stop_playing();
    if (have_stream)
        audio_close(&stream);
    have_stream = 0;
    if (font)
        tsf_close(font);
    font = NULL;
}

/* The engine's music volume is 0..127; the stream's is 0..256. */
static void MusSetVolume(int volume)
{
    if (have_stream)
        audio_set_volume(&stream, (uint32_t)(volume < 0 ? 0 : volume > 127 ? 127 : volume) * 2);
}

static void MusPause(void)
{
    paused = 1;
    if (font)
        tsf_note_off_all(font);
}

static void MusResume(void) { paused = 0; }

static void *MusRegister(void *data, int len)
{
    struct song *s = calloc(1, sizeof *s);
    if (!s)
        return NULL;
    const uint8_t *d = data;
    /* "MUS" 0x1A, then the score's length and start. */
    if (len >= 16 && memcmp(d, "MUS\x1a", 4) == 0) {
        int score_len = d[4] | d[5] << 8, start = d[6] | d[7] << 8;
        if (start >= 16 && start < len && start + score_len <= len && (s->data = malloc(len))) {
            memcpy(s->data, d, len);
            s->len = len;
            s->start = start;
            s->valid = 1;
        }
    }
    return s;                           /* not MUS (a PWAD's MIDI): plays silence */
}

static void MusUnregister(void *handle)
{
    struct song *s = handle;
    if (!s)
        return;
    if (s == current) {
        stop_playing();
        current = NULL;
    }
    free(s->data);
    free(s);
}

static void MusPlay(void *handle, boolean loop)
{
    struct song *s = handle;
    stop_playing();
    current = s;
    if (!font || !s || !s->valid)
        return;
    reset_channels();
    pos = s->start;
    wait_frames = 0;
    looping = loop;
    paused = 0;
    playing = 1;
}

static void MusStop(void) { stop_playing(); }

static boolean MusPlaying(void) { return playing; }

/* Render until the stream is ~200 ms ahead, running the score's events at
   their sample positions: render up to the next event, do it, go on. */
static void MusPoll(void)
{
    if (!font || !have_stream)
        return;
    int queued = (int)(stream.frames - audio_space(&stream));
    int want = AHEAD - queued;
    static short buf[512 * 2];
    while (want > 0) {
        int active = playing && !paused;
        while (active && wait_frames <= 0 && playing)
            run_events();
        int n = want < 512 ? want : 512;
        if (playing && !paused && wait_frames < n)
            n = wait_frames < 1 ? 1 : (int)wait_frames;
        tsf_render_short(font, buf, n, 0);
        audio_write(&stream, buf, (uint32_t)n);
        want -= n;
        if (playing && !paused)
            wait_frames -= n;
    }
}

static snddevice_t music_devices[] = {
    SNDDEVICE_SB, SNDDEVICE_PAS, SNDDEVICE_GUS,
    SNDDEVICE_WAVEBLASTER, SNDDEVICE_SOUNDCANVAS, SNDDEVICE_AWE32,
    SNDDEVICE_GENMIDI,
};

music_module_t DG_music_module = {
    music_devices, sizeof music_devices / sizeof music_devices[0],
    MusInit, MusShutdown, MusSetVolume, MusPause, MusResume,
    MusRegister, MusUnregister, MusPlay, MusStop, MusPlaying, MusPoll,
};
