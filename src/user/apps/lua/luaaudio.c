/*
 * luaaudio.c - the `audio` Lua module: sound through the playback service.
 *
 *   local audio = require "audio"
 *   local s = audio.open(22050, 1, "mygame")  -- rate, channels (1|2), name
 *   s:write({0, 1200, 2400, ...})             -- samples -32768..32767, interleaved
 *   s:write(bytes)                            -- or a string of 16-bit little-endian samples
 *   s:space()       -> frames that fit now (write that many and it never waits)
 *   s:drain([ms])   -> true once audiod has taken everything (false on timeout)
 *   s:volume(v)     -- 0..256 (256 = unchanged)
 *   s:close()       -- also happens when the stream is garbage-collected
 *
 *   audio.tone(freq, ms [, amplitude])  -- play a sine and wait for it (beeps, tests)
 *   audio.info()    -> { device, rate, streams, played, peak, master, xruns }
 *   audio.master(v) -- the master volume, 0..256
 *
 * Sound files (audio 1.1), decoded by libaudiodec.so: WAV, MP3, FLAC, Ogg
 * Vorbis, told apart by their first bytes:
 *   local d = audio.load(path)   -> decoder | nil, message
 *   d:info()        -> { format, rate, channels, frames, seconds }
 *                      (frames and seconds 0 for an MP3 until d:length())
 *   d:read(frames)  -> a string of 16-bit samples (s:write takes it), or nil
 *                      at the end; at most 65536 frames a call
 *   d:seek(seconds) -> true | false     d:tell() -> seconds
 *   d:length()      -> seconds: an MP3 is decoded once to the end to learn it
 *   d:close()       -- also on garbage collection
 *
 *   audio.levels(samples, channels [, bands]) -> peaks, bars
 *        for a meter or a spectrum: samples is such a string; peaks has each
 *        channel's loudest sample, bars `bands` (default 16, at most 64)
 *        spectrum bars from the last 1024 frames (an FFT, low to high,
 *        spaced evenly in pitch). All 0..1.
 *
 * Internet radio (audio 1.2, luaradio.c): MP3 and Ogg Vorbis streams over
 * http and https, decoded in threads of their own, so reading never waits:
 *   local r = audio.radio(url)   -> radio | nil, message
 *   r:read(frames)  -> a string of what is ready ("" while buffering), nil
 *                      once it is over (an error, or the server ended it)
 *   r:state()       -> "connecting" | "buffering", percent | "playing" |
 *                      "error", message | "ended"
 *   r:info()        -> { format, rate, channels } once known, else nil
 *   r:title()       -> the song now playing (ICY StreamTitle), or nil
 *   r:station()     -> { name, genre, bitrate, type } from the headers
 *   r:close()       -- also on garbage collection
 *   audio.resolve(url) -> { url, ... } | nil, message: a playlist link (M3U,
 *                      PLS) to its streams; a stream to itself. Waits.
 *
 * An equalizer (audio 1.3, luaeq.c): 10 bands, 31 Hz to 16 kHz:
 *   local e = audio.eq(rate, channels)
 *   e:set(gains, preamp)  -- 10 gains and the preamp in dB, -12..12
 *   e:process(pcm) -> pcm -- such a string, filtered
 *   e:reset()   e:response(freqs) -> { dB, ... }   e:bands() -> { Hz, ... }
 *
 * The clipboard (audio 1.4; clip.h):
 *   audio.clipboard() -> decoder | nil   -- the sound on it, as audio.load's
 *   audio.setclipboard(samples, rate, channels) -> true | nil, message
 *                      -- such a string of samples, at most 32 MB
 *
 * Errors come back as nil plus a message, like io.open.
 */

#include <math.h>
#include <string.h>

#include "lua.h"
#include "lauxlib.h"
#include "audio.h"
#include "audiodec.h"
#include "clip.h"
#include "rat.h"
#include "luamods.h"

void luaradio_open(lua_State *L);       /* luaradio.c */
void luaeq_open(lua_State *L);          /* luaeq.c */

