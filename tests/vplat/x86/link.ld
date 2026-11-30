ENTRY(_start)
SECTIONS {
  .tramp 0x8000 : { *(.tramp) }  /* smp.c: where the other processors start */
  . = 0x200000;
  .text : { *(.text.start) *(.text*) }
  .rodata : { *(.rodata*) }
  .data : { *(.data*) }
  .bss : { *(.bss*) *(COMMON) }
}
