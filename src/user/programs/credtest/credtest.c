/*
 * credtest - checks process identities (uid/gid) with two processes.
 *
 * arg0 = 1: the server. Registers as "credtest", answers two calls with
 *           the uid and gid the kernel reported for the caller.
 * arg0 = 2: the client. Calls as root; drops to user 1000, group 100; must
 *           then fail to become root again; calls again, this time with a
 *           request that *claims* to be root. The server must report what
 *           the kernel says (1000), not what the request says.
 *
 * The kernel log: root may read it; user 1000 (group 100) may not, nor
 * subscribe to it; the server, after the calls, becomes user 1001 in the
 * group "log" and may read it again.
 */

#include "rat.h"

struct claim {
    uint32_t uid, gid;          /* what the client says it is (ignored) */
};

struct seen {
    uint32_t uid, gid;          /* what the kernel says the client is */
};

static int server(void)
{
    if (sys_register("credtest") < 0)
        return 1;
    for (int i = 0; i < 2; i++) {
        struct claim c;
        uint64_t len;
        uint32_t uid, gid;
        int64_t client = sys_accept_cred(&c, sizeof(c), &len, 0, &uid, &gid);
        if (client < 0)
            return 2;
        rat_printf("call from pid %ld: the kernel says uid %u gid %u (the request claims %u)\n",
                   client, uid, gid, c.uid);
        struct seen s = { uid, gid };
        sys_reply((uint64_t)client, &s, sizeof(s));
    }

    /* Not root, but in the group "log". */
    char buf[64];
    struct rat_klog_read rq = { .buffer = (uint64_t)buf, .length = sizeof(buf) };
    if (sys_setcred(1001, RAT_LOG_GID) != 0 || sys_klog_read(&rq) < 0) {
        print("FAILED: group log could not read the kernel log\n");
        return 3;
    }
    print("kernel log: readable by user 1001 in the group log\n");
    return 0;
}

static int fail(const char *what)
{
    rat_printf("FAILED: %s\n", what);
    return 1;
}

static int client(void)
{
    int64_t srv = sys_lookup("credtest");
    for (int tries = 0; srv < 0 && tries < 100; tries++) {
        sys_sleep(10);
        srv = sys_lookup("credtest");
    }
    if (srv < 0)
        return fail("no credtest server");

    uint32_t uid, gid;
    sys_getcred(&uid, &gid);
    if (uid != 0 || gid != 0)
        return fail("a boot program should start as root");

    char buf[64];
    struct rat_klog_read rq = { .buffer = (uint64_t)buf, .length = sizeof(buf) };
    if (sys_klog_read(&rq) < 0)
        return fail("root could not read the kernel log");

    struct claim c = { 0, 0 };
    struct seen s;
    if (sys_call((uint64_t)srv, &c, sizeof(c), &s, sizeof(s)) != sizeof(s) || s.uid != 0)
        return fail("the server should see root");

    if (sys_setcred(1000, 100) != 0)
        return fail("root could not become user 1000");
    sys_getcred(&uid, &gid);
    if (uid != 1000 || gid != 100)
        return fail("getcred after setcred");
    if (sys_setcred(0, 0) != RAT_EPERM)
        return fail("user 1000 became root again");
    if (sys_setcred(1000, 0) != RAT_EPERM)
        return fail("user 1000 changed its group");

    c = (struct claim){ 0, 0 };            /* a lie */
    if (sys_call((uint64_t)srv, &c, sizeof(c), &s, sizeof(s)) != sizeof(s))
        return fail("second call");
    if (s.uid != 1000 || s.gid != 100)
        return fail("the server believed the request instead of the kernel");

    rq = (struct rat_klog_read){ .buffer = (uint64_t)buf, .length = sizeof(buf) };
    if (sys_klog_read(&rq) != RAT_EPERM)
        return fail("user 1000 read the kernel log");
    if (sys_klog_subscribe() != RAT_EPERM)
        return fail("user 1000 subscribed to the kernel log");

    print("identities: root at boot, root -> 1000 allowed, back to root refused, "
          "servers see the kernel's answer; kernel log refused to user 1000\n");
    return 0;
}

int main(uint64_t role, uint64_t arg1)
{
    (void)arg1;
    return role == 1 ? server() : client();
}