#define STREAM_MT "leptos.audio.stream"
#define DEC_MT    "leptos.audio.decoder"
#define READ_MAX  65536                 /* frames per d:read */

struct lstream {
    struct audio_stream s;
    int open;
};

static struct lstream *check_stream(lua_State *L)
{
    struct lstream *ls = luaL_checkudata(L, 1, STREAM_MT);
    if (!ls->open)
        luaL_error(L, "audio stream is closed");
    return ls;
}

static int fail(lua_State *L, int code)
{
    lua_pushnil(L);
    lua_pushfstring(L, "audio error %d%s", code,
                    code == -5 ? " (no playback service)" : "");
    return 2;
}

static int l_open(lua_State *L)
{
    lua_Integer rate = luaL_checkinteger(L, 1);
    lua_Integer channels = luaL_optinteger(L, 2, 1);
    const char *name = luaL_optstring(L, 3, "lua");
    struct lstream *ls = lua_newuserdatauv(L, sizeof *ls, 0);
    ls->open = 0;
    luaL_setmetatable(L, STREAM_MT);
    int st = audio_open(&ls->s, (uint32_t)rate, (uint32_t)channels, name);
    if (st < 0)
        return fail(L, st);
    ls->open = 1;
    return 1;
}

/* s:write(table | string) -> frames written */
static int l_write(lua_State *L)
{
    struct lstream *ls = check_stream(L);
    int16_t chunk[1024];
    uint32_t ch = ls->s.channels;
    uint32_t per = (uint32_t)(sizeof chunk / sizeof chunk[0]) / ch * ch;  /* whole frames */
    lua_Integer frames = 0;

    if (lua_type(L, 2) == LUA_TSTRING) {
        size_t len;
        const unsigned char *b = (const unsigned char *)lua_tolstring(L, 2, &len);
        size_t samples = len / 2;
        for (size_t i = 0; i < samples; ) {
            uint32_t n = 0;
            while (n < per && i < samples) {
                chunk[n++] = (int16_t)(b[i * 2] | b[i * 2 + 1] << 8);
                i++;
            }
            int64_t put = audio_write(&ls->s, chunk, n / ch);
            frames += put;
            if (put < n / ch)
                break;                  /* audiod has gone */
        }
    } else {
        luaL_checktype(L, 2, LUA_TTABLE);
        lua_Integer count = luaL_len(L, 2);
        for (lua_Integer i = 1; i <= count; ) {
            uint32_t n = 0;
            while (n < per && i <= count) {
                lua_Integer v = (lua_rawgeti(L, 2, i), lua_tointeger(L, -1));
                lua_pop(L, 1);
                if (v > 32767) v = 32767;
                if (v < -32768) v = -32768;
                chunk[n++] = (int16_t)v;
                i++;
            }
            int64_t put = audio_write(&ls->s, chunk, n / ch);
            frames += put;
            if (put < n / ch)
                break;
        }
    }
    lua_pushinteger(L, frames);
    return 1;
}

static int l_space(lua_State *L)
{
    struct lstream *ls = check_stream(L);
    lua_pushinteger(L, audio_space(&ls->s));
    return 1;
}

static int l_drain(lua_State *L)
{
    struct lstream *ls = check_stream(L);
    lua_Integer ms = luaL_optinteger(L, 2, 10000);
    lua_pushboolean(L, audio_drain(&ls->s, (uint32_t)ms) == 0);
    return 1;
}

static int l_volume(lua_State *L)
{
    struct lstream *ls = check_stream(L);
    lua_Integer v = luaL_checkinteger(L, 2);
    lua_pushboolean(L, audio_set_volume(&ls->s, (uint32_t)v) == 0);
    return 1;
}

static int l_close(lua_State *L)
{
    struct lstream *ls = luaL_checkudata(L, 1, STREAM_MT);
    if (ls->open) {
        audio_close(&ls->s);
        ls->open = 0;
    }
    return 0;
}

