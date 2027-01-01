/*
 * fftest - boot checks of /bin/ffmpeg and /bin/ffprobe (FFmpeg's libraries,
 * docs/video.md), run as a person would run them, their output in files.
 *
 * Its own inputs, made here: a second of a stereo tone (tone.wav) and 32
 * frames of a moving colour pattern (pattern.rgb, raw RGB). Then:
 *
 *   ffprobe     reports the WAV's stream
 *   FLAC        encoded and decoded again: the same samples (the MD5 of
 *               the PCM, as ffmpeg's md5 muxer gives it, both ways)
 *   AAC         encoded into an .m4a and read back: a second of AAC
 *   FFV1        the pattern, lossless, in Matroska, decoded to RGB again:
 *               byte for byte what went in (compared here)
 *   MPEG-4      the pattern in an .mp4 (lossy): decoded, it stays close to
 *               the original (mean error per byte, computed here)
 *   hflip       a filter: the output is the input mirrored, exactly
 *   -benchmark  the CPU time line (getrusage)
 *   clips       the ones `make media-samples` made, if the pack has them
 *               (the tests pack's share/media): H.264, HEVC, AV1, VP9, VP8, MPEG-4,
 *               DivX 3, WMV2, MPEG-2, FLV1, Theora, MJPEG with AAC, AC-3,
 *               E-AC-3, Opus, Vorbis, MP3, MP2, WMA, PCM, ALAC: decoded, the
 *               same framemd5 as FFmpeg 9.1 on the build machine
 *   ffplay      the Video Player's (if its pack is installed): the tone
 *               without a window, then a clip in one, each to its end;
 *               the frames it dropped and the A-V drift, in the log; the
 *               big clips (720p, 1080p) too; and open sends a .mkv to it
 *
 * Prints PASS/FAIL lines, and how fast the MPEG-4 decode was.
 */
#include <fcntl.h>
#include <math.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define DIR "/tmp/fftest"
#define FFMPEG "/bin/ffmpeg"
#define FFPROBE "/bin/ffprobe"
#define FFPLAY "/apps/ffplay/bin/ffplay"

#define W 96
#define H 64
#define FRAMES 32
#define FRAME_BYTES (W * H * 3)

extern char **environ;

static int failures;
static char err[4096];                  /* the last command's stderr */

static void check(int ok, const char *what)
{
    printf("fftest: %s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) {
        printf("fftest:   it said: \"%s\"\n", err);
        failures++;
    }
}

static unsigned char *load(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    *len = 0;
    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    unsigned char *b = malloc((size_t)n + 1);
    if (b && fread(b, 1, (size_t)n, f) == (size_t)n) {
        b[n] = 0;
        *len = (size_t)n;
    }
    fclose(f);
    return b;
}

static int contains(const char *path, const char *text)
{
    size_t len;
    char *b = (char *)load(path, &len);
    int r = b && strstr(b, text) != NULL;
    free(b);
    return r;
}

/* Run program (NULL-terminated arguments) with stdin from /dev/null and
   stdout into `output` (or a scratch file); its stderr is kept in
   DIR/stderr and the first lines of it in err[]. Returns the exit code. */
