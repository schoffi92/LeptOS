/*
 * hwreport - a report on this PC, for bringing LeptOS up on new hardware
 * (docs/install.md, "Trying a real PC").
 *
 *   hwreport [DIR]
 *
 * Writes a folder leptos-hwreport-<date>-<time> into DIR, or, without one,
 * onto the first USB stick with a FAT volume mounted (put one in: it is
 * mounted at /mnt/<label>). In it:
 *
 *   report.txt   LeptOS, the boot (firmware, loader, command line, timers),
 *                the processor (CPUID), each core (started? running
 *                tasks? its TSC), the interrupts and where they go
 *                (/proc/interrupts), the firmware's memory map, every
 *                PCI function with the LeptOS driver that takes it (or
 *                none), the ACPI tables, the disks, the network
 *   pci.txt      each PCI function's configuration space, in hex
 *   klog.txt     the kernel log of this boot, all of it that is kept
 *   acpi/NAME.dat the ACPI tables as the firmware wrote them (for iasl -d)
 *   crash-*.txt  the crash records in /var/log (crashsave)
 *
 * Root only (the kernel's SYS_HWINFO; sudo hwreport). Settings > About has
 * a button for it. Eject the stick before pulling it out.
 */

#include <dirent.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "disks.h"
#include "rat.h"
#include <rat/hwinfo.h>
#include <rat/nic_ids.h>

static char out_dir[320];
static FILE *rep;

static void die(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "hwreport: ");
    vfprintf(stderr, fmt, ap);
    fprintf(stderr, "\n");
    va_end(ap);
    exit(1);
}

static void section(const char *title)
{
    fprintf(rep, "\n== %s ==\n\n", title);
}

/* A file under the report folder. */
static FILE *open_out(const char *name, const char *mode)
{
    char path[448];
    snprintf(path, sizeof path, "%s/%s", out_dir, name);
    FILE *f = fopen(path, mode);
    if (!f)
        die("%s: %s", path, strerror(errno));
    return f;
}

/* Copy a whole file (or a command's output) into the report. */
static void include_file(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) {
        fprintf(rep, "(%s: %s)\n", path, strerror(errno));
        return;
    }
    char line[512];
    while (fgets(line, sizeof line, f))
        fputs(line, rep);
    fclose(f);
}

static void include_command(const char *cmd)
{
    FILE *p = popen(cmd, "r");
    if (!p) {
        fprintf(rep, "(%s: could not run)\n", cmd);
        return;
    }
    char line[512];
    while (fgets(line, sizeof line, p))
        fputs(line, rep);
    pclose(p);
}

/* ---- Where to write ------------------------------------------------------- */

static int find_stick(char *at, size_t size)
{
    static struct disks_list list;
    disks_scan(&list);
    for (int i = 0; i < list.n; i++) {
        const struct disks_disk *d = &list.d[i];
        if (strncmp(d->name, "usb", 3) != 0)
            continue;
        for (int j = 0; j < d->nparts; j++) {
            const struct disks_part *p = &d->parts[j];
            if (p->at[0] && (!strcmp(p->fs, "fat") || !strcmp(p->fs, "exfat"))) {
                snprintf(at, size, "%s", p->at);
                return 0;
            }
        }
    }
    return -1;
}

/* ---- The boot -------------------------------------------------------------- */

static void report_boot(void)
{
    static struct rat_hw_boot b;
    if (sys_hwinfo(RAT_HW_BOOT, 0, &b, sizeof b) < 0)
        die("the kernel refused: run it as root (sudo hwreport)");
    section("LeptOS");
    include_file("/etc/os-release");

    section("The boot");
    fprintf(rep, "firmware:      %s\n", b.firmware == RAT_HW_UEFI ? "UEFI" : "BIOS (or UEFI's CSM)");
    fprintf(rep, "boot loader:   %s\n", b.bootloader);
    fprintf(rep, "command line:  %s\n", b.cmdline[0] ? b.cmdline : "(nothing added)");
    fprintf(rep, "kernel at:     %#lx (physical)\n", (unsigned long)b.kernel_phys);
    fprintf(rep, "RAM usable:    %lu MiB, %lu MiB of it above 4 GiB\n",
            (unsigned long)(b.usable_bytes >> 20), (unsigned long)(b.high_bytes >> 20));
    if (b.acpi_revision >= 0)
        fprintf(rep, "ACPI:          revision %d (%s), OEM '%.6s'\n", b.acpi_revision,
                b.acpi_revision >= 2 ? "2.0 or later" : "1.0", b.acpi_oem);
    else
        fprintf(rep, "ACPI:          none found\n");
    fprintf(rep, "clock:         %s, %lu Hz\n", b.clock, (unsigned long)b.clock_rate);
    fprintf(rep, "tick:          %s at %u Hz%s%s%s\n", b.tick, b.tick_hz,
            b.measured[0] ? " (" : "", b.measured, b.measured[0] ? ")" : "");
    if (b.fb_width)
        fprintf(rep, "screen:        %ux%u (the boot framebuffer, %u bytes a line)\n",
                b.fb_width, b.fb_height, b.fb_pitch);
    if (b.crash_record[0])
        fprintf(rep, "crash record:  at %#lx and %#lx\n", (unsigned long)b.crash_record[0],
                (unsigned long)b.crash_record[1]);
    else
        fprintf(rep, "crash record:  no room this boot\n");
}