/* audio.tone(freq, ms [, amplitude]): a sine on its own stream, waited for. */
static int l_tone(lua_State *L)
{
    double freq = luaL_checknumber(L, 1);
    lua_Integer ms = luaL_checkinteger(L, 2);
    double amp = luaL_optnumber(L, 3, 8000);
    const uint32_t rate = 22050;
    struct audio_stream s;
    int st = audio_open(&s, rate, 1, "tone");
    if (st < 0)
        return fail(L, st);
    int16_t buf[512];
    uint32_t total = (uint32_t)(rate * ms / 1000), done = 0;
    double phase = 0, step = 2 * 3.14159265358979323846 * freq / rate;
    while (done < total) {
        uint32_t n = total - done < 512 ? total - done : 512;
        for (uint32_t i = 0; i < n; i++) {
            buf[i] = (int16_t)(amp * sin(phase));
            phase += step;
        }
        if (audio_write(&s, buf, n) < n)
            break;                      /* audiod has gone */
        done += n;
    }
    audio_drain(&s, (uint32_t)ms + 2000);
    audio_close(&s);
    lua_pushboolean(L, 1);
    return 1;
}

static int l_info(lua_State *L)
{
    struct audio_info info;
    int st = audio_get_info(&info);
    if (st < 0)
        return fail(L, st);
    lua_createtable(L, 0, 7);
    lua_pushstring(L, info.device);           lua_setfield(L, -2, "device");
    lua_pushinteger(L, info.rate);            lua_setfield(L, -2, "rate");
    lua_pushinteger(L, info.streams);         lua_setfield(L, -2, "streams");
    lua_pushinteger(L, (lua_Integer)info.frames_played); lua_setfield(L, -2, "played");
    lua_pushinteger(L, info.peak);            lua_setfield(L, -2, "peak");
    lua_pushinteger(L, info.master_volume);   lua_setfield(L, -2, "master");
    lua_pushinteger(L, info.xruns);           lua_setfield(L, -2, "xruns");
    return 1;
}

static int l_master(lua_State *L)
{
    lua_Integer v = luaL_checkinteger(L, 1);
    lua_pushboolean(L, audio_set_master((uint32_t)v) == 0);
    return 1;
}

/* ---- Decoders ---------------------------------------------------------- */

struct ldec {
    struct audiodec *d;
    struct audiodec_info in;
    struct clip_data clip;              /* what it decodes from, if the clipboard's */
};

static struct ldec *check_dec(lua_State *L)
{
    struct ldec *ld = luaL_checkudata(L, 1, DEC_MT);
    if (!ld->d)
        luaL_error(L, "audio decoder is closed");
    return ld;
}

static int l_load(lua_State *L)
{
    const char *path = luaL_checkstring(L, 1);
    struct ldec *ld = lua_newuserdatauv(L, sizeof *ld, 0);
    memset(ld, 0, sizeof *ld);
    luaL_setmetatable(L, DEC_MT);
    int err = 0;
    ld->d = audiodec_open(path, &err);
    if (!ld->d) {
        lua_pushnil(L);
        lua_pushfstring(L, "%s: %s", path, audiodec_strerror(err));
        return 2;
    }
    audiodec_info(ld->d, &ld->in);
    return 1;
}

/* audio.clipboard(): a decoder over the clipboard's WAV, which it keeps
   until it is closed. */
static int l_clipboard(lua_State *L)
{
    struct ldec *ld = lua_newuserdatauv(L, sizeof *ld, 0);
    memset(ld, 0, sizeof *ld);
    luaL_setmetatable(L, DEC_MT);
    if (clip_open(&ld->clip, CLIP_KIND_SOUND) != CLIP_KIND_SOUND) {
        ld->clip.data = NULL;
        return 0;
    }
    int err = 0;
    ld->d = audiodec_open_memory(ld->clip.data, ld->clip.info.size, &err);
    if (!ld->d) {
        clip_close(&ld->clip);
        lua_pushnil(L);
        lua_pushstring(L, audiodec_strerror(err));
        return 2;
    }
    audiodec_info(ld->d, &ld->in);
    return 1;
}

