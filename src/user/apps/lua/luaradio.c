/*
 * luaradio.c - internet radio for the Lua `audio` module (audio 1.2):
 * audio.radio(url) and audio.resolve(url). See luaaudio.c for the module.
 *
 * A radio stream never ends and arrives at the network's pace, and Lua's
 * loop must never wait for it. So a radio object runs two threads:
 *
 *   net     libcurl, blocking in its own thread: the response's headers
 *           (icy-metaint, icy-name, icy-genre, icy-br, Content-Type), then
 *           the body. ICY metadata blocks (every icy-metaint bytes when we
 *           ask with "Icy-MetaData: 1") are taken out of it and their
 *           StreamTitle kept; the sound bytes go into a byte ring, the
 *           thread waiting while it is full.
 *   decode  audiodec_open_callbacks reading the byte ring (waiting while it
 *           is empty), decoding into a ring of 16-bit frames, waiting while
 *           that is full.
 *
 * Lua takes ready frames with r:read(); it gets "" until about two
 * seconds are buffered (and again after running dry). One mutex guards
 * the lot; one condition variable wakes whoever waits. Closing sets
 * `stop`, wakes everyone, and curl's progress callback aborts the
 * transfer. Nobody waits for the threads: the last to leave frees it all.
 *
 * A dropped connection (a curl error after sound has come) is tried again
 * up to three times (counted anew after a good while); a stream the server ends cleanly is over ("ended").
 */
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <strings.h>
#include <unistd.h>

#include <curl/curl.h>

#include <rat/audio.h>

#include "lauxlib.h"
#include "lua.h"

#include "audiodec.h"

#define RADIO_MT     "leptos.audio.radio"
#define BYTE_RING    (256 * 1024)
#define PCM_SECONDS  4                  /* the frame ring */
#define PREBUFFER_MS 2000               /* before Lua gets any */
#define REBUFFER_MS  1000               /* after running dry */
#define RETRIES      3                  /* after a drop, 1, 3 and 6 seconds apart */
#define GOOD_BYTES   (64 * 1024)        /* so much from one connection: it was good, the
                                           next drop has all the retries again */

enum { ST_CONNECTING, ST_BUFFERING, ST_PLAYING, ST_ERROR, ST_ENDED };
static const char *const state_names[] = { "connecting", "buffering", "playing", "error", "ended" };

struct radio {
    pthread_mutex_t mu;
    pthread_cond_t cv;
    int users;                          /* Lua and the threads: the last one frees it */
    char url[8192];
    int stop;

    /* The byte ring: net -> decode. */
    unsigned char *bytes;
    size_t bhead, blen;
    int net_done;                       /* no more bytes will come */
    int connected;                      /* headers seen, sound coming */
    int sound_seen;                     /* some sound bytes came (retry allowed) */
    size_t since;                       /* sound bytes from this connection */

    /* ICY. */
    long metaint, until_meta;
    int meta_left;
    char meta[16 * 255 + 1];
    int meta_got;
    char title[256], name[128], genre[128], ctype[64];
    int bitrate;

    /* The frame ring: decode -> Lua. */
    int16_t *pcm;
    size_t pcap, phead, plen;           /* in frames */
    uint32_t rate, channels;
    const char *format;
    int buffering;                      /* Lua waits for `want` frames */
    size_t want;
    int dec_done;

    int failed;
    char msg[256];
};

static void fail(struct radio *r, const char *fmt, const char *arg)
{
    if (!r->failed) {
        r->failed = 1;
        snprintf(r->msg, sizeof r->msg, fmt, arg ? arg : "");
    }
}

/* ---- The net thread ------------------------------------------------------ */

static void push_bytes(struct radio *r, const unsigned char *p, size_t n)
{
    while (n > 0 && !r->stop) {
        while (r->blen == BYTE_RING && !r->stop)
            pthread_cond_wait(&r->cv, &r->mu);
        size_t tail = (r->bhead + r->blen) % BYTE_RING;
        size_t room = BYTE_RING - r->blen;
        size_t run = BYTE_RING - tail;
        size_t k = n < room ? n : room;
        if (k > run) k = run;
        memcpy(r->bytes + tail, p, k);
        r->blen += k;
        p += k;
        n -= k;
        r->sound_seen = 1;
        r->since += k;
        pthread_cond_broadcast(&r->cv);
    }
}

