/* user.ld - layout of a LeptOS user program.
 *
 * Programs start at 0x400000. Code, read-only data and writable data go
 * into separate segments, each starting on its own page, so the ELF loader
 * can give each page exactly the permissions of its segment:
 *   text    r-x
 *   rodata  r--
 *   data    rw-   (.data from the file, then .bss: zero-filled, not in the file)
 */

OUTPUT_FORMAT(elf64-x86-64)
ENTRY(_start)

PHDRS
{
    text   PT_LOAD FLAGS(5);    /* PF_R | PF_X */
    rodata PT_LOAD FLAGS(4);    /* PF_R */
    data   PT_LOAD FLAGS(6);    /* PF_R | PF_W */
    tls    PT_TLS;              /* thread-local variables' template */
}

SECTIONS
{
    . = 0x400000;

    .text :
    {
        *(.text.start)
        *(.text .text.*)
    } :text

    . = ALIGN(4K);
    .rodata :
    {
        *(.rodata .rodata.*)
    } :rodata

    /* Constructors and destructors: lists of functions to call before main
       and after exit (__attribute__((constructor)), C++ globals). KEEP:
       nothing refers to them by name, so --gc-sections would drop them.
       posix_start runs them; native programs have none. */
    .init_array :
    {
        PROVIDE_HIDDEN(__init_array_start = .);
        KEEP(*(SORT_BY_INIT_PRIORITY(.init_array.*)))
        KEEP(*(.init_array))
        PROVIDE_HIDDEN(__init_array_end = .);
    } :rodata
    .fini_array :
    {
        PROVIDE_HIDDEN(__fini_array_start = .);
        KEEP(*(SORT_BY_INIT_PRIORITY(.fini_array.*)))
        KEEP(*(.fini_array))
        PROVIDE_HIDDEN(__fini_array_end = .);
    } :rodata

    . = ALIGN(4K);
    /* Thread-local variables (__thread): the template every thread's copy
       starts from -- .tdata's values, then .tbss's zeros (which take no
       room here). The kernel makes the main thread's copy (PT_TLS). */
    .tdata :
    {
        *(.tdata .tdata.*)
    } :data :tls
    .tbss :
    {
        *(.tbss .tbss.*)
    } :data :tls

    .data :
    {
        *(.data .data.*)
    } :data

    .bss :
    {
        *(COMMON)
        *(.bss .bss.*)
    } :data

    /DISCARD/ :
    {
        *(.comment)
        *(.note .note.*)
        *(.eh_frame)
    }
}
