/*
 * usbstor - USB storage units as block devices.
 *
 *   usbstor                      the service (/kernel/launch.list)
 *   usbstor serve UNIT ID NAME   one unit as block device NAME (the
 *                                service starts these)
 *
 * xhcid talks to USB sticks, disks and card readers and keeps a table of
 * their units (rat/usb.h). A block request carries no device id, so one
 * process serves one name: the service watches the table (USB_WATCH waits
 * until it changes) and, for each unit that comes, starts a child of its
 * own program that registers "usb0", "usb1"... (the lowest number free)
 * and passes each block request on to xhcid with the unit's number. Then
 * it starts a diskpart for each partition on it: "usb0p1", "usb0p2".
 *
 * A CD or DVD drive is "cd4".."cd7" instead (rat/usb.h), with no
 * partitions: a disc is one filesystem (and a hybrid ISO's MBR is not to
 * be split). A drive stays while discs come and go: when xhcid counts a
 * change of medium, its child is ended and started anew (as satacd does),
 * so the filesystem of the old disc ends with it, and the new one is
 * mounted.
 *
 * Then it mounts what is on it: `disks automount usbN` (lib/disks) starts
 * the filesystem servers, FAT owned by whoever is at the screen, and tells
 * the desktop, which offers to open it.
 *
 * A unit that goes (unplugged) or is ejected: its child is ended, and its
 * diskparts end with it (they watch their disk), and so do the filesystem
 * servers on them (they watch their device): their mounts go.
 *
 * The service is "usbstor" (rat/usb.h): it ejects for the user at the
 * screen (USBSTOR_EJECT runs `disks eject` as root), so Files and the
 * Disks window need no password for a stick. A child of its own watches
 * xhcid's table (USB_WATCH waits) and tells it when it changes.
 *
 * The child: only root may read, write or claim (block_refused, as every
 * block driver); claims (BLOCK_CLAIM, rat/block.h) are kept here, as
 * diskpart keeps them. When xhcid says the unit is gone (RAT_ENOENT), the
 * child ends.
 */

#include "rat.h"
#include "fs.h"
#include <rat/block.h>
#include <rat/usb.h>
#include "parttable/parttable.h"
#include "session.h"

/* ---- the child: one unit as a block device ---- */

static int64_t usb;                 /* xhcid */
static uint64_t owner;              /* the process that claimed the device; 0: none */
static uint8_t call_buf[sizeof(struct usb_request) + BLOCK_SCSI_CALL_MAX];
static uint8_t reply_buf[BLOCK_SCSI_REPLY_MAX];

static uint32_t number(const char *s)
{
    uint32_t n = 0;
    while (*s >= '0' && *s <= '9')
        n = n * 10 + (uint32_t)(*s++ - '0');
    return n;
}