/* ---- The processor ---------------------------------------------------------- */

static void cpuid(uint32_t leaf, uint32_t sub, uint32_t r[4])
{
    __asm__ volatile("cpuid" : "=a"(r[0]), "=b"(r[1]), "=c"(r[2]), "=d"(r[3])
                     : "a"(leaf), "c"(sub));
}

struct flag {
    int reg, bit;
    const char *name;
};

static void flags(const uint32_t r[4], const struct flag *f, int n, int *col)
{
    for (int i = 0; i < n; i++) {
        if (!(r[f[i].reg] >> f[i].bit & 1))
            continue;
        int len = (int)strlen(f[i].name) + 1;
        if (*col + len > 76) {
            fprintf(rep, "\n              ");
            *col = 14;
        }
        fprintf(rep, " %s", f[i].name);
        *col += len;
    }
}

static void report_cpu(void)
{
    section("The processor");
    uint32_t r[4], max, ext;
    char vendor[13];
    cpuid(0, 0, r);
    max = r[0];
    memcpy(vendor, &r[1], 4);
    memcpy(vendor + 4, &r[3], 4);
    memcpy(vendor + 8, &r[2], 4);
    vendor[12] = '\0';
    cpuid(0x80000000u, 0, r);
    ext = r[0];
    char brand[49] = "";
    if (ext >= 0x80000004u) {
        for (uint32_t i = 0; i < 3; i++) {
            cpuid(0x80000002u + i, 0, r);
            memcpy(brand + i * 16, r, 16);
        }
        brand[48] = '\0';
    }
    const char *b = brand;
    while (*b == ' ')
        b++;
    fprintf(rep, "vendor:        %s\n", vendor);
    fprintf(rep, "name:          %s\n", b[0] ? b : "(none given)");
    cpuid(1, 0, r);
    uint32_t family = (r[0] >> 8) & 0xF, model = (r[0] >> 4) & 0xF, stepping = r[0] & 0xF;
    if (family == 0xF)
        family += (r[0] >> 20) & 0xFF;
    if (family == 0x6 || family >= 0xF)
        model += ((r[0] >> 16) & 0xF) << 4;
    fprintf(rep, "family:        %u, model %u, stepping %u (signature %08x)\n", family, model,
            stepping, r[0]);
    fprintf(rep, "logical CPUs:  %u in this package, by CPUID (the cores below: by ACPI)\n",
            r[3] >> 28 & 1 ? (r[1] >> 16) & 0xFF : 1);
    if (r[2] >> 31 & 1) {
        uint32_t h[4];
        char hv[13];
        cpuid(0x40000000u, 0, h);
        memcpy(hv, &h[1], 4);
        memcpy(hv + 4, &h[2], 4);
        memcpy(hv + 8, &h[3], 4);
        hv[12] = '\0';
        fprintf(rep, "hypervisor:    %s\n", hv);
    }
    static const struct flag f1[] = {
        { 3, 0, "fpu" }, { 3, 4, "tsc" }, { 3, 5, "msr" }, { 3, 6, "pae" }, { 3, 9, "apic" },
        { 3, 13, "pge" }, { 3, 16, "pat" }, { 3, 19, "clflush" }, { 3, 25, "sse" },
        { 3, 26, "sse2" }, { 2, 0, "sse3" }, { 2, 9, "ssse3" }, { 2, 12, "fma" },
        { 2, 13, "cx16" }, { 2, 19, "sse4.1" }, { 2, 20, "sse4.2" }, { 2, 21, "x2apic" },
        { 2, 23, "popcnt" }, { 2, 24, "tsc-deadline" }, { 2, 25, "aes" }, { 2, 26, "xsave" },
        { 2, 28, "avx" }, { 2, 29, "f16c" }, { 2, 30, "rdrand" }, { 2, 31, "hypervisor" },
    };
    int col = 14;
    fprintf(rep, "features:     ");
    flags(r, f1, sizeof f1 / sizeof f1[0], &col);
    if (max >= 7) {
        static const struct flag f7[] = {
            { 1, 3, "bmi1" }, { 1, 5, "avx2" }, { 1, 7, "smep" }, { 1, 8, "bmi2" },
            { 1, 16, "avx512f" }, { 1, 18, "rdseed" }, { 1, 20, "smap" }, { 1, 29, "sha" },
            { 2, 2, "umip" }, { 2, 7, "cet-ss" }, { 3, 20, "cet-ibt" },
        };
        cpuid(7, 0, r);
        flags(r, f7, sizeof f7 / sizeof f7[0], &col);
    }
    if (ext >= 0x80000001u) {
        static const struct flag fe[] = {
            { 3, 11, "syscall" }, { 3, 20, "nx" }, { 3, 26, "pdpe1gb" }, { 3, 27, "rdtscp" },
            { 3, 29, "lm" }, { 2, 0, "lahf" }, { 2, 5, "lzcnt" },
        };
        cpuid(0x80000001u, 0, r);
        flags(r, fe, sizeof fe / sizeof fe[0], &col);
    }
    if (ext >= 0x80000007u) {
        static const struct flag fi[] = { { 3, 8, "invariant-tsc" } };
        cpuid(0x80000007u, 0, r);
        flags(r, fi, 1, &col);
    }
    fprintf(rep, "\n");
}

