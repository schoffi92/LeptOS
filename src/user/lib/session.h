#pragma once
#include <stdint.h>

/* Who is at the screen: the user and group of the session whose desktop is
   up (the display server knows: WIN_SESSION). 0, or RAT_ENOENT at the
   login screen (or with no display server); *uid and *gid are then
   WIN_NO_SESSION. */
int64_t session_user(uint32_t *uid, uint32_t *gid);
