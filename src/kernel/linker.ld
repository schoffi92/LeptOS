/* linker.ld - The lept kernel is a higher-half kernel.
 *
 * The image is linked for physical address 2 MiB ("load address", LMA),
 * but it is relocatable: GRUB may load it at any 2 MiB boundary instead
 * (asm/start.asm), and kernel_phys_offset says how far it moved.
 * Except for the small .boot section, the kernel is linked to run at
 * KERNEL_VMA + link address ("virtual address", VMA), in the top 2 GiB
 * of the address space. The lower half is left free for user programs.
 *
 * Every section starts and ends on a 4 KiB page boundary, so vmm_init can
 * give each one its own page permissions (code r-x, rodata r--, data rw-).
 */

OUTPUT_FORMAT(elf64-x86-64)
ENTRY(_start)

KERNEL_VMA = 0xFFFFFFFF80000000;

SECTIONS
{
    . = 2M;                     /* start.asm's LINK_BASE */
    kernel_phys_start = .;

    /* Runs before the jump to the higher half: linked at its physical
       address. The Multiboot2 header must be within the first 32 KiB. */
    .boot :
    {
        KEEP(*(.multiboot2))
        *(.boot)
    }

    . = ALIGN(4K);
    . += KERNEL_VMA;

    .text : AT(ADDR(.text) - KERNEL_VMA) ALIGN(4K)
    {
        text_start = .;
        *(.text .text.*)
        . = ALIGN(4K);
        text_end = .;
    }

    .rodata : AT(ADDR(.rodata) - KERNEL_VMA) ALIGN(4K)
    {
        rodata_start = .;
        *(.rodata .rodata.*)
        . = ALIGN(4K);
        rodata_end = .;
    }

    .data : AT(ADDR(.data) - KERNEL_VMA) ALIGN(4K)
    {
        data_start = .;
        *(.data .data.*)
    }

    .bss : AT(ADDR(.bss) - KERNEL_VMA) ALIGN(4K)
    {
        *(COMMON)
        *(.bss .bss.*)
        . = ALIGN(4K);
    }

    kernel_end = .;
    kernel_phys_end = kernel_end - KERNEL_VMA;

    /DISCARD/ :
    {
        *(.comment)
        *(.note .note.*)
        *(.eh_frame)
    }
}
