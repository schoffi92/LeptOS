/*
 * canvas.c - the patch window's picture (see canvas.h).
 */

#include <stdio.h>
#include <string.h>

#include "canvas.h"
#include "cables.h"

#define MARGIN   16                 /* around all boxes */
#define GAP_X    90                 /* between columns: room for the cables */
#define GAP_Y    18
#define BOX_MIN  120                /* a box's least width */
#define PORT     8                  /* a port's square */
#define PORT_HIT 12                 /* how far from its middle it still counts */

enum drag { DRAG_NONE, DRAG_BOX, DRAG_CABLE };

struct box {
    uint32_t id;
    int x, y, w, h;
    int moved;                      /* the user put it there */
};

struct port {
    int box;                        /* its index; -1: no port */
    int output;
    unsigned number;
};

struct canvas {
    struct audio_graph g;           /* node i's box is box[i], link i's cable is cable[i] */
    struct box box[AUDIO_NODES_MAX];
    struct cable cable[AUDIO_LINKS_MAX];
    struct audio_graph_link selected, wanted;
    int has_selected;
    int hover_cable;                /* -1: none */
    uint32_t hover_node;
    enum drag drag;
    int drag_box, grab_x, grab_y;   /* DRAG_BOX: which, and where it was taken */
    struct port drag_port;          /* DRAG_CABLE: where it starts */
    int mouse_x, mouse_y;
};

/* ---- Where things are ---------------------------------------------------- */

static int title_height(void) { return mgf_text_height() + 8; }
static int row_height(void)   { return mgf_text_height() + 4 > 16 ? mgf_text_height() + 4 : 16; }

static void port_place(const struct canvas *c, int box, int output, unsigned number, int *x, int *y)
{
    const struct box *b = &c->box[box];
    *x = output ? b->x + b->w : b->x;
    *y = b->y + title_height() + (int)number * row_height() + row_height() / 2;
}

static int box_of(const struct canvas *c, uint32_t id)
{
    for (uint32_t i = 0; i < c->g.nodes; i++)
        if (c->g.node[i].id == id)
            return (int)i;
    return -1;
}

static int box_at(const struct canvas *c, int x, int y)
{
    for (int i = (int)c->g.nodes - 1; i >= 0; i--) {        /* the last is on top */
        const struct box *b = &c->box[i];
        if (x >= b->x && x < b->x + b->w && y >= b->y && y < b->y + b->h)
            return i;
    }
    return -1;
}

static struct port port_at(const struct canvas *c, int x, int y)
{
    for (int i = (int)c->g.nodes - 1; i >= 0; i--)
        for (int output = 0; output < 2; output++) {
            unsigned n = output ? c->g.node[i].outs : c->g.node[i].ins;
            for (unsigned k = 0; k < n; k++) {
                int px, py;
                port_place(c, i, output, k, &px, &py);
                if (x >= px - PORT_HIT && x <= px + PORT_HIT && y >= py - row_height() / 2 &&
                    y < py + row_height() / 2)
                    return (struct port){ i, output, k };
            }
        }
    return (struct port){ .box = -1 };
}

static void cables_lay(struct canvas *c)
{
    for (uint32_t i = 0; i < c->g.links; i++) {
        const struct audio_graph_link *l = &c->g.link[i];
        int from = box_of(c, l->from), to = box_of(c, l->to), x0, y0, x1, y1;
        if (from < 0 || to < 0) {                           /* cannot be; far outside then */
            cable_shape(&c->cable[i], -1000, -1000, -1000, -1000);
            continue;
        }
        port_place(c, from, 1, l->out, &x0, &y0);
        port_place(c, to, 0, l->in, &x1, &y1);
        cable_shape(&c->cable[i], x0, y0, x1, y1);
    }
}

/* Room for all boxes; inside a scroll area it is as large as the view at
   least. */
