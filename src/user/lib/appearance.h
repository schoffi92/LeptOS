#pragma once

/*
 * Read and write ~/.config/appearance, the per-user desktop look.
 *
 * Free of malloc and libm, so native programs (the desktop, the terminal)
 * and POSIX ones (the Appearance app) can all link it. Paths are passed in
 * whole: the caller resolves ~ from the user's home, because a native
 * program has no getpwuid.
 */

#include <stddef.h>
#include <rat/appearance.h>

/* Fill `a` with the built-in dark look (never fails). */
void appearance_defaults(struct appearance *a);

/* The desktop registers this name. After saving the settings, Appearance
   sends it a message of type APPEARANCE_MSG_CHANGED, and the desktop reads
   them again and pushes them to the display: the new look shows at once. */
#define APPEARANCE_DESKTOP_NAME "@desktop"   /* "@": a user's, not root's */
#define APPEARANCE_MSG_CHANGED  0x6B6F6F6Cu     /* "look" */

/* Choose the theme by codename ("light", "retro", ...): sets theme_name and
   the old number with it. A codename that is not [a-z0-9_-] (at most 31) is
   ignored. Returns 1 if it was taken. */
int appearance_set_theme(struct appearance *a, const char *codename, size_t len);

/* Start from the defaults, then apply whatever keys `path` sets. Returns 0
   if the file was read (even partly), or a negative RAT_E* if it could not
   be opened -- in which case `a` still holds the defaults, ready to use. */
int appearance_load(const char *path, struct appearance *a);

/* Write `a` to `path` as key=value lines, creating or replacing it. The
   parent directory must already exist. Returns 0 or a negative RAT_E*. */
int appearance_save(const char *path, const struct appearance *a);
