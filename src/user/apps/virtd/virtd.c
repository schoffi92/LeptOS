/*
 * virtd - who may have a virtual machine, and how large (root service).
 *
 * The kernel lets a process make a guest only after root granted it one
 * (RAT_HVM_GRANT): it knows a process's user, but not the groups in
 * /etc/group. virtd does, and the kernel tells it who calls. So a program
 * asks here first (rat/virt.h): a member of the group virt gets the grant,
 * with the memory limits of /etc/virt.conf. Anyone else is refused, root
 * too unless it is a member.
 *
 * Both files are read at every request: a change needs no restart.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <rat/hvm.h>
#include <rat/virt.h>

#include "rat.h"
#include "users.h"

#define CONF "/etc/virt.conf"

/* "1/3" or "25%" of total bytes; 0 if it is neither. */
static uint64_t share(const char *text, uint64_t total)
{
    char *end;
    if (*text < '0' || *text > '9')
        return 0;
    unsigned long part = strtoul(text, &end, 10), whole = 100;
    if (*end == '/' && end[1] >= '0' && end[1] <= '9')
        whole = strtoul(end + 1, &end, 10);
    else if (*end == '%')
        end++;
    else
        return 0;
    end += strspn(end, " \t\r\n");
    if (*end || !part || part > whole || whole > 1000)
        return 0;
    return total / whole * part;
}

static void read_limits(uint64_t total, struct rat_hvm_grant *g)
{
    g->guest_max = total / 3;
    g->all_max = total / 2;
    FILE *f = fopen(CONF, "r");
    if (!f)
        return;                         /* no file: the defaults */
    char line[256];
    while (fgets(line, sizeof line, f)) {
        char *s = line + strspn(line, " \t");
        uint64_t *to = !strncmp(s, "guest_memory=", 13) ? &g->guest_max
                     : !strncmp(s, "all_guests=", 11) ? &g->all_max : NULL;
        if (!to)
            continue;
        uint64_t bytes = share(strchr(s, '=') + 1, total);
        if (bytes)
            *to = bytes;
        else
            printf("virtd: %s: not a share of the memory (1/3, 25%%): %s", CONF, s);
    }
    fclose(f);
}

static int member(uint32_t uid)
{
    static struct users_entry all[64];
    int n = users_list(all, 64);
    for (int i = 0; i < n; i++)
        if (all[i].uid == uid)
            return users_member(VIRT_GROUP, all[i].name);
    return 0;
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (sys_register(VIRTD_NAME) < 0) {
        printf("virtd: cannot register\n");
        return 1;
    }
    printf("virtd ready (guests for the group %s)\n", VIRT_GROUP);

    for (;;) {
        struct virtd_request req;
        uint64_t len;
        uint32_t uid, gid;
        int64_t client = sys_accept_cred(&req, sizeof req, &len, 0, &uid, &gid);
        if (client < 0)
            continue;
        struct virtd_reply rp = { .status = 0 };
        struct rat_procstat ps = { .max = 0 };
        struct rat_hvm_grant g = { .pid = (uint64_t)client };
        if (len < sizeof req || req.op != VIRTD_ASK) {
            rp.status = RAT_EINVAL;
        } else if (!member(uid)) {
            printf("virtd: refused uid %u (not in the group %s)\n", uid, VIRT_GROUP);
            rp.status = RAT_EPERM;
        } else if (sys_procstat(&ps) < 0) {
            rp.status = RAT_EIO;
        } else {
            read_limits(ps.mem_total_kib * 1024, &g);
            rp.status = (int32_t)sys_hvm(RAT_HVM_GRANT, (uint64_t)&g, 0);
            rp.guest_max = g.guest_max;
        }
        sys_reply((uint64_t)client, &rp, sizeof rp);
    }
}
