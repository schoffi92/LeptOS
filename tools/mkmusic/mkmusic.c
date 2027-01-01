/*
 * mkmusic - plays LeptOS GP's menu music into raw sound, at build time.
 *
 *   mkmusic <out.raw> [rate]
 *
 * The music is written here, as notes, and this program is its
 * instruments: a 16-bar surf-rock loop in E, 152 beats a minute, in the
 * spirit of the early sixties. It is part of LeptOS, under the
 * repository's licence, so the game needs no separately licensed music.
 *
 * The instruments:
 *   - lead and bass: plucked strings (Karplus-Strong: a burst of noise in
 *     a delay line one period long, averaged a little at each pass, which
 *     rings and dies away like a string);
 *   - the organ: three sines a chord, short stabs on the off-beats, with a
 *     slow vibrato;
 *   - drums: a kick (a sine falling in pitch), a snare (noise and a short
 *     tone) and a hi-hat (noise with the lows taken out);
 *   - the lead goes through an echo, a dotted eighth late, as surf guitars
 *     did.
 *
 * Output: raw signed 16-bit little-endian mono at `rate` (22050 by
 * default), no header, as mkpcm writes it: the game streams it and starts
 * it again at the end. The loop is played twice and the second time kept,
 * so the strings and the echo still ringing at the end of the loop are
 * heard at its start too, and it joins up without a click.
 *
 * Everything is deterministic (a fixed-seed noise generator): the same
 * file comes out on every build.
 */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BPM     152
#define BARS    16
#define STEPS   8                       /* eighth notes a bar */

/* ---- The score --------------------------------------------------------------
 * A bar is 8 eighths: a note (E5, F#4, Bb3), "-" holds the one before, "."
 * is silence. */
static const char *const CHORDS[BARS] = {
    "E", "E", "A", "A", "E", "E", "B", "B",
    "A", "A", "E", "E", "B", "A", "E", "B",
};

static const char *const LEAD[BARS] = {
    "E5 - B4 - G#4 B4 E5 -",
    "F#5 E5 D#5 E5 B4 - . .",
    "C#5 - A4 - E4 A4 C#5 -",
    "E5 D5 C#5 A4 B4 - . .",
    "E5 - B4 - G#4 B4 E5 G#5",
    "F#5 E5 D#5 E5 F#5 - . .",
    "F#5 - D#5 - B4 D#5 F#5 -",
    "A5 G#5 F#5 D#5 B4 - . .",
    "A5 - E5 - C#5 E5 A5 -",
    "G#5 F#5 E5 C#5 E5 - . .",
    "G#5 - E5 - B4 E5 G#5 -",
    "F#5 E5 D#5 B4 E5 - . .",
    "F#5 - B5 - A5 G#5 F#5 D#5",
    "E5 - C#5 - E5 A5 G#5 F#5",
    "E5 - - - B4 G#4 B4 E5",
    "D#5 - F#5 - B5 - . .",
};

/* The bass: steps of the chord, in eighths: root, fifth, octave, sixth. */
static const int BASS_STEPS[STEPS] = { 0, 0, 7, 7, 12, 12, 9, 7 };

/* Drums, a letter an eighth: k kick, s snare, h hat alone, x kick and hat,
   S snare and hat. The last bar is a fill. */
static const char DRUMS[]      = "xhShxxSh";
static const char DRUMS_FILL[] = "xhShSSSS";

/* ---- Noise -------------------------------------------------------------------- */
static uint32_t seed = 0x2027u;
static double noise(void)               /* -1 .. 1 */
{
    seed = seed * 1664525u + 1013904223u;
    return (double)(seed >> 8) / (double)(1u << 23) - 1.0;
}

/* ---- Notes ---------------------------------------------------------------------
 * "C#5" -> MIDI number (60 = C4); -1 for anything else. */
static int note_number(const char *s)
{
    static const int base[7] = { 9, 11, 0, 2, 4, 5, 7 };      /* A B C D E F G */
    if (*s < 'A' || *s > 'G') return -1;
    int n = base[*s - 'A'];
    s++;
    if (*s == '#') { n++; s++; }
    else if (*s == 'b') { n--; s++; }
    if (*s < '0' || *s > '9') return -1;
    return n + 12 * (*s - '0' + 1);
}

static double freq(int midi) { return 440.0 * pow(2.0, (midi - 69) / 12.0); }

/* The chord's root, MIDI, in octave 2. The chords are all major. */
static int chord_root(const char *c)
{
    char buf[4];
    snprintf(buf, sizeof buf, "%c2", c[0]);
    return note_number(buf);
}

