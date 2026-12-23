/* Program and data go from 1000 up, and 16384 bytes of buffers up to 1FFFF at most, variables to the top of chip memory below the
 * stacks: see hw.h for what lies between. */
SECTIONS {
  . = 0x1000;
  .text : { build/start.o(.text) *(.text*) *(.rodata*) *(.data*) }
  . = ALIGN(4);
  _text_end = .; /* pair_tab follows, see main.c */
  ASSERT(. + 16384 <= 0x20000, "program too large")
  . = 0xe9000;
  .bss : { __bss_start = .; *(.bss*) *(COMMON) . = ALIGN(4); _end = .; }
  ASSERT(. <= 0xf8000, "too many variables")
  /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
}
