/* The recorder runs where the loader copies it: PODRACE_BASE, as the PowerPC sees it. */
ENTRY(start)
SECTIONS {
  . = 0x92900000;
  .text : { KEEP(*(.header)) *(.text*) *(.rodata*) *(.data*) *(.sdata*) *(.bss*) *(.sbss*) *(COMMON) }
  ASSERT(. <= 0x92903000, "the recorder has outgrown PODRACE_CODE_SIZE")
  /DISCARD/ : { *(.eh_frame*) *(.comment*) }
}
