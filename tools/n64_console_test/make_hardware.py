#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Makes hardware.inc, the test's Nintendo 64 program, from hardware.c. The pinned LLVM has no MIPS target on every
system, so the result is kept in the repository.

  python tools/n64_console_test/make_hardware.py      (needs a clang with MIPS support, ld.lld and llvm-objcopy)
"""
import os
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
BASE = 0x80001000


def main():
    if len(sys.argv) > 1:
        sys.exit(__doc__)
    with tempfile.TemporaryDirectory() as tmp:
        obj, elf, code = (os.path.join(tmp, n) for n in ('o', 'elf', 'bin'))
        subprocess.run(['clang', '--target=mips-none-elf', '-march=mips3', '-mabi=n32', '-O2', '-G0', '-mno-abicalls', '-fno-pic',
                        '-ffreestanding', '-fno-builtin', '-w', '-c', os.path.join(HERE, 'hardware.c'), '-o', obj], check=True)
        subprocess.run(['ld.lld', '-m', 'elf32btsmipn32', '--defsym', f'BASE={BASE:#x}', '-e', '_start', '-T',
                        os.path.join(HERE, 'hardware.ld'), obj, '-o', elf], check=True)
        subprocess.run(['llvm-objcopy', '-O', 'binary', '-j', '.all', elf, code], check=True)
        symbols = subprocess.run(['llvm-readelf', '-sW', elf], check=True, capture_output=True, text=True).stdout
        with open(code, 'rb') as f:
            data = f.read()
    result = next(line.split()[1] for line in symbols.splitlines() if line.endswith(' result'))
    header = bytearray(64)
    struct.pack_into('>III', header, 0, 0x80371240, 0xF, BASE)
    header[0x20:0x34] = b'HARDWARE TEST'.ljust(20)
    header[0x3B:0x3F] = b'NHWE'
    words = struct.unpack(f'>{len(data) // 4}I', data)
    with open(os.path.join(HERE, 'hardware.inc'), 'w', encoding='ascii', newline='\n') as f:
        f.write('/* Made by make_hardware.py from hardware.c: the header (at 0) and the code (at 1000) of a cartridge. */\n')
        f.write(f'constexpr uint32_t kResults = 0x{result}u;\n')
        for name, values in (('kHeader', struct.unpack('>16I', header)), ('kCode', words)):
            f.write(f'constexpr uint32_t {name}[] = {{\n')
            f.writelines('    ' + ' '.join(f'0x{w:08X},' for w in values[i:i + 10]) + '\n' for i in range(0, len(values), 10))
            f.write('};\n')
    print(len(data), 'bytes of code')


if __name__ == '__main__':
    main()
