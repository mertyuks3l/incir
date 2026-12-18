/* Layout for the C test programs: everything from 0x10000 up. */
ENTRY(_start)
SECTIONS {
    . = 0x10000;
    .text : { *(.text.start) *(.text .text.*) }
    .rodata : { *(.rodata .rodata.* .srodata .srodata.*) }
    .data : { *(.data .data.* .sdata .sdata.*) }
    __global_pointer$ = . + 0x800;
    .bss : { *(.sbss .sbss.* .bss .bss.* COMMON) }
    _end = .;
}
