/*
 * satacd - SATA CD and DVD drives as block devices.
 *
 *   satacd                       the service (/kernel/launch.list)
 *   satacd serve DRIVE NAME      drive DRIVE as block device NAME (the
 *                                service starts these)
 *
 * ahcid serves its drives on the control name "ahci" (rat/ahci.h): one
 * process is one name, so a child of this program gives each drive its
 * own, "cd0", "cd1", and passes its block requests on (as usbstor does
 * for USB sticks). A drive with no disc in is served too: it answers
 * BLOCK_INFO with 0 blocks.
 *
 * The service asks ahcid every two seconds what is in the drives. A
 * drive's `medium` changes when a disc is taken out or put in: the child
 * is ended and started anew, so the filesystem served from the old disc
 * ends with it (isofs watches its device and takes its mount away); for
 * a disc that came, `disks automount cdN` mounts it and tells the desktop.
 *
 * It is the service "satacd": it ejects for the user at the screen, who
 * is not root (a struct usbstor_request, USBSTOR_EJECT, disk "cd0"; runs
 * `disks eject` as root), as usbstor does for sticks.
 *
 * The child: only root may read or claim (block_refused, as every block
 * driver); claims are kept here. BLOCK_EJECT opens the tray (refused
 * while another process holds the claim: a mounted disc), and the child
 * ends.
 */

#include "rat.h"
#include "fs.h"
#include <rat/block.h>
#include <rat/ahci.h>
#include <rat/usb.h>
#include "session.h"

#define POLL_MS 2000

static int64_t ahci;
static uint64_t owner;              /* the process that claimed the device; 0: none */
static uint8_t call_buf[sizeof(struct ahci_request) + BLOCK_SCSI_CALL_MAX];
static uint8_t reply_buf[BLOCK_SCSI_REPLY_MAX];

static uint32_t number(const char *s)
{
    uint32_t n = 0;
    while (*s >= '0' && *s <= '9')
        n = n * 10 + (uint32_t)(*s++ - '0');
    return n;
}

/* ---- the child: one drive as a block device ---- */