/* StreamTitle='Artist - Song'; from a metadata block. */
static void take_meta(struct radio *r)
{
    r->meta[r->meta_got] = '\0';
    const char *t = strstr(r->meta, "StreamTitle='");
    if (!t)
        return;
    t += 13;
    const char *end = strstr(t, "';");
    size_t n = end ? (size_t)(end - t) : strlen(t);
    while (n > 0 && t[n - 1] == '\'') n--;
    if (n >= sizeof r->title) n = sizeof r->title - 1;
    memcpy(r->title, t, n);
    r->title[n] = '\0';
}

/* The body: sound bytes, with a metadata block after every metaint. */
static size_t on_body(char *data, size_t size, size_t nmemb, void *ctx)
{
    struct radio *r = ctx;
    size_t n = size * nmemb;
    const unsigned char *p = (const unsigned char *)data;
    pthread_mutex_lock(&r->mu);
    if (r->failed || r->stop) {
        pthread_mutex_unlock(&r->mu);
        return 0;                       /* abort the transfer */
    }
    r->connected = 1;
    pthread_cond_broadcast(&r->cv);
    while (n > 0 && !r->stop) {
        if (r->metaint <= 0) {
            push_bytes(r, p, n);
            break;
        }
        if (r->meta_left > 0) {         /* inside a metadata block */
            size_t k = n < (size_t)r->meta_left ? n : (size_t)r->meta_left;
            memcpy(r->meta + r->meta_got, p, k);
            r->meta_got += (int)k;
            r->meta_left -= (int)k;
            p += k;
            n -= k;
            if (r->meta_left == 0) {
                take_meta(r);
                r->until_meta = r->metaint;
            }
        } else if (r->until_meta == 0) { /* the length byte */
            r->meta_left = p[0] * 16;
            r->meta_got = 0;
            p++;
            n--;
            if (r->meta_left == 0)
                r->until_meta = r->metaint;
        } else {
            size_t k = n < (size_t)r->until_meta ? n : (size_t)r->until_meta;
            push_bytes(r, p, k);
            r->until_meta -= (long)k;
            p += k;
            n -= k;
        }
    }
    int stop = r->stop;
    pthread_mutex_unlock(&r->mu);
    return stop ? 0 : size * nmemb;
}

/* Is this Content-Type something libaudiodec can decode? Unknown ones are
   tried (the decoder tells by the first bytes). */
static int type_refused(const char *t)
{
    static const char *const no[] = { "audio/aac", "audio/aacp", "audio/x-aac", "audio/mp4",
                                      "audio/m4a", "audio/x-m4a", "audio/opus", "audio/webm",
                                      "text/html", NULL };
    for (int i = 0; no[i]; i++)
        if (!strncasecmp(t, no[i], strlen(no[i])))
            return 1;
    return 0;
}

static void header_value(char *dst, size_t cap, const char *line, size_t len, size_t skip)
{
    const char *v = line + skip;
    size_t n = len - skip;
    while (n > 0 && (*v == ' ' || *v == '\t')) v++, n--;
    while (n > 0 && (v[n - 1] == '\r' || v[n - 1] == '\n' || v[n - 1] == ' ')) n--;
    if (n >= cap) n = cap - 1;
    memcpy(dst, v, n);
    dst[n] = '\0';
}

static size_t on_header(char *line, size_t size, size_t nmemb, void *ctx)
{
    struct radio *r = ctx;
    size_t n = size * nmemb;
    char v[160];
    pthread_mutex_lock(&r->mu);
    if (n > 12 && !strncasecmp(line, "icy-metaint:", 12)) {
        header_value(v, sizeof v, line, n, 12);
        r->metaint = atol(v);
        r->until_meta = r->metaint;
        r->meta_left = 0;
    } else if (n > 9 && !strncasecmp(line, "icy-name:", 9)) {
        header_value(r->name, sizeof r->name, line, n, 9);
    } else if (n > 10 && !strncasecmp(line, "icy-genre:", 10)) {
        header_value(r->genre, sizeof r->genre, line, n, 10);
    } else if (n > 7 && !strncasecmp(line, "icy-br:", 7)) {
        header_value(v, sizeof v, line, n, 7);
        r->bitrate = atoi(v);
    } else if (n > 13 && !strncasecmp(line, "content-type:", 13)) {
        header_value(r->ctype, sizeof r->ctype, line, n, 13);
    }
    pthread_mutex_unlock(&r->mu);
    return n;
}

