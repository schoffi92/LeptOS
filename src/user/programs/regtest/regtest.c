/*
 * regtest - a boot self-test for the registry (regd) and its bring-up.
 *
 * It waits for "regd" to appear -- which, by regd's design, means every
 * installed pack is already mounted -- then checks the registry lists Doom and
 * that /apps/doom (brought up from the registry, not from a hardcoded mount) is
 * readable. This proves the data-driven path: a line in the registry file
 * becomes a running packfs mounted at /apps/<name>.
 */

#include <rat/reg.h>
#include "rat.h"
#include "fs.h"

int main(uint64_t arg0, uint64_t arg1)
{
    (void)arg0;
    (void)arg1;

    int64_t regd = -1;
    for (int i = 0; i < 300 && regd < 0; i++) {
        regd = sys_lookup("regd");
        if (regd < 0)
            sys_sleep(10);
    }
    if (regd < 0) {
        print("regtest: regd not found\n");
        return 1;
    }

    struct reg_request rq;
    struct reg_reply rp;
    int found = 0;
    uint32_t count = 0;
    for (uint32_t i = 0;; i++) {
        memset(&rq, 0, sizeof(rq));
        rq.op = REG_LIST;
        rq.index = i;
        if (sys_call((uint64_t)regd, &rq, sizeof(rq), &rp, sizeof(rp)) < 0 || rp.status < 0)
            break;
        count = rp.count;
        if (strcmp(rp.entry.name, "doom") == 0)
            found = 1;
    }

    struct fs_stat st;
    int64_t m = -1;
    for (int i = 0; i < 300 && m < 0; i++) {
        m = fs_open("/apps/doom/manifest.json", FS_READ_ACCESS, 0, &st);
        if (m < 0)
            sys_sleep(10);
    }
    int readable = m >= 0;
    if (m >= 0)
        fs_close((uint32_t)m);

    if (!found || !readable) {
        rat_printf("regtest: FAILED (doom in registry=%d, /apps/doom readable=%d)\n",
                   found, readable);
        return 2;
    }
    rat_printf("regtest: registry has %u pack(s); doom brought up and mounted at /apps/doom\n",
               count);
    return 0;
}
