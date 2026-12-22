#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Makes genesis.bin from the sources (z80asm, binutils-m68k-linux-gnu).
set -e
cd "$(dirname "$0")"
z80asm -o z80prog.bin z80prog.s
m68k-linux-gnu-as -m68000 --register-prefix-optional -o genesis.o genesis.s
m68k-linux-gnu-ld -e 0 -Ttext=0 --oformat binary -o genesis.bin genesis.o
rm -f genesis.o z80prog.bin
