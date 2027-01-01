/*
 * disks - the disks and their partitions; as root, change them.
 *
 *   disks [list] [DISK...]                     the disks, partitions, free space, mounts
 *   disks new DISK SIZE|rest [ext2|ratfs|fat|exfat [LABEL]]   a partition (formatted and mounted)
 *   disks delete DISK N                        partition N, if nothing uses it
 *   disks format DEVICE ext2|ratfs|fat|exfat [LABEL]   an empty filesystem: what was there is lost
 *   disks mount DEVICE                         checked, then mounted under /mnt
 *   disks unmount DIR                          its server stops; the volume is left clean
 *   disks eject DISK                           a USB stick or a disc (cd0), safe to take out: its volumes
 *                                              unmounted, the device stopped. The user at
 *                                              the screen may too (through usbstor)
 *   disks automount DISK                       mount every volume on it (usbstor runs it
 *                                              for a stick that comes) and tell the desktop
 *   disks automount --fixed                    the same for every SATA and NVMe disk but
 *                                              the system's, quietly (at boot: launch.list)
 *
 * SIZE is bytes or 100M, 2G, 512K; "rest" is all of the biggest free space.
 * Partitions are named for their disk (disk3, part2, sata0p1: lib/disks.h).
 * The system's partitions (the root, EFI and BIOS boot) and anything
 * mounted or in use are refused. -p (first) prints the list in tab-separated
 * lines, after a change too: for the Disks window. A change ends with
 * "disks: done".
 */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>

#include "disks.h"
#include "parttable/parttable.h"
#include "rat.h"
#include <rat/usb.h>
#include <rat/ahci.h>
#include "appearance.h"     /* APPEARANCE_DESKTOP_NAME */

static int parsable;
static struct disks_list list;

static const char *table_word(const struct disks_disk *d)
{
    if (!d->readable)
        return "?";
    return d->table == PT_GPT ? "gpt" : d->table == PT_MBR ? "mbr" : "none";
}

static void print_parsable(void)
{
    for (int i = 0; i < list.n; i++) {
        const struct disks_disk *d = &list.d[i];
        printf("disk\t%s\t%llu\t%s\t%d\t%llu\t%llu\t%d\n", d->name,
               (unsigned long long)d->sectors, table_word(d), d->system,
               (unsigned long long)d->free_first, (unsigned long long)d->free_count, d->slot_free);
        for (int j = 0; j < d->nparts; j++) {
            const struct disks_part *p = &d->parts[j];
            printf("part\t%s\t%d\t%s\t%llu\t%s\t%s\t%d\t%d\t%llu\t%s\t%s\n", d->name, p->n,
                   p->device, (unsigned long long)p->bytes, p->type, p->fs, p->system,
                   p->in_use, (unsigned long long)p->free_bytes, p->at, p->label);
        }
    }
    for (int i = 0; i < list.nvols; i++) {
        const struct disks_part *v = &list.vols[i];
        printf("vol\t%s\t%s\t%llu\t%llu\t%d\t%s\n", v->device, v->fs,
               (unsigned long long)v->bytes, (unsigned long long)v->free_bytes, v->system, v->at);
    }
}

static void print_disk(const struct disks_disk *d)
{
    char size[32];
    disks_size_text(d->sectors * 512, size, sizeof size);
    const char *t = d->table == PT_GPT ? "GPT" : d->table == PT_MBR ? "MBR" : "no partition table";
    printf("%s  %s%s%s%s\n", d->name, size, d->readable ? "  " : "", d->readable ? t : "",
           d->system ? "  (the system's disk)" : "");
    if (!d->readable)
        return;
    for (int j = 0; j < d->nparts; j++) {
        const struct disks_part *p = &d->parts[j];
        disks_size_text(p->bytes, size, sizeof size);
        char label[24] = "";
        if (p->label[0])
            snprintf(label, sizeof label, "\"%s\"", p->label);
        printf("  %2d %-8s %9s %-5s %-5s %-11s %s%s%s\n", p->n, p->device, size, p->type,
               p->fs[0] ? p->fs : "-", label, p->at[0] ? p->at : p->in_use ? "in use" : "",
               p->system ? " system" : "", p->served ? "" : " unserved");
    }
    if (d->free_count) {
        disks_size_text(d->free_count * 512, size, sizeof size);
        printf("     %-8s %9s%s\n", "free", size, d->slot_free ? "" : "  (the table is full)");
    }
}