static void size_to_fit(MgfWidget *w)
{
    struct canvas *c = mgf_priv(w);
    int right = 0, bottom = 0;
    for (uint32_t i = 0; i < c->g.nodes; i++) {
        if (c->box[i].x + c->box[i].w > right)
            right = c->box[i].x + c->box[i].w;
        if (c->box[i].y + c->box[i].h > bottom)
            bottom = c->box[i].y + c->box[i].h;
    }
    mgf_set_size_hint(w, right + MARGIN, bottom + MARGIN);
}

/* The boxes the user did not move, in columns: whatever hears a node stands
   to the right of it. */
static void arrange(struct canvas *c)
{
    int column[AUDIO_NODES_MAX] = { 0 }, width[AUDIO_NODES_MAX + 1] = { 0 };
    for (uint32_t i = 0; i < c->g.nodes; i++)
        column[i] = c->g.node[i].ins > 0;                   /* sources first */
    /* The graph has no loops: after as many rounds as there are nodes, every
       column is right. */
    for (uint32_t round = 0; round < c->g.nodes; round++)
        for (uint32_t k = 0; k < c->g.links; k++) {
            int from = box_of(c, c->g.link[k].from), to = box_of(c, c->g.link[k].to);
            if (from >= 0 && to >= 0 && column[to] <= column[from] && column[from] + 1 < AUDIO_NODES_MAX)
                column[to] = column[from] + 1;
        }
    for (uint32_t i = 0; i < c->g.nodes; i++) {
        struct box *b = &c->box[i];
        unsigned rows = c->g.node[i].ins > c->g.node[i].outs ? c->g.node[i].ins : c->g.node[i].outs;
        b->w = mgf_text_width(c->g.node[i].name) + 20;
        if (b->w < BOX_MIN)
            b->w = BOX_MIN;
        b->h = title_height() + (int)rows * row_height() + 4;
        if (b->w > width[column[i]])
            width[column[i]] = b->w;
    }
    int x = MARGIN;
    for (int col = 0; col < AUDIO_NODES_MAX; col++) {
        /* A cable that passes this column on its way must not look as if it
           went into a box here: the boxes start below it. */
        int y = MARGIN;
        for (uint32_t k = 0; k < c->g.links; k++) {
            int from = box_of(c, c->g.link[k].from), to = box_of(c, c->g.link[k].to);
            if (from < 0 || to < 0 || column[from] >= col || column[to] <= col)
                continue;
            int below = c->box[from].y + c->box[from].h, end = MARGIN + c->box[to].h;
            below = (below > end ? below : end) + GAP_Y;
            if (below > y)
                y = below;
        }
        for (uint32_t i = 0; i < c->g.nodes; i++) {
            if (column[i] != col)
                continue;
            if (!c->box[i].moved)
                c->box[i].x = x, c->box[i].y = y;
            y += c->box[i].h + GAP_Y;
        }
        if (width[col])
            x += width[col] + GAP_X;
    }
    cables_lay(c);
}

/* ---- Painting ------------------------------------------------------------ */

static void draw_cable(MgfPainter *p, const struct cable *c, int thick, uint32_t color)
{
    for (int i = 0; i + 1 < CABLE_POINTS; i++) {
        int dx = c->x[i + 1] - c->x[i], dy = c->y[i + 1] - c->y[i];
        int ax = dx < 0 ? -dx : dx, ay = dy < 0 ? -dy : dy, steps = ax > ay ? ax : ay;
        for (int s = 0; s <= steps; s++) {
            int x = c->x[i] + (steps ? dx * s / steps : 0), y = c->y[i] + (steps ? dy * s / steps : 0);
            mgf_paint_fill(p, x - thick / 2, y - thick / 2, thick, thick, color);
        }
    }
}