static int on_progress(void *ctx, curl_off_t a, curl_off_t b, curl_off_t c, curl_off_t d)
{
    (void)a; (void)b; (void)c; (void)d;
    struct radio *r = ctx;
    return r->stop;                     /* nonzero: abort */
}

/* Let go of r (r->mu held): whoever is last frees it. Closing does not wait
   for the threads: a name lookup cannot be cut short, and takes seconds when
   no server answers. */
static void leave(struct radio *r)
{
    int last = --r->users == 0;
    pthread_mutex_unlock(&r->mu);
    if (!last)
        return;
    pthread_cond_destroy(&r->cv);
    pthread_mutex_destroy(&r->mu);
    free(r->bytes);
    free(r->pcm);
    free(r);
}

static int curl_ready;
static struct curl_slist *icy_ok;       /* an old SHOUTcast server's "ICY 200 OK" */

static void start_curl(void)
{
    if (curl_ready)
        return;
    curl_global_init(CURL_GLOBAL_DEFAULT);
    icy_ok = curl_slist_append(NULL, "ICY 200 OK");
    curl_ready = 1;
}

static void *net_main(void *arg)
{
    static const int waits[RETRIES] = { 1, 3, 6 };
    struct radio *r = arg;
    for (int tries = 0;;) {
        CURL *c = curl_easy_init();
        if (!c) {
            pthread_mutex_lock(&r->mu);
            fail(r, "cannot start a transfer%s", NULL);
            break;
        }
        struct curl_slist *hdr = curl_slist_append(NULL, "Icy-MetaData: 1");
        curl_easy_setopt(c, CURLOPT_URL, r->url);
        curl_easy_setopt(c, CURLOPT_HTTP200ALIASES, icy_ok);
        curl_easy_setopt(c, CURLOPT_HTTPHEADER, hdr);
        curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(c, CURLOPT_MAXREDIRS, 5L);
        curl_easy_setopt(c, CURLOPT_USERAGENT, "LeptOS-Jukebox/1.0");
        curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 10L);
        curl_easy_setopt(c, CURLOPT_LOW_SPEED_LIMIT, 1L);     /* nothing for 15 s: dropped */
        curl_easy_setopt(c, CURLOPT_LOW_SPEED_TIME, 15L);
        curl_easy_setopt(c, CURLOPT_HEADERFUNCTION, on_header);
        curl_easy_setopt(c, CURLOPT_HEADERDATA, r);
        curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, on_body);
        curl_easy_setopt(c, CURLOPT_WRITEDATA, r);
        curl_easy_setopt(c, CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(c, CURLOPT_XFERINFOFUNCTION, on_progress);
        curl_easy_setopt(c, CURLOPT_XFERINFODATA, r);
        /* The status and the type are checked before the body: a write
           callback refusing aborts the transfer. */
        curl_easy_setopt(c, CURLOPT_FAILONERROR, 1L);
        CURLcode res = curl_easy_perform(c);
        long code = 0;
        curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
        curl_slist_free_all(hdr);
        curl_easy_cleanup(c);

        pthread_mutex_lock(&r->mu);
        if (r->stop || r->failed)
            break;
        if (res == CURLE_OK)
            break;                      /* the server ended it: over */
        if (res == CURLE_HTTP_RETURNED_ERROR) {
            char what[32];
            snprintf(what, sizeof what, "%ld", code);
            fail(r, "the server answered %s", what);
            break;
        }
        if (r->since >= GOOD_BYTES)
            tries = 0;
        if (!r->sound_seen || tries >= RETRIES) {
            fail(r, "%s", curl_easy_strerror(res));
            break;
        }
        /* Dropped after sound came: once more, a moment later, with the
           metadata counting from the start again. */
        r->metaint = 0;
        r->connected = 0;
        r->since = 0;
        struct timespec until;
        clock_gettime(CLOCK_REALTIME, &until);
        until.tv_sec += waits[tries++];
        while (!r->stop && pthread_cond_timedwait(&r->cv, &r->mu, &until) != ETIMEDOUT)
            ;
        if (r->stop)
            break;
        pthread_mutex_unlock(&r->mu);
    }
    r->net_done = 1;
    pthread_cond_broadcast(&r->cv);
    leave(r);
    return NULL;
}

