#pragma once
#include <stdint.h>

/*
 * ACPI tables: what the firmware tells the system about the machine (the
 * FADT's power registers, the HPET, the interrupt controllers...). acpi_init
 * walks the RSDT/XSDT once, checks each table's checksum, and keeps every
 * good one mapped (uncached, wherever the firmware put it) for good; the
 * DSDT, which the FADT points to, is added to the list too.
 */

struct acpi_sdt {
    char     sig[4];
    uint32_t length;
    uint8_t  revision;
    uint8_t  checksum;
    char     oemid[6];
    char     oem_table_id[8];
    uint32_t oem_revision;
    uint32_t creator_id;
    uint32_t creator_revision;
} __attribute__((packed));

/* A Generic Address Structure: where a register is. */
struct acpi_gas {
    uint8_t  space;             /* 0 memory, 1 I/O port, 2 PCI config space */
    uint8_t  bit_width;
    uint8_t  bit_offset;
    uint8_t  access_size;
    uint64_t addr;
} __attribute__((packed));

struct acpi_fadt {
    struct acpi_sdt h;
    uint32_t firmware_ctrl;
    uint32_t dsdt;
    uint8_t  reserved;
    uint8_t  preferred_pm_profile;
    uint16_t sci_int;
    uint32_t smi_cmd;
    uint8_t  acpi_enable;
    uint8_t  acpi_disable;
    uint8_t  s4bios_req;
    uint8_t  pstate_cnt;
    uint32_t pm1a_evt_blk;
    uint32_t pm1b_evt_blk;
    uint32_t pm1a_cnt_blk;
    uint32_t pm1b_cnt_blk;
    uint32_t pm2_cnt_blk;
    uint32_t pm_tmr_blk;        /* the ACPI PM timer's I/O port */
    uint32_t gpe0_blk;
    uint32_t gpe1_blk;
    uint8_t  lens[6];           /* pm1_evt .. gpe1_blk lengths */
    uint8_t  gpe1_base;
    uint8_t  cst_cnt;
    uint16_t p_lvl2_lat;
    uint16_t p_lvl3_lat;
    uint16_t flush_size;
    uint16_t flush_stride;
    uint8_t  duty_offset;
    uint8_t  duty_width;
    uint8_t  day_alrm;
    uint8_t  mon_alrm;
    uint8_t  century;
    uint16_t iapc_boot_arch;
    uint8_t  reserved2;
    uint32_t flags;             /* offset 112 */
    struct acpi_gas reset_reg;  /* ACPI 2.0+ */
    uint8_t  reset_value;       /* offset 128 */
    /* more follows, but this is all we need */
} __attribute__((packed));

#define ACPI_FADT_PWR_BUTTON   (1u << 4)    /* the power button is an AML device, not in PM1 */
#define ACPI_FADT_HW_REDUCED   (1u << 20)   /* no PM1 registers at all */
#define ACPI_FADT_TMR_VAL_EXT  (1u << 8)    /* the PM timer has 32 bits, not 24 */
#define ACPI_FADT_RESET_REG_SUP (1u << 10)

/* The RSDP GRUB copied into the boot information (Multiboot2 tags 14/15).
   A UEFI PC has no BIOS area to scan, so this is the only way to find ACPI
   there. Keeps a copy; a 2.0+ RSDP wins over a 1.0 one. Returns 1 if the
   copy was taken (its checksum is good). Before acpi_init. */
int acpi_set_rsdp(const void *rsdp, unsigned len, int acpi2);

/* Find and map the tables (after vmm_init). Returns how many. */
int acpi_init(void);

/* The table with this signature ("FACP", "HPET", "APIC", "DSDT"...), or
   NULL. Mapped whole and checked. */
const struct acpi_sdt *acpi_find(const char *sig);

/* Table i (from 0), and its physical address; NULL past the last. */
const struct acpi_sdt *acpi_table(int i, uint64_t *phys);

/* The RSDP's revision (0: ACPI 1.0) and OEM id (6 characters, no NUL);
   -1 when there are no ACPI tables. */
int acpi_rsdp_info(char oemid[6]);