static int serve(uint32_t unit, uint32_t id, const char *name)
{
    if (sys_register(name) < 0) {
        rat_printf("usbstor: cannot register the name '%s'\n", name);
        return 1;
    }
    struct usb_request *head = (struct usb_request *)call_buf;
    uint8_t *request = call_buf + sizeof *head;
    struct block_request *rq = (struct block_request *)request;
    for (;;) {
        uint64_t len;
        uint32_t uid, gid;
        int64_t client = sys_accept_cred(request, sizeof call_buf - sizeof *head, &len, 1,
                                         &uid, &gid);
        if (client == RAT_EMSG) {
            struct rat_message msg;
            uint64_t pid;
            if (sys_receive(&msg) >= 0 && msg.sender == RAT_KERNEL_PID &&
                msg.type == RAT_MSG_EXITED) {
                memcpy(&pid, msg.data, sizeof pid);
                if (pid == owner)
                    owner = 0;
            }
            continue;
        }
        if (client < 0)
            continue;
        struct block_reply *rp = (struct block_reply *)reply_buf;
        memset(rp, 0, sizeof *rp);
        uint64_t out = sizeof *rp;
        if (block_refused(uid, request, len)) {
            rp->status = RAT_EPERM;
        } else if (len < sizeof *rq) {
            rp->status = RAT_EINVAL;
        } else if (rq->op == BLOCK_CLAIM) {
            if (owner && owner != (uint64_t)client)
                rp->status = RAT_EBUSY;
            else if (sys_watch((uint64_t)client) < 0)
                rp->status = RAT_EINVAL;
            else
                owner = (uint64_t)client;
        } else if (rq->op == BLOCK_RELEASE) {
            if (owner && owner != (uint64_t)client)
                rp->status = RAT_EPERM;
            else
                owner = 0;
        } else if (rq->op == BLOCK_WRITE && name[0] == 'c') {
            rp->status = RAT_EROFS;         /* a disc (cdN): never written here */
        } else if (rq->op == BLOCK_SCSI && name[0] != 'c') {
            rp->status = RAT_EINVAL;        /* a drive's command: not for a stick */
        } else if (rq->op == BLOCK_SCSI && owner && owner != (uint64_t)client &&
                   (len < sizeof *rq + sizeof(struct block_scsi) ||
                    !block_scsi_asks(((const struct block_scsi *)(rq + 1))->cdb[0]))) {
            rp->status = RAT_EBUSY;         /* a disc mounted: not under isofs */
        } else if (rq->op == BLOCK_WRITE && owner && owner != (uint64_t)client) {
            rp->status = RAT_EBUSY;
        } else if (rq->op == BLOCK_EJECT) {
            if (owner && owner != (uint64_t)client) {
                rp->status = RAT_EBUSY;     /* still mounted */
            } else {
                struct usb_request e = { .op = USB_EJECT, .unit = unit, .id = id };
                struct block_reply er;
                int64_t n = sys_call((uint64_t)usb, &e, sizeof e, &er, sizeof er);
                rp->status = n < (int64_t)sizeof er ? (n < 0 ? n : RAT_EIO) : er.status;
                if (rp->status == 0 || rp->status == RAT_ENOENT) {
                    sys_reply((uint64_t)client, rp, sizeof *rp);
                    rat_printf("usbstor: %s is ejected\n", name);
                    return 0;               /* the device ends; its diskparts with it */
                }
            }
        } else {
            head->op = USB_IO;
            head->unit = unit;
            head->id = id;
            head->gen = 0;
            int64_t n = sys_call((uint64_t)usb, call_buf, sizeof *head + len, reply_buf,
                                 sizeof reply_buf);
            if (n < (int64_t)sizeof *rp) {
                memset(rp, 0, sizeof *rp);
                rp->status = n < 0 ? n : RAT_EIO;
            } else {
                out = (uint64_t)n;
            }
            if (rp->status == RAT_ENOENT) {     /* unplugged */
                sys_reply((uint64_t)client, rp, sizeof *rp);
                return 0;
            }
        }
        sys_reply((uint64_t)client, reply_buf, out);
    }
}

/* ---- the service ---- */

struct image {
    void *v;
    uint64_t size;
};

/* A program's bytes, to start it. 0 or -1. */
static int load(const char *path, struct image *im)
{
    struct fs_stat st;
    int64_t h = fs_open(path, FS_READ_ACCESS, 0, &st);
    if (h < 0)
        return -1;
    int64_t at = sys_mmap(0, (st.size + 4095) & ~4095ull);
    uint64_t done = 0;
    while (at > 0 && done < st.size) {
        int64_t n = fs_read((uint32_t)h, done, (char *)at + done, st.size - done);
        if (n <= 0)
            break;
        done += (uint64_t)n;
    }
    fs_close((uint32_t)h);
    if (at <= 0 || done < st.size)
        return -1;
    im->v = (void *)at;
    im->size = st.size;
    return 0;
}

/* Start a program with these arguments (argv[0] first); its pid, or < 0.
   Nobody waits for it, unless `wait`: then its exit code. */
static int64_t start_ex(const struct image *im, const char *const *argv, int wait)
{
    static char args[256];
    size_t len = 0;
    uint64_t argc = 0;
    for (; argv[argc]; argc++) {
        size_t n = strlen(argv[argc]) + 1;
        if (len + n > sizeof args)
            return RAT_EINVAL;
        memcpy(args + len, argv[argc], n);
        len += n;
    }
    int64_t pid = sys_spawn_args(im->v, im->size, argv[0], args, len, argc);
    if (pid >= 0 && wait)
        return sys_wait((uint64_t)pid);
    if (pid >= 0)
        sys_detach((uint64_t)pid);
    return pid;
}