/* ---- The cores (docs/smp.md) ----------------------------------------------- */

static void report_cores(void)
{
    section("The cores");
    struct rat_cpu c;
    if (sys_cpuinfo(0, &c) != 0) {
        fprintf(rep, "(SYS_CPUINFO refused)\n");
        return;
    }
    fprintf(rep, "listed:        %u by the firmware (ACPI MADT), %u started\n", c.count,
            c.count_online);
    if (c.tsc_hz)
        fprintf(rep, "TSC:           %lu MHz, %s\n", (unsigned long)(c.tsc_hz / 1000000),
                c.tsc_invariant ? "invariant" : "not invariant");
    else
        fprintf(rep, "TSC:           rate unknown%s\n", c.tsc_invariant ? ", invariant" : "");
    static const char *const vm_state[] = {
        "yes", "no: neither AMD SVM nor Intel VT-x",
        "no: Intel VT-x is not supported", "no: turned off in the firmware's setup",
        "no: no nested paging, or not enough of it", "no: turned off (nosvm, novmx)",
        "no: not every processor could switch it on", "no: out of memory at boot",
    };
    struct rat_hvm_info vm;
    if (sys_hvm_info(&vm) == 0 && vm.state < sizeof vm_state / sizeof vm_state[0])
        fprintf(rep, "guests:        %s%s (revision %u, %u ASIDs, features %x, %u cores)\n",
                vm_state[vm.state], vm.vendor == RAT_HVM_VENDOR_INTEL ? ", Intel VT-x"
                                    : vm.vendor == RAT_HVM_VENDOR_AMD ? ", AMD SVM" : "",
                vm.revision, vm.asids, vm.features, vm.cpus);
    fprintf(rep, "core  APIC id  started  runs tasks  APIC timer  TSC offset\n");
    for (uint64_t i = 0; sys_cpuinfo(i, &c) == 0; i++)
        fprintf(rep, "%4u  %7u  %-7s  %-10s  %6lu MHz  %+ld ns (+-%lu)\n", c.index, c.apic_id,
                c.online ? "yes" : "no", c.joined ? "yes" : "no",
                (unsigned long)(c.apic_timer_hz / 1000000), (long)c.tsc_offset_ns,
                (unsigned long)c.tsc_error_ns);
    fprintf(rep, "\n");
    include_file("/proc/interrupts");
}

/* ---- Memory ------------------------------------------------------------------ */