static int serve(uint32_t drive, const char *name)
{
    if (sys_register(name) < 0) {
        rat_printf("satacd: cannot register the name '%s'\n", name);
        return 1;
    }
    struct ahci_request *head = (struct ahci_request *)call_buf;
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
        if (len > sizeof call_buf - sizeof *head || block_refused(uid, request, len)) {
            rp->status = len > sizeof call_buf - sizeof *head ? RAT_EINVAL : RAT_EPERM;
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
        } else if (rq->op == BLOCK_SCSI && owner && owner != (uint64_t)client &&
                   (len < sizeof *rq + sizeof(struct block_scsi) ||
                    !block_scsi_asks(((const struct block_scsi *)(rq + 1))->cdb[0]))) {
            rp->status = RAT_EBUSY;         /* a disc mounted: not under isofs */
        } else if (rq->op == BLOCK_EJECT) {
            if (owner && owner != (uint64_t)client) {
                rp->status = RAT_EBUSY;     /* still mounted */
            } else {
                struct ahci_request e = { .op = AHCI_EJECT, .drive = drive };
                struct block_reply er;
                int64_t n = sys_call((uint64_t)ahci, &e, sizeof e, &er, sizeof er);
                rp->status = n < (int64_t)sizeof er ? (n < 0 ? n : RAT_EIO) : er.status;
                if (rp->status == 0) {
                    sys_reply((uint64_t)client, rp, sizeof *rp);
                    rat_printf("satacd: %s is ejected\n", name);
                    return 0;               /* the service starts it anew, empty */
                }
            }
        } else {
            head->op = AHCI_IO;
            head->drive = drive;
            int64_t n = sys_call((uint64_t)ahci, call_buf, sizeof *head + len, reply_buf,
                                 sizeof reply_buf);
            if (n < (int64_t)sizeof *rp) {
                memset(rp, 0, sizeof *rp);
                rp->status = n < 0 ? n : RAT_EIO;
            } else {
                out = (uint64_t)n;
            }
            if (rp->status == RAT_ENOENT) {     /* the disc changed or went */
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

static void unload(struct image *im)
{
    sys_munmap((uint64_t)im->v, (im->size + 4095) & ~4095ull);
}

/* Start a program with these arguments (argv[0] first); its pid, or with
   `wait` its exit code. */
static int64_t start(const struct image *im, const char *const *argv, int wait)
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
    return pid;
}

/* /bin/disks, read anew each time (a system update may replace it). */
static int64_t disks(const char *const *argv, int wait)
{
    struct image im;
    if (load("/bin/disks", &im) < 0)
        return RAT_ENOENT;
    int64_t r = start(&im, argv, wait);
    if (r >= 0 && !wait)
        sys_detach((uint64_t)r);
    unload(&im);
    return r;
}

static struct image self;

/* Each drive: its child (0: none), and the disc it was started for. */
static struct {
    int64_t pid;
    uint32_t medium;
} kids[AHCI_DRIVES];

/* Ask ahcid what is in the drives; start, end and restart children. */
static void reconcile(void)
{
    struct ahci_request rq = { .op = AHCI_LIST };
    static struct ahci_list_reply l;
    int64_t n = sys_call((uint64_t)ahci, &rq, sizeof rq, &l, sizeof l);
    if (n < (int64_t)sizeof l || l.status < 0)
        return;
    for (int i = 0; i < AHCI_DRIVES; i++) {
        const struct ahci_drive *d = &l.drives[i];
        if (!d->present)
            continue;
        char name[8];
        rat_snprintf(name, sizeof name, "cd%d", i);
        if (kids[i].pid > 0 && kids[i].medium == d->medium)
            continue;
        if (kids[i].pid > 0) {              /* another disc, or none: end the old one */
            sys_kill((uint64_t)kids[i].pid);
            sys_wait((uint64_t)kids[i].pid);
            for (int t = 0; t < 100 && sys_lookup(name) >= 0; t++)
                sys_sleep(10);
            kids[i].pid = 0;
        }
        char drive[4];
        rat_snprintf(drive, sizeof drive, "%d", i);
        const char *av[] = { "satacd", "serve", drive, name, NULL };
        int64_t pid = start(&self, av, 0);
        if (pid < 0) {
            rat_printf("satacd: cannot start a server for '%s'\n", name);
            continue;
        }
        sys_watch((uint64_t)pid);
        kids[i].pid = pid;
        kids[i].medium = d->medium;
        for (int t = 0; t < 100 && sys_lookup(name) < 0; t++)
            sys_sleep(10);
        if (d->blocks) {
            rat_printf("satacd: a disc in '%s' (%lu MiB) is %s\n", d->model, d->blocks / 2048,
                       name);
            const char *dv[] = { "disks", "automount", name, NULL };
            if (disks(dv, 0) < 0)
                rat_printf("satacd: cannot run disks automount %s\n", name);
        }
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
    if (disk[0] != 'c' || disk[1] != 'd' || disk[2] < '0' || disk[2] >= '0' + AHCI_DRIVES ||
        disk[3] || kids[disk[2] - '0'].pid <= 0)
        return RAT_ENOENT;
    const char *av[] = { "disks", "eject", disk, NULL };
    int64_t code = disks(av, 1);
    if (code == 0)
        return 0;
    return code == 1 ? RAT_EBUSY : RAT_EIO;
}

int main(uint64_t arg0, uint64_t arg1)
{
    char **argv = (char **)arg1;
    ahci = -1;
    for (int t = 0; t < 50 && ahci < 0; t++) {  /* ahcid starts before init */
        ahci = sys_lookup(AHCI_NAME);
        if (ahci < 0)
            sys_sleep(100);
    }
    if (argv && arg0 == 4 && !strcmp(argv[1], "serve")) {
        if (ahci < 0)
            return 1;
        return serve(number(argv[2]), argv[3]);
    }
    if (argv && arg0 != 1) {
        print("usage: satacd\n");
        return 2;
    }
    if (ahci < 0)
        return 0;                       /* no SATA controller: nothing to do */
    struct ahci_request rq = { .op = AHCI_LIST };
    static struct ahci_list_reply l;
    int64_t n = sys_call((uint64_t)ahci, &rq, sizeof rq, &l, sizeof l);
    int drives = 0;
    for (int i = 0; n >= (int64_t)sizeof l && i < AHCI_DRIVES; i++)
        drives += l.drives[i].present;
    if (!drives)
        return 0;                       /* no CD or DVD drive */
    if (load("/sbin/satacd", &self) < 0) {
        print("satacd: cannot read /sbin/satacd\n");
        return 1;
    }
    if (sys_register(SATACD_NAME) < 0) {
        print("satacd: cannot register the name 'satacd'\n");
        return 1;
    }
    reconcile();
    for (;;) {
        struct usbstor_request er;
        uint64_t len;
        uint32_t uid, gid;
        int64_t client = sys_accept_timeout(&er, sizeof er, &len, 1, &uid, &gid, POLL_MS);
        if (client == RAT_ETIMEOUT) {
            reconcile();
            continue;
        }
        if (client == RAT_EMSG) {           /* a child ended (an eject): start it anew */
            struct rat_message m;
            uint64_t pid;
            if (sys_receive(&m) >= 0 && m.sender == RAT_KERNEL_PID && m.type == RAT_MSG_EXITED) {
                memcpy(&pid, m.data, sizeof pid);
                for (int i = 0; i < AHCI_DRIVES; i++)
                    if (kids[i].pid == (int64_t)pid) {
                        sys_wait(pid);
                        kids[i].pid = 0;
                    }
                reconcile();
            }
            continue;
        }
        if (client < 0)
            continue;
        int64_t status = len == sizeof er && er.op == USBSTOR_EJECT ? eject(uid, &er) : RAT_EINVAL;
        sys_reply((uint64_t)client, &status, sizeof status);
    }
}