/* ---- The decode thread --------------------------------------------------- */

/* The decoder's read: what the byte ring has (waiting for some), 0 at the
   end. Before the first sound bytes, the Content-Type is checked. */
static size_t ring_read(void *ctx, void *buf, size_t len)
{
    struct radio *r = ctx;
    pthread_mutex_lock(&r->mu);
    while (r->blen == 0 && !r->net_done && !r->stop && !r->failed)
        pthread_cond_wait(&r->cv, &r->mu);
    size_t n = 0;
    if (!r->stop && !r->failed) {
        n = len < r->blen ? len : r->blen;
        size_t run = BYTE_RING - r->bhead;
        size_t a = n < run ? n : run;
        memcpy(buf, r->bytes + r->bhead, a);
        memcpy((unsigned char *)buf + a, r->bytes, n - a);
        r->bhead = (r->bhead + n) % BYTE_RING;
        r->blen -= n;
        pthread_cond_broadcast(&r->cv);
    }
    pthread_mutex_unlock(&r->mu);
    return n;
}

static void *dec_main(void *arg)
{
    struct radio *r = arg;
    /* Wait for the headers (or the end), to refuse a type before decoding. */
    pthread_mutex_lock(&r->mu);
    while (!r->connected && !r->net_done && !r->stop && !r->failed)
        pthread_cond_wait(&r->cv, &r->mu);
    if (r->ctype[0] && type_refused(r->ctype))
        fail(r, "format not supported (%s)", r->ctype);
    int go = !r->stop && !r->failed && r->connected;
    pthread_mutex_unlock(&r->mu);

    struct audiodec *d = NULL;
    int err = 0;
    if (go)
        d = audiodec_open_callbacks(ring_read, r, &err);
    pthread_mutex_lock(&r->mu);
    if (go && !d && !r->stop)
        fail(r, "%s", r->sound_seen ? audiodec_strerror(err) : "no sound came");
    if (d) {
        struct audiodec_info in;
        audiodec_info(d, &in);
        int known = in.rate >= AUDIO_RATE_MIN && in.rate <= AUDIO_RATE_MAX && in.channels > 0;
        int16_t *ring = known ? malloc((size_t)in.rate * PCM_SECONDS * in.channels * sizeof *ring) : NULL;
        if (!known) {
            fail(r, "format not supported (%s)", "sample rate");
        } else if (!ring) {
            fail(r, "out of memory%s", NULL);
        } else {
            r->pcm = ring;
            r->pcap = (size_t)in.rate * PCM_SECONDS;
            r->rate = in.rate;
            r->channels = in.channels;
            r->format = in.format;
            r->buffering = 1;
            r->want = (size_t)in.rate * PREBUFFER_MS / 1000;
            pthread_cond_broadcast(&r->cv);
        }
    }
    pthread_mutex_unlock(&r->mu);

    int16_t *chunk = d ? malloc(2048 * AUDIODEC_MAX_CHANNELS * sizeof *chunk) : NULL;
    while (d && r->pcm && chunk) {
        uint64_t got = audiodec_read_s16(d, chunk, 2048);  /* (waits in ring_read) */
        pthread_mutex_lock(&r->mu);
        if (got == 0 || r->stop || r->failed) {
            pthread_mutex_unlock(&r->mu);
            break;
        }
        const int16_t *p = chunk;
        size_t left = (size_t)got;
        while (left > 0 && !r->stop) {
            while (r->plen == r->pcap && !r->stop)
                pthread_cond_wait(&r->cv, &r->mu);
            size_t tail = (r->phead + r->plen) % r->pcap;
            size_t k = r->pcap - r->plen;
            if (k > left) k = left;
            if (k > r->pcap - tail) k = r->pcap - tail;
            memcpy(r->pcm + tail * r->channels, p, k * r->channels * sizeof *p);
            r->plen += k;
            p += k * r->channels;
            left -= k;
        }
        pthread_mutex_unlock(&r->mu);
    }
    free(chunk);
    if (d)
        audiodec_close(d);
    pthread_mutex_lock(&r->mu);
    r->dec_done = 1;
    pthread_cond_broadcast(&r->cv);
    leave(r);
    return NULL;
}