static void report_memory(void)
{
    section("The firmware's memory map");
    static const char *const types[] = { "?", "usable", "reserved", "ACPI (reclaimable)",
                                         "ACPI NVS", "bad" };
    struct rat_hw_mem m;
    for (uint64_t i = 0; sys_hwinfo(RAT_HW_MEMMAP, i, &m, sizeof m) > 0; i++) {
        char other[16];
        snprintf(other, sizeof other, "type %u", m.type);
        fprintf(rep, "%016lx-%016lx  %8lu KiB  %s\n", (unsigned long)m.start,
                (unsigned long)(m.start + m.length - 1), (unsigned long)(m.length >> 10),
                m.type >= 1 && m.type < 6 ? types[m.type] : other);
    }
}

/* ---- PCI ------------------------------------------------------------------------ */

static const char *vendor_name(uint16_t v)
{
    switch (v) {
    case 0x8086: return "Intel";
    case 0x1022: return "AMD";
    case 0x1002: return "AMD/ATI";
    case 0x10DE: return "NVIDIA";
    case 0x10EC: return "Realtek";
    case 0x14E4: return "Broadcom";
    case 0x1B21: return "ASMedia";
    case 0x1912: return "Renesas";
    case 0x168C: return "Qualcomm Atheros";
    case 0x17CB: return "Qualcomm";
    case 0x144D: return "Samsung";
    case 0x15B7: return "SanDisk/WD";
    case 0x1987: return "Phison";
    case 0x1C5C: return "SK hynix";
    case 0x2646: return "Kingston";
    case 0xC0A9: return "Micron";
    case 0x1E0F: return "KIOXIA";
    case 0x80EE: return "VirtualBox";
    case 0x15AD: return "VMware";
    case 0x1AF4: return "virtio";
    case 0x1234: return "QEMU";
    case 0x1B36: return "Red Hat (QEMU)";
    default:     return "";
    }
}

static const char *class_name(uint8_t c, uint8_t s, uint8_t p)
{
    switch (c << 8 | s) {
    case 0x0101: return "IDE controller";
    case 0x0104: return "RAID controller";
    case 0x0106: return p == 1 ? "SATA controller (AHCI)" : "SATA controller";
    case 0x0108: return p == 2 ? "NVMe SSD" : "memory controller";
    case 0x0200: return "Ethernet";
    case 0x0280: return "network (Wi-Fi?)";
    case 0x0300: return "VGA graphics";
    case 0x0302: return "3D graphics";
    case 0x0380: return "graphics";
    case 0x0401: return "audio (AC'97)";
    case 0x0403: return "audio (HD Audio)";
    case 0x0480: return "multimedia";
    case 0x0500: return "RAM controller";
    case 0x0600: return "host bridge";
    case 0x0601: return "ISA bridge";
    case 0x0604: return "PCI bridge";
    case 0x0680: return "bridge";
    case 0x0700: return "serial port";
    case 0x0780: return "communication (ME?)";
    case 0x0805: return "SD host";
    case 0x0880: return "system peripheral";
    case 0x0C03: return p == 0x30 ? "USB 3 (xHCI)" : p == 0x20 ? "USB 2 (EHCI)" :
                        p == 0x10 ? "USB 1 (OHCI)" : p == 0x00 ? "USB 1 (UHCI)" : "USB";
    case 0x0C05: return "SMBus";
    case 0x0C80: return "serial bus";
    case 0x0D11: return "Bluetooth";
    case 0x1080: return "encryption";
    case 0x1180: return "signal processing (thermal?)";
    default:     return "";
    }
}

/* Which LeptOS driver takes it (as the kernel's main.c decides), or why
   none does. "" for what needs none (bridges and the like). */
static const char *driver_for(uint16_t v, uint16_t d, uint8_t c, uint8_t s, uint8_t p)
{
    if (c == 0x01 && s == 0x06 && p == 0x01) return "ahcid";
    if (c == 0x01 && s == 0x08 && p == 0x02) return "nvmed";
    if (c == 0x01 && s == 0x01) return "none (IDE): set the firmware's SATA mode to AHCI";
    if (c == 0x01 && s == 0x04) return "none: RAID mode (set the firmware's SATA mode to AHCI)";
    if (c == 0x01) return "none";
    if (c == 0x0C && s == 0x03) return p == 0x30 ? "xhcid" : "none (only USB 3 controllers)";
    if (c == 0x04 && s == 0x01) return "ac97d";
    if (c == 0x04 && s == 0x03) return "hdad";
    if (c == 0x04) return "none";
    if (c == 0x02 && s == 0x00) {
        const struct rat_nic_id *id = rat_nic_find(v, d);
        return id ? rat_nic_driver(id->family) : "none: an Ethernet card LeptOS does not know";
    }
    if (c == 0x02) return "none (no Wi-Fi)";
    if (c == 0x03) {
        if (v == 0x15AD && d == 0x0405) return "display (VMware SVGA II)";
        if (v == 0x8086) return "display (Intel: Haswell or later but not Ice Lake, else the boot framebuffer)";
        return "the boot framebuffer only";
    }
    if (v == 0x80EE && d == 0xCAFE) return "vmmdevd";
    if (c == 0x06 || c == 0x05 || c == 0x08 || c == 0x0C || c == 0x11 || c == 0x07)
        return "";
    return "none";
}

