/*
 * audiorule-check - who may link what in the audio graph
 * (src/user/lib/audiorule.c), on the build machine: make audiorule-check.
 */
#include <stdio.h>
#include "../../src/user/lib/audiorule.c"

#define ROOT 0u
#define JACK 1000u
#define DAISY 1001u
#define SYS  AUDIO_RULE_SYSTEM

static const struct {
    uint32_t uid;
    int member;
    uint32_t from, to;
    int may;
    const char *what;
} cases[] = {
    { ROOT, 0, SYS, SYS, 1, "root: Programs to the card" },
    { ROOT, 0, JACK, DAISY, 1, "root: jack's node to daisy's" },
    { JACK, 1, JACK, JACK, 1, "a member: two of their own" },
    { JACK, 1, SYS, JACK, 1, "a member: Programs into their effect" },
    { JACK, 1, JACK, SYS, 1, "a member: their effect to the card" },
    { JACK, 1, SYS, SYS, 1, "a member: Programs to the card" },
    { JACK, 1, DAISY, JACK, 0, "a member: may not listen to another user's" },
    { JACK, 1, JACK, DAISY, 0, "a member: may not play into another user's" },
    { JACK, 1, DAISY, SYS, 0, "a member: not another user's to the card" },
    { JACK, 1, SYS, DAISY, 0, "a member: not Programs into another user's" },
    { JACK, 1, DAISY, DAISY, 0, "a member: not two of another user's" },
    { JACK, 1, ROOT, JACK, 0, "a member: root's nodes are not the system's" },
    { JACK, 1, JACK, ROOT, 0, "... nor to play into" },
    { JACK, 0, JACK, JACK, 0, "not a member: not even their own" },
    { JACK, 0, SYS, SYS, 0, "not a member: not the system's" },
    { JACK, 0, SYS, JACK, 0, "not a member: may not listen to Programs" },
};

int main(void)
{
    int n = (int)(sizeof cases / sizeof cases[0]), failed = 0;
    for (int i = 0; i < n; i++) {
        int got = audio_may_link(cases[i].uid, cases[i].member, cases[i].from, cases[i].to);
        int ok = !!got == cases[i].may;
        failed += !ok;
        printf("audiorule-check: %s %s (%s)\n", ok ? "PASS" : "FAIL", cases[i].what, got ? "may" : "may not");
    }
    printf("audiorule-check: %d checks, %d failed\n", n, failed);
    return failed != 0;
}
