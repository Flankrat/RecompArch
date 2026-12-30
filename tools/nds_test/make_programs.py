#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""make_programs.py: builds the Nintendo DS test programs from arm9.c and arm7.c, all written for RecompArch.

programs.inc holds the finished code of both processors, so that building the test needs no ARM compiler, and the right answers
from outside any DS emulator: the arithmetic program's come from qemu-arm (-cpu arm946), the moving code's are worked out here.
Needs Linux with clang, ld.lld, llvm-objcopy and qemu-arm.

  python3 make_programs.py                   writes programs.inc beside this file
  python3 make_programs.py --roms <folder>   writes .nds files, to look at in an emulator
"""
import argparse, os, struct, subprocess, tempfile

TESTS = {1: 'cpu', 2: 'pic2d', 3: 'input', 4: 'pic3d', 5: 'turns', 6: 'moves', 7: 'tone', 8: 'save', 9: 'divide', 10: 'busy', 11: 'flash', 12: 'draws'}
GAMES = ('save', 'busy', 'flash')   # laid out as cartridge games
HERE = os.path.dirname(os.path.abspath(__file__))


def run(*cmd):
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode:
        raise SystemExit(' '.join(cmd) + '\n' + r.stderr)
    return r.stdout


def compile_(src, arch, base, test, d):
    o, e, b = (os.path.join(d, x) for x in ('t.o', 't.elf', 't.bin'))
    run('clang', f'--target={arch}-none-eabi', '-ffreestanding', '-fno-builtin', '-O2', '-marm', '-mfloat-abi=soft', f'-DTEST={test}', '-c', src, '-o', o)
    ld = os.path.join(d, 't.ld')
    with open(ld, 'w') as f:
        f.write('SECTIONS { . = %#x; .text : { *(.start) *(.text*) *(.rodata*) *(.data*) *(.bss*) *(COMMON) } '
                '/DISCARD/ : { *(.ARM.*) *(.comment) } }' % base)
    run('ld.lld', '-T', ld, '-e', '_start', o, '-o', e)
    run('llvm-objcopy', '-O', 'binary', e, b)
    with open(b, 'rb') as f:
        data = f.read()
    return data + bytes(-len(data) % 4)


def crc16(data):
    crc = 0xFFFF
    for x in data:
        crc ^= x
        for _ in range(8):
            crc = crc >> 1 ^ (0xA001 if crc & 1 else 0)
    return crc


def rom(name, arm9, arm7):
    """As main.cpp's MakeRom: a homebrew file, or for GAMES the layout of a cartridge game."""
    game = name in GAMES
    at9, start = (0x4000, 0x800) if game else (0x200, 0)
    arm9 = bytes(start) + arm9
    at7 = (at9 + len(arm9) + 511) & ~511
    end = at7 + len(arm7)
    h = bytearray(0x200)
    h[0:12], h[12:16] = f'RATEST {name}'.upper().encode()[:12].ljust(12, b'\0'), b'UZCJ' if name == 'flash' else b'ZRAE' if game else b'####'
    struct.pack_into('<8I', h, 0x20, at9, 0x02000000 + start, 0x02000000, len(arm9), at7, 0x02380000, 0x02380000, len(arm7))
    struct.pack_into('<2I', h, 0x80, end, 0x200)
    struct.pack_into('<H', h, 0x15E, crc16(h[:0x15E]))
    data = bytearray(0x20000)
    data[0:0x200], data[at9:at9 + len(arm9)], data[at7:end] = h, arm9, arm7
    return bytes(data)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--roms')
    args = ap.parse_args()
    arm9, arm7 = os.path.join(HERE, 'arm9.c'), os.path.join(HERE, 'arm7.c')
    code = {}
    with tempfile.TemporaryDirectory() as d:
        for t, name in TESTS.items():
            code[name] = compile_(arm9, 'armv5te', 0x02000800 if name in GAMES else 0x02000000, t, d), compile_(arm7, 'armv4t', 0x02380000, t, d)
        e = os.path.join(d, 'host.elf')
        run('clang', '--target=armv5te-none-linux-gnueabi', '-ffreestanding', '-fno-builtin', '-nostdlib', '-static', '-fuse-ld=lld', '-O2', '-marm',
            '-DTEST=1', '-DHOST', arm9, '-o', e)
        sums = run('qemu-arm', '-cpu', 'arm946', e).split()
    v = 1
    for i in range(2000):   # arm9.c's TEST 6
        a = lambda x: (x * 3 + 7) & 0xFFFFFFFF
        b = lambda x: ((x - (x >> 31)) & 0xFFFFFFFF) ^ 0x55
        v = (b if i & 1 else a)(v)
        v = (a if i % 3 else b)(v)
    if args.roms:
        os.makedirs(args.roms, exist_ok=True)
        for name, (a9, a7) in code.items():
            with open(os.path.join(args.roms, name + '.nds'), 'wb') as f:
                f.write(rom(name, a9, a7))
        print('answers:', *sums, f'{v:08x}')
        return
    with open(os.path.join(HERE, 'programs.inc'), 'w', newline='\n') as f:
        f.write('// SPDX-License-Identifier: GPL-3.0-or-later\n// Made by make_programs.py from arm9.c and arm7.c: don\'t edit.\n')
        f.write(f'constexpr uint32_t kCpuAnswers[2] = {{ 0x{sums[0]}, 0x{sums[1]} }};   // qemu-arm\n')
        f.write(f'constexpr uint32_t kMovesAnswer = 0x{v:08x};\n')
        for name, both in code.items():
            for cpu, data in zip('97', both):
                words = struct.unpack(f'<{len(data) // 4}I', data)
                f.write(f'constexpr uint32_t k_{name}{cpu}[] = {{')
                for i, w in enumerate(words):
                    f.write(('\n    ' if i % 12 == 0 else ' ') + f'0x{w:x},')
                f.write('\n};\n')
        f.write('struct Program { const char* name; const uint32_t *arm9; size_t words9; const uint32_t* arm7; size_t words7; };\n')
        f.write('constexpr Program kPrograms[] = {\n')
        for name in code:
            f.write(f'    {{ "{name}", k_{name}9, std::size(k_{name}9), k_{name}7, std::size(k_{name}7) }},\n')
        f.write('};\n')


if __name__ == '__main__':
    main()