/* ---- A plucked string --------------------------------------------------------- */
struct string {
    double buf[4096];
    int len, pos;
    double damp;                        /* how fast it dies: 1 = never */
    double bright;                      /* 1: pure average; lower keeps more highs */
    double ap_c, ap_x, ap_y;            /* the tuning allpass */
};

/* The loop is len samples, less half a sample times `bright` (the
   averaging takes in the next sample). A whole number of samples would
   leave high notes up to half a semitone out: a first-order allpass adds
   the fraction that is left (Jaffe and Smith's tuning). y = c x + x[n-1]
   - c y[n-1] delays low frequencies by (1 - c) / (1 + c) samples. */
static void pluck(struct string *s, double f, double rate, double amp)
{
    double period = rate / f + 0.5 * s->bright;
    int len = (int)(period - 0.1);      /* the allpass then adds 0.1 .. 1.1 */
    if (len < 2) len = 2;
    if (len > 4096) len = 4096;
    double frac = period - len;
    s->len = len;
    s->ap_c = (1 - frac) / (1 + frac);
    s->ap_x = s->ap_y = 0;
    s->pos = 0;
    double prev = 0;
    for (int i = 0; i < s->len; i++) {     /* a slightly smoothed burst: less hiss */
        double n = noise();
        prev = 0.6 * n + 0.4 * prev;
        s->buf[i] = amp * prev;
    }
}

static double string_next(struct string *s)
{
    if (s->len == 0) return 0;
    int i = s->pos, j = (s->pos + 1) % s->len;
    double out = s->buf[i];
    double avg = s->bright * 0.5 * (s->buf[i] + s->buf[j]) + (1.0 - s->bright) * s->buf[i];
    double ap = s->ap_c * avg + s->ap_x - s->ap_c * s->ap_y;
    s->ap_x = avg;
    s->ap_y = ap;
    s->buf[i] = ap * s->damp;
    s->pos = j;
    return out;
}

static void string_mute(struct string *s, double by)
{
    for (int i = 0; i < s->len; i++) s->buf[i] *= by;
}

/* ---- Drums ---------------------------------------------------------------------
 * Each is a voice that runs from its start: t is the time since it was hit. */
static double kick(double t)
{
    if (t > 0.35) return 0;
    double f0 = 130, f1 = 45;
    double phase = 2 * M_PI * (f1 * t + (f0 - f1) * 0.04 * (1 - exp(-t / 0.04)));
    return sin(phase) * exp(-t / 0.11);
}

static double snare(double t, double *hp)
{
    if (t > 0.3) return 0;
    double n = noise();
    double out = n - *hp;               /* take some lows out of the noise */
    *hp = 0.7 * *hp + 0.3 * n;
    return 0.8 * out * exp(-t / 0.07) + 0.4 * sin(2 * M_PI * 185 * t) * exp(-t / 0.03);
}

static double hat(double t, double *last)
{
    if (t > 0.08) return 0;
    double n = noise();
    double out = n - *last;             /* a first difference: highs only */
    *last = n;
    return out * exp(-t / 0.018);
}