static int show(int argc, char **argv)
{
    if (argc == 0)
        disks_scan(&list);
    else {
        memset(&list, 0, sizeof list);
        for (int i = 0; i < argc && list.n < DISKS_MAX; i++) {
            if (disks_read(argv[i], &list.d[list.n]) < 0) {
                fprintf(stderr, "disks: %s\n", disks_why());
                return 1;
            }
            list.n++;
        }
    }
    if (parsable) {
        print_parsable();
        return 0;
    }
    for (int i = 0; i < list.n; i++)
        print_disk(&list.d[i]);
    int unread = 0;
    for (int i = 0; i < list.n; i++)
        unread |= !list.d[i].readable;
    if (unread && list.nvols) {
        printf("mounted:\n");
        for (int i = 0; i < list.nvols; i++) {
            char size[32], free_[32];
            disks_size_text(list.vols[i].bytes, size, sizeof size);
            disks_size_text(list.vols[i].free_bytes, free_, sizeof free_);
            printf("  %-9s %-5s %10s, %s free  %s\n", list.vols[i].device, list.vols[i].fs, size,
                   free_, list.vols[i].at);
        }
    }
    if (unread)
        printf("(the partitions and free space: as root, sudo disks)\n");
    return 0;
}

static int usage(void)
{
    fprintf(stderr,
            "usage: disks [-p] [list] [DISK...]\n"
            "       disks [-p] new DISK SIZE|rest [ext2|ratfs|fat|exfat [LABEL]]\n"
            "       disks [-p] delete DISK N\n"
            "       disks [-p] format DEVICE ext2|ratfs|fat|exfat [LABEL]\n"
            "       disks [-p] mount DEVICE\n"
            "       disks [-p] unmount DIR\n"
            "       disks eject DISK\n"
            "       disks automount DISK | --fixed\n");
    return 2;
}

/* After a change: say so, and with -p the new state for the window. */
static int done(void)
{
    printf("disks: done\n");
    if (parsable) {
        disks_scan(&list);
        print_parsable();
    }
    return 0;
}

static int failed(void)
{
    fprintf(stderr, "disks: %s\n", disks_why());
    return 1;
}

/* Not root: the usbstor service (a stick, or a USB drive's disc: cd4 and
   up) or satacd (a SATA drive's disc: cd0-cd3) ejects for the user at the
   screen. */
static int eject_as_user(const char *disk)
{
    int disc = !strncmp(disk, "cd", 2);
    int sata = disc && disk[2] >= '0' && disk[2] < '0' + USB_CD_FIRST && !disk[3];
    int64_t svc = sys_lookup(sata ? SATACD_NAME : USBSTOR_NAME);
    if (svc < 0) {
        fprintf(stderr, "disks: no %s service: sudo disks eject %s\n",
                sata ? "CD/DVD" : "USB storage", disk);
        return 1;
    }
    struct usbstor_request rq = { .op = USBSTOR_EJECT };
    snprintf(rq.disk, sizeof rq.disk, "%s", disk);
    int64_t status;
    int64_t n = sys_call((uint64_t)svc, &rq, sizeof rq, &status, sizeof status);
    if (n < (int64_t)sizeof status)
        status = n < 0 ? n : RAT_EIO;
    if (status == 0) {
        printf("disks: %s is ejected: %s\n", disk,
               disc ? "the disc can be taken out" : "it can be pulled out");
        return 0;
    }
    fprintf(stderr, "disks: %s\n",
            status == RAT_EPERM  ? "only the user at the screen (or root) may eject it" :
            status == RAT_EBUSY  ? "files are open on it: close the programs using them first" :
            status == RAT_ENOENT ? "there is no such USB disk or drive" : "it did not eject");
    return 1;
}

/* Every volume on `disk` that is not mounted yet: mounted, and the desktop
   told where (it offers to open it). */
static int automount(const char *disk, int tell)
{
    static struct disks_disk d;
    if (disks_read(disk, &d) < 0)
        return failed();
    int mounted = 0, errors = 0;
    for (int j = 0; j < d.nparts; j++) {
        const struct disks_part *p = &d.parts[j];
        if (!disks_can_mount(p->fs) || p->at[0] || p->in_use || p->system)
            continue;
        char at[64];
        if (disks_mount(p->device, at, sizeof at) < 0) {
            fprintf(stderr, "disks: %s: %s\n", p->device, disks_why());
            errors++;
            continue;
        }
        printf("disks: %s is mounted at %s\n", p->device, at);
        mounted++;
        int64_t desktop = tell ? sys_lookup(APPEARANCE_DESKTOP_NAME) : -1;
        if (desktop >= 0 && strlen(at) < RAT_MESSAGE_DATA) {
            struct rat_message m = { .type = USB_MSG_MOUNTED };
            memcpy(m.data, at, strlen(at) + 1);
            sys_send((uint64_t)desktop, &m);
        }
    }
    if (!mounted && !errors && tell)
        printf("disks: nothing to mount on %s\n", disk);
    return errors ? 1 : 0;
}