/* audio.setclipboard(samples, rate, channels): a WAV file made of them. */
static int l_setclipboard(lua_State *L)
{
    size_t n;
    const char *pcm = luaL_checklstring(L, 1, &n);
    lua_Integer rate = luaL_checkinteger(L, 2), ch = luaL_checkinteger(L, 3);
    luaL_argcheck(L, rate >= 1000 && rate <= 192000, 2, "between 1000 and 192000");
    luaL_argcheck(L, ch == 1 || ch == 2, 3, "1 or 2");
    luaL_argcheck(L, n > 0 && n % ((size_t)ch * 2) == 0, 1, "not whole frames of 16-bit samples");
    int64_t r = RAT_ENOSPC;
    if (n <= CLIP_DATA_MAX - 44) {
        uint8_t *wav = lua_newuserdatauv(L, n + 44, 0);
        uint32_t bytes = (uint32_t)n, size = bytes + 36, sixteen = 16, hz = (uint32_t)rate;
        uint32_t per_s = hz * (uint32_t)ch * 2;
        uint16_t pcm_format = 1, channels = (uint16_t)ch, frame = (uint16_t)(ch * 2), bits = 16;
        memcpy(wav, "RIFF", 4);          memcpy(wav + 4, &size, 4);
        memcpy(wav + 8, "WAVEfmt ", 8);  memcpy(wav + 16, &sixteen, 4);
        memcpy(wav + 20, &pcm_format, 2); memcpy(wav + 22, &channels, 2);
        memcpy(wav + 24, &hz, 4);        memcpy(wav + 28, &per_s, 4);
        memcpy(wav + 32, &frame, 2);     memcpy(wav + 34, &bits, 2);
        memcpy(wav + 36, "data", 4);     memcpy(wav + 40, &bytes, 4);
        memcpy(wav + 44, pcm, n);
        r = clip_set_sound(wav, n + 44);
    }
    if (r < 0) {
        lua_pushnil(L);
        lua_pushstring(L, r == RAT_ENOSPC ? "longer than the clipboard holds (32 MB)"
                        : r == RAT_EPERM ? "another user's clipboard" : "no clipboard service");
        return 2;
    }
    lua_pushboolean(L, 1);
    return 1;
}

static int l_dec_info(lua_State *L)
{
    struct ldec *ld = check_dec(L);
    lua_createtable(L, 0, 5);
    lua_pushstring(L, ld->in.format);              lua_setfield(L, -2, "format");
    lua_pushinteger(L, ld->in.rate);               lua_setfield(L, -2, "rate");
    lua_pushinteger(L, ld->in.channels);           lua_setfield(L, -2, "channels");
    lua_pushinteger(L, (lua_Integer)ld->in.frames); lua_setfield(L, -2, "frames");
    lua_pushnumber(L, ld->in.rate ? (lua_Number)ld->in.frames / ld->in.rate : 0);
    lua_setfield(L, -2, "seconds");
    return 1;
}

/* d:read(frames): decoded straight into a Lua string buffer. */
static int l_dec_read(lua_State *L)
{
    struct ldec *ld = check_dec(L);
    lua_Integer want = luaL_checkinteger(L, 2);
    if (want <= 0)
        return luaL_argerror(L, 2, "frames must be positive");
    if (want > READ_MAX)
        want = READ_MAX;
    size_t bytes = (size_t)want * ld->in.channels * sizeof(int16_t);
    luaL_Buffer b;
    int16_t *out = (int16_t *)luaL_buffinitsize(L, &b, bytes);
    uint64_t got = audiodec_read_s16(ld->d, out, (uint64_t)want);
    if (got == 0) {
        luaL_pushresultsize(&b, 0);
        lua_pop(L, 1);
        lua_pushnil(L);
        return 1;
    }
    luaL_pushresultsize(&b, (size_t)got * ld->in.channels * sizeof(int16_t));
    return 1;
}