static void draw_port(MgfPainter *p, const struct canvas *c, int box, int output, unsigned number)
{
    int x, y;
    char text[12];
    port_place(c, box, output, number, &x, &y);
    int used = 0;
    for (uint32_t i = 0; i < c->g.links && !used; i++) {
        const struct audio_graph_link *l = &c->g.link[i];
        used = output ? l->from == c->g.node[box].id && l->out == number
                      : l->to == c->g.node[box].id && l->in == number;
    }
    mgf_paint_fill(p, x - PORT / 2, y - PORT / 2, PORT, PORT, mgf_color(used ? MGF_COLOR_PRIMARY : MGF_COLOR_FIELD));
    mgf_paint_frame(p, x - PORT / 2, y - PORT / 2, PORT, PORT, 1, mgf_color(MGF_COLOR_INK));
    snprintf(text, sizeof text, "%u", number);
    int tx = output ? x - PORT - mgf_text_width(text) : x + PORT;
    mgf_paint_text(p, tx, y - mgf_text_height() / 2, text, mgf_color(MGF_COLOR_TEXT));
}

static void paint(MgfWidget *w, MgfPainter *p)
{
    struct canvas *c = mgf_priv(w);
    mgf_paint_fill(p, 0, 0, mgf_paint_width(p), mgf_paint_height(p), mgf_color(MGF_COLOR_BG));

    int chosen = -1;
    for (uint32_t i = 0; i < c->g.links; i++) {
        if (c->has_selected && !memcmp(&c->g.link[i], &c->selected, sizeof c->selected))
            chosen = (int)i;
        else
            draw_cable(p, &c->cable[i], (int)i == c->hover_cable ? 4 : 2, mgf_color(MGF_COLOR_PRIMARY));
    }
    if (chosen >= 0)
        draw_cable(p, &c->cable[chosen], 4, mgf_color(MGF_COLOR_TEXT));

    for (uint32_t i = 0; i < c->g.nodes; i++) {
        const struct box *b = &c->box[i];
        const struct audio_graph_node *n = &c->g.node[i];
        mgf_paint_fill(p, b->x, b->y, b->w, b->h, mgf_color(MGF_COLOR_BG));
        mgf_paint_fill(p, b->x, b->y, b->w, title_height(), mgf_color(MGF_COLOR_STRIP));
        mgf_paint_frame(p, b->x, b->y, b->w, b->h, 1, mgf_color(MGF_COLOR_INK));
        mgf_paint_fill(p, b->x, b->y + title_height(), b->w, 1, mgf_color(MGF_COLOR_INK));
        mgf_paint_text(p, b->x + (b->w - mgf_text_width(n->name)) / 2, b->y + 4, n->name,
                       mgf_color(MGF_COLOR_TEXT));
        for (unsigned k = 0; k < n->ins; k++)
            draw_port(p, c, (int)i, 0, k);
        for (unsigned k = 0; k < n->outs; k++)
            draw_port(p, c, (int)i, 1, k);
    }

    if (c->drag == DRAG_CABLE) {
        struct cable loose;
        int x, y;
        port_place(c, c->drag_port.box, c->drag_port.output, c->drag_port.number, &x, &y);
        if (c->drag_port.output)
            cable_shape(&loose, x, y, c->mouse_x, c->mouse_y);
        else
            cable_shape(&loose, c->mouse_x, c->mouse_y, x, y);
        draw_cable(p, &loose, 2, mgf_color(MGF_COLOR_TEXT));
    }
}

/* ---- The mouse and the keys ---------------------------------------------- */

static void select_cable(MgfWidget *w, int i)
{
    struct canvas *c = mgf_priv(w);
    if (i < 0 ? !c->has_selected
              : c->has_selected && !memcmp(&c->selected, &c->g.link[i], sizeof c->selected))
        return;
    c->has_selected = i >= 0;
    if (i >= 0)
        c->selected = c->g.link[i];
    mgf_update(w);
    mgf_emit(w, MGF_CHANGED);
}

