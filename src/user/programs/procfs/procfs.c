/*
 * procfs - a synthetic filesystem over the kernel's statistics, mounted at
 * /proc. Like devfs it owns no disk; it answers the fs protocol out of what
 * sys_procstat() reports:
 *
 *   /proc/uptime        seconds since boot
 *   /proc/meminfo       MemTotal / MemFree in kB
 *   /proc/cpuinfo       each processor: its number, APIC ID, vendor, name,
 *                       family/model/stepping, APIC timer clock, running?,
 *                       its TSC against CPU 0's
 *   /proc/interrupts    each interrupt in use: how many came on each
 *                       processor, its kind, where it is sent, whose it is;
 *                       then each processor's ticks and IPIs (Linux's shape)
 *   /proc/<pid>/        one directory per live process
 *   /proc/<pid>/stat    that process's pid, name, state, parent, owner and
 *                       CPU time (timer ticks that found it running)
 *   /proc/boot/         what GRUB loaded, as the kernel holds it:
 *   /proc/boot/cmdline  the kernel command line
 *   /proc/boot/<name>   each boot module by its grub.cfg name (kernel,
 *                       drive, fs, ...): root only. The installer copies
 *                       the running system from here.
 *
 * It is read-only in shape and refuses to create, delete or change anything.
 * Contents are generated afresh on each read, so /proc always reflects the
 * live system (and, as on any system, a listing can race process churn).
 *
 * A handle encodes which node it refers to, in its low bits:
 *   kind 0  a fixed node (root, uptime, meminfo, cpuinfo, interrupts), which one in the
 *           high bits
 *   kind 1  a /proc/<pid> directory, the pid in the high bits
 *   kind 2  a /proc/<pid>/stat file,  the pid in the high bits
 *   kind 3  /proc/boot: 0 the directory, 1 cmdline, 2 + i module i
 */

#include <rat/fs.h>
#include "rat.h"

#define KIND_FIXED 0
#define KIND_PIDDIR 1
#define KIND_PIDSTAT 2
#define KIND_BOOT 3
enum { FIXED_ROOT = 1, FIXED_UPTIME = 2, FIXED_MEMINFO = 3, FIXED_CPUINFO = 4,
       FIXED_INTERRUPTS = 5 };

#define H_FIXED(n)   (((uint32_t)(n) << 2) | KIND_FIXED)
#define H_PIDDIR(p)  (((uint32_t)(p) << 2) | KIND_PIDDIR)
#define H_PIDSTAT(p) (((uint32_t)(p) << 2) | KIND_PIDSTAT)
#define H_BOOT(n)    (((uint32_t)(n) << 2) | KIND_BOOT)
#define BOOT_DIR     0
#define BOOT_CMDLINE 1
#define BOOT_MODULE  2              /* + the module's index */

#define PROC_MAX 256

static struct {
    struct fs_request rq;
    uint8_t data[FS_DATA_MAX];
} req;

static struct {
    struct fs_reply rp;
    uint8_t data[FS_DATA_MAX];
} rep;

static struct rat_procinfo procs[PROC_MAX];
static struct rat_procstat snap;
static char content[8192];          /* /proc/cpuinfo: up to 32 processors */
static uint32_t caller_uid;         /* who sent the request being served */

/* Boot module i's name and size (sys_boot_module, no bytes); 0 if there is
   no module i. n == BOOT_CMDLINE gives the command line's size. */
static int boot_info(uint32_t n, char name[32], uint64_t *size)
{
    struct rat_boot_module m = {
        .index = n == BOOT_CMDLINE ? RAT_BOOT_CMDLINE : n - BOOT_MODULE,
    };
    if (n == BOOT_DIR || sys_boot_module(&m) < 0)
        return 0;
    if (name)
        memcpy(name, m.name, 32);
    *size = m.size;
    return 1;
}

static void snapshot(void)
{
    snap = (struct rat_procstat){ .buffer = (uint64_t)procs, .max = PROC_MAX };
    if (sys_procstat(&snap) < 0)
        snap.count = 0;
}

static int find_pid(uint64_t pid)
{
    for (uint64_t i = 0; i < snap.count; i++)
        if (procs[i].pid == pid)
            return (int)i;
    return -1;
}

