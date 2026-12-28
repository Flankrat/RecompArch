#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Makes hardware.inc and family.inc, the tests' Nintendo 64 programs, from hardware.c and family.c. The pinned LLVM has no MIPS
target on every system, so the results are kept in the repository.

  python tools/n64_console_test/make_hardware.py      (needs a clang with MIPS support, ld.lld and llvm-objcopy)
  python tools/n64_console_test/make_hardware.py --library <hardware|family> <folder>
        the program in the .inc file recompiled as a game's library has it (tools/n64/recompile.py): cmake/n64.cmake runs this
"""
import os
import re
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
BASE = 0x80001000
# the name in the header, the game ID and the last byte (libdragon's way to say: 32 KB of save memory)
PROGRAMS = {'hardware': (b'HARDWARE TEST', b'NHWE', 0), 'family': (b'FAMILY TEST', b'NEDE', 0x30)}


def cartridge(name):
    """The cartridge file the tests make from a .inc file."""
    with open(os.path.join(HERE, name + '.inc'), encoding='ascii') as f:
        header, code = (re.findall(r'0x([0-9A-F]{8}),', part) for part in f.read().split('kCode[]'))
    rom = bytes.fromhex(''.join(header)).ljust(0x1000, b'\0') + bytes.fromhex(''.join(code))
    return rom.ljust(0x4000, b'\0')


def make(name):
    title, game, last = PROGRAMS[name]
    with tempfile.TemporaryDirectory() as tmp:
        obj, elf, code = (os.path.join(tmp, n) for n in ('o', 'elf', 'bin'))
        subprocess.run(['clang', '--target=mips-none-elf', '-march=mips3', '-mabi=n32', '-O2', '-G0', '-mno-abicalls', '-fno-pic',
                        '-ffreestanding', '-fno-builtin', '-w', '-c', os.path.join(HERE, name + '.c'), '-o', obj], check=True)
        subprocess.run(['ld.lld', '-m', 'elf32btsmipn32', '--defsym', f'BASE={BASE:#x}', '-e', '_start', '-T',
                        os.path.join(HERE, 'hardware.ld'), obj, '-o', elf], check=True)
        subprocess.run(['llvm-objcopy', '-O', 'binary', '-j', '.all', elf, code], check=True)
        symbols = subprocess.run(['llvm-readelf', '-sW', elf], check=True, capture_output=True, text=True).stdout
        with open(code, 'rb') as f:
            data = f.read()
    result = next(line.split()[1] for line in symbols.splitlines() if line.endswith(' result'))
    header = bytearray(64)
    struct.pack_into('>III', header, 0, 0x80371240, 0xF, BASE)
    header[0x20:0x34] = title.ljust(20)
    header[0x3B:0x3F] = game
    header[0x3F] = last
    words = struct.unpack(f'>{len(data) // 4}I', data)
    with open(os.path.join(HERE, name + '.inc'), 'w', encoding='ascii', newline='\n') as f:
        f.write(f'/* Made by make_hardware.py from {name}.c: the header (at 0) and the code (at 1000) of a cartridge. */\n')
        f.write(f'constexpr uint32_t kResults = 0x{result}u;\n')
        for table, values in (('kHeader', struct.unpack('>16I', header)), ('kCode', words)):
            f.write(f'constexpr uint32_t {table}[] = {{\n')
            f.writelines('    ' + ' '.join(f'0x{w:08X},' for w in values[i:i + 10]) + '\n' for i in range(0, len(values), 10))
            f.write('};\n')
    print(name, len(data), 'bytes of code')


def main():
    if len(sys.argv) == 4 and sys.argv[1] == '--library' and sys.argv[2] in PROGRAMS:
        sys.path.insert(0, os.path.dirname(HERE))
        from n64 import recompile
        print(recompile.library(cartridge(sys.argv[2]), 'game', sys.argv[3])[1])
        return
    if len(sys.argv) > 1:
        sys.exit(__doc__)
    for name in PROGRAMS:
        make(name)


if __name__ == '__main__':
    main()
