/*
 * powerd: reboot/shutdown for programs that are not root.
 *
 * The kernel's SYS_POWER is root only, because bringing the machine down is
 * irreversible and affects everyone. The desktop runs as an ordinary user, so
 * it cannot call it. powerd is started as root at boot and registered as
 * "powerd"; it brings the machine down on request, but only for a caller it
 * trusts: root, or a user in the group "wheel" (the same rule sudo uses). The
 * kernel tells us the caller's uid, so the caller cannot lie about who it is.
 *
 * On an authorized request the machine goes down, so a reply is seen only when
 * the request is refused (or the hardware would not obey).
 *
 * The computer's power button turns it off too, whoever is logged in, or
 * nobody: powerd asks the kernel for a press twice a second.
 */

#include <rat/abi.h>
#include <rat/power.h>
#include <rat/usb.h>

#include "rat.h"
#include "fs.h"

#define FILE_MAX 4096
#define BUTTON_MS 500           /* how often the power button is looked at */
static char file_buf[FILE_MAX + 1];

/* A whole (small) file, 0-terminated, into file_buf; its length or an error. */
static int64_t read_file(const char *path)
{
    struct fs_stat st;
    int64_t h = fs_open(path, FS_READ_ACCESS, 0, &st);
    if (h < 0)
        return h;
    int64_t n = st.size < FILE_MAX ? fs_read((uint32_t)h, 0, file_buf, st.size) : RAT_ENOSPC;
    fs_close((uint32_t)h);
    if (n < 0)
        return n;
    file_buf[n] = '\0';
    return n;
}

/* Field `index` (0-based, ':'-separated) of `line`, into out; 0 if absent. */
static int field(const char *line, int index, char *out, size_t size)
{
    for (; index > 0; index--) {
        while (*line && *line != ':' && *line != '\n')
            line++;
        if (*line != ':')
            return 0;
        line++;
    }
    size_t n = 0;
    while (line[n] && line[n] != ':' && line[n] != '\n' && n + 1 < size) {
        out[n] = line[n];
        n++;
    }
    out[n] = '\0';
    return 1;
}

static const char *next_line(const char *p)
{
    while (*p && *p != '\n')
        p++;
    return *p ? p + 1 : (const char *)0;
}

static uint64_t to_number(const char *s, int *ok)
{
    uint64_t v = 0;
    *ok = *s != '\0';
    for (; *s; s++) {
        if (*s < '0' || *s > '9')
            *ok = 0;
        else
            v = v * 10 + (uint64_t)(*s - '0');
    }
    return v;
}

/* The name of user `uid` (from /etc/passwd) into name; 0 if unknown. */
static int user_name(uint32_t uid, char name[32])
{
    if (read_file("/etc/passwd") < 0)
        return 0;
    for (const char *l = file_buf; l; l = next_line(l)) {
        char id[16];
        int ok;
        if (field(l, 2, id, sizeof(id)) && to_number(id, &ok) == uid && ok &&
            field(l, 0, name, 32) && name[0])
            return 1;
    }
    return 0;
}

/* Is `user` a member of `group` in /etc/group? */
static int in_group(const char *group, const char *user)
{
    if (read_file("/etc/group") < 0)
        return 0;
    for (const char *l = file_buf; l; l = next_line(l)) {
        char name[32], members[256];
        if (!field(l, 0, name, sizeof(name)) || strcmp(name, group) != 0 ||
            !field(l, 3, members, sizeof(members)))
            continue;
        for (char *m = members; *m;) {
            char *end = m;
            while (*end && *end != ',')
                end++;
            char saved = *end;
            *end = '\0';
            if (!strcmp(m, user))
                return 1;
            m = saved ? end + 1 : end;
        }
        return 0;                   /* found the group; user was not in it */
    }
    return 0;
}

/* May this uid power the machine down? Root always; others only via wheel. */
static int may_power(uint32_t uid)
{
    if (uid == RAT_ROOT_UID)
        return 1;
    char name[32];
    if (!user_name(uid, name))
        return 0;
    return in_group("wheel", name);
}

/* Bring the machine down; USB disks write out their caches first. */
static int64_t go_down(uint64_t action)
{
    int64_t usb = sys_lookup("usb");
    if (usb >= 0) {
        struct usb_request rq = { .op = USB_SYNC };
        struct block_reply rp = { .status = 0 };
        if (sys_call((uint64_t)usb, &rq, sizeof rq, &rp, sizeof rp) >= 0 && rp.status < 0)
            print("powerd: a USB disk did not write out its cache\n");
    }
    return sys_power(action);
}

int main(void)
{
    if (sys_register(POWERD_NAME) < 0) {
        print("powerd: cannot register\n");
        return 1;
    }
    print("powerd ready (root and wheel may reboot or shut down)\n");
    /* The simulator and some machines have no button: never look again. */
    int button = sys_power(RAT_POWER_BUTTON) >= 0;

    for (;;) {
        struct powerd_request req;
        uint64_t len;
        uint32_t uid, gid;
        int64_t client = sys_accept_timeout(&req, sizeof req, &len, 0, &uid, &gid, button ? BUTTON_MS : 0);
        if (button && sys_power(RAT_POWER_BUTTON) == 1) {
            print("powerd: the power button was pressed: shutting down\n");
            go_down(RAT_POWER_OFF);
        }
        if (client < 0)
            continue;

        struct powerd_reply rp = { .status = 0 };
        if (len < sizeof req || (req.op != RAT_POWER_REBOOT && req.op != RAT_POWER_OFF)) {
            rp.status = RAT_EINVAL;
        } else if (!may_power(uid)) {
            rat_printf("powerd: refused uid %u (not root or wheel)\n", uid);
            rp.status = RAT_EPERM;
        }

        if (rp.status != 0) {
            sys_reply((uint64_t)client, &rp, sizeof rp);
            continue;
        }

        /* Authorized. Answer first so the caller's call returns cleanly, then
           bring the machine down -- sys_power does not return on success. */
        rat_printf("powerd: uid %u requested %s\n", uid,
                   req.op == RAT_POWER_REBOOT ? "reboot" : "shutdown");
        sys_reply((uint64_t)client, &rp, sizeof rp);
        go_down(req.op);
    }
}