/* Every fixed disk but the system's: its volumes mounted at boot, as a
   stick's are when it comes (a second disk's data, at /mnt/<label>). */
static int automount_fixed(void)
{
    int64_t system = sys_lookup("disk");
    int errors = 0;
    for (int kind = 0; kind < 2; kind++)
        for (int i = 0; i < (kind ? 4 : 8); i++) {
            char name[8];
            snprintf(name, sizeof name, kind ? "nvme%d" : "sata%d", i);
            int64_t pid = sys_lookup(name);
            if (pid < 0 || pid == system)
                continue;
            errors |= automount(name, 0);
        }
    return errors;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    static char err_buf[512];
    setvbuf(stderr, err_buf, _IOLBF, sizeof err_buf);  /* a message in one piece in the log */
    int i = 1;
    if (i < argc && !strcmp(argv[i], "-p")) {
        parsable = 1;
        i++;
    }
    const char *cmd = i < argc ? argv[i] : "list";
    if (i < argc)
        i++;
    if (!strcmp(cmd, "list"))
        return show(argc - i, argv + i);
    if (strcmp(cmd, "new") && strcmp(cmd, "delete") && strcmp(cmd, "format") &&
        strcmp(cmd, "mount") && strcmp(cmd, "unmount") && strcmp(cmd, "eject") &&
        strcmp(cmd, "automount")) {
        if (cmd[0] == '-')
            return usage();
        return show(argc - i + 1, argv + i - 1);    /* disks sata0 */
    }
    if (!strcmp(cmd, "eject") && geteuid() != 0) {
        if (argc - i != 1)
            return usage();
        return eject_as_user(argv[i]);
    }
    if (geteuid() != 0) {
        fprintf(stderr, "disks: changing the disks takes root: sudo disks %s ...\n", cmd);
        return 1;
    }
    int n = argc - i;
    char **a = argv + i;
    char dev[16], at[64];
    if (!strcmp(cmd, "new")) {
        if (n < 2 || n > 4)
            return usage();
        uint64_t bytes = 0;
        if (strcmp(a[1], "rest") && !(bytes = disks_parse_size(a[1]))) {
            fprintf(stderr, "disks: '%s' is not a size (100M, 2G, rest)\n", a[1]);
            return 2;
        }
        int r = disks_new(a[0], bytes, n >= 3 ? a[2] : NULL, n >= 4 ? a[3] : NULL,
                          dev, sizeof dev, at, sizeof at);
        if (r < 0)
            return failed();
        printf("disks: partition %d of %s is %s%s%s\n", r, a[0], dev, at[0] ? ", mounted at " : "", at);
        return done();
    }
    if (!strcmp(cmd, "delete")) {
        if (n != 2 || atoi(a[1]) < 1)
            return usage();
        if (disks_delete(a[0], atoi(a[1])) < 0)
            return failed();
        printf("disks: partition %s of %s is deleted\n", a[1], a[0]);
        return done();
    }
    if (!strcmp(cmd, "format")) {
        if (n < 2 || n > 3)
            return usage();
        if (disks_format(a[0], a[1], n == 3 ? a[2] : NULL) < 0)
            return failed();
        printf("disks: %s holds an empty %s\n", a[0], a[1]);
        return done();
    }
    if (!strcmp(cmd, "mount")) {
        if (n != 1)
            return usage();
        if (disks_mount(a[0], at, sizeof at) < 0)
            return failed();
        printf("disks: %s is mounted at %s\n", a[0], at);
        return done();
    }
    if (!strcmp(cmd, "eject")) {
        if (n != 1)
            return usage();
        if (disks_eject(a[0]) < 0)
            return failed();
        printf("disks: %s is ejected: %s\n", a[0],
               strncmp(a[0], "cd", 2) ? "it can be pulled out" : "the disc can be taken out");
        return done();
    }
    if (!strcmp(cmd, "automount")) {
        if (n != 1)
            return usage();
        if (!strcmp(a[0], "--fixed"))
            return automount_fixed();
        return automount(a[0], 1);
    }
    if (n != 1)
        return usage();
    if (disks_unmount(a[0]) < 0)
        return failed();
    printf("disks: %s is unmounted\n", a[0]);
    return done();
}
