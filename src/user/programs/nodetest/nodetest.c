/*
 * nodetest - boot test for the audio graph's nodes, links and transport
 * (docs/sound.md, "The audio graph"; lib/audionode.c).
 *
 *   nodetest             as root: three nodes of our own, a source, an effect
 *                        and a recorder. The recorder must hear the source raw
 *                        and with the effect, sample by sample, each as many
 *                        blocks late as there are nodes before it. Then the
 *                        block's times, the transport, what is refused, a node
 *                        that hangs, and a program that ends with its node.
 *   nodetest member      as somebody in the group audio: what they may link
 *   nodetest stranger    as somebody who is not
 *   nodetest leave       adds a node and ends (nodetest starts it)
 */

#include "rat.h"
#include "audio.h"
#include "audionode.h"
#include "fs.h"

static int failures;

static void check(int ok, const char *what, int64_t got)
{
    rat_printf("nodetest: %s %s (got %ld)\n", ok ? "PASS" : "FAIL", what, (long)got);
    if (!ok)
        failures++;
}

static struct audio_graph g;
static struct audio_node source, effect, recorder;

static uint32_t id_of(const char *name)
{
    if (audio_get_graph(&g) < 0)
        return 0;
    for (uint32_t i = 0; i < g.nodes; i++)
        if (!strcmp(g.node[i].name, name))
            return g.node[i].id;
    return 0;
}

static uint32_t card_id(void)
{
    if (audio_get_graph(&g) < 0)
        return 0;
    for (uint32_t i = 0; i < g.nodes; i++)
        if (g.node[i].uid == AUDIO_SYSTEM && g.node[i].ins)
            return g.node[i].id;
    return 0;
}

/* audiod's own: Programs, the card, and a microphone if the card can record. */
static uint32_t own_nodes(void)
{
    uint32_t n = 0;
    for (uint32_t i = 0; i < g.nodes; i++)
        n += g.node[i].uid == AUDIO_SYSTEM;
    return n;
}

static uint32_t late_of(uint32_t id)
{
    if (audio_get_graph(&g) == 0)
        for (uint32_t i = 0; i < g.nodes; i++)
            if (g.node[i].id == id)
                return g.node[i].late;
    return 0;
}

/* The source's sample at a frame: a saw no float rounds, never 0. */
static float tone(uint64_t frame)
{
    return (float)(1 + frame % 1000) / 4096;
}

/* What the recorder saw. */
static struct {
    uint32_t blocks, raw_right, raw_wrong, fx_right, fx_wrong;
    uint64_t last_block, last_frame;
    int64_t  first_time, last_time;
    uint32_t frame_wrong, time_wrong;
    struct audio_transport t;
} seen;

static void record(void)
{
    const struct audio_node_memory *m = recorder.mem;
    const float *raw = audio_node_in(&recorder, 0), *fx = audio_node_in(&recorder, 1);
    int64_t now = sys_clock();
    if (seen.blocks) {
        uint64_t steps = m->block - seen.last_block;
        seen.frame_wrong += m->frame - seen.last_frame != steps * AUDIO_BLOCK;
        /* a block's time after the last one's, give or take 5 ms */
        int64_t off = m->time - seen.last_time - (int64_t)(steps * AUDIO_BLOCK * 1000000000 / m->rate);
        seen.time_wrong += off > 5000000 || off < -5000000;
    } else {
        seen.first_time = m->time - now;
    }
    seen.last_block = m->block;
    seen.last_frame = m->frame;
    seen.last_time = m->time;
    seen.t = m->transport;
    seen.blocks++;
    /* Silence: somebody was late. Anything else must be right. */
    int raw_ok = 1, fx_ok = 1, raw_quiet = 1, fx_quiet = 1;
    for (uint32_t i = 0; i < m->frames; i++) {
        raw_ok &= m->frame >= AUDIO_BLOCK && raw[i] == tone(m->frame - AUDIO_BLOCK + i);
        fx_ok &= m->frame >= 2 * AUDIO_BLOCK && fx[i] == tone(m->frame - 2 * AUDIO_BLOCK + i) / 2;
        raw_quiet &= raw[i] == 0;
        fx_quiet &= fx[i] == 0;
    }
    seen.raw_right += raw_ok;
    seen.raw_wrong += !raw_ok && !raw_quiet;
    seen.fx_right += fx_ok;
    seen.fx_wrong += !fx_ok && !fx_quiet;
}

/* Do our nodes' work for `blocks` of the recorder's blocks (10 s at most). */
static void work(uint32_t blocks)
{
    memset(&seen, 0, sizeof seen);
    int64_t end = sys_clock() + 10000000000;
    while (seen.blocks < blocks && sys_clock() < end) {
        struct rat_message m;
        if (sys_receive_timeout(&m, 100) < 0)
            continue;
        if (audio_node_message(&source, &m)) {
            for (uint32_t i = 0; i < source.mem->frames; i++)
                audio_node_out(&source, 0)[i] = tone(source.mem->frame + i);
            audio_node_done(&source);
        } else if (audio_node_message(&effect, &m)) {
            for (uint32_t i = 0; i < effect.mem->frames; i++)
                audio_node_out(&effect, 0)[i] = audio_node_in(&effect, 0)[i] / 2;
            audio_node_done(&effect);
        } else if (audio_node_message(&recorder, &m)) {
            record();
            audio_node_done(&recorder);
        }
    }
}