static int l_dec_seek(lua_State *L)
{
    struct ldec *ld = check_dec(L);
    lua_Number sec = luaL_checknumber(L, 2);
    if (sec < 0)
        sec = 0;
    uint64_t frame = (uint64_t)(sec * ld->in.rate);
    if (ld->in.frames && frame > ld->in.frames)
        frame = ld->in.frames;
    lua_pushboolean(L, audiodec_seek(ld->d, frame) == 0);
    return 1;
}

static int l_dec_tell(lua_State *L)
{
    struct ldec *ld = check_dec(L);
    lua_pushnumber(L, ld->in.rate ? (lua_Number)audiodec_tell(ld->d) / ld->in.rate : 0);
    return 1;
}

/* d:length(): known, or (an MP3) decoded to the end once, then back to
   where it was. */
static int l_dec_length(lua_State *L)
{
    struct ldec *ld = check_dec(L);
    if (!ld->in.frames) {
        uint64_t at = audiodec_tell(ld->d), n = at;
        static int16_t scratch[4096 * AUDIODEC_MAX_CHANNELS];
        uint64_t got;
        while ((got = audiodec_read_s16(ld->d, scratch, 4096)) > 0)
            n += got;
        ld->in.frames = n;
        audiodec_seek(ld->d, at);
    }
    lua_pushnumber(L, ld->in.rate ? (lua_Number)ld->in.frames / ld->in.rate : 0);
    return 1;
}

static int l_dec_close(lua_State *L)
{
    struct ldec *ld = luaL_checkudata(L, 1, DEC_MT);
    if (ld->d) {
        audiodec_close(ld->d);
        ld->d = NULL;
    }
    clip_close(&ld->clip);
    return 0;
}

/* ---- Levels: a meter and a spectrum ------------------------------------- */

#define FFT_N 1024

/* An in-place radix-2 FFT of re/im[FFT_N]. */
static void fft(float *re, float *im)
{
    for (int i = 1, j = 0; i < FFT_N; i++) {    /* bit-reversed order */
        int bit = FFT_N >> 1;
        for (; j & bit; bit >>= 1)
            j ^= bit;
        j |= bit;
        if (i < j) {
            float t = re[i]; re[i] = re[j]; re[j] = t;
            t = im[i]; im[i] = im[j]; im[j] = t;
        }
    }
    for (int len = 2; len <= FFT_N; len <<= 1) {
        double a = -2 * 3.14159265358979323846 / len;
        float wr = (float)cos(a), wi = (float)sin(a);
        for (int i = 0; i < FFT_N; i += len) {
            float cr = 1, ci = 0;
            for (int k = 0; k < len / 2; k++) {
                int u = i + k, v = i + k + len / 2;
                float tr = re[v] * cr - im[v] * ci, ti = re[v] * ci + im[v] * cr;
                re[v] = re[u] - tr; im[v] = im[u] - ti;
                re[u] += tr;        im[u] += ti;
                float nr = cr * wr - ci * wi;
                ci = cr * wi + ci * wr;
                cr = nr;
            }
        }
    }
}

/* audio.levels(samples, channels [, bands]) -> peaks, bars. The bars:
   the mono mix of the last FFT_N frames through a Hann window, the bins
   1..FFT_N/2-1 shared out between the bands on a log scale (each band at
   least one bin), the loudest bin of each in dB, -60..0 dB as 0..1. */
