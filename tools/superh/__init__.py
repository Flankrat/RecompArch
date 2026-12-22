# SPDX-License-Identifier: GPL-3.0-or-later
"""The shared SuperH front end: SH-4 (Dreamcast) and SH-2 (Saturn).

  isa.py    the instruction table: patterns, versions, costs, and each instruction's meaning as C
  cgen.py   turns the table into an interpreter, and guest code into C
  flow.py   finds code: functions, blocks, literal pools, switch tables

It knows the processor and nothing about a console: memory, timing, interrupts and system calls come
from the console's own header (runtime/superh/sh_state.h lists the names it can define).
"""