static uint32_t peak_now(void)
{
    struct audio_info i;
    return audio_get_info(&i) < 0 ? 0xFFFFFFFF : i.peak;
}

static void refusals(void)
{
    struct audio_node extra, one_more;
    int r = audio_link(source.id, 0, recorder.id, 0);
    check(r == RAT_EEXIST, "the same link again is refused", r);
    r = audio_link(effect.id, 0, effect.id, 0);
    check(r == RAT_ELOOP, "a loop is refused", r);
    r = audio_link(source.id, 1, recorder.id, 0);
    check(r == RAT_EINVAL, "a port that is not there is refused", r);
    r = audio_link(999999, 0, recorder.id, 0);
    check(r == RAT_ENOENT, "a node that is not there too", r);
    r = audio_node_add(&extra, "", 1, 1, 0);
    check(r == RAT_EINVAL, "a node without a name is refused", r);
    r = audio_node_add(&extra, "a\033[2J", 1, 1, 0);
    check(r == RAT_EINVAL, "a name with control characters too", r);
    r = audio_node_add(&extra, "big", AUDIO_PORTS_MAX + 1, 0, 0);
    check(r == RAT_EINVAL, "33 ports are refused", r);
    r = audio_node_add(&extra, "nt extra", 1, 1, 100);
    check(r == 0, "a fourth node", r);
    r = audio_node_add(&one_more, "nt more", 1, 1, 0);
    check(r == RAT_EFULL, "a fifth is refused", r);
    uint32_t delay = 0;
    if (id_of("nt extra"))
        for (uint32_t i = 0; i < g.nodes; i++)
            if (g.node[i].id == extra.id)
                delay = g.node[i].delay;
    check(delay == AUDIO_BLOCK + 100, "its delay is listed, with the block's", delay);
    audio_node_remove(&extra);
    check(!id_of("nt extra"), "removed, it is gone", 0);
    struct audio_node not_ours = { .id = id_of("Programs") };
    r = audio_node_remove(&not_ours);
    check(r == RAT_EPERM, "Programs cannot be removed", r);
}

static void transport(void)
{
    struct audio_transport t;
    int r = audio_transport(AUDIO_T_TEMPO, AUDIO_TEMPO_MAX + 1, &t);
    check(r == RAT_EINVAL, "transport: a tempo of 1000 is refused", r);
    audio_transport(AUDIO_T_STOP, 0, 0);
    audio_transport(AUDIO_T_TEMPO, 90500, 0);
    audio_transport(AUDIO_T_LOCATE, 48000, 0);
    work(3);
    check(!seen.t.playing && seen.t.position == 48000 && seen.t.tempo == 90500,
          "transport: stopped at 48000, 90.5 a minute, in the block's header", (int64_t)seen.t.position);
    audio_transport(AUDIO_T_PLAY, 0, 0);
    work(12);
    uint64_t at = seen.t.position, past = at - 48000;
    check(seen.t.playing && at >= 48000 + 10 * AUDIO_BLOCK && past % AUDIO_BLOCK == 0,
          "transport: it plays, block by block", (int64_t)at);
    audio_transport(AUDIO_T_STOP, 0, 0);
    audio_transport(AUDIO_T_LOCATE, 0, 0);
    r = audio_transport(AUDIO_T_TEMPO, 120000, &t);
    check(r == 0 && !t.playing && t.position == 0 && t.tempo == 120000, "transport: back to the start", r);
}

/* Start ourselves again, as `nodetest leave`. */
static int64_t start_leaver(void)
{
    static uint8_t image[256 * 1024];
    struct fs_stat st;
    int64_t h = fs_open("/apps/tests/sbin/nodetest", FS_READ_ACCESS, 0, &st);
    if (h < 0)
        return h;
    uint64_t done = 0;
    while (done < st.size && st.size <= sizeof image) {
        int64_t n = fs_read((uint32_t)h, done, image + done, st.size - done);
        if (n <= 0)
            break;
        done += (uint64_t)n;
    }
    fs_close((uint32_t)h);
    static const char args[] = "nodetest\0leave";
    return done == st.size ? sys_spawn_args(image, st.size, "nodetest", args, sizeof args, 2) : RAT_EIO;
}