static void get_path(char *out)
{
    size_t n = req.rq.length;
    if (n >= FS_PATH_MAX)
        n = FS_PATH_MAX - 1;
    memcpy(out, req.data, n);
    out[n] = '\0';
}

/* Parse a run of digits; returns the value and advances *p past them, or
   leaves *p unchanged and returns 0 if there were none. */
static uint64_t parse_uint(const char **p, int *ok)
{
    const char *s = *p;
    uint64_t v = 0;
    *ok = 0;
    while (*s >= '0' && *s <= '9') {
        v = v * 10 + (uint64_t)(*s - '0');
        s++;
        *ok = 1;
    }
    *p = s;
    return v;
}

static void fill_stat(uint32_t handle, int is_dir)
{
    rep.rp.inode = handle ? handle : 1;
    rep.rp.uid = 0;
    rep.rp.gid = 0;
    rep.rp.size = 0;
    rep.rp.type = is_dir ? FS_TYPE_DIR : FS_TYPE_FILE;
    rep.rp.mode = is_dir ? 0555 : 0444;     /* read-only */
    if ((handle & 3) == KIND_BOOT && !is_dir) {
        uint64_t size = 0;
        boot_info(handle >> 2, NULL, &size);
        rep.rp.size = size;
        if ((handle >> 2) >= BOOT_MODULE)
            rep.rp.mode = 0400;             /* the system's own files: root's */
    }
}

/* Resolve a path to a handle, or 0 if it names nothing here. Sets *is_dir. */
static uint32_t node_of(const char *path, int *is_dir)
{
    if (strcmp(path, "/") == 0) {
        *is_dir = 1;
        return H_FIXED(FIXED_ROOT);
    }
    if (strcmp(path, "/uptime") == 0) {
        *is_dir = 0;
        return H_FIXED(FIXED_UPTIME);
    }
    if (strcmp(path, "/meminfo") == 0) {
        *is_dir = 0;
        return H_FIXED(FIXED_MEMINFO);
    }
    if (strcmp(path, "/cpuinfo") == 0) {
        *is_dir = 0;
        return H_FIXED(FIXED_CPUINFO);
    }
    if (strcmp(path, "/interrupts") == 0) {
        *is_dir = 0;
        return H_FIXED(FIXED_INTERRUPTS);
    }
    if (strcmp(path, "/boot") == 0) {
        *is_dir = 1;
        return H_BOOT(BOOT_DIR);
    }
    if (strcmp(path, "/boot/cmdline") == 0) {
        *is_dir = 0;
        return H_BOOT(BOOT_CMDLINE);
    }
    if (memcmp(path, "/boot/", 6) == 0) {
        char name[32];
        uint64_t size;
        for (uint32_t n = BOOT_MODULE; boot_info(n, name, &size); n++)
            if (strcmp(path + 6, name) == 0) {
                *is_dir = 0;
                return H_BOOT(n);
            }
        return 0;
    }
    if (path[0] == '/') {                   /* /<pid> or /<pid>/stat */
        const char *p = path + 1;
        int ok;
        uint64_t pid = parse_uint(&p, &ok);
        if (ok) {
            snapshot();
            if (find_pid(pid) < 0)
                return 0;                   /* no such live process */
            if (*p == '\0') {
                *is_dir = 1;
                return H_PIDDIR(pid);
            }
            if (strcmp(p, "/stat") == 0) {
                *is_dir = 0;
                return H_PIDSTAT(pid);
            }
        }
    }
    return 0;
}

/* /proc/cpuinfo: a paragraph per processor, in Linux's "key : value"
   shape so scripts that count "processor" lines work. */
