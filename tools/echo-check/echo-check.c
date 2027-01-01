/*
 * echo-check - the devkit's c-soundcard template's echo (effect.c) on this
 * machine: make echo-check.
 */
#include <math.h>
#include <stdio.h>
#include "../../src/devkit/templates/c-soundcard/effect.c"

static int checks, failures;

static void check(int ok, const char *what)
{
    printf("echo-check: %s %s\n", ok ? "PASS" : "FAIL", what);
    checks++;
    failures += !ok;
}

static int near(float a, float b)
{
    return fabsf(a - b) < 1e-5f;
}

int main(void)
{
    static struct echo e, f;
    static float in[4096], out[4096], whole[4096], none[4096];

    /* One click, an echo of 700 frames: longer than a block of 512. */
    echo_init(&e, 700, 0.5f);
    in[0] = 0.8f;
    for (int b = 0; b < 8; b++)
        echo_run(&e, in + b * 512, out + b * 512, 512);
    check(near(out[0], 0.8f), "the click itself comes at once");
    check(near(out[700], 0.4f), "its echo after 700 frames, half as loud");
    check(near(out[1400], 0.2f), "the echo's echo, half of that");
    check(near(out[2100], 0.1f), "and again");
    int quiet = 1;
    for (int i = 0; i < 4096; i++)
        quiet &= i % 700 == 0 || out[i] == 0;
    check(quiet, "silence in between");
    check(e.at == 4096 % 700, "at: moved on by one each frame, in the ring");

    /* A saw: the same in blocks of any size. */
    for (int i = 0; i < 4096; i++)
        in[i] = (float)(i % 100) / 200;
    echo_init(&e, 700, 0.5f);
    echo_run(&e, in, whole, 4096);
    echo_init(&f, 700, 0.5f);
    for (int i = 0, n; i < 4096; i += n) {
        n = 1 + i % 333;
        if (n > 4096 - i)
            n = 4096 - i;
        echo_run(&f, in + i, out + i, (uint32_t)n);
    }
    int same = 1, right = 1;
    for (int i = 0; i < 4096; i++) {
        same &= near(out[i], whole[i]);
        right &= near(whole[i], in[i] + (i >= 700 ? 0.5f * whole[i - 700] : 0));
    }
    check(same, "blocks of other sizes: the same sound");
    check(right, "every sample is the input plus half of what came out 700 before");

    echo_init(&e, 700, 0);
    echo_run(&e, in, out, 4096);
    check(!memcmp(in, out, sizeof in), "feedback 0: unchanged");

    echo_init(&e, 1, 0.5f);
    echo_run(&e, in, out, 512);
    right = 1;
    for (int i = 1; i < 512; i++)
        right &= near(out[i], in[i] + 0.5f * out[i - 1]);
    check(right, "the shortest delay, 1 frame");
    echo_init(&e, ECHO_MAX, 0.5f);
    right = near(e.line[ECHO_MAX - 1], 0);
    for (int i = 0; i < 48; i++)
        echo_run(&e, i ? none : in, out, 1000);
    echo_run(&e, none, out, 1000);
    for (int i = 0; i < 1000; i++)
        right &= near(out[i], in[i] / 2);
    check(right, "the longest");

    printf("echo-check: %d checks, %d failed\n", checks, failures);
    return failures != 0;
}
