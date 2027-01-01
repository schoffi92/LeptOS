/*
 * tl_internal.h - libtextlayout's own (textlayout.h is its interface).
 *
 *   fonts.c   families and what stands in for them
 *   breaks.c  where a line may be broken (UAX #14)
 *   hyphen.c  where a word may be divided (Liang's patterns)
 *   layout.c  the text, its lines, drawing, hit testing
 */
#pragma once

#include "textlayout.h"

#define TL_PRIVATE __attribute__((visibility("hidden")))

/* The character at p (p < end); its length in *n. Bad bytes: U+FFFD. */
TL_PRIVATE uint32_t tl_decode(const char *p, const char *end, int *n);
/* A font of the collection that has the character, or NULL. */
TL_PRIVATE L2dFont *tl_fonts_fallback(TlFonts *f, uint32_t ch, int bold, int italic, int *fake);
/* tl_breaks for decoded characters. */
TL_PRIVATE void tl_break_classes(const uint32_t *ch, size_t n, uint8_t *out);
/* A mark drawn on the character before it. */
TL_PRIVATE int tl_is_mark(uint32_t ch);
