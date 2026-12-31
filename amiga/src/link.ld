/* Program and data go from 1000 up to 1FFFF at most, variables to the top of chip memory below the
 * stacks: see hw.h for what lies between. mkadf.py checks the sizes. */
SECTIONS {
  . = 0x1000;
  .text : { build/start.o(code) *(CODE code) *(DATA data) *(.text) *(.data) }
  . = ALIGN(4);
  _text_end = .; /* a table of text_pair takes what is left if it fits, see main.c */
  . = 0xec800;
  .bss (NOLOAD) : {
    __bss_start = .;
    _SDA_BASE_ = . + 0x7ffe; /* a4: reaches the first 64K */
    *(__MERGED) *(vars) *(.bss) *(BSS bss) *(.bssfar) *(COMMON)
    . = ALIGN(4);
    _end = .;
  }
}
