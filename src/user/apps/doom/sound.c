/*
 * Doom's sound effects on LeptOS: the engine's sound module (DG_sound_module).
 *
 * The engine decides WHAT plays (which effect, on which of its 8 channels,
 * how loud, how far left or right); this file makes it audible. The
 * channels are mixed here into one stereo stream to the playback service
 * at 11025 Hz -- the rate of Doom's own sound effects -- and audiod
 * resamples that to whatever the sound card runs at.
 *
 * Effects are WAD lumps in the DMX format: a little header (format 3, the
 * sample rate, the length), then 8-bit unsigned samples with 16 bytes of
 * padding at each end.
 *
 * Latency: the engine calls Update once per tic (35 times a second). Each
 * time, we top the stream up to about 60 ms, no more -- the stream's ring
 * could hold most of a second, and a gunshot heard that late is useless.
 *
 * Music is music.c (DG_music_module), on a stream of its own.
 */

#include "audio.h"

#include "doomtype.h"
#include "i_sound.h"
#include "m_misc.h"
#include "w_wad.h"
#include "z_zone.h"
#include "deh_str.h"

#define MIX_RATE     11025
#define CHANNELS     16                 /* the engine uses snd_channels (8) of them */
#define TARGET_FILL  (MIX_RATE * 60 / 1000)

struct channel {
    const uint8_t *data;                /* 8-bit unsigned samples */
    uint32_t length;                    /* in samples */
    uint32_t pos;                       /* 16.16 fixed point, in samples */
    uint32_t step;                      /* 16.16: input samples per output frame */
    int      left, right;               /* gains, 0..256 */
    int      active;
};

static struct channel channels[CHANNELS];
static struct audio_stream stream;
static int stream_open;
static boolean sfx_prefix;

/* Satisfy the engine's sound configuration with FEATURE_SOUND on: these
   belong to SDL's sample-rate converter, which we do not have. */
int use_libsamplerate = 0;
float libsamplerate_scale = 0.65f;
void I_InitTimidityConfig(void) {}

/* ---- Effects --------------------------------------------------------------- */

static int lump_for(sfxinfo_t *sfx)
{
    char name[9];
    if (sfx->link)
        sfx = sfx->link;                /* some effects are another at a new pitch */
    if (sfx_prefix)
        M_snprintf(name, sizeof name, "ds%s", DEH_String(sfx->name));
    else
        M_StringCopy(name, DEH_String(sfx->name), sizeof name);
    return W_CheckNumForName(name);
}

static int GetSfxLumpNum(sfxinfo_t *sfx)
{
    return lump_for(sfx);
}

/* vol 0..127, sep 0 (left) .. 254 (right), 128 = centre. */
static void set_params(struct channel *c, int vol, int sep)
{
    if (vol < 0) vol = 0;
    if (vol > 127) vol = 127;
    if (sep < 0) sep = 0;
    if (sep > 254) sep = 254;
    c->left  = vol * (254 - sep) * 2 / 254;     /* 0..254 at the far side */
    c->right = vol * sep * 2 / 254;
}

static int StartSound(sfxinfo_t *sfx, int ch, int vol, int sep)
{
    if (ch < 0 || ch >= CHANNELS || !stream_open)
        return -1;
    struct channel *c = &channels[ch];
    c->active = 0;

    int lump = sfx->lumpnum >= 0 ? sfx->lumpnum : lump_for(sfx);
    if (lump < 0)
        return -1;
    const uint8_t *d = W_CacheLumpNum(lump, PU_STATIC);
    int len = W_LumpLength(lump);
    if (len < 8 || d[0] != 3 || d[1] != 0)
        return -1;                      /* not a DMX sound */
    uint32_t rate = d[2] | d[3] << 8;
    uint32_t count = d[4] | d[5] << 8 | (uint32_t)d[6] << 16 | (uint32_t)d[7] << 24;
    if (count > (uint32_t)len - 8)
        count = (uint32_t)len - 8;
    if (count <= 32 || rate < 4000)
        return -1;

    c->data = d + 8 + 16;               /* skip the header and the front padding */
    c->length = count - 32;             /* ...and both paddings */
    c->pos = 0;
    c->step = (uint32_t)(((uint64_t)rate << 16) / MIX_RATE);
    set_params(c, vol, sep);
    c->active = 1;
    return ch;
}

static void StopSound(int ch)
{
    if (ch >= 0 && ch < CHANNELS)
        channels[ch].active = 0;
}

static boolean SoundIsPlaying(int ch)
{
    return ch >= 0 && ch < CHANNELS && channels[ch].active;
}

static void UpdateSoundParams(int ch, int vol, int sep)
{
    if (ch >= 0 && ch < CHANNELS)
        set_params(&channels[ch], vol, sep);
}

/* ---- Mixing ---------------------------------------------------------------- */

static int16_t mixbuf[2 * TARGET_FILL];

static void Update(void)
{
    if (!stream_open)
        return;
    uint32_t queued = stream.frames - audio_space(&stream);
    if (queued >= TARGET_FILL)
        return;
    uint32_t n = TARGET_FILL - queued;

    for (uint32_t i = 0; i < n; i++) {
        int32_t l = 0, r = 0;
        for (int ch = 0; ch < CHANNELS; ch++) {
            struct channel *c = &channels[ch];
            if (!c->active)
                continue;
            uint32_t idx = c->pos >> 16;
            if (idx >= c->length) {
                c->active = 0;          /* finished: the engine sees it stop */
                continue;
            }
            int32_t s = ((int32_t)c->data[idx] - 128) << 8;     /* to 16-bit signed */
            l += (s * c->left) >> 8;
            r += (s * c->right) >> 8;
            c->pos += c->step;
        }
        if (l > 32767) l = 32767;
        if (l < -32768) l = -32768;
        if (r > 32767) r = 32767;
        if (r < -32768) r = -32768;
        mixbuf[i * 2] = (int16_t)l;
        mixbuf[i * 2 + 1] = (int16_t)r;
    }
    audio_write(&stream, mixbuf, n);    /* fits: we never queue more than TARGET_FILL */
}

/* ---- Module ---------------------------------------------------------------- */

static boolean Init(boolean use_sfx_prefix)
{
    sfx_prefix = use_sfx_prefix;
    for (int i = 0; i < CHANNELS; i++)
        channels[i].active = 0;
    stream_open = audio_open(&stream, MIX_RATE, 2, "doom") == 0;
    return stream_open;                 /* no audiod: the engine plays silently */
}

static void Shutdown(void)
{
    if (stream_open)
        audio_close(&stream);
    stream_open = 0;
}

static void CacheSounds(sfxinfo_t *sounds, int num)
{
    (void)sounds;
    (void)num;                          /* loaded on first use instead */
}

static snddevice_t sound_devices[] = {
    SNDDEVICE_SB, SNDDEVICE_PAS, SNDDEVICE_GUS,
    SNDDEVICE_WAVEBLASTER, SNDDEVICE_SOUNDCANVAS, SNDDEVICE_AWE32,
};

sound_module_t DG_sound_module = {
    sound_devices, sizeof sound_devices / sizeof sound_devices[0],
    Init, Shutdown, GetSfxLumpNum, Update, UpdateSoundParams,
    StartSound, StopSound, SoundIsPlaying, CacheSounds,
};