static int64_t start(const struct image *im, const char *const *argv)
{
    return start_ex(im, argv, 0);
}

/* /bin/disks, read anew each time (a system update may replace it). */
static int64_t disks(const char *const *argv, int wait)
{
    struct image im;
    if (load("/bin/disks", &im) < 0)
        return RAT_ENOENT;
    int64_t r = start_ex(&im, argv, wait);
    sys_munmap((uint64_t)im.v, (im.size + 4095) & ~4095ull);
    return r;
}

static struct image self, diskpart;

/* The partition library reads the new disk through this. */
static int read_disk(void *ctx, uint64_t lba, uint32_t count, void *out)
{
    struct block_request rq = { .op = BLOCK_READ, .count = count, .first = lba };
    int64_t n = sys_call((uint64_t)*(int64_t *)ctx, &rq, sizeof rq, reply_buf, sizeof reply_buf);
    if (n < (int64_t)(sizeof(struct block_reply) + (uint64_t)count * BLOCK_SIZE) ||
        ((struct block_reply *)reply_buf)->status < 0)
        return -1;
    memcpy(out, reply_buf + sizeof(struct block_reply), (size_t)count * BLOCK_SIZE);
    return 0;
}

/* A diskpart for each partition of the new disk `name`. */
static void partitions(const char *name, uint64_t blocks)
{
    int64_t dev = -1;
    for (int t = 0; t < 200 && dev < 0; t++) {          /* the child registers */
        dev = sys_lookup(name);
        if (dev < 0)
            sys_sleep(10);
    }
    if (dev < 0 || !blocks)
        return;
    static struct pt_table table;
    static struct pt_entry entry;
    int kind = pt_read(read_disk, &dev, blocks, &table);
    if (kind != PT_MBR && kind != PT_GPT)
        return;                         /* none (one filesystem on all of it), or damaged */
    for (int n = 1; n <= table.entries; n++) {
        if (pt_get(read_disk, &dev, &table, n, &entry) != 1)
            continue;
        char nb[8], part[16];
        rat_snprintf(nb, sizeof nb, "%d", n);
        rat_snprintf(part, sizeof part, "%sp%d", name, n);
        const char *argv[] = { "diskpart", name, nb, part, NULL };
        if (start(&diskpart, argv) < 0) {
            rat_printf("usbstor: cannot start diskpart for '%s'\n", part);
            continue;
        }
        for (int t = 0; t < 300 && sys_lookup(part) < 0; t++)  /* before disks automount */
            sys_sleep(10);
    }
}

/* names[k]: the unit served as "usb<k>" (its id; 0: the name is free);
   cds[k]: a CD/DVD unit served as "cd<USB_CD_FIRST + k>", and the medium
   its child serves. */
struct served { uint32_t id; int64_t pid; uint32_t medium; };
static struct served names[USB_UNITS], cds[USB_CDS];

static void cd_name(char *out, size_t n, int k)
{
    rat_snprintf(out, n, "cd%d", USB_CD_FIRST + k);
}

/* End the child serving `name`, and wait until the name is free. */
static void end_child(struct served *s, const char *name)
{
    sys_kill((uint64_t)s->pid);         /* (an ejected one has ended) */
    for (int t = 0; t < 100 && sys_lookup(name) >= 0; t++)
        sys_sleep(10);
    s->id = 0;
}

/* Start a child serving unit i (u) as `name`; 0, or -1. */
static int serve_unit(struct served *s, int i, const struct usb_unit *u, const char *name)
{
    char unit[12], id[12];
    rat_snprintf(unit, sizeof unit, "%d", i);
    rat_snprintf(id, sizeof id, "%u", u->id);
    const char *av[] = { "usbstor", "serve", unit, id, name, NULL };
    int64_t pid = start(&self, av);
    if (pid < 0) {
        rat_printf("usbstor: cannot start a server for '%s'\n", name);
        return -1;
    }
    s->id = u->id;
    s->pid = pid;
    s->medium = u->medium;
    return 0;
}

