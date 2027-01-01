/*
 * audiopatch-check - the remembered sound links (src/user/lib/audiopatch.c),
 * on the build machine: make audiopatch-check.
 */
#include <stdio.h>
#include <string.h>
#include "../../src/user/lib/audiopatch.c"

static int checks, failed;

static void is(const char *what, long got, long want)
{
    checks++;
    if (got != want) {
        failed++;
        printf("FAIL %s: got %ld, want %ld\n", what, got, want);
    }
}

#define JACK 1000u
enum { PROGRAMS = 1, CARD = 2, MIC = 3, FX = 7, REC = 8 };

static struct audio_graph g;

static void node(uint32_t id, const char *name, uint32_t uid, uint32_t ins, uint32_t outs)
{
    struct audio_graph_node *n = &g.node[g.nodes++];
    memset(n, 0, sizeof *n);
    n->id = id, n->uid = uid, n->ins = ins, n->outs = outs;
    snprintf(n->name, sizeof n->name, "%s", name);
}

static void link_(uint32_t from, uint32_t out, uint32_t to, uint32_t in)
{
    g.link[g.links++] = (struct audio_graph_link){ from, out, to, in };
}

static void unlink_(uint32_t i)
{
    g.link[i] = g.link[--g.links];
}

/* Programs into the card, as audiod starts. */
static void fresh(const char *driver)
{
    memset(&g, 0, sizeof g);
    node(PROGRAMS, "Programs", AUDIO_SYSTEM, 0, 2);
    node(CARD, driver, AUDIO_SYSTEM, 2, 2);
    node(MIC, "Microphone", AUDIO_SYSTEM, 0, 2);
    link_(PROGRAMS, 0, CARD, 0);
    link_(PROGRAMS, 1, CARD, 1);
}

static struct audio_graph_link add[AUDIO_LINKS_MAX], cut[AUDIO_LINKS_MAX];
static uint32_t adds, cuts;

static int in_list(const struct audio_graph_link *l, uint32_t n, uint32_t from, uint32_t out, uint32_t to,
                   uint32_t in)
{
    for (uint32_t i = 0; i < n; i++)
        if (l[i].from == from && l[i].out == out && l[i].to == to && l[i].in == in)
            return 1;
    return 0;
}

