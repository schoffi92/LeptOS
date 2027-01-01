#pragma once

/*
 * keymap.h - keyboard layouts: which character a key types.
 *
 * The PS/2 driver reports where a key is (its scancode), with a US guess at
 * the character. The display server translates each key again with the
 * session's layout before it reaches a window, so every program gets the
 * letter printed on the user's keyboard in input_key.ch.
 *
 * A layout has four levels per key: plain, Shift, AltGr (the right Alt) and
 * AltGr+Shift. Caps Lock acts as Shift on keys whose Shift character is the
 * capital of the plain one. A dead key (the German ^ and the accents, the
 * French ^ and the diaeresis) types nothing by itself and puts its accent
 * on the next letter: ^ then e is an e with a circumflex; ^ then Space is
 * a ^ on its own.
 */
#include <stdint.h>
#include <rat/input.h>

#define KEYMAP_NAME_MAX 8               /* "hu", "de"... with the NUL */
#define KEYMAP_KEYS 0x59                /* scancodes 0x00..0x58 */

struct keymap {
    const char *name;                   /* "hu": what settings files keep */
    const char *title;                  /* "Hungarian": what a dialog shows */
    int altgr;                          /* has AltGr characters */
    uint32_t key[KEYMAP_KEYS][4];       /* levels: plain, Shift, AltGr, AltGr+Shift;
                                           KEYMAP_DEAD | accent for a dead key */
};
#define KEYMAP_DEAD 0x80000000u

/* What a dead key left pending: carry one per keyboard between calls. */
struct keymap_state {
    uint32_t dead;                      /* the accent waiting for its letter, or 0 */
};

/* The layouts there are, in the order a dialog lists them. */
int keymap_count(void);
const struct keymap *keymap_at(int i);

/* The layout called `name`, or NULL. The default is "us". */
const struct keymap *keymap_find(const char *name);
const struct keymap *keymap_default(void);

/* The character key k types on layout m (0 for none: a release, a
   modifier, an arrow, a dead key). The key's own modifiers say Shift,
   AltGr and Caps Lock; st keeps a dead key's accent until the next key. */
uint32_t keymap_translate(const struct keymap *m, struct keymap_state *st,
                          const struct input_key *k);