static void cap_names(const uint32_t *cfg, char *out, size_t size)
{
    out[0] = '\0';
    if (!(cfg[1] >> 16 & 0x10))
        return;                             /* no capability list */
    uint8_t at = (uint8_t)(cfg[0x34 / 4] & 0xFC);
    for (int n = 0; at >= 0x40 && n < 48; n++) {
        uint32_t head = cfg[at / 4];
        const char *name;
        switch (head & 0xFF) {
        case 0x01: name = "PM"; break;
        case 0x05: name = "MSI"; break;
        case 0x09: name = "vendor"; break;
        case 0x0D: name = "bridge-ids"; break;
        case 0x10: name = "PCIe"; break;
        case 0x11: name = "MSI-X"; break;
        case 0x12: name = "SATA"; break;
        case 0x13: name = "AF"; break;
        default:   name = "?"; break;
        }
        size_t len = strlen(out);
        snprintf(out + len, size - len, "%s%s", len ? " " : "", name);
        at = (uint8_t)((head >> 8) & 0xFC);
    }
}

static void report_pci(void)
{
    section("PCI");
    fprintf(rep, "bus:dev.fn vendor:device  what                          LeptOS driver\n");
    FILE *hex = open_out("pci.txt", "w");
    static struct rat_hw_pci d;
    for (uint64_t i = 0; sys_hwinfo(RAT_HW_PCI, i, &d, sizeof d) > 0; i++) {
        uint16_t v = d.config[0] & 0xFFFF, dev = d.config[0] >> 16;
        uint8_t c = d.config[2] >> 24, s = (d.config[2] >> 16) & 0xFF, p = (d.config[2] >> 8) & 0xFF;
        uint8_t rev = d.config[2] & 0xFF, irq = d.config[0x3C / 4] & 0xFF;
        uint8_t pin = (d.config[0x3C / 4] >> 8) & 0xFF;
        const char *what = class_name(c, s, p), *vn = vendor_name(v);
        char what_buf[64];
        if (!what[0]) {
            snprintf(what_buf, sizeof what_buf, "class %02x.%02x.%02x", c, s, p);
            what = what_buf;
        }
        char label[96];
        snprintf(label, sizeof label, "%s%s%s", vn, vn[0] ? " " : "", what);
        const char *drv = driver_for(v, dev, c, s, p);
        fprintf(rep, "%02x:%02x.%x    %04x:%04x   %-29s %s\n", d.bus, d.dev, d.fn, v, dev, label,
                drv[0] ? drv : "-");
        char caps[96];
        cap_names(d.config, caps, sizeof caps);
        fprintf(rep, "                          revision %02x, IRQ line %u pin %c%s%s\n", rev, irq,
                pin ? 'A' + pin - 1 : '-', caps[0] ? ", " : "", caps);

        fprintf(hex, "%02x:%02x.%x %04x:%04x\n", d.bus, d.dev, d.fn, v, dev);
        for (int row = 0; row < 16; row++) {
            fprintf(hex, "  %02x:", row * 16);
            for (int k = 0; k < 4; k++)
                fprintf(hex, " %08x", d.config[row * 4 + k]);
            fprintf(hex, "\n");
        }
    }
    fclose(hex);
}

/* ---- ACPI --------------------------------------------------------------------- */

static uint8_t table[1 << 20];

