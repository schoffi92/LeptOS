/* lib/session.c - who is at the screen (see session.h). */

#include "rat.h"
#include "session.h"
#include <rat/window.h>

int64_t session_user(uint32_t *uid, uint32_t *gid)
{
    *uid = *gid = WIN_NO_SESSION;
    int64_t display = sys_lookup("display");
    if (display < 0)
        return RAT_ENOENT;
    struct win_session_request rq = { .op = WIN_SESSION };
    struct win_session_reply rp;
    int64_t n = sys_call((uint64_t)display, &rq, sizeof rq, &rp, sizeof rp);
    if (n < (int64_t)sizeof rp || rp.status < 0)
        return RAT_ENOENT;
    *uid = rp.uid;
    *gid = rp.gid;
    return rp.uid == WIN_NO_SESSION ? RAT_ENOENT : 0;
}