/* The next cable, or the one before, round and round. */
static void select_next(MgfWidget *w, int step)
{
    struct canvas *c = mgf_priv(w);
    int n = (int)c->g.links, at = -1;
    if (!n)
        return;
    for (int i = 0; i < n; i++)
        if (c->has_selected && !memcmp(&c->g.link[i], &c->selected, sizeof c->selected))
            at = i;
    select_cable(w, at < 0 ? (step > 0 ? 0 : n - 1) : (at + step + n) % n);
}

static void hover(MgfWidget *w, int x, int y)
{
    struct canvas *c = mgf_priv(w);
    int box = box_at(c, x, y);
    int cable = box < 0 && port_at(c, x, y).box < 0 ? cable_under(c->cable, (int)c->g.links, x, y) : -1;
    uint32_t node = box < 0 ? 0 : c->g.node[box].id;
    if (cable != c->hover_cable) {
        c->hover_cable = cable;
        mgf_update(w);
    }
    if (node != c->hover_node) {
        c->hover_node = node;
        mgf_emit(w, CANVAS_HOVER);
    }
}

static void press(MgfWidget *w, int x, int y)
{
    struct canvas *c = mgf_priv(w);
    struct port port = port_at(c, x, y);
    int box = box_at(c, x, y);
    if (port.box >= 0) {
        c->drag = DRAG_CABLE;
        c->drag_port = port;
        mgf_update(w);
    } else if (box >= 0) {
        c->drag = DRAG_BOX;
        c->drag_box = box;
        c->grab_x = x - c->box[box].x;
        c->grab_y = y - c->box[box].y;
    } else {
        select_cable(w, cable_under(c->cable, (int)c->g.links, x, y));
    }
}

static void release(MgfWidget *w, int x, int y)
{
    struct canvas *c = mgf_priv(w);
    enum drag was = c->drag;
    c->drag = DRAG_NONE;
    if (was == DRAG_BOX)
        size_to_fit(w);
    if (was != DRAG_CABLE)
        return;
    mgf_update(w);
    struct port a = c->drag_port, b = port_at(c, x, y);
    if (b.box < 0 || a.output == b.output)
        return;
    struct port from = a.output ? a : b, to = a.output ? b : a;
    c->wanted = (struct audio_graph_link){ c->g.node[from.box].id, from.number, c->g.node[to.box].id,
                                           to.number };
    mgf_emit(w, CANVAS_LINK);
}

static int event(MgfWidget *w, const MgfEvent *ev)
{
    struct canvas *c = mgf_priv(w);
    switch (ev->type) {
    case MGF_EV_PRESS:
        c->mouse_x = ev->x, c->mouse_y = ev->y;
        if (ev->button == 1)
            press(w, ev->x, ev->y);
        else if (ev->button == 2 && box_at(c, ev->x, ev->y) < 0)    /* and its menu follows */
            select_cable(w, cable_under(c->cable, (int)c->g.links, ev->x, ev->y));
        return 1;
    case MGF_EV_MOVE:
        c->mouse_x = ev->x, c->mouse_y = ev->y;
        if (c->drag == DRAG_BOX) {
            struct box *b = &c->box[c->drag_box];
            int x = ev->x - c->grab_x, y = ev->y - c->grab_y;
            b->x = x < 0 ? 0 : x;
            b->y = y < 0 ? 0 : y;
            b->moved = 1;
            cables_lay(c);
            mgf_update(w);
        } else if (c->drag == DRAG_CABLE) {
            mgf_update(w);
        } else {
            hover(w, ev->x, ev->y);
        }
        return 1;
    case MGF_EV_RELEASE:
        if (ev->button == 1)
            release(w, ev->x, ev->y);
        return 1;
    case MGF_EV_LEAVE:
        if (c->drag == DRAG_NONE)
            hover(w, -1000, -1000);
        return 1;
    case MGF_EV_KEY:
        if (!ev->pressed || ev->mods)
            return 0;
        if (ev->scancode == 0x01 && c->drag == DRAG_CABLE) {        /* Esc: no cable after all */
            c->drag = DRAG_NONE;
            mgf_update(w);
            return 1;
        }
        if (ev->extended && (ev->scancode == 0x4B || ev->scancode == 0x48)) {   /* Left, Up */
            select_next(w, -1);
            return 1;
        }
        if (ev->extended && (ev->scancode == 0x4D || ev->scancode == 0x50)) {   /* Right, Down */
            select_next(w, 1);
            return 1;
        }
        return 0;
    }
    return 0;
}

