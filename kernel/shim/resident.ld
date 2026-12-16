/* The packer supplies the start and the extent covered by its cache clean.
   The live allocation includes zero-filled storage omitted from the image. */
ENTRY(_start)
MEMORY {
    resident : ORIGIN = resident_base, LENGTH = resident_bytes
}
PHDRS {
    code PT_LOAD FLAGS(5);
    state PT_LOAD FLAGS(6);
}

__stack_top = ORIGIN(resident) - 4096;
SECTIONS {
    .entry : { KEEP(*(.cpu_entry)) } >resident :code
    .vectors ALIGN(2048) : { KEEP(*(.cpu_vectors)) } >resident :code
    .text : { *(.text .text.*) } >resident :code
    .rodata ALIGN(16) : { *(.rodata .rodata.*) } >resident :code
    .data ALIGN(64) : { *(.data .data.*) } >resident :state
    .zero (NOLOAD) : ALIGN(16) {
        __zero_base = .;
        *(.bss .bss.* COMMON)
        . = ALIGN(16);
        __zero_limit = .;
    } >resident :state
    /DISCARD/ : { *(.comment* .note* .eh_frame* .ARM.attributes*) }
}
ASSERT(_start == ORIGIN(resident), "unexpected CPU entry")
ASSERT(SIZEOF(.vectors) == 2048 && el2_vectors == ADDR(.vectors), "invalid vector table")
ASSERT((__zero_base | __zero_limit) % 16 == 0, "unaligned zero fill")
