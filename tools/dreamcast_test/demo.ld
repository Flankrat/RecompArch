/* SPDX-License-Identifier: GPL-3.0-or-later */
/* demo.c: one block at the address where the console puts a disc's program */
ENTRY(_start)
SECTIONS
{
    . = 0x8C010000;
    .text : { *(.start) *(.text .text.*) *(.rodata .rodata.*) }
    .data : { *(.data .data.*) . = ALIGN(4); }
    bss_start = .;
    .bss : { *(.bss .bss.* COMMON) . = ALIGN(4); }
    bss_end = .;
    /DISCARD/ : { *(.comment) *(.note*) *(.gnu*) *(.eh_frame*) }
}