static void init(MgfWidget *w)
{
    struct canvas *c = mgf_priv(w);
    c->hover_cable = -1;
    mgf_set_flags(w, MGF_FOCUSABLE, 1);
}

static const MgfClass canvas_class = {
    .name = "canvas",
    .priv_size = sizeof(struct canvas),
    .init = init,
    .paint = paint,
    .event = event,
};

/* ---- For the window ------------------------------------------------------ */

MgfWidget *canvas_new(MgfWidget *parent)
{
    return mgf_widget_new(parent, &canvas_class);
}

void canvas_set_graph(MgfWidget *w, const struct audio_graph *g, int keep)
{
    struct canvas *c = mgf_priv(w);
    static struct box old[AUDIO_NODES_MAX];
    uint32_t olds = c->g.nodes;
    int same_nodes = olds == g->nodes;

    /* A cable or a box in the hand belongs to a node: find it again. */
    uint32_t held = c->drag == DRAG_CABLE ? c->g.node[c->drag_port.box].id
                  : c->drag == DRAG_BOX ? c->g.node[c->drag_box].id : 0;
    memcpy(old, c->box, sizeof old);
    memset(c->box, 0, sizeof c->box);
    c->g = *g;
    for (uint32_t i = 0; i < c->g.nodes; i++) {
        c->box[i].id = c->g.node[i].id;
        uint32_t k = 0;
        while (k < olds && old[k].id != c->box[i].id)
            k++;
        if (k < olds)
            c->box[i] = old[k];
        else
            same_nodes = 0;
    }
    /* Nothing runs away under the mouse. */
    if (same_nodes && (keep || c->drag != DRAG_NONE))
        cables_lay(c);
    else
        arrange(c);
    if (c->drag != DRAG_NONE) {
        int i = box_of(c, held);
        if (i < 0)
            c->drag = DRAG_NONE;
        else
            c->drag_box = c->drag_port.box = i;
    }
    c->hover_cable = -1;

    int still = 0;
    for (uint32_t i = 0; i < c->g.links; i++)
        still |= c->has_selected && !memcmp(&c->g.link[i], &c->selected, sizeof c->selected);
    if (c->has_selected && !still)
        select_cable(w, -1);
    size_to_fit(w);
    mgf_update(w);
}

int canvas_selected(MgfWidget *w, struct audio_graph_link *l)
{
    struct canvas *c = mgf_priv(w);
    if (c->has_selected)
        *l = c->selected;
    return c->has_selected;
}

struct audio_graph_link canvas_wanted(MgfWidget *w)
{
    return ((struct canvas *)mgf_priv(w))->wanted;
}

uint32_t canvas_hovered(MgfWidget *w)
{
    return ((struct canvas *)mgf_priv(w))->hover_node;
}

void canvas_arrange(MgfWidget *w)
{
    struct canvas *c = mgf_priv(w);
    for (uint32_t i = 0; i < c->g.nodes; i++)
        c->box[i].moved = 0;
    arrange(c);
    size_to_fit(w);
    mgf_update(w);
}

int canvas_port(MgfWidget *w, uint32_t node, int output, unsigned port, int *x, int *y)
{
    struct canvas *c = mgf_priv(w);
    int i = box_of(c, node);
    if (i < 0 || port >= (output ? c->g.node[i].outs : c->g.node[i].ins))
        return -1;
    port_place(c, i, output, port, x, y);
    return 0;
}
