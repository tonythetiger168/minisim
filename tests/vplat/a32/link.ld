/* link.ld - the bare-metal a7 tests: everything in RAM at 0x40000000 */
ENTRY(_start)
SECTIONS {
    . = 0x40000000;
    .text : { *(.text*) *(.rodata*) *(.data*) }
    .bss : { *(.bss*) }
}