/* ---- Rendering -------------------------------------------------------------- */
int main(int argc, char **argv)
{
    if (argc < 2 || argc > 3) {
        fprintf(stderr, "usage: mkmusic <out.raw> [rate]\n");
        return 2;
    }
    double rate = argc == 3 ? strtod(argv[2], NULL) : 22050;
    if (rate < 8000 || rate > 96000) {
        fprintf(stderr, "mkmusic: bad rate\n");
        return 2;
    }

    /* The score as per-eighth events. */
    int lead[BARS * STEPS];             /* MIDI to pluck, -2 hold, -1 silence */
    for (int b = 0; b < BARS; b++) {
        char line[128];
        snprintf(line, sizeof line, "%s", LEAD[b]);
        int k = 0;
        for (char *tok = strtok(line, " "); tok; tok = strtok(NULL, " ")) {
            if (k >= STEPS) { fprintf(stderr, "mkmusic: bar %d is too long\n", b + 1); return 1; }
            int n = strcmp(tok, "-") == 0 ? -2 : strcmp(tok, ".") == 0 ? -1 : note_number(tok);
            if (n == -1 && strcmp(tok, ".") != 0) {
                fprintf(stderr, "mkmusic: bar %d: bad note %s\n", b + 1, tok);
                return 1;
            }
            lead[b * STEPS + k++] = n;
        }
        if (k != STEPS) { fprintf(stderr, "mkmusic: bar %d has %d eighths\n", b + 1, k); return 1; }
    }

    long step_len = (long)(rate * 60.0 / BPM / 2 + 0.5);    /* samples an eighth */
    long loop_len = step_len * STEPS * BARS;
    long total = 2 * loop_len;          /* twice: keep the second */
    double *mix = calloc((size_t)total, sizeof *mix);
    long echo_len = step_len * 3 / 2;   /* a dotted eighth */
    double *echo = calloc((size_t)echo_len, sizeof *echo);
    if (!mix || !echo) { fprintf(stderr, "mkmusic: out of memory\n"); return 1; }

    static struct string lead_s, bass_s;
    lead_s.damp = 0.9985; lead_s.bright = 0.55;
    bass_s.damp = 0.9965; bass_s.bright = 0.9;

    double kick_t = 9, snare_t = 9, hat_t = 9, snare_hp = 0, hat_last = 0;
    double organ_t = 9;
    int organ_notes[3] = { 0, 0, 0 };
    long echo_pos = 0;

    for (long i = 0; i < total; i++) {
        long in_loop = i % loop_len;
        int step = (int)(in_loop / step_len);
        int bar = step / STEPS, k = step % STEPS;
        double t = 1.0 / rate;

        if (in_loop % step_len == 0) {                 /* a new eighth */
            int n = lead[step];
            if (n >= 0) pluck(&lead_s, freq(n), rate, 0.9);
            else if (n == -1) string_mute(&lead_s, 0.05);

            int root = chord_root(CHORDS[bar]);
            if (root < 40) root += 12;                 /* keep the bass between E2 and D#3 */
            pluck(&bass_s, freq(root + BASS_STEPS[k]), rate, 0.8);

            char d = (bar == BARS - 1 ? DRUMS_FILL : DRUMS)[k];
            if (d == 'x' || d == 'k') kick_t = 0;
            if (d == 's' || d == 'S') snare_t = 0;
            if (d == 'h' || d == 'x' || d == 'S') hat_t = 0;

            if (k % 2 == 1) {                          /* organ on the off-beats */
                int r = chord_root(CHORDS[bar]) + 24;  /* octave 4 */
                if (r < 64) r += 12;
                organ_notes[0] = r; organ_notes[1] = r + 4; organ_notes[2] = r + 7;
                organ_t = 0;
            }
        }

        double lead_v = string_next(&lead_s);
        double e = echo[echo_pos];
        echo[echo_pos] = lead_v + 0.35 * e;
        echo_pos = (echo_pos + 1) % echo_len;

        double organ = 0;
        if (organ_t < 0.16) {
            double vib = 1 + 0.004 * sin(2 * M_PI * 5.5 * (double)i / rate);
            double env = organ_t < 0.005 ? organ_t / 0.005 : exp(-(organ_t - 0.005) / 0.06);
            for (int j = 0; j < 3; j++) {
                double ph = 2 * M_PI * freq(organ_notes[j]) * vib * (double)i / rate;
                organ += (sin(ph) + 0.35 * sin(2 * ph) + 0.15 * sin(3 * ph)) * env;
            }
        }

        double v = 0.55 * lead_v + 0.22 * e
                 + 0.75 * string_next(&bass_s)
                 + 0.09 * organ
                 + 0.8 * kick(kick_t) + 0.35 * snare(snare_t, &snare_hp) + 0.12 * hat(hat_t, &hat_last);
        mix[i] = v;
        kick_t += t; snare_t += t; hat_t += t; organ_t += t;
    }

    /* The second pass, made as loud as it can be without clipping. */
    double peak = 0;
    for (long i = loop_len; i < total; i++)
        if (fabs(mix[i]) > peak) peak = fabs(mix[i]);
    double gain = peak > 0 ? 0.85 * 32767.0 / peak : 0;

    FILE *out = fopen(argv[1], "wb");
    if (!out) { perror(argv[1]); return 1; }
    for (long i = loop_len; i < total; i++) {
        long s = lround(mix[i] * gain);
        if (s > 32767) s = 32767;
        if (s < -32768) s = -32768;
        unsigned char b[2] = { (unsigned char)(s & 0xFF), (unsigned char)((s >> 8) & 0xFF) };
        fwrite(b, 1, 2, out);
    }
    if (fclose(out) != 0) { perror(argv[1]); return 1; }
    free(mix);
    free(echo);
    return 0;
}