static int cpuinfo_text(void)
{
    int len = 0;
    struct rat_cpu c;
    struct rat_hvm_info vm;
    const char *guests = sys_hvm_info(&vm) != 0 || vm.state != RAT_HVM_READY ? "none"
                         : vm.vendor == RAT_HVM_VENDOR_INTEL ? "Intel VT-x" : "AMD SVM";
    for (uint64_t i = 0; sys_cpuinfo(i, &c) == 0; i++) {
        int n = rat_snprintf(content + len, sizeof(content) - (size_t)len,
                             "processor\t: %u\n"
                             "apicid\t\t: %u\n"
                             "vendor_id\t: %s\n"
                             "model name\t: %s\n"
                             "cpu family\t: %u\n"
                             "model\t\t: %u\n"
                             "stepping\t: %u\n"
                             "apic timer MHz\t: %lu\n"
                             "tsc MHz\t\t: %lu%s\n"
                             "tsc offset ns\t: %ld (+-%lu)\n"
                             "virtualization\t: %s\n"
                             "runs tasks\t: %s\n"
                             "online\t\t: %s\n\n",
                             c.index, c.apic_id, c.vendor, c.brand[0] ? c.brand : "unknown",
                             c.family, c.model, c.stepping, c.apic_timer_hz / 1000000,
                             c.tsc_hz / 1000000, c.tsc_invariant ? " (invariant)" : "",
                             c.tsc_offset_ns, c.tsc_error_ns, guests,
                             c.joined ? "yes" : "no",
                             c.online ? "yes" : "no");
        if (n < 0 || len + n >= (int)sizeof(content))
            break;
        len += n;
    }
    return len;
}

/* /proc/interrupts, as Linux has it: a column per running processor. */
static int add(int len, const char *fmt, ...)
{
    if (len < 0 || len >= (int)sizeof(content))
        return len;
    va_list ap;
    va_start(ap, fmt);
    int n = rat_vsnprintf(content + len, sizeof(content) - (size_t)len, fmt, ap);
    va_end(ap);
    return n < 0 ? len : len + n > (int)sizeof(content) - 1 ? (int)sizeof(content) - 1 : len + n;
}

static int interrupts_text(void)
{
    static struct rat_cpu cpu[RAT_IRQ_CPUS];
    int col[RAT_IRQ_CPUS], ncol = 0;
    for (uint64_t i = 0; i < RAT_IRQ_CPUS && sys_cpuinfo(i, &cpu[i]) == 0; i++)
        if (cpu[i].online)
            col[ncol++] = (int)i;
    int len = add(0, "    ");
    for (int k = 0; k < ncol; k++) {
        char head[16];
        rat_snprintf(head, sizeof head, "CPU%d", col[k]);
        len = add(len, " %10s", head);
    }
    len = add(len, "\n");
    struct rat_irq q;
    for (uint64_t i = 0; sys_irqinfo(i, &q) == 0; i++) {
        len = add(len, "%3u:", q.irq);
        for (int k = 0; k < ncol; k++)
            len = add(len, " %10lu", q.counts[col[k]]);
        const char *kind = q.kind == RAT_IRQ_PIC ? "PIC" : q.kind == RAT_IRQ_MSI ? "MSI" : "LAPIC";
        len = add(len, "  %-5s vector %u, to CPU%u  %s\n", kind, q.vector, q.cpu,
                  q.name[0] ? q.name : "-");
    }
    static const char *const rows[] = { "LOC", "RES", "TLB" };
    static const char *const what[] = { "timer ticks", "reschedule IPIs", "TLB shootdowns" };
    for (int r = 0; r < 3; r++) {
        len = add(len, "%s:", rows[r]);
        for (int k = 0; k < ncol; k++) {
            const struct rat_cpu *c = &cpu[col[k]];
            len = add(len, " %10lu", r == 0 ? c->ticks : r == 1 ? c->resched_ipis : c->flush_ipis);
        }
        len = add(len, "  %s\n", what[r]);
    }
    return len;
}

static int gen_content(uint32_t handle)
{
    uint32_t kind = handle & 3;
    if (kind == KIND_PIDSTAT) {
        snapshot();
        int i = find_pid(handle >> 2);
        if (i < 0)
            return -1;
        struct rat_procinfo *pr = &procs[i];
        const char *state = pr->state == 0 ? "running" :
                            pr->state == 1 ? "exiting" : "zombie";
        return rat_snprintf(content, sizeof(content),
                            "pid %lu (%s) %s ppid %lu uid %u gid %u ticks %lu\n",
                            pr->pid, pr->name, state, pr->ppid, pr->uid, pr->gid,
                            pr->cpu_ticks);
    }
    if (kind == KIND_FIXED) {
        snapshot();
        if ((handle >> 2) == FIXED_UPTIME) {
            uint64_t s = snap.uptime_ns / 1000000000ull;
            uint64_t cs = (snap.uptime_ns / 10000000ull) % 100;
            return rat_snprintf(content, sizeof(content), "%lu.%02lu\n", s, cs);
        }
        if ((handle >> 2) == FIXED_MEMINFO)
            return rat_snprintf(content, sizeof(content),
                                "MemTotal: %lu kB\nMemFree:  %lu kB\n",
                                snap.mem_total_kib, snap.mem_free_kib);
        if ((handle >> 2) == FIXED_CPUINFO)
            return cpuinfo_text();
        if ((handle >> 2) == FIXED_INTERRUPTS)
            return interrupts_text();
    }
    return -1;                              /* a directory, or unknown */
}

