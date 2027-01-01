/*
 * canvastest - boot test of the patch window's picture (apps/patchbay), in a
 * window that is never shown, with a graph made up here: no sound.
 */
#include <stdio.h>
#include <string.h>

#include "../patchbay/canvas.c"
#include "../patchbay/cables.c"

enum { PROGRAMS = 1, CARD = 2, FX = 5 };

static int failures, links, changes;

static void check(int ok, const char *what)
{
    printf("canvastest: %s %s\n", ok ? "PASS" : "FAIL", what);
    failures += !ok;
}

static void on_link(MgfWidget *w, void *data) { (void)w, (void)data; links++; }
static void on_change(MgfWidget *w, void *data) { (void)w, (void)data; changes++; }

static void node_add(struct audio_graph *g, uint32_t id, const char *name, uint32_t ins, uint32_t outs)
{
    struct audio_graph_node *n = &g->node[g->nodes++];
    n->id = id, n->ins = ins, n->outs = outs;
    snprintf(n->name, sizeof n->name, "%s", name);
}

static MgfWidget *win, *w;

static void drag(int x0, int y0, int x1, int y1)
{
    mgf_feed_mouse(win, 0, x0, y0, 0, 0);
    mgf_feed_mouse(win, 1, x0, y0, 1, 0);
    mgf_feed_mouse(win, 0, (x0 + x1) / 2, (y0 + y1) / 2, 1, 0);
    mgf_feed_mouse(win, 0, x1, y1, 1, 0);
    mgf_repaint(win);
    mgf_feed_mouse(win, 2, x1, y1, 0, 0);
}

static void key(int scancode, int extended)
{
    mgf_feed_key(win, scancode, extended, 1, 0, "");
    mgf_feed_key(win, scancode, extended, 0, 0, "");
}