/* ---- Lua ---------------------------------------------------------------- */

static struct radio **check_radio(lua_State *L)
{
    struct radio **pr = luaL_checkudata(L, 1, RADIO_MT);
    if (!*pr)
        luaL_error(L, "radio is closed");
    return pr;
}

static void radio_close(struct radio *r)
{
    pthread_mutex_lock(&r->mu);
    r->stop = 1;
    pthread_cond_broadcast(&r->cv);
    leave(r);
}

static int start_thread(struct radio *r, void *(*fn)(void *))
{
    pthread_t t;
    pthread_mutex_lock(&r->mu);
    r->users++;
    pthread_mutex_unlock(&r->mu);
    if (pthread_create(&t, NULL, fn, r) == 0) {
        pthread_detach(t);
        return 1;
    }
    pthread_mutex_lock(&r->mu);
    r->users--;
    pthread_mutex_unlock(&r->mu);
    return 0;
}

/* audio.radio(url) -> a radio, playing from now on (or nil, err). */
static int l_radio(lua_State *L)
{
    size_t ulen;
    const char *url = luaL_checklstring(L, 1, &ulen);
    if (ulen >= sizeof ((struct radio *)0)->url) {
        lua_pushnil(L);
        lua_pushliteral(L, "the address is too long");
        return 2;
    }
    start_curl();
    struct radio **pr = lua_newuserdatauv(L, sizeof *pr, 0);
    *pr = NULL;
    luaL_setmetatable(L, RADIO_MT);
    struct radio *r = calloc(1, sizeof *r);
    if (r) r->bytes = malloc(BYTE_RING);
    if (!r || !r->bytes) {
        if (r) free(r);
        lua_pushnil(L);
        lua_pushliteral(L, "out of memory");
        return 2;
    }
    memcpy(r->url, url, ulen + 1);
    pthread_mutex_init(&r->mu, NULL);
    pthread_cond_init(&r->cv, NULL);
    *pr = r;
    r->users = 1;
    if (!start_thread(r, net_main) || !start_thread(r, dec_main)) {
        radio_close(r);
        *pr = NULL;
        lua_pushnil(L);
        lua_pushliteral(L, "cannot start the radio's threads");
        return 2;
    }
    return 1;
}

static int state_of(struct radio *r, int *pct)
{
    *pct = 0;
    if (r->failed) return ST_ERROR;
    if (r->dec_done && r->plen == 0) return r->pcm ? ST_ENDED : ST_ERROR;
    if (!r->pcm) return r->connected ? ST_BUFFERING : ST_CONNECTING;
    if (r->buffering) {
        *pct = r->want ? (int)(r->plen * 100 / r->want) : 0;
        if (*pct > 99) *pct = 99;
        return ST_BUFFERING;
    }
    return ST_PLAYING;
}