/* A medium on `name`: mount what is on it. */
static void automount(const char *name, uint64_t blocks)
{
    if (!blocks)
        return;
    const char *dv[] = { "disks", "automount", name, NULL };
    if (disks(dv, 0) < 0)
        rat_printf("usbstor: cannot run disks automount %s\n", name);
}

/* A CD/DVD unit: served as cdN, served anew when its disc changes. */
static void reconcile_disc(int i, const struct usb_unit *u)
{
    char name[16];
    int k = -1;
    for (int j = 0; j < USB_CDS; j++)
        if (cds[j].id == u->id)
            k = j;
    if (k >= 0 && cds[k].medium == u->medium)
        return;                         /* the same disc (or still none) */
    if (k >= 0) {                       /* another disc, or none: end the old server */
        cd_name(name, sizeof name, k);
        end_child(&cds[k], name);
    } else {
        k = 0;
        while (k < USB_CDS && cds[k].id)
            k++;
        if (k == USB_CDS)
            return;
        cd_name(name, sizeof name, k);
    }
    if (serve_unit(&cds[k], i, u, name) < 0)
        return;
    for (int t = 0; t < 200 && sys_lookup(name) < 0; t++)  /* before disks automount */
        sys_sleep(10);
    if (u->blocks)
        rat_printf("usbstor: '%s %s' (%s): a disc of %lu MiB in %s\n", u->vendor, u->product,
                   u->where, u->blocks / 2048, name);
    else
        rat_printf("usbstor: '%s %s' (%s) is %s, with no disc in\n", u->vendor, u->product,
                   u->where, name);
    automount(name, u->blocks);
}

/* The table changed: end what went (or was ejected), serve what came. */
static void reconcile(void)
{
    struct usb_request rq = { .op = USB_LIST };
    static struct usb_list_reply l;
    int64_t n = sys_call((uint64_t)usb, &rq, sizeof rq, &l, sizeof l);
    if (n < (int64_t)sizeof l || l.status < 0)
        return;
    for (int pass = 0; pass < 2; pass++) {              /* what went */
        struct served *t = pass ? cds : names;
        int count = pass ? USB_CDS : USB_UNITS;
        for (int k = 0; k < count; k++) {
            if (!t[k].id)
                continue;
            int here = 0;
            for (int i = 0; i < USB_UNITS; i++)
                here |= l.units[i].present && !l.units[i].ejected && l.units[i].id == t[k].id;
            if (!here) {
                char name[16];
                if (pass)
                    cd_name(name, sizeof name, k);
                else
                    rat_snprintf(name, sizeof name, "usb%d", k);
                end_child(&t[k], name);
                rat_printf("usbstor: %s is gone\n", name);
            }
        }
    }
    for (int i = 0; i < USB_UNITS; i++) {               /* what came */
        const struct usb_unit *u = &l.units[i];
        if (!u->present || u->ejected)
            continue;
        if (u->type == USB_TYPE_CDROM) {
            reconcile_disc(i, u);
            continue;
        }
        int known = 0, k = 0;
        for (int j = 0; j < USB_UNITS; j++)
            known |= names[j].id == u->id;
        if (known)
            continue;
        while (k < USB_UNITS && names[k].id)
            k++;
        if (k == USB_UNITS)
            break;
        char name[16];
        rat_snprintf(name, sizeof name, "usb%d", k);
        if (serve_unit(&names[k], i, u, name) < 0)
            continue;
        rat_printf("usbstor: '%s %s' (%s, %lu MiB) is %s\n", u->vendor, u->product, u->where,
                   u->blocks / 2048, name);
        partitions(name, u->blocks);
        automount(name, u->blocks);
    }
}

