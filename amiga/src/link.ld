/* Program and data go from 1000 up to 1FFFF at most, variables to the top of chip memory below the
 * stacks: see hw.h for what lies between. */
SECTIONS {
  . = 0x1000;
  .text : { build/start.o(.text) *(.text*) *(.rodata*) *(.data*) }
  . = ALIGN(4);
  _text_end = .; /* pair_tab takes what is left, see main.c */
  ASSERT(. <= 0x20000, "program too large")
  . = 0xec800;
  .bss : { __bss_start = .; *(.bss*) *(COMMON) . = ALIGN(4); _end = .; }
  ASSERT(. <= 0xfd000, "too many variables")
  /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
}