static void report_acpi(void)
{
    section("ACPI tables (acpi/*.dat; iasl -d decompiles them)");
    char dir[340];
    snprintf(dir, sizeof dir, "%s/acpi", out_dir);
    mkdir(dir, 0755);
    char seen[64][5];
    int nseen = 0;
    for (uint64_t i = 0;; i++) {
        int64_t size = sys_hwinfo(RAT_HW_ACPI, i, table, sizeof table);
        if (size < 0)
            break;
        uint64_t n = (uint64_t)size < sizeof table ? (uint64_t)size : sizeof table;
        char sig[5] = { 0 };
        memcpy(sig, table, 4);
        for (int k = 0; k < 4; k++)
            if (sig[k] < ' ' || sig[k] > '~')
                sig[k] = '_';
        int dup = 0;
        for (int k = 0; k < nseen; k++)
            dup += !strcmp(seen[k], sig);
        if (nseen < 64)
            memcpy(seen[nseen++], sig, 5);
        char name[32];
        if (dup)
            snprintf(name, sizeof name, "acpi/%s%d.dat", sig, dup);
        else
            snprintf(name, sizeof name, "acpi/%s.dat", sig);
        FILE *f = open_out(name, "wb");
        fwrite(table, 1, n, f);
        fclose(f);
        char oem[7] = { 0 }, oem_table[9] = { 0 };
        if (n >= 24) {
            memcpy(oem, table + 10, 6);
            memcpy(oem_table, table + 16, 8);
        }
        fprintf(rep, "%-14s %7ld bytes  revision %u  OEM '%s' '%s'\n", name + 5, (long)size,
                n > 8 ? table[8] : 0, oem, oem_table);
    }
}

/* ---- The kernel log, the crash records --------------------------------------- */

static void write_klog(void)
{
    FILE *f = open_out("klog.txt", "w");
    static char buf[RAT_KLOG_READ_MAX];
    struct rat_klog_read rq = { 0, (uint64_t)buf, sizeof buf, 0, 0 };
    for (;;) {
        int64_t n = sys_klog_read(&rq);
        if (n <= 0)
            break;
        if (rq.lost)
            fprintf(f, "[... %lu bytes no longer kept ...]\n", (unsigned long)rq.lost);
        fwrite(buf, 1, (size_t)n, f);
        rq.offset = rq.next_offset;
    }
    fclose(f);
}

static int copy_crash_records(void)
{
    DIR *d = opendir("/var/log");
    if (!d)
        return 0;
    int copied = 0;
    struct dirent *e;
    static char buf[16384];
    while ((e = readdir(d))) {
        if (strncmp(e->d_name, "crash-", 6) != 0)
            continue;
        char from[300];
        snprintf(from, sizeof from, "/var/log/%s", e->d_name);
        FILE *in = fopen(from, "r");
        if (!in)
            continue;
        FILE *out = open_out(e->d_name, "w");
        size_t n;
        while ((n = fread(buf, 1, sizeof buf, in)) > 0)
            fwrite(buf, 1, n, out);
        fclose(out);
        fclose(in);
        copied++;
    }
    closedir(d);
    return copied;
}

/* ---- main ---------------------------------------------------------------------- */

int main(int argc, char **argv)
{
    if (argc > 2 || (argc == 2 && argv[1][0] == '-')) {
        fprintf(stderr, "usage: hwreport [DIR]\n");
        return 2;
    }
    if (geteuid() != 0)
        die("it takes root: sudo hwreport");
    char base[256];
    if (argc == 2)
        snprintf(base, sizeof base, "%s", argv[1]);
    else if (find_stick(base, sizeof base) < 0)
        die("no USB stick with a FAT volume is mounted: put one in, or name a folder "
            "(hwreport /tmp)");

    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    char stamp[32];
    strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%S", &tm);
    snprintf(out_dir, sizeof out_dir, "%s/leptos-hwreport-%s", base, stamp);
    if (mkdir(out_dir, 0755) != 0)
        die("%s: %s", out_dir, strerror(errno));

    rep = open_out("report.txt", "w");
    fprintf(rep, "LeptOS hardware report, %04d-%02d-%02d %02d:%02d\n", tm.tm_year + 1900,
            tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min);
    report_boot();
    report_cpu();
    report_cores();
    report_memory();
    report_pci();
    report_acpi();
    section("Disks");
    include_command("/bin/disks list 2>&1");
    section("Network");
    include_command("/bin/netcfg 2>&1");
    write_klog();
    int crashes = copy_crash_records();
    fprintf(rep, "\n(the kernel log is in klog.txt; %d crash record%s copied)\n", crashes,
            crashes == 1 ? "" : "s");
    if (fclose(rep) != 0)
        die("report.txt: not written whole");

    printf("hwreport: written to %s\n", out_dir);
    return 0;
}
