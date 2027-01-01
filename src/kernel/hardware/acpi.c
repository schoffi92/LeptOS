/*
 * acpi.c: finding the firmware's ACPI tables, once (acpi.h).
 *
 * The RSDP points to the RSDT (32-bit table addresses) or, from ACPI 2.0,
 * the XSDT (64-bit); each entry is a table with a common header and a
 * checksum: all its bytes add up to 0. A table whose length or sum is wrong
 * is passed over, as firmware bugs go.
 */
#include "acpi.h"
#include "../kernel.h"
#include "../memory/vmm.h"

struct rsdp {
    char     sig[8];            /* "RSD PTR " */
    uint8_t  checksum;
    char     oemid[6];
    uint8_t  revision;          /* 0 = ACPI 1.0 (RSDT); >=2 has the XSDT */
    uint32_t rsdt_addr;
    uint32_t length;
    uint64_t xsdt_addr;
    uint8_t  ext_checksum;
    uint8_t  reserved[3];
} __attribute__((packed));

_Static_assert(__builtin_offsetof(struct acpi_fadt, flags) == 112, "FADT flags at 112");
_Static_assert(__builtin_offsetof(struct acpi_fadt, reset_value) == 128, "FADT reset value at 128");

#define TABLES_MAX 64
#define TABLE_MAX_BYTES (4u << 20)      /* a big DSDT is a few hundred KiB */

static struct {
    const struct acpi_sdt *t;
    uint64_t phys;
} tables[TABLES_MAX];
static int ntables;
static const struct rsdp *rsdp;

static int sig_eq(const char *a, const char *b, int n)
{
    for (int i = 0; i < n; i++)
        if (a[i] != b[i])
            return 0;
    return 1;
}

static uint8_t sum_bytes(const void *p, uint64_t n)
{
    const uint8_t *b = p;
    uint8_t s = 0;
    for (uint64_t i = 0; i < n; i++)
        s = (uint8_t)(s + b[i]);
    return s;
}

/* Scan a physical range for the RSDP, which sits on a 16-byte boundary. */
static const struct rsdp *find_rsdp_in(uint64_t start, uint64_t end)
{
    for (uint64_t a = start; a < end; a += 16) {
        const struct rsdp *r = phys_to_virt(a);
        if (sig_eq(r->sig, "RSD PTR ", 8) && sum_bytes(r, 20) == 0)
            return r;
    }
    return 0;
}

/* The boot loader's copy, if it gave one. */
static struct rsdp boot_rsdp;
static int have_boot_rsdp;      /* 0 none, 1 ACPI 1.0 copy, 2 ACPI 2.0+ copy */

int acpi_set_rsdp(const void *p, unsigned len, int acpi2)
{
    const struct rsdp *r = p;
    if (len < 20 || !sig_eq(r->sig, "RSD PTR ", 8) || sum_bytes(r, 20) != 0)
        return 0;
    if (have_boot_rsdp == 2 && !acpi2)
        return 0;               /* keep the 2.0 copy */
    unsigned n = len < sizeof boot_rsdp ? len : sizeof boot_rsdp;
    uint8_t *d = (uint8_t *)&boot_rsdp;
    for (unsigned i = 0; i < sizeof boot_rsdp; i++)
        d[i] = i < n ? ((const uint8_t *)p)[i] : 0;
    if (n < sizeof boot_rsdp)
        boot_rsdp.revision = 0; /* no room for the XSDT fields: use the RSDT */
    have_boot_rsdp = acpi2 ? 2 : 1;
    return 1;
}

static const struct rsdp *find_rsdp(void)
{
    if (have_boot_rsdp)
        return &boot_rsdp;

    /* The EBDA (its segment is at physical 0x40E), then the BIOS area. */
    uint16_t ebda_seg = *(uint16_t *)phys_to_virt(0x40E);
    uint64_t ebda = (uint64_t)ebda_seg << 4;
    const struct rsdp *r = 0;
    if (ebda)
        r = find_rsdp_in(ebda, ebda + 1024);
    if (!r)
        r = find_rsdp_in(0xE0000, 0x100000);
    return r;
}

/* A table mapped whole, or NULL if it cannot be trusted. */
static const struct acpi_sdt *map_table(uint64_t phys)
{
    if (phys == 0)
        return NULL;
    const struct acpi_sdt *h = vmm_map_mmio(phys, sizeof *h);
    if (!h || h->length < sizeof *h || h->length > TABLE_MAX_BYTES)
        return NULL;
    const struct acpi_sdt *t = vmm_map_mmio(phys, h->length);
    if (!t || sum_bytes(t, t->length) != 0)
        return NULL;
    return t;
}

static void add(const struct acpi_sdt *t, uint64_t phys)
{
    if (t && ntables < TABLES_MAX) {
        tables[ntables].t = t;
        tables[ntables].phys = phys;
        ntables++;
    }
}

int acpi_init(void)
{
    rsdp = find_rsdp();
    if (!rsdp) {
        kprintf("ACPI: no tables (no RSDP)\n");
        return 0;
    }
    int xsdt = rsdp->revision >= 2 && rsdp->xsdt_addr;
    uint64_t root_phys = xsdt ? rsdp->xsdt_addr : rsdp->rsdt_addr;
    const struct acpi_sdt *root = map_table(root_phys);
    if (!root) {
        kprintf("ACPI: the %s is damaged\n", xsdt ? "XSDT" : "RSDT");
        return 0;
    }
    add(root, root_phys);
    uint64_t entry = xsdt ? 8 : 4;
    uint64_t n = (root->length - sizeof *root) / entry;
    const uint8_t *e = (const uint8_t *)root + sizeof *root;
    int bad = 0;
    for (uint64_t i = 0; i < n; i++) {
        uint64_t phys = 0;
        memcpy(&phys, e + i * entry, entry);    /* (unaligned: XSDT entries are) */
        const struct acpi_sdt *t = map_table(phys);
        if (t)
            add(t, phys);
        else
            bad++;
    }
    /* The DSDT is not in the list: the FADT points to it. */
    const struct acpi_fadt *f = (const struct acpi_fadt *)acpi_find("FACP");
    if (f && f->dsdt)
        add(map_table(f->dsdt), f->dsdt);

    char names[TABLES_MAX * 5 + 1];
    int at = 0;
    for (int i = 0; i < ntables; i++) {
        memcpy(names + at, tables[i].t->sig, 4);
        names[at + 4] = ' ';
        at += 5;
    }
    names[at ? at - 1 : 0] = '\0';
    kprintf("ACPI: %d tables (%c%c%c%c%c%c, ACPI %s): %s%s\n", ntables,
            rsdp->oemid[0], rsdp->oemid[1], rsdp->oemid[2], rsdp->oemid[3],
            rsdp->oemid[4], rsdp->oemid[5], rsdp->revision >= 2 ? "2.0+" : "1.0",
            names, bad ? " (some damaged, passed over)" : "");
    return ntables;
}

const struct acpi_sdt *acpi_find(const char *sig)
{
    for (int i = 0; i < ntables; i++)
        if (sig_eq(tables[i].t->sig, sig, 4))
            return tables[i].t;
    return NULL;
}

const struct acpi_sdt *acpi_table(int i, uint64_t *phys)
{
    if (i < 0 || i >= ntables)
        return NULL;
    if (phys)
        *phys = tables[i].phys;
    return tables[i].t;
}

int acpi_rsdp_info(char oemid[6])
{
    if (!rsdp)
        return -1;
    memcpy(oemid, rsdp->oemid, 6);
    return rsdp->revision;
}
