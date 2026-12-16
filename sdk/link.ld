ENTRY(_start)
SECTIONS {
  . = 0x00100000;                 /* where PS2 executables normally load */
  .text   : { *(.text.start) *(.text*) }
  .rodata : { *(.rodata*) }
  .data   : { *(.data*) *(.sdata*) }
  _gp = ALIGN(16) + 0x7FF0;
  .bss    : { _bss_start = .; *(.sbss*) *(.bss*) *(COMMON) . = ALIGN(4); _end = .; }
  _stack_top = 0x01F00000;
  /DISCARD/ : { *(.MIPS.abiflags) *(.reginfo) *(.pdr) *(.comment) }
}
