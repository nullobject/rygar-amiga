/* Program and data go from 1000 to 1FFFF, variables to the top of chip memory below the
 * stacks: see hw.h for what lies between. */
SECTIONS {
  . = 0x1000;
  .text : { build/start.o(.text) *(.text*) *(.rodata*) *(.data*) }
  ASSERT(. <= 0x20000, "program too large")
  . = 0xea000;
  .bss : { __bss_start = .; *(.bss*) *(COMMON) . = ALIGN(4); _end = .; }
  ASSERT(. <= 0xf8000, "too many variables")
  /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
}
