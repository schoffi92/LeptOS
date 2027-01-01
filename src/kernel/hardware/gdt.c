#include "gdt.h"
#include "smp.h"
#include "cpu.h"

_Static_assert(sizeof(struct tss) == 104, "TSS must be 104 bytes");

/* Defined in asm/gdt.asm */
struct gdt_ptr {
    uint16_t limit;
    uint64_t base;
} __attribute__((packed));
extern void gdt_load(const struct gdt_ptr *ptr, uint16_t code_sel, uint16_t data_sel);

/*
 * Descriptor layout (8 bytes): base and limit are split into pieces for
 * 1980s compatibility, and in 64-bit mode the CPU ignores them for code and
 * data segments anyway. What matters is the access byte and the flags.
 *
 * Access byte: P(7) DPL(6-5) S(4) Type(3-0)
 *   0x9B  kernel code: present, ring 0, code, readable, accessed
 *   0x93  kernel data: present, ring 0, data, writable, accessed
 *   0xFB  user code:   same with DPL 3
 *   0xF3  user data:   same with DPL 3
 * Flags (upper nibble of byte 6): G(3) D/B(2) L(1)
 *   0xA   code: 4 KiB granularity, L = 64-bit code segment
 *   0xC   data: 4 KiB granularity, 32-bit size bit (ignored in long mode)
 */
static uint64_t segment(uint8_t access, uint8_t flags)
{
    return 0xFFFFull                    /* limit 0..15  */
         | ((uint64_t)access << 40)
         | (0xFull << 48)               /* limit 16..19 */
         | ((uint64_t)flags << 52);
}


/*
 * The TSS followed by the I/O permission bitmap: one bit per I/O port
 * (65536 ports = 8 KiB), 1 = ring 3 may NOT use the port. Before an
 * in/out instruction in ring 3, the CPU looks up the port's bit here
 * (because RFLAGS.IOPL is 0). The bitmap must be followed by one extra
 * byte of all ones, since a 16- or 32-bit access checks several bits and
 * may read one byte past the end.
 */
#define IO_PORTS 65536

struct tss_block {
    struct tss tss;
    uint8_t io_bitmap[IO_PORTS / 8 + 1];
} __attribute__((packed, aligned(16)));

/* Each core has its own GDT and TSS: the TSS holds the stack its
   interrupts arrive on, and ltr marks a TSS descriptor "busy" (so its GDT
   is not const, and two cores cannot share one descriptor). */
static struct cpu_tables {
    uint64_t gdt[7] __attribute__((aligned(16)));
    struct tss_block tss_block;
} tables[SMP_MAX_CPUS];


/* Separate stack for the double fault handler, used via IST1. A double
   fault can mean the normal stack is broken (overflowed into the guard
   page), so the handler must not depend on it. */
static uint8_t double_fault_stack[16 * 1024] __attribute__((aligned(16)));

static void set_tss_descriptor(uint64_t *gdt, int index, uint64_t base, uint32_t limit)
{
    /* A system descriptor is 16 bytes in long mode: the low 8 bytes have
       the classic layout, the high 8 bytes hold base bits 32..63. */
    gdt[index] = (limit & 0xFFFF)
               | ((base & 0xFFFFFF) << 16)
               | ((uint64_t)0x89 << 40)         /* present, type 9: 64-bit TSS */
               | ((uint64_t)((limit >> 16) & 0xF) << 48)
               | (((base >> 24) & 0xFF) << 56);
    gdt[index + 1] = base >> 32;
}

void gdt_init_cpu(int cpu, uint64_t double_fault_stack_top)
{
    uint64_t *gdt = tables[cpu].gdt;
    struct tss_block *tb = &tables[cpu].tss_block;
    gdt[0] = 0;                         /* the null descriptor is required */
    gdt[1] = segment(0x9B, 0xA);        /* 0x08 kernel code */
    gdt[2] = segment(0x93, 0xC);        /* 0x10 kernel data */
    gdt[3] = segment(0xF3, 0xC);        /* 0x18 user data   */
    gdt[4] = segment(0xFB, 0xA);        /* 0x20 user code   */

    tb->tss.ist[IST_DOUBLE_FAULT - 1] = double_fault_stack_top;
    /* The bitmap starts right after the TSS. All ports denied to start
       with; the scheduler opens a driver's ports while the driver runs. */
    tb->tss.iomap_base = sizeof(struct tss);
    for (uint64_t i = 0; i < sizeof(tb->io_bitmap); i++)
        tb->io_bitmap[i] = 0xFF;
    set_tss_descriptor(gdt, 5, (uint64_t)tb, sizeof(*tb) - 1);   /* 0x28 */

    struct gdt_ptr ptr = { .limit = sizeof(tables[cpu].gdt) - 1, .base = (uint64_t)gdt };
    gdt_load(&ptr, GDT_KERNEL_CODE, GDT_KERNEL_DATA);

    __asm__ volatile("ltr %0" : : "r"((uint16_t)GDT_TSS));

    /* gdt_load put the null selector in GS, which may clear its base (it
       does on AMD and in QEMU): this processor's struct cpu again (smp.h). */
    wrmsr(0xC0000101, (uint64_t)&cpus[cpu]);    /* MSR_GS_BASE */
}

void gdt_init(void)
{
    gdt_init_cpu(0, (uint64_t)(double_fault_stack + sizeof(double_fault_stack)));
}

/* These two change this processor's TSS (smp.h): each has its own, with
   its own kernel stack pointer and port bitmap. */
#define tss_block (&tables[this_cpu()->index].tss_block)

void tss_set_kernel_stack(uint64_t rsp0)
{
    tss_block->tss.rsp[0] = rsp0;
}

void tss_set_io_ports(uint16_t first, uint16_t count, int allowed)
{
    for (uint32_t port = first; port < (uint32_t)first + count && port < IO_PORTS; port++) {
        uint8_t bit = (uint8_t)(1 << (port % 8));
        if (allowed)
            tss_block->io_bitmap[port / 8] &= (uint8_t)~bit;
        else
            tss_block->io_bitmap[port / 8] |= bit;
    }
}