static int main_test(void)
{
    struct audio_info info;
    for (int i = 0; i < 300 && (audio_peek_info(&info) < 0 || !info.device[0]); i++)
        sys_sleep(10);
    uint32_t programs = id_of("Programs"), card = card_id();
    check(programs && card && g.links == 2, "Programs and the card are there, linked twice", g.links);

    int r = audio_node_add(&source, "nt source", 0, 1, 0);
    if (r == 0) r = audio_node_add(&effect, "nt effect", 1, 1, 0);
    if (r == 0) r = audio_node_add(&recorder, "nt recorder", 2, 0, 0);
    check(r == 0, "three nodes of our own", r);
    if (r < 0)
        return 1;
    r = audio_link(source.id, 0, recorder.id, 0);
    if (r == 0) r = audio_link(source.id, 0, effect.id, 0);
    if (r == 0) r = audio_link(effect.id, 0, recorder.id, 1);
    check(r == 0, "one output into two inputs, and through the effect", r);

    work(5);                            /* until everything flows */
    work(60);
    check(seen.blocks == 60, "60 blocks came", seen.blocks);
    check(seen.raw_right >= 50 && !seen.raw_wrong, "the raw copy is the source's, one block later", seen.raw_right);
    check(seen.fx_right >= 50 && !seen.fx_wrong, "the effect's is half of it, two blocks later", seen.fx_right);
    check(!seen.frame_wrong, "the frame numbers have no gap", seen.frame_wrong);
    check(seen.time_wrong <= 3, "the blocks' times follow each other at the card's pace", seen.time_wrong);
    /* We look at the time when we wake, and are not urgent: that may be two
       ticks after the block came. */
    check(seen.first_time > -20000000 && seen.first_time < 200000000, "a block is heard a little later, not before", seen.first_time / 1000);

    peak_now();
    work(5);
    uint32_t p = peak_now();
    check(p == 0, "nothing of it reaches the card", p);
    for (uint32_t c = 0; c < 2 && r == 0; c++)
        r = audio_link(source.id, 0, card, c);
    work(10);
    p = peak_now();
    check(r == 0 && p >= 7990 && p <= 8010, "linked to the card, it is heard: peak ~8000", p);
    r = audio_unlink(source.id, 0, card, 0);
    if (r == 0) r = audio_unlink(source.id, 0, card, 1);
    check(r == 0, "unlinked again", r);

    refusals();
    transport();

    /* Nobody does our nodes' work for half a second. */
    uint32_t late = late_of(effect.id);
    audio_peek_info(&info);
    uint64_t played = info.frames_played;
    uint32_t xruns = info.xruns;
    sys_sleep(500);
    audio_peek_info(&info);
    late = late_of(effect.id) - late;
    check(late >= 20, "a node that hangs is counted late", late);
    check(info.frames_played - played > info.rate / 4, "... and the card plays on", (int64_t)(info.frames_played - played));
    check(info.xruns - xruns <= 2, "... without a dropout", info.xruns - xruns);
    work(5);
    work(30);
    check(seen.fx_right >= 20 && !seen.fx_wrong, "... and when it is back, so is its sound", seen.fx_right);

    int64_t pid = start_leaver();
    int64_t code = pid < 0 ? pid : sys_wait((uint64_t)pid);
    check(code == 0, "another program adds a node and ends", code);
    int gone = 0;
    for (int i = 0; i < 100 && !gone; i++) {
        gone = !id_of("nt leaver");
        sys_sleep(10);
    }
    check(gone, "... and its node is gone", g.nodes);

    audio_node_remove(&source);
    audio_node_remove(&effect);
    audio_node_remove(&recorder);
    audio_get_graph(&g);
    check(g.nodes == own_nodes() && g.links == 2, "at the end the graph is as it was", g.links);
    return 0;
}

static int member(void)
{
    struct audio_node n;
    uint32_t programs = id_of("Programs"), card = card_id();
    int r = audio_node_add(&n, "nt member", 1, 1, 0);
    check(r == 0, "a member may add a node", r);
    if (r < 0)
        return 1;
    r = audio_link(programs, 0, n.id, 0);
    check(r == 0, "a member may link Programs to it", r);
    r = audio_link(n.id, 0, card, 0);
    check(r == 0, "... and it to the card", r);
    r = audio_transport(AUDIO_T_LOCATE, 0, 0);
    check(r == 0, "a member may move the transport", r);
    audio_node_remove(&n);
    return 0;
}

static int stranger(void)
{
    struct audio_node n;
    uint32_t programs = id_of("Programs"), card = card_id();
    int r = audio_node_add(&n, "nt stranger", 1, 1, 0);
    check(r == RAT_EPERM, "not in the group audio: no node", r);
    r = audio_unlink(programs, 0, card, 0);
    check(r == RAT_EPERM, "... no change of links", r);
    r = audio_transport(AUDIO_T_PLAY, 0, 0);
    check(r == RAT_EPERM, "... no change of the transport", r);
    r = audio_get_graph(&g);
    check(r == 0 && g.nodes >= 2, "... but looking is allowed", r);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "leave"))
        return audio_node_add(&source, "nt leaver", 1, 1, 0) != 0;
    int gave_up = argc < 2 ? main_test() : !strcmp(argv[1], "member") ? member() : stranger();
    if (gave_up || failures) {
        print("nodetest: FAILED\n");
        return 1;
    }
    print("nodetest: all passed\n");
    return 0;
}
