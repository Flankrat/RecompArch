# SPDX-License-Identifier: GPL-3.0-or-later
"""The MIPS front end: reads MIPS machine code and writes C for it. Shared by every console with a
MIPS processor (PlayStation, PlayStation 2 and its I/O processor, Nintendo 64, PSP).

  isa.py        what a word means: the table of instructions, one variant per processor
  semantics.py  the C an instruction becomes on the 32-bit R3000A
  flow.py       which words are code: functions, blocks, jump tables
  emit.py       functions as C source, with delay slots, and the tables the program finds them by

It knows the instruction set and nothing else: no memory map, no system calls, no console. The
generated C reaches the console through the macros runtime/mips/mips_state.h describes.
"""
