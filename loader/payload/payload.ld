ENTRY(_start)
SECTIONS
{
  . = 0xACE00000;
  .text : { *(.text.start) *(.text*) *(.rodata*) *(.data*) }
  . = 0xACE02100;
  .vec100 : { *(.vec100) }
  . = 0xACE02400;
  .vec400 : { *(.vec400) }
  . = 0xACE02600;
  .vec600 : { *(.vec600) }
  /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
}
