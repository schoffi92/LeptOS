#pragma once

/*
 * The patch window's picture: a box for every node of the audio graph, inputs
 * on its left and outputs on its right, and a cable for every link. The
 * widget shows a graph and says what the user wants; it changes no links
 * itself.
 *
 *   MGF_CHANGED     another cable is selected (or none)
 *   CANVAS_LINK     a cable was drawn from an output to an input:
 *                   canvas_wanted says which
 *   CANVAS_HOVER    the mouse came over another box, or left it
 */

#include <rat/audio.h>
#include "mgf.h"

#define CANVAS_LINK  (MGF_SIGNAL_USER + 1)
#define CANVAS_HOVER (MGF_SIGNAL_USER + 2)

MgfWidget *canvas_new(MgfWidget *parent);

/* Show this graph (it is copied). keep: boxes that are there stay where they
   are (the user changed a link just now); else only those the user moved do. */
void canvas_set_graph(MgfWidget *w, const struct audio_graph *g, int keep);

/* The selected link; 0: none is. */
int canvas_selected(MgfWidget *w, struct audio_graph_link *l);

/* The link the user drew (in a CANVAS_LINK handler). */
struct audio_graph_link canvas_wanted(MgfWidget *w);

/* The number of the node under the mouse, or 0. */
uint32_t canvas_hovered(MgfWidget *w);

/* All boxes back in order, those the user moved as well. */
void canvas_arrange(MgfWidget *w);

/* Where a port is, in the widget's coordinates (for tests). 0, or -1. */
int canvas_port(MgfWidget *w, uint32_t node, int output, unsigned port, int *x, int *y);