/* r:read(frames) -> what is ready ("" while buffering), nil once over. */
static int l_read(lua_State *L)
{
    struct radio *r = *check_radio(L);
    lua_Integer want = luaL_checkinteger(L, 2);
    luaL_argcheck(L, want > 0, 2, "frames must be positive");
    pthread_mutex_lock(&r->mu);
    int pct, st = state_of(r, &pct);
    if (st == ST_ERROR || st == ST_ENDED) {
        pthread_mutex_unlock(&r->mu);
        lua_pushnil(L);
        return 1;
    }
    if (r->pcm && r->buffering && (r->plen >= r->want || r->dec_done))
        r->buffering = 0;
    if (!r->pcm || r->buffering) {
        pthread_mutex_unlock(&r->mu);
        lua_pushliteral(L, "");
        return 1;
    }
    size_t n = (size_t)want < r->plen ? (size_t)want : r->plen;
    size_t bpf = r->channels * sizeof(int16_t);
    luaL_Buffer b;
    char *out = luaL_buffinitsize(L, &b, n * bpf);
    size_t run = r->pcap - r->phead;
    size_t a = n < run ? n : run;
    memcpy(out, r->pcm + r->phead * r->channels, a * bpf);
    memcpy(out + a * bpf, r->pcm, (n - a) * bpf);
    r->phead = (r->phead + n) % r->pcap;
    r->plen -= n;
    if (r->plen == 0 && !r->dec_done) {  /* dry: wait for a second again */
        r->buffering = 1;
        r->want = (size_t)r->rate * REBUFFER_MS / 1000;
    }
    pthread_cond_broadcast(&r->cv);
    pthread_mutex_unlock(&r->mu);
    luaL_pushresultsize(&b, n * bpf);
    return 1;
}

/* r:state() -> name, and the buffer's percent or the error's message. */
static int l_state(lua_State *L)
{
    struct radio *r = *check_radio(L);
    pthread_mutex_lock(&r->mu);
    int pct, st = state_of(r, &pct);
    lua_pushstring(L, state_names[st]);
    if (st == ST_ERROR)
        lua_pushstring(L, r->msg[0] ? r->msg : "the stream ended before any sound");
    else if (st == ST_BUFFERING)
        lua_pushinteger(L, pct);
    else
        lua_pushnil(L);
    pthread_mutex_unlock(&r->mu);
    return 2;
}

static int l_info(lua_State *L)
{
    struct radio *r = *check_radio(L);
    pthread_mutex_lock(&r->mu);
    if (!r->pcm) {
        pthread_mutex_unlock(&r->mu);
        lua_pushnil(L);
        return 1;
    }
    lua_createtable(L, 0, 3);
    lua_pushstring(L, r->format);  lua_setfield(L, -2, "format");
    lua_pushinteger(L, r->rate);   lua_setfield(L, -2, "rate");
    lua_pushinteger(L, r->channels); lua_setfield(L, -2, "channels");
    pthread_mutex_unlock(&r->mu);
    return 1;
}

static int l_title(lua_State *L)
{
    struct radio *r = *check_radio(L);
    pthread_mutex_lock(&r->mu);
    if (r->title[0]) lua_pushstring(L, r->title); else lua_pushnil(L);
    pthread_mutex_unlock(&r->mu);
    return 1;
}

static int l_station(lua_State *L)
{
    struct radio *r = *check_radio(L);
    pthread_mutex_lock(&r->mu);
    lua_createtable(L, 0, 4);
    if (r->name[0])  { lua_pushstring(L, r->name);  lua_setfield(L, -2, "name"); }
    if (r->genre[0]) { lua_pushstring(L, r->genre); lua_setfield(L, -2, "genre"); }
    if (r->ctype[0]) { lua_pushstring(L, r->ctype); lua_setfield(L, -2, "type"); }
    if (r->bitrate)  { lua_pushinteger(L, r->bitrate); lua_setfield(L, -2, "bitrate"); }
    pthread_mutex_unlock(&r->mu);
    return 1;
}

static int l_close(lua_State *L)
{
    struct radio **pr = luaL_checkudata(L, 1, RADIO_MT);
    if (*pr) {
        radio_close(*pr);
        *pr = NULL;
    }
    return 0;
}

/* ---- audio.resolve ------------------------------------------------------- */

struct fetch {
    char buf[64 * 1024];
    size_t len;
    char ctype[64];
    int is_stream;                      /* an audio type: the URL itself plays */
};

static size_t fetch_header(char *line, size_t size, size_t nmemb, void *ctx)
{
    struct fetch *f = ctx;
    size_t n = size * nmemb;
    if (n > 13 && !strncasecmp(line, "content-type:", 13)) {
        header_value(f->ctype, sizeof f->ctype, line, n, 13);
        f->is_stream = !strncasecmp(f->ctype, "audio/", 6) && !strstr(f->ctype, "mpegurl") &&
                       !strstr(f->ctype, "scpls") && !strstr(f->ctype, "x-pn");
        f->is_stream |= !strncasecmp(f->ctype, "application/ogg", 15);
    }
    return n;
}