/* A boot module (not the cmdline) is root's alone. */
static int boot_denied(uint32_t h)
{
    return (h & 3) == KIND_BOOT && (h >> 2) >= BOOT_MODULE && caller_uid != 0;
}

static uint64_t do_open(void)
{
    char path[FS_PATH_MAX];
    get_path(path);
    int is_dir;
    uint32_t h = node_of(path, &is_dir);
    if (h == 0) {
        rep.rp.status = (req.rq.flags & FS_CREATE) ? RAT_EPERM : RAT_ENOENT;
        return sizeof(rep.rp);
    }
    if (boot_denied(h)) {
        rep.rp.status = RAT_EACCES;
        return sizeof(rep.rp);
    }
    rep.rp.status = 0;
    rep.rp.file = h;
    fill_stat(h, is_dir);
    return sizeof(rep.rp);
}

static uint64_t do_stat(void)
{
    char path[FS_PATH_MAX];
    get_path(path);
    int is_dir;
    uint32_t h = node_of(path, &is_dir);
    if (h == 0) {
        rep.rp.status = RAT_ENOENT;
        return sizeof(rep.rp);
    }
    rep.rp.status = 0;
    fill_stat(h, is_dir);
    return sizeof(rep.rp);
}

/* A read of /proc/boot/cmdline or a module: straight from the kernel. */
static uint64_t do_read_boot(void)
{
    uint32_t n = req.rq.file >> 2;
    if (n == BOOT_DIR || boot_denied(req.rq.file)) {
        rep.rp.status = n == BOOT_DIR ? RAT_EINVAL : RAT_EACCES;
        return sizeof(rep.rp);
    }
    struct rat_boot_module m = {
        .index = n == BOOT_CMDLINE ? RAT_BOOT_CMDLINE : n - BOOT_MODULE,
        .offset = req.rq.offset,
        .buffer = (uint64_t)rep.data,
        .length = req.rq.length > FS_DATA_MAX ? FS_DATA_MAX : req.rq.length,
    };
    int64_t got = sys_boot_module(&m);
    rep.rp.status = got;
    return sizeof(rep.rp) + (got > 0 ? (uint64_t)got : 0);
}

static uint64_t do_read(void)
{
    if ((req.rq.file & 3) == KIND_BOOT)
        return do_read_boot();
    int len = gen_content(req.rq.file);
    if (len < 0) {
        rep.rp.status = RAT_EINVAL;         /* a directory is not readable */
        return sizeof(rep.rp);
    }
    uint64_t off = req.rq.offset;
    if (off >= (uint64_t)len) {
        rep.rp.status = 0;                  /* past the end */
        return sizeof(rep.rp);
    }
    uint32_t want = req.rq.length > FS_DATA_MAX ? FS_DATA_MAX : req.rq.length;
    uint32_t avail = (uint32_t)len - (uint32_t)off;
    uint32_t n = want < avail ? want : avail;
    memcpy(rep.data, content + off, n);
    rep.rp.status = (int64_t)n;
    return sizeof(rep.rp) + n;
}

/* Name the entry at index `idx` of a directory handle; returns 0 if there is
   no such entry. Fills rep.rp.name and the stat fields. */