static int l_levels(lua_State *L)
{
    size_t len;
    const unsigned char *b = (const unsigned char *)luaL_checklstring(L, 1, &len);
    lua_Integer ch = luaL_checkinteger(L, 2);
    lua_Integer bands = luaL_optinteger(L, 3, 16);
    luaL_argcheck(L, ch >= 1 && ch <= AUDIODEC_MAX_CHANNELS, 2, "1 to 8 channels");
    luaL_argcheck(L, bands >= 1 && bands <= 64, 3, "1 to 64 bands");
    size_t frames = len / 2 / (size_t)ch;

    int peak[AUDIODEC_MAX_CHANNELS] = { 0 };
    for (size_t i = 0; i < frames * (size_t)ch; i++) {
        int v = (int16_t)(b[i * 2] | b[i * 2 + 1] << 8);
        if (v < 0)
            v = -v;
        if (v > peak[i % (size_t)ch])
            peak[i % (size_t)ch] = v;
    }
    lua_createtable(L, (int)ch, 0);
    for (int c = 0; c < ch; c++) {
        lua_pushnumber(L, peak[c] > 32767 ? 1.0 : peak[c] / 32767.0);
        lua_rawseti(L, -2, c + 1);
    }

    static float re[FFT_N], im[FFT_N];
    size_t first = frames > FFT_N ? frames - FFT_N : 0;
    for (int i = 0; i < FFT_N; i++) {
        float v = 0;
        size_t f = first + (size_t)i;
        if (f < frames) {
            for (int c = 0; c < ch; c++) {
                size_t k = (f * (size_t)ch + (size_t)c) * 2;
                v += (int16_t)(b[k] | b[k + 1] << 8);
            }
            v /= (float)ch * 32768.0f;
        }
        float hann = 0.5f - 0.5f * (float)cos(2 * 3.14159265358979323846 * i / (FFT_N - 1));
        re[i] = v * hann;
        im[i] = 0;
    }
    fft(re, im);

    lua_createtable(L, (int)bands, 0);
    const int bins = FFT_N / 2 - 1;             /* 1 .. FFT_N/2-1 */
    int lo = 1;
    for (int k = 0; k < bands; k++) {
        int hi = (int)(pow((double)bins, (double)(k + 1) / (double)bands) + 0.5);
        if (hi <= lo)
            hi = lo + 1;
        if (k == bands - 1 || hi > bins + 1)
            hi = bins + 1;
        float best = 0;
        for (int i = lo; i < hi && i <= bins; i++) {
            float m = re[i] * re[i] + im[i] * im[i];
            if (m > best)
                best = m;
        }
        /* A full-scale sine through the Hann window peaks at FFT_N/4. */
        double mag = sqrt((double)best) / (FFT_N / 4.0);
        double db = mag > 0 ? 20 * log10(mag) : -120;
        double v = (db + 60) / 60;
        lua_pushnumber(L, v < 0 ? 0 : v > 1 ? 1 : v);
        lua_rawseti(L, -2, k + 1);
        lo = hi < bins + 1 ? hi : bins;
    }
    return 2;
}

int luaopen_audio(lua_State *L)
{
    static const luaL_Reg methods[] = {
        { "write", l_write }, { "space", l_space }, { "drain", l_drain },
        { "volume", l_volume }, { "close", l_close }, { NULL, NULL },
    };
    static const luaL_Reg functions[] = {
        { "open", l_open }, { "tone", l_tone }, { "info", l_info },
        { "master", l_master }, { "load", l_load }, { "levels", l_levels },
        { "clipboard", l_clipboard }, { "setclipboard", l_setclipboard },
        { NULL, NULL },
    };
    static const luaL_Reg dec_methods[] = {
        { "info", l_dec_info }, { "read", l_dec_read }, { "seek", l_dec_seek },
        { "tell", l_dec_tell }, { "length", l_dec_length }, { "close", l_dec_close },
        { NULL, NULL },
    };
    luaL_newmetatable(L, DEC_MT);
    luaL_newlib(L, dec_methods);
    lua_setfield(L, -2, "__index");
    lua_pushcfunction(L, l_dec_close);
    lua_setfield(L, -2, "__gc");
    lua_pop(L, 1);

    luaL_newmetatable(L, STREAM_MT);
    luaL_newlib(L, methods);
    lua_setfield(L, -2, "__index");
    lua_pushcfunction(L, l_close);
    lua_setfield(L, -2, "__gc");
    lua_pop(L, 1);

    luaL_newlib(L, functions);
    luaradio_open(L);                   /* audio.radio, audio.resolve (luaradio.c) */
    luaeq_open(L);                      /* audio.eq (luaeq.c) */
    lua_pushliteral(L, LUAMOD_AUDIO_VERSION);
    lua_setfield(L, -2, "_VERSION");
    return 1;
}