int main(int argc, char **argv)
{
    static struct audio_graph g;
    struct audio_graph_link l;
    int x0, y0, x1, y1, x2, y2;
    mgf_init(argc, argv);
    win = mgf_window_offscreen(800, 500);
    if (!win) {
        check(0, "a window in memory");
        return 1;
    }
    w = canvas_new(win);
    mgf_set_geometry(w, 0, 0, 800, 500);
    mgf_on(w, CANVAS_LINK, on_link, NULL);
    mgf_on(w, MGF_CHANGED, on_change, NULL);
    mgf_set_focus(w);

    node_add(&g, PROGRAMS, "Programs", 0, 2);
    node_add(&g, CARD, "hdad", 2, 2);
    node_add(&g, FX, "My Effect", 2, 2);
    g.link[g.links++] = (struct audio_graph_link){ PROGRAMS, 0, FX, 0 };
    g.link[g.links++] = (struct audio_graph_link){ PROGRAMS, 1, CARD, 1 };
    g.link[g.links++] = (struct audio_graph_link){ FX, 0, CARD, 0 };
    canvas_set_graph(w, &g, 0);
    mgf_repaint(win);

    int all = canvas_port(w, PROGRAMS, 1, 0, &x0, &y0) == 0 && canvas_port(w, FX, 0, 0, &x1, &y1) == 0 &&
              canvas_port(w, CARD, 0, 0, &x2, &y2) == 0;
    check(all && x0 < x1 && x1 < x2, "who hears stands to the right of what is heard");
    check(canvas_port(w, CARD, 0, 2, &x2, &y2) == -1 && canvas_port(w, 99, 0, 0, &x2, &y2) == -1,
          "a port or a node that is not there");

    /* Drawing a cable, either way round. */
    canvas_port(w, PROGRAMS, 1, 1, &x0, &y0);
    canvas_port(w, FX, 0, 1, &x1, &y1);
    drag(x0, y0, x1, y1);
    l = canvas_wanted(w);
    check(links == 1 && l.from == PROGRAMS && l.out == 1 && l.to == FX && l.in == 1, "an output to an input");
    memset(&((struct canvas *)mgf_priv(w))->wanted, 0, sizeof l);
    drag(x1, y1, x0, y0);
    l = canvas_wanted(w);
    check(links == 2 && l.from == PROGRAMS && l.out == 1 && l.to == FX && l.in == 1, "an input to an output");
    canvas_port(w, CARD, 0, 0, &x2, &y2);
    drag(x1, y1, x2, y2);
    check(links == 2, "an input to an input: no link");
    drag(x0, y0, 790, 490);
    check(links == 2, "dropped beside: no link");
    mgf_feed_mouse(win, 1, x0, y0, 1, 0);
    key(0x01, 0);
    mgf_feed_mouse(win, 2, x1, y1, 0, 0);
    check(links == 2, "Esc in the middle: no link");

    /* Choosing a cable: the piece in its middle, with nothing near it. */
    const struct cable *c = &((struct canvas *)mgf_priv(w))->cable[1];
    int mx = c->x[CABLE_POINTS / 2], my = c->y[CABLE_POINTS / 2];
    struct audio_graph one = g;
    one.link[0] = one.link[1];
    one.links = 1;
    canvas_set_graph(w, &one, 1);
    changes = 0;
    if (box_at(mgf_priv(w), mx, my) >= 0)               /* the effect stands on it: put it away */
        drag(mx, my, mx, my + 200);
    mgf_feed_mouse(win, 1, mx, my + 1, 1, 0);
    mgf_feed_mouse(win, 2, mx, my + 1, 0, 0);
    check(canvas_selected(w, &l) && l.from == PROGRAMS && l.out == 1 && l.to == CARD && changes == 1,
          "a click on a cable");
    mgf_feed_mouse(win, 1, 795, 495, 1, 0);
    mgf_feed_mouse(win, 2, 795, 495, 0, 0);
    check(!canvas_selected(w, &l) && changes == 2, "a click beside: none");

    canvas_set_graph(w, &g, 1);
    key(0x4D, 1);
    int first = canvas_selected(w, &l) && !memcmp(&l, &g.link[0], sizeof l);
    key(0x4D, 1);
    check(first && canvas_selected(w, &l) && !memcmp(&l, &g.link[1], sizeof l), "the arrow keys: one, the next");
    key(0x4B, 1);
    key(0x4B, 1);
    check(canvas_selected(w, &l) && !memcmp(&l, &g.link[2], sizeof l), "... and back, round to the last");
    g.links = 2;
    canvas_set_graph(w, &g, 1);
    check(!canvas_selected(w, &l), "the chosen link is gone: none is chosen");

    /* Moving a box. */
    canvas_arrange(w);
    canvas_port(w, CARD, 0, 0, &x0, &y0);
    drag(x0 + 40, y0 - title_height(), x0 + 60, y0 - title_height() + 150);
    canvas_port(w, CARD, 0, 0, &x1, &y1);
    check(x1 == x0 + 20 && y1 == y0 + 150, "a box goes with the mouse");
    node_add(&g, 9, "Other", 1, 1);
    canvas_set_graph(w, &g, 0);
    canvas_port(w, CARD, 0, 0, &x2, &y2);
    check(x2 == x1 && y2 == y1, "it stays there when a node comes");
    canvas_arrange(w);
    canvas_port(w, CARD, 0, 0, &x2, &y2);
    check(y2 != y1, "Arrange puts it back");

    /* As many as there can be, and nothing at all. */
    memset(&g, 0, sizeof g);
    for (uint32_t i = 1; i <= AUDIO_NODES_MAX; i++)
        node_add(&g, i, "WWWWWWWWWWWWWWW", 32, 32);
    for (uint32_t i = 0; i < AUDIO_LINKS_MAX; i++)
        g.link[g.links++] = (struct audio_graph_link){ i / 32 + 1, i % 32, i / 32 + 2, i % 32 };
    canvas_set_graph(w, &g, 0);
    check(mgf_repaint(win) == 1, "sixteen nodes, 128 links");
    memset(&g, 0, sizeof g);
    canvas_set_graph(w, &g, 0);
    key(0x4D, 1);
    check(mgf_repaint(win) == 1 && !canvas_selected(w, &l), "no nodes");

    if (failures)
        printf("canvastest: %d FAILED\n", failures);
    else
        printf("canvastest: all passed\n");
    return failures != 0;
}
