ENTRY(pectin_arm64e_el1_shim)
MEMORY {
    fault (rx) : ORIGIN = fault_site, LENGTH = 40
    platform (rx) : ORIGIN = platform_base, LENGTH = platform_size
}
SECTIONS {
    .support : {
        *(.text.entry)
        *(.text .text.* .rodata .rodata.*)
        *(.irq_routes)
        . = ALIGN(64);
    } >platform =0x1f2003d5
    .dispatch : { KEEP(*(.dispatch)) } >fault
    .writable : { *(.data* .bss* COMMON .got* .dynamic* .rela*) } >platform
    /DISCARD/ : { *(.comment* .note* .eh_frame*) }
}
ASSERT(!SIZEOF(.writable), "EL1 support requires writable storage or relocations")
ASSERT(pectin_arm64e_el1_shim == ORIGIN(platform), "EL1 entry misplaced")
ASSERT(SIZEOF(.dispatch) == LENGTH(fault), "wrong exception dispatch length")
