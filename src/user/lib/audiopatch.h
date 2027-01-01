#pragma once

/*
 * The user's sound links, remembered: the patch window (apps/patchbay)
 * writes what the user linked by hand, and the tray links it again when the
 * programs come back (docs/sound.md, "The patch window").
 *
 * Nodes have new numbers each time, so the file has names. One link a line,
 * output's node and port, input's node and port, ports from 0 as soundctl has
 * them; a node's name cannot have a ':'. The card is "@card", whatever its driver is called:
 *
 *     link=Programs:0:My Effect:0
 *     link=My Effect:0:@card:0
 *
 * What is remembered is an input: "this one hears these". Files are the
 * callers' business; this one only knows text and graphs, and is tested on
 * the build machine (make audiopatch-check).
 */

#include <stddef.h>
#include <stdint.h>
#include <rat/audio.h>

#define AUDIO_PATCH_FILE "soundlinks"   /* in $LOCALAPPDATA, or ~/.config */
#define AUDIO_PATCH_TEXT 8192           /* room for the longest file's text */
#define AUDIO_PATCH_CARD "@card"

struct audio_patch_link {
    char     from[AUDIO_NAME_MAX], to[AUDIO_NAME_MAX];
    uint32_t out, in;                   /* from 0 */
};

struct audio_patch {
    uint32_t count;
    struct audio_patch_link link[AUDIO_LINKS_MAX];
};

/* The file's text into p. Lines that make no sense are left out. */
void audio_patch_read(struct audio_patch *p, const char *text, size_t length);

/* p as the file's text, ended with a 0; its length (without it). `size`
   should be AUDIO_PATCH_TEXT; what does not fit is left out, whole lines. */
size_t audio_patch_write(const struct audio_patch *p, char *text, size_t size);

/* The user changed what input `in` of node `to` hears: remember what it hears
   now, in g. Links from programs that are not running stay remembered. An
   input of a node without outputs (a recorder: it says itself what it hears,
   each time) is not. 1: p has changed. */
int audio_patch_remember(struct audio_patch *p, const struct audio_graph *g, uint32_t to, uint32_t in);

/* What to do now that nodes have come. known: the numbers of the nodes that
   were there before; the others are new. The remembered links with a new
   node at one end go to add[]. If they lead to an input that also hears
   Programs or the microphone, and that is not remembered, that link goes
   to cut[]: else the sound would be heard both raw and through the effect.
   Links the programs made themselves are never cut. Both arrays have room
   for AUDIO_LINKS_MAX. */
void audio_patch_plan(const struct audio_patch *p, const struct audio_graph *g,
                      const uint32_t *known, uint32_t known_count,
                      struct audio_graph_link *add, uint32_t *adds,
                      struct audio_graph_link *cut, uint32_t *cuts);