static int run(const char *program, const char *output, ...)
{
    char *args[32] = { strrchr(program, '/') + 1 };
    int n = 1;
    va_list ap;
    va_start(ap, output);
    for (char *a; n < 31 && (a = va_arg(ap, char *));)
        args[n++] = a;
    va_end(ap);
    args[n] = NULL;

    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 1, output ? output : DIR "/stdout", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    posix_spawn_file_actions_addopen(&fa, 2, DIR "/stderr", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    pid_t pid;
    int st = -1;
    if (posix_spawn(&pid, program, &fa, NULL, args, environ) != 0 || waitpid(pid, &st, 0) < 0)
        st = -1;
    posix_spawn_file_actions_destroy(&fa);
    size_t len;
    unsigned char *e = load(DIR "/stderr", &len);
    snprintf(err, sizeof err, "%s", e ? (char *)e : "");
    free(e);
    return st >= 0 && WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

/* ffmpeg, quiet, never reading the terminal, overwriting its output. */
#define FF(out, ...) run(FFMPEG, out, "-hide_banner", "-nostdin", "-loglevel", "error", "-y", __VA_ARGS__, NULL)

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

/* The md5 muxer's one line ("MD5=..."), from a file. */
static void md5_line(const char *path, char *out, size_t size)
{
    size_t len;
    char *b = (char *)load(path, &len);
    snprintf(out, size, "%s", b ? b : "");
    out[strcspn(out, "\r\n")] = 0;
    free(b);
}

static void write_le16(FILE *f, unsigned v) { fputc(v & 255, f); fputc(v >> 8, f); }
static void write_le32(FILE *f, unsigned v) { write_le16(f, v & 0xffff); write_le16(f, v >> 16); }

/* A second of 16-bit stereo at 44100 Hz: 440 Hz left, 660 Hz right. */
static void make_tone(const char *path)
{
    const unsigned rate = 44100, n = rate, bytes = n * 4;
    FILE *f = fopen(path, "wb");
    if (!f)
        return;
    fwrite("RIFF", 1, 4, f);
    write_le32(f, 36 + bytes);
    fwrite("WAVEfmt ", 1, 8, f);
    write_le32(f, 16);
    write_le16(f, 1);                   /* PCM */
    write_le16(f, 2);
    write_le32(f, rate);
    write_le32(f, rate * 4);
    write_le16(f, 4);
    write_le16(f, 16);
    fwrite("data", 1, 4, f);
    write_le32(f, bytes);
    for (unsigned i = 0; i < n; i++) {
        double t = (double)i / rate;
        write_le16(f, (unsigned)(short)lrint(8000 * sin(2 * M_PI * 440 * t)) & 0xffff);
        write_le16(f, (unsigned)(short)lrint(8000 * sin(2 * M_PI * 660 * t)) & 0xffff);
    }
    fclose(f);
}

/* Smooth gradients that move from frame to frame (MPEG-4 keeps them well). */
static unsigned char *make_pattern(void)
{
    unsigned char *p = malloc((size_t)FRAME_BYTES * FRAMES);
    if (!p)
        return NULL;
    for (int f = 0; f < FRAMES; f++)
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++) {
                unsigned char *px = p + (size_t)f * FRAME_BYTES + (y * W + x) * 3;
                px[0] = (unsigned char)(x * 2 + f * 3);
                px[1] = (unsigned char)(y * 3 + f * 5);
                px[2] = (unsigned char)(x + y + f * 7);
            }
    return p;
}

/* The clips `make media-samples` made (tools/make-media.sh), if the tests
   pack has them: each decoded here, every stream, must give exactly the
   framemd5 FFmpeg 9.1 gave on the build machine. */
#define MEDIA "/apps/tests/share/media"

static void test_clips(void)
{
    size_t len;
    char *list = (char *)load(MEDIA "/list", &len);
    if (!list) {
        printf("fftest: no test clips in " MEDIA " (make media-samples)\n");
        return;
    }
    int n = 0;
    for (char *name = strtok(list, "\n"); name; name = strtok(NULL, "\n")) {
        if (!*name)
            continue;
        char clip[256], ref[256], what[300];
        snprintf(clip, sizeof clip, MEDIA "/%s", name);
        snprintf(ref, sizeof ref, MEDIA "/%s.framemd5", name);
        double t0 = now();
        int code = FF(DIR "/clip.framemd5", "-i", clip, "-map", "0", "-flags", "+bitexact", "-fflags", "+bitexact",
                      "-f", "framemd5", "-");
        double secs = now() - t0;
        size_t la, lb;
        char *got = (char *)load(DIR "/clip.framemd5", &la), *want = (char *)load(ref, &lb);
        int same = code == 0 && got && want && la == lb && !memcmp(got, want, la);
        if (!same && got && want) {
            /* Say where: the first line that differs. */
            size_t i = 0, line = 1;
            while (i < la && i < lb && got[i] == want[i])
                if (got[i++] == '\n')
                    line++;
            char *g = got + i, *w = want + i;
            while (g > got && g[-1] != '\n') g--;
            while (w > want && w[-1] != '\n') w--;
            g[strcspn(g, "\n")] = 0;
            w[strcspn(w, "\n")] = 0;
            printf("fftest:   %s line %zu: got \"%s\", expected \"%s\"\n", name, line, g, w);
        }
        free(got);
        free(want);
        snprintf(what, sizeof what, "%s: decoded exactly as on the build machine (%.2f s)", name, secs);
        check(same, what);
        n++;
    }
    free(list);
    printf("fftest: %d test clips\n", n);
}

/* ffplay (the Video Player's pack, src/packs/ffplay), as the player runs
   it, on SDL 2: first sound alone (-nodisp, through audiod), then a clip
   with pictures and sound in a window, scaled up. Each must end by itself
   (-autoexit) with status 0. From ffplay's status line (it writes one
   every 30 ms) the log gets the frames it dropped to keep up and how far
   pictures and sound drifted apart: reported, not judged, since that
   depends on the machine. */
static void test_ffplay(void)
{
    struct stat st;
    if (stat(FFPLAY, &st) != 0) {
        printf("fftest: SKIP ffplay: no %s (the ffplay pack is not installed)\n", FFPLAY);
        return;
    }

    double t0 = now();
    int code = run(FFPLAY, NULL, "-hide_banner", "-autoexit", "-nodisp", DIR "/tone.wav", NULL);
    double secs = now() - t0;
    printf("fftest: ffplay: the 1 s tone took %.2f s to play\n", secs);
    check(code == 0 && secs >= 0.9 && secs < 10, "ffplay -nodisp: the tone, through the sound service");

    /* The MPEG-4 pattern (32 frames, 1.28 s) with the tone, in Matroska. */
    int ok = FF(NULL, "-i", DIR "/pattern.mp4", "-i", DIR "/tone.wav", "-map", "0:v", "-map", "1:a",
                "-c:v", "copy", "-c:a", "pcm_s16le", DIR "/play.mkv") == 0;
    t0 = now();
    code = ok ? run(FFPLAY, NULL, "-hide_banner", "-autoexit", "-x", "384", "-y", "256", DIR "/play.mkv", NULL) : -1;
    secs = now() - t0;
    size_t len;
    char *log = (char *)load(DIR "/stderr", &len);
    char *last = NULL;
    for (char *p = log; p && (p = strstr(p, " fd=")); p++)
        last = p;
    int drops = last ? atoi(last + 4) : -1;
    double drift = 0;
    char *av = last ? strstr(last - 12 > log ? last - 12 : log, "A-V:") : NULL;
    if (av && av < last)
        drift = atof(av + 4);
    printf("fftest: ffplay: %d frames in %.2f s, %d dropped (%.0f%%), A-V drift %.3f s at the end\n", FRAMES, secs,
           drops, drops >= 0 ? 100.0 * drops / FRAMES : 0.0, drift);
    check(code == 0 && last != NULL, "ffplay: an MPEG-4 clip with sound, in a window, to the end");
    free(log);

    /* A video opened from Files (open, as a double-click runs it): the
       Video Player is the app for .mkv (its manifest's file_types). -n
       only says what it would run. */
    check(run("/bin/open", DIR "/open", "-n", DIR "/play.mkv", NULL) == 0 &&
              contains(DIR "/open", "applaunch ffplay " DIR "/play.mkv"),
          "open: a .mkv opens in the Video Player");

    /* The big clips of make media-samples (720p, 1080p), in a 960x540
       window: how many of their frames (as many as the reference has
       video lines) the player had to drop on this machine. */
    FILE *list = fopen(MEDIA "/list", "r");
    char name[256];
    while (list && fgets(name, sizeof name, list)) {
        name[strcspn(name, "\r\n")] = 0;
        if (!strstr(name, "_720p") && !strstr(name, "_1080p"))
            continue;
        char clip[512], ref[600], what[600];
        snprintf(clip, sizeof clip, MEDIA "/%s", name);
        snprintf(ref, sizeof ref, "%s.framemd5", clip);
        char *r = (char *)load(ref, &len);
        int frames = 0;
        for (char *p = r; p && *p; p = strchr(p, '\n') ? strchr(p, '\n') + 1 : NULL)
            frames += !strncmp(p, "0,", 2);
        free(r);
        t0 = now();
        code = run(FFPLAY, NULL, "-hide_banner", "-autoexit", "-x", "960", "-y", "540", clip, NULL);
        secs = now() - t0;
        log = (char *)load(DIR "/stderr", &len);
        last = NULL;
        for (char *p = log; p && (p = strstr(p, " fd=")); p++)
            last = p;
        drops = last ? atoi(last + 4) : -1;
        printf("fftest: ffplay %s: %d frames in %.2f s, %d dropped (%.0f%%)\n", name, frames, secs, drops,
               frames > 0 && drops >= 0 ? 100.0 * drops / frames : 0.0);
        snprintf(what, sizeof what, "ffplay: %s, in a 960x540 window, to the end", name);
        check(code == 0 && last != NULL, what);
        free(log);
    }
    if (list)
        fclose(list);
}

int main(void)
{
    mkdir(DIR, 0755);
    make_tone(DIR "/tone.wav");
    unsigned char *pattern = make_pattern();
    FILE *pf = fopen(DIR "/pattern.rgb", "wb");
    if (pf) {
        fwrite(pattern, 1, (size_t)FRAME_BYTES * FRAMES, pf);
        fclose(pf);
    }
    char size[16], md5a[128], md5b[128];
    snprintf(size, sizeof size, "%dx%d", W, H);

    /* The programs start, and know what they are. (How long that takes is
       mostly ld.so loading FFmpeg's libraries: about 11 MB.) */
    double t_start = now();
    check(run(FFMPEG, DIR "/version", "-hide_banner", "-version", NULL) == 0 &&
              contains(DIR "/version", "ffmpeg version 9.1"),
          "ffmpeg -version");
    printf("fftest: ffmpeg -version took %.2f s\n", now() - t_start);

    /* ffprobe reads the WAV. */
    check(run(FFPROBE, DIR "/probe", "-v", "error", "-show_entries", "stream=codec_name,sample_rate,channels",
              "-of", "default=nw=1", DIR "/tone.wav", NULL) == 0 &&
              contains(DIR "/probe", "codec_name=pcm_s16le") && contains(DIR "/probe", "sample_rate=44100") &&
              contains(DIR "/probe", "channels=2"),
          "ffprobe: a 44100 Hz stereo pcm_s16le stream");

    /* FLAC: lossless both ways. */
    int ok = FF(NULL, "-i", DIR "/tone.wav", "-f", "md5", DIR "/wav.md5") == 0 &&
             FF(NULL, "-i", DIR "/tone.wav", "-c:a", "flac", DIR "/tone.flac") == 0 &&
             FF(NULL, "-i", DIR "/tone.flac", "-f", "md5", DIR "/flac.md5") == 0;
    md5_line(DIR "/wav.md5", md5a, sizeof md5a);
    md5_line(DIR "/flac.md5", md5b, sizeof md5b);
    check(ok && !strncmp(md5a, "MD5=", 4) && !strcmp(md5a, md5b), "FLAC: encoded and decoded, the same samples");
    printf("fftest: tone %s\n", md5a);

    /* AAC: into an .m4a, and read back. */
    check(FF(NULL, "-i", DIR "/tone.wav", "-c:a", "aac", "-b:a", "128k", DIR "/tone.m4a") == 0 &&
              run(FFPROBE, DIR "/probe", "-v", "error", "-show_entries", "stream=codec_name:format=duration",
                  "-of", "default=nw=1", DIR "/tone.m4a", NULL) == 0 &&
              contains(DIR "/probe", "codec_name=aac") && contains(DIR "/probe", "duration=1.0"),
          "AAC: a second of it in an .m4a");

    /* FFV1 in Matroska: the same bytes back. */
    size_t len = 0;
    unsigned char *back = NULL;
    ok = FF(NULL, "-f", "rawvideo", "-pix_fmt", "rgb24", "-s", size, "-r", "25", "-i", DIR "/pattern.rgb",
            "-c:v", "ffv1", DIR "/pattern.mkv") == 0 &&
         FF(NULL, "-i", DIR "/pattern.mkv", "-f", "rawvideo", "-pix_fmt", "rgb24", DIR "/ffv1.rgb") == 0;
    back = load(DIR "/ffv1.rgb", &len);
    check(ok && back && len == (size_t)FRAME_BYTES * FRAMES && !memcmp(back, pattern, len),
          "FFV1 in Matroska: lossless, the same pixels back");
    free(back);

    /* MPEG-4 in MP4: close to the original. */
    ok = FF(NULL, "-f", "rawvideo", "-pix_fmt", "rgb24", "-s", size, "-r", "25", "-i", DIR "/pattern.rgb",
            "-c:v", "mpeg4", "-q:v", "2", DIR "/pattern.mp4") == 0;
    double t0 = now();
    ok = ok && FF(NULL, "-i", DIR "/pattern.mp4", "-f", "rawvideo", "-pix_fmt", "rgb24", DIR "/mpeg4.rgb") == 0;
    double secs = now() - t0;
    back = load(DIR "/mpeg4.rgb", &len);
    double err_sum = 0;
    if (back && len == (size_t)FRAME_BYTES * FRAMES)
        for (size_t i = 0; i < len; i++)
            err_sum += abs((int)back[i] - (int)pattern[i]);
    double mean = len ? err_sum / (double)len : 999;
    printf("fftest: MPEG-4: mean error %.2f per byte; %d frames decoded in %.2f s (with start-up)\n", mean,
           FRAMES, secs);
    check(ok && back && len == (size_t)FRAME_BYTES * FRAMES && mean < 4.0,
          "MPEG-4 in MP4: encoded, decoded, close to the original");
    free(back);

    /* A filter: hflip mirrors each frame, exactly (from the lossless copy). */
    ok = FF(NULL, "-i", DIR "/pattern.mkv", "-vf", "hflip", "-f", "rawvideo", "-pix_fmt", "rgb24",
            DIR "/hflip.rgb") == 0;
    back = load(DIR "/hflip.rgb", &len);
    int mirrored = ok && back && len == (size_t)FRAME_BYTES * FRAMES;
    for (int f = 0; mirrored && f < FRAMES; f++)
        for (int y = 0; mirrored && y < H; y++)
            for (int x = 0; x < W; x++) {
                size_t a = (size_t)f * FRAME_BYTES + (y * W + x) * 3;
                size_t b = (size_t)f * FRAME_BYTES + (y * W + (W - 1 - x)) * 3;
                if (memcmp(back + a, pattern + b, 3)) {
                    mirrored = 0;
                    break;
                }
            }
    check(mirrored, "hflip: each frame mirrored, exactly");
    free(back);

    /* -benchmark: the CPU time ffmpeg used (getrusage). */
    check(run(FFMPEG, NULL, "-hide_banner", "-nostdin", "-benchmark", "-i", DIR "/pattern.mp4", "-f", "null", "-",
              NULL) == 0 &&
              strstr(err, "bench: utime=") != NULL,
          "ffmpeg -benchmark: CPU time");
    char *bench = strstr(err, "bench: utime=");
    if (bench) {
        bench[strcspn(bench, "\r\n")] = 0;
        printf("fftest: %s\n", bench);
    }

    free(pattern);
    test_clips();
    test_ffplay();
    printf("fftest: %s\n", failures ? "FAILED" : "all passed");
    return failures ? 1 : 0;
}