static int list_entry(uint32_t dir, uint64_t idx)
{
    uint32_t kind = dir & 3;
    if (kind == KIND_FIXED && (dir >> 2) == FIXED_ROOT) {
        snapshot();
        if (idx == 0) {
            memcpy(rep.rp.name, "uptime", 7);
            fill_stat(H_FIXED(FIXED_UPTIME), 0);
            return 1;
        }
        if (idx == 1) {
            memcpy(rep.rp.name, "meminfo", 8);
            fill_stat(H_FIXED(FIXED_MEMINFO), 0);
            return 1;
        }
        if (idx == 2) {
            memcpy(rep.rp.name, "cpuinfo", 8);
            fill_stat(H_FIXED(FIXED_CPUINFO), 0);
            return 1;
        }
        if (idx == 3) {
            memcpy(rep.rp.name, "interrupts", 11);
            fill_stat(H_FIXED(FIXED_INTERRUPTS), 0);
            return 1;
        }
        if (idx == 4) {
            memcpy(rep.rp.name, "boot", 5);
            fill_stat(H_BOOT(BOOT_DIR), 1);
            return 1;
        }
        if (idx - 5 < snap.count) {
            uint64_t pid = procs[idx - 5].pid;
            rat_snprintf(rep.rp.name, FS_NAME_MAX, "%lu", pid);
            fill_stat(H_PIDDIR(pid), 1);
            return 1;
        }
        return 0;
    }
    if (kind == KIND_BOOT && (dir >> 2) == BOOT_DIR) {
        /* cmdline, then the modules in grub.cfg's order */
        char name[32];
        uint64_t size;
        uint32_t n = idx == 0 ? BOOT_CMDLINE : BOOT_MODULE + (uint32_t)(idx - 1);
        if (idx > 0xFFFF || !boot_info(n, name, &size))
            return 0;
        if (n == BOOT_CMDLINE)
            memcpy(rep.rp.name, "cmdline", 8);
        else
            memcpy(rep.rp.name, name, 32);
        fill_stat(H_BOOT(n), 0);
        return 1;
    }
    if (kind == KIND_PIDDIR) {
        if (idx == 0) {
            memcpy(rep.rp.name, "stat", 5);
            fill_stat(H_PIDSTAT(dir >> 2), 0);
            return 1;
        }
        return 0;
    }
    return 0;
}

static uint64_t do_list(void)
{
    uint32_t kind = req.rq.file & 3;
    if (kind == KIND_PIDSTAT || (kind == KIND_FIXED && (req.rq.file >> 2) != FIXED_ROOT) ||
        (kind == KIND_BOOT && (req.rq.file >> 2) != BOOT_DIR)) {
        rep.rp.status = RAT_ENOTDIR;
        return sizeof(rep.rp);
    }
    memset(rep.rp.name, 0, FS_NAME_MAX);
    if (!list_entry(req.rq.file, req.rq.offset)) {
        rep.rp.status = RAT_ENOENT;         /* past the end */
        return sizeof(rep.rp);
    }
    rep.rp.status = (int64_t)req.rq.offset;     /* gapless: this index is the one */
    return sizeof(rep.rp);
}

static uint64_t handle(uint64_t len)
{
    memset(&rep.rp, 0, sizeof(rep.rp));
    if (len < sizeof(struct fs_request)) {
        rep.rp.status = RAT_EINVAL;
        return sizeof(rep.rp);
    }
    switch (req.rq.op) {
    case FS_OPEN:
        return do_open();
    case FS_STAT:
    case FS_LSTAT:
        return do_stat();
    case FS_FSTAT:
        fill_stat(req.rq.file, (req.rq.file & 3) == KIND_PIDDIR ||
                               req.rq.file == H_FIXED(FIXED_ROOT) ||
                               req.rq.file == H_BOOT(BOOT_DIR));
        rep.rp.status = 0;
        return sizeof(rep.rp);
    case FS_READ:
        return do_read();
    case FS_LIST:
        return do_list();
    case FS_CLOSE:
    case FS_GRANT:
        rep.rp.status = 0;
        return sizeof(rep.rp);
    default:
        /* WRITE, APPEND, TRUNCATE, MKDIR, DELETE, CHMOD, CHOWN, RENAME,
           SYMLINK, READLINK, STATFS, CHECK: /proc is read-only. */
        rep.rp.status = RAT_EPERM;
        return sizeof(rep.rp);
    }
}

int main(uint64_t arg0, uint64_t arg1)
{
    (void)arg0;
    (void)arg1;

    if (sys_register("procfs") < 0) {
        print("procfs: cannot register the name 'procfs'\n");
        return 1;
    }
    print("procfs: serving uptime, meminfo, cpuinfo, interrupts, per-process stat and the boot modules\n");

    for (;;) {
        uint64_t len;
        uint32_t uid, gid;
        int64_t client = sys_accept_cred(&req, sizeof(req), &len, 0, &uid, &gid);
        if (client < 0)
            continue;
        caller_uid = uid;
        uint64_t out = handle(len);
        sys_reply((uint64_t)client, &rep, out);
    }
}