/* USBSTOR_EJECT from `uid`: root, or the user at the screen. */
static int64_t eject(uint32_t uid, const struct usbstor_request *rq)
{
    uint32_t su, sg;
    session_user(&su, &sg);
    if (uid != RAT_ROOT_UID && uid != su)
        return RAT_EPERM;
    char disk[sizeof rq->disk];
    memcpy(disk, rq->disk, sizeof disk);
    disk[sizeof disk - 1] = '\0';
    int k = -1;
    for (int j = 0; j < USB_UNITS; j++) {
        char nm[16];
        rat_snprintf(nm, sizeof nm, "usb%d", j);
        if (names[j].id && !strcmp(nm, disk))
            k = j;
    }
    for (int j = 0; j < USB_CDS; j++) {
        char nm[16];
        cd_name(nm, sizeof nm, j);
        if (cds[j].id && !strcmp(nm, disk))
            k = j;
    }
    if (k < 0)
        return RAT_ENOENT;
    const char *av[] = { "disks", "eject", disk, NULL };
    int64_t code = disks(av, 1);
    if (code == 0)
        return 0;
    return sys_lookup(disk) >= 0 ? RAT_EBUSY : RAT_EIO;     /* still there: something holds it */
}

/* The watcher: wait for the table to change, tell the service. */
static int watch(void)
{
    int64_t service = -1;
    for (int t = 0; t < 100 && service < 0; t++) {
        service = sys_lookup(USBSTOR_NAME);
        if (service < 0)
            sys_sleep(10);
    }
    uint32_t gen = 0;
    for (;;) {
        struct usb_request rq = { .op = USB_WATCH, .gen = gen };
        static struct usb_list_reply l;
        int64_t n = sys_call((uint64_t)usb, &rq, sizeof rq, &l, sizeof l);
        if (n == RAT_ENOPROC || n == RAT_ENOENT)
            return 0;                   /* xhcid ended */
        if (n < (int64_t)sizeof l || l.status < 0) {
            sys_sleep(1000);
            continue;
        }
        gen = l.gen;
        struct rat_message m = { .type = USBSTOR_MSG_CHANGED };
        if (sys_send((uint64_t)service, &m) < 0)
            return 0;                   /* the service ended */
    }
}

int main(uint64_t arg0, uint64_t arg1)
{
    char **argv = (char **)arg1;
    usb = -1;
    for (int t = 0; t < 300 && usb < 0; t++) {          /* xhcid registers when its devices are set up */
        usb = sys_lookup("usb");
        if (usb < 0)
            sys_sleep(100);
    }
    if (argv && arg0 == 5 && !strcmp(argv[1], "serve")) {
        if (usb < 0)
            return 1;
        return serve(number(argv[2]), number(argv[3]), argv[4]);
    }
    if (argv && arg0 == 2 && !strcmp(argv[1], "watch"))
        return usb < 0 ? 1 : watch();
    if (argv && arg0 != 1) {
        print("usage: usbstor\n");
        return 2;
    }
    if (usb < 0)
        return 0;                       /* no USB controller: nothing to do */
    if (load("/sbin/usbstor", &self) < 0 || load("/sbin/diskpart", &diskpart) < 0) {
        print("usbstor: cannot read /sbin/usbstor or /sbin/diskpart\n");
        return 1;
    }
    if (sys_register(USBSTOR_NAME) < 0) {
        print("usbstor: cannot register the name 'usbstor'\n");
        return 1;
    }
    const char *wv[] = { "usbstor", "watch", NULL };
    int64_t watcher = start(&self, wv);
    if (watcher < 0) {
        print("usbstor: cannot start its watcher\n");
        return 1;
    }
    reconcile();
    for (;;) {
        struct usbstor_request rq;
        uint64_t len;
        uint32_t uid, gid;
        int64_t client = sys_accept_cred(&rq, sizeof rq, &len, 1, &uid, &gid);
        if (client == RAT_EMSG) {
            struct rat_message m;
            if (sys_receive(&m) >= 0 && m.sender == (uint64_t)watcher &&
                m.type == USBSTOR_MSG_CHANGED)
                reconcile();
            continue;
        }
        if (client < 0)
            continue;
        int64_t status = len == sizeof rq && rq.op == USBSTOR_EJECT ? eject(uid, &rq) : RAT_EINVAL;
        sys_reply((uint64_t)client, &status, sizeof status);
        if (status == 0)
            reconcile();                /* the ejected unit's name is free now */
    }
}
