#pragma once
#include <stdint.h>

/*
 * Who may link which nodes of the audio graph: the one place that decides
 * it (audiod asks here for every link and unlink).
 *
 * This file knows nothing about audiod or LeptOS: tools/audiorule-check
 * tests it on the build machine (make audiorule-check).
 */

#define AUDIO_RULE_ROOT   0             /* root's uid */
#define AUDIO_RULE_SYSTEM 0xFFFFFFFF    /* the owner of audiod's own nodes */

/* May the user `uid` make or take away a link from a node of `from_owner`'s
   to one of `to_owner`'s? 1 or 0. member: `uid` is in the group audio. */
int audio_may_link(uint32_t uid, int member, uint32_t from_owner, uint32_t to_owner);