int main(void)
{
    static struct audio_patch p, q;
    static char text[AUDIO_PATCH_TEXT];
    const uint32_t before[] = { PROGRAMS, CARD, MIC };

    /* The user puts an effect between Programs and the card, by hand. */
    fresh("ac97");
    node(FX, "My Effect", JACK, 2, 2);
    link_(PROGRAMS, 0, FX, 0);
    is("remember: an effect's input", audio_patch_remember(&p, &g, FX, 0), 1);
    is("remember: again, nothing new", audio_patch_remember(&p, &g, FX, 0), 0);
    unlink_(0);                         /* Programs 1 -> card 1 */
    link_(FX, 0, CARD, 0);
    is("remember: the card's input", audio_patch_remember(&p, &g, CARD, 0), 1);
    is("two links", p.count, 2);
    size_t n = audio_patch_write(&p, text, sizeof text);
    is("text", strcmp(text, "# Sound links made by hand (written by the patch window).\n"
                            "link=Programs:0:My Effect:0\nlink=My Effect:0:@card:0\n"), 0);
    is("its length", (long)n, (long)strlen(text));
    audio_patch_read(&q, text, n);
    is("read back", q.count == 2 && !memcmp(p.link, q.link, 2 * sizeof p.link[0]), 1);

    /* Another day, another card: the effect comes. */
    fresh("hdad");
    node(FX, "My Effect", JACK, 2, 2);
    audio_patch_plan(&q, &g, before, 3, add, &adds, cut, &cuts);
    is("plan: links", adds, 2);
    is("plan: Programs to the effect", in_list(add, adds, PROGRAMS, 0, FX, 0), 1);
    is("plan: the effect to the card", in_list(add, adds, FX, 0, CARD, 0), 1);
    is("plan: one cut", cuts, 1);
    is("plan: Programs no longer straight", in_list(cut, cuts, PROGRAMS, 0, CARD, 0), 1);

    /* It is there already: what the user does now is their business. */
    const uint32_t all[] = { PROGRAMS, CARD, MIC, FX };
    audio_patch_plan(&q, &g, all, 4, add, &adds, cut, &cuts);
    is("nothing new: nothing to do", adds + cuts, 0);

    /* Without the effect Programs stays linked, or nothing would be heard. */
    fresh("hdad");
    audio_patch_plan(&q, &g, 0, 0, add, &adds, cut, &cuts);
    is("the effect is not running: nothing to do", adds + cuts, 0);

    /* The effect linked itself, to other places as well. */
    fresh("hdad");
    node(FX, "My Effect", JACK, 2, 2);
    node(9, "Other", JACK, 2, 2);
    link_(PROGRAMS, 0, FX, 0);
    link_(9, 0, CARD, 0);
    audio_patch_plan(&q, &g, before, 3, add, &adds, cut, &cuts);
    is("what is there is not linked twice", adds, 1);
    is("another program's link is not cut", in_list(cut, cuts, 9, 0, CARD, 0), 0);

    /* The effect now has fewer ports. */
    fresh("hdad");
    node(FX, "My Effect", JACK, 0, 1);
    audio_patch_plan(&q, &g, before, 3, add, &adds, cut, &cuts);
    is("a port that is gone: left out", adds, 1);

    /* A change while the effect is away does not forget it. */
    fresh("hdad");
    link_(MIC, 0, CARD, 0);
    is("remember: the microphone too", audio_patch_remember(&q, &g, CARD, 0), 1);
    is("the absent effect stays, Programs and the microphone come", q.count, 4);

    /* Taken away while it is there: forgotten. */
    q = p;
    fresh("hdad");
    node(FX, "My Effect", JACK, 2, 2);
    is("forget: Programs to the effect", audio_patch_remember(&q, &g, FX, 0), 1);
    is("the other one stays", q.count == 1 && !strcmp(q.link[0].from, "My Effect"), 1);
    is("another input says nothing about this one", audio_patch_remember(&q, &g, FX, 1), 0);

    /* A recorder. */
    node(REC, "record", JACK, 2, 0);
    link_(MIC, 0, REC, 0);
    is("a recorder's input is not remembered", audio_patch_remember(&q, &g, REC, 0), 0);
    is("a node that is gone", audio_patch_remember(&q, &g, 99, 0), 0);

    /* Text that makes no sense. */
    const char *bad = "link=\nlink=a:1:b\nlink=a:-1:b:1\nlink=a:32:b:1\nlink=a:1:b:1x\nlink=:1:b:1\n"
                      "link=a name of sixteen:1:b:1\nlnk=a:1:b:1\nlink=a:99999999999:b:1\nlink=a:1:b:";
    audio_patch_read(&q, bad, strlen(bad));
    is("bad lines are left out", q.count, 0);
    const char *good = "\r\n# x\nlink=a:1:b:2\r\nlink=a:1:b:2\nlink=fifteen letters:31:b:0";
    audio_patch_read(&q, good, strlen(good));
    is("good ones, once each, the last without its end", q.count, 2);
    is("port 31", q.count == 2 && q.link[1].out == 31, 1);

    /* The largest file fits; a small room gets whole lines. */
    q.count = 0;
    for (uint32_t i = 0; i < AUDIO_LINKS_MAX; i++) {
        struct audio_patch_link l = { "fifteen letters", "letters fifteen", i % 32, i / 32 + 27 };
        q.link[q.count++] = l;
    }
    n = audio_patch_write(&q, text, sizeof text);
    audio_patch_read(&p, text, n);
    is("128 long links: written and read", p.count, AUDIO_LINKS_MAX);
    n = audio_patch_write(&q, text, 200);
    is("no room: whole lines only", n < 200 && text[n - 1] == '\n' && !text[n], 1);

    printf("audiopatch-check: %d checks, %d failed\n", checks, failed);
    return failed != 0;
}
