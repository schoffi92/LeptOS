/*
 * mb.h - included ahead of awk's sources (app.mk): text is UTF-8.
 *
 * awk takes strings as UTF-8 when the locale has multibyte characters.
 * LeptOS's C library has the "C" locale only (docs/localization.md), but
 * its text is UTF-8 everywhere: 4 is the longest character.
 */

#include <stdlib.h>

#undef MB_CUR_MAX
#define MB_CUR_MAX 4