static size_t fetch_body(char *data, size_t size, size_t nmemb, void *ctx)
{
    struct fetch *f = ctx;
    size_t n = size * nmemb;
    if (f->is_stream)
        return 0;                       /* a stream: no need to read it */
    size_t room = sizeof f->buf - 1 - f->len;
    if (n > room) n = room;
    memcpy(f->buf + f->len, data, n);
    f->len += n;
    return n == size * nmemb ? n : 0;   /* past 64 KB: enough */
}

/* audio.resolve(url) -> { stream url, ... } | nil, err. A playlist (M3U or
   PLS) gives its entries; an audio type gives the URL itself. Waits for
   the answer (at most 10 seconds): for when a station is added, not while
   one plays. */
static int l_resolve(lua_State *L)
{
    const char *url = luaL_checkstring(L, 1);
    start_curl();
    struct fetch *f = calloc(1, sizeof *f);
    CURL *c = f ? curl_easy_init() : NULL;
    if (!c) {
        free(f);
        lua_pushnil(L);
        lua_pushliteral(L, "out of memory");
        return 2;
    }
    curl_easy_setopt(c, CURLOPT_URL, url);
    curl_easy_setopt(c, CURLOPT_HTTP200ALIASES, icy_ok);
    curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(c, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(c, CURLOPT_USERAGENT, "LeptOS-Jukebox/1.0");
    curl_easy_setopt(c, CURLOPT_TIMEOUT, 10L);
    curl_easy_setopt(c, CURLOPT_FAILONERROR, 1L);
    curl_easy_setopt(c, CURLOPT_HEADERFUNCTION, fetch_header);
    curl_easy_setopt(c, CURLOPT_HEADERDATA, f);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, fetch_body);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, f);
    CURLcode res = curl_easy_perform(c);
    char *eff = NULL;
    curl_easy_getinfo(c, CURLINFO_EFFECTIVE_URL, &eff);
    lua_pushstring(L, eff ? eff : url);             /* after redirects */
    int top = lua_gettop(L);
    curl_easy_cleanup(c);

    if (f->is_stream) {
        lua_createtable(L, 1, 0);
        lua_pushvalue(L, top);
        lua_rawseti(L, -2, 1);
        free(f);
        return 1;
    }
    if (res != CURLE_OK && res != CURLE_WRITE_ERROR) {
        lua_pushnil(L);
        lua_pushstring(L, curl_easy_strerror(res));
        free(f);
        return 2;
    }
    /* Each line: "FileN=url" (PLS) or a URL (M3U); comments skipped. */
    f->buf[f->len] = '\0';
    lua_newtable(L);
    int n = 0;
    for (char *line = strtok(f->buf, "\r\n"); line; line = strtok(NULL, "\r\n")) {
        while (*line == ' ' || *line == '\t') line++;
        char *u = line;
        if (!strncasecmp(line, "file", 4)) {
            char *eq = strchr(line, '=');
            if (eq) u = eq + 1;
        }
        if (!strncasecmp(u, "http://", 7) || !strncasecmp(u, "https://", 8)) {
            lua_pushstring(L, u);
            lua_rawseti(L, -2, ++n);
        }
    }
    free(f);
    if (n == 0) {
        lua_pushnil(L);
        lua_pushliteral(L, "no stream in the answer");
        return 2;
    }
    return 1;
}

void luaradio_open(lua_State *L)
{
    static const luaL_Reg methods[] = {
        { "read", l_read }, { "state", l_state }, { "info", l_info }, { "title", l_title },
        { "station", l_station }, { "close", l_close }, { NULL, NULL },
    };
    luaL_newmetatable(L, RADIO_MT);
    luaL_newlib(L, methods);
    lua_setfield(L, -2, "__index");
    lua_pushcfunction(L, l_close);
    lua_setfield(L, -2, "__gc");
    lua_pop(L, 1);
    /* audio.radio, audio.resolve: into the module table on the stack top. */
    lua_pushcfunction(L, l_radio);
    lua_setfield(L, -2, "radio");
    lua_pushcfunction(L, l_resolve);
    lua_setfield(L, -2, "resolve");
}
