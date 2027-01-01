/*
 * audiorule.c - who may link what (see audiorule.h).
 */
#include "audiorule.h"

/* A node a member may use: their own, or the system's. */
static int may_use(uint32_t uid, uint32_t owner)
{
    return owner == uid || owner == AUDIO_RULE_SYSTEM;
}

/*
 * A link carries sound from one node to another. Whoever makes it can listen
 * to the first node and play into the second. So:
 *
 *   1. Root may link anything.
 *   2. Somebody who is not in the group audio may link nothing.
 *   3. A member may use their own nodes and the system's ("Programs", the
 *      card), in any combination. A node of another user's is not theirs to
 *      listen to, nor to play into: both ends must be allowed.
 *
 *   uid                    who asks
 *   member                 1: in the group audio
 *   from_owner, to_owner   whose nodes: a uid, or AUDIO_RULE_SYSTEM
 *
 * Careful: root's own nodes belong to root, not to the system.
 */
int audio_may_link(uint32_t uid, int member, uint32_t from_owner, uint32_t to_owner)
{
    if (uid == AUDIO_RULE_ROOT)
        return 1;
    if (!member)
        return 0;
    return may_use(uid, from_owner) && may_use(uid, to_owner);
}
