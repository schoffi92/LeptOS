/*
 * mountd - the mount service.
 *
 * Holds the authoritative mount table (see <rat/mount.h>). It starts with the
 * root filesystem mounted ("/" -> the "fs" server) and lets root add or remove
 * mounts at run time; any process may read the table. mountd keeps names, not
 * pids, and never touches a block device itself -- it is pure policy, consulted
 * by each client's fs library to route requests.
 *
 * A mount whose server has ended stays in the table (the server may come
 * back) but not in the list: every program looks each server up as it
 * starts, and would wait seconds for that one.
 */

#include <rat/mount.h>
#include "rat.h"

static struct mount_entry table[MOUNT_MAX];
static uint32_t ntable;
static enum { NEW, UP, GONE } state[MOUNT_MAX];     /* its server: not up yet, up, was up */
static uint32_t generation = 1;         /* bumped on every successful change */

static struct mount_request request;
static struct mount_reply reply;

/* A mount point must be an absolute path that fits an entry. */
static int valid_point(const char *at)
{
    size_t n = strlen(at);
    return at[0] == '/' && n > 0 && n < MOUNT_POINT_MAX;
}

static int valid_name(const char *name)
{
    size_t n = strlen(name);
    return n > 0 && n < MOUNT_NAME_MAX;
}

/* The entry with this exact mount point, or -1. */
static int find_point(const char *at)
{
    for (uint32_t i = 0; i < ntable; i++)
        if (strcmp(table[i].at, at) == 0)
            return (int)i;
    return -1;
}

static int64_t do_add(const struct mount_entry *e)
{
    if (!valid_point(e->at) || !valid_name(e->server))
        return RAT_EINVAL;
    int i = find_point(e->at);          /* re-mounting a point replaces it */
    if (i < 0) {
        if (ntable >= MOUNT_MAX)
            return RAT_ENOSPC;
        i = (int)ntable++;
    }
    table[i] = *e;
    state[i] = NEW;
    generation++;
    return 0;
}

static int64_t do_remove(const char *at)
{
    if (strcmp(at, "/") == 0)           /* the root is never unmounted */
        return RAT_EINVAL;
    int i = find_point(at);
    if (i < 0)
        return RAT_ENOENT;
    table[i] = table[--ntable];         /* order does not matter: swap with last */
    state[i] = state[ntable];
    generation++;
    return 0;
}

/* Is entry i's server gone? One that is not up yet (at boot) is not. */
static int gone(uint32_t i)
{
    int up = sys_lookup(table[i].server) >= 0;
    if (up ? state[i] == GONE : state[i] == UP)
        generation++;                   /* others have to hear of it too */
    if (up)
        state[i] = UP;
    else if (state[i] == UP)
        state[i] = GONE;
    return state[i] == GONE;
}

static uint64_t handle(uint64_t len, uint32_t uid)
{
    memset(&reply, 0, MOUNT_REPLY_SIZE(reply.count > MOUNT_MAX_OLD ? reply.count : MOUNT_MAX_OLD));
    if (len < sizeof(struct mount_request)) {
        reply.status = RAT_EINVAL;
        return MOUNT_REPLY_SIZE(MOUNT_MAX_OLD);
    }
    switch (request.op) {
    case MOUNT_LIST:
        for (uint32_t i = 0; i < ntable; i++)
            if (i == 0 || !gone(i))     /* (0 is the root) */
                reply.table[reply.count++] = table[i];
        reply.status = (int64_t)reply.count;
        break;
    case MOUNT_ADD:
        reply.status = (uid == 0) ? do_add(&request.entry) : RAT_EPERM;
        break;
    case MOUNT_REMOVE:
        reply.status = (uid == 0) ? do_remove(request.entry.at) : RAT_EPERM;
        break;
    case MOUNT_GEN:
        reply.status = (int64_t)generation;
        break;
    default:
        reply.status = RAT_EINVAL;
    }
    reply.generation = generation;
    return MOUNT_REPLY_SIZE(reply.count > MOUNT_MAX_OLD ? reply.count : MOUNT_MAX_OLD);
}

int main(uint64_t arg0, uint64_t arg1)
{
    (void)arg0;
    (void)arg1;

    /* Bootstrap the system mounts: the root disk, devfs and procfs. These
       exist before init runs, so they are here rather than in /etc/fstab. */
    memcpy(table[0].at, "/", 2);
    memcpy(table[0].server, "fs", 3);
    memcpy(table[1].at, "/dev", 5);
    memcpy(table[1].server, "devfs", 6);
    memcpy(table[2].at, "/proc", 6);
    memcpy(table[2].server, "procfs", 7);
    ntable = 3;

    if (sys_register("mountd") < 0) {
        print("mountd: cannot register the name 'mountd'\n");
        return 1;
    }
    rat_printf("mountd: serving %u mount(s); %s -> %s, %s -> %s, %s -> %s\n",
               ntable, table[0].at, table[0].server, table[1].at, table[1].server,
               table[2].at, table[2].server);

    for (;;) {
        uint64_t len;
        uint32_t uid, gid;
        int64_t client = sys_accept_cred(&request, sizeof(request), &len, 0, &uid, &gid);
        if (client < 0)
            continue;
        uint64_t out = handle(len, uid);
        sys_reply((uint64_t)client, &reply, out);
    }
}
