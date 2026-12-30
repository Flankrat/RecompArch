#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Builds RecompArch's own GameCube test program (program.c) and lays it out as an installed game,
so the whole way a player's game takes can be tested where no game may be: on GitHub's machines.

  python tools/console_test/make_test_disc.py --hub <folder of the program> [--llvm <folder with clang and lld>]

writes <hub>/games/<NAME>/game/<ID>/ with sys/main.dol, boot.bin, bi2.bin, apploader.img, fst.bin
and files/readme.txt, all made here, and prints that folder. What comes next is what the hub does
for a game without a recipe (python tools/console_test/run_test.py does all of it):

  RECOMP_HUB_GAMES=<hub>/games python tools/build_game_code.py --game <SHORT> --new-game <that folder> ...

It needs a clang with the PowerPC target (LLVM's releases and most distributions' have it) and lld.
Nothing here comes from a game or from Nintendo's SDK.
"""
import argparse
import os
import shutil
import struct
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))

GAME_ID = 'GRTE00'        # G: GameCube, RT: "RecompArch test", E: 60 Hz; maker 00: none (no real game has it)
NAME = 'RecompArchTest'   # its folder in the hub
SHORT = 'x' + GAME_ID[:4].lower()   # its recipe's name (tools/new_game.py --local)
TITLE = 'RecompArch test program'
BASE = 0x80003100         # where GameCube programs start
GC_MAGIC = 0xC2339F3D     # at 0x1C of a GameCube disc header (tools/new_game.py)

LINKER_SCRIPT = f"""ENTRY(_start)
SECTIONS {{
  . = 0x{BASE:08X};
  .text : {{ *(.text.start) *(.text .text.*) }}
  . = ALIGN(32);
  .data : {{ *(.rodata .rodata.*) *(.sdata2 .sdata2.*) *(.data .data.*) *(.sdata .sdata.*) *(.got .got.*) }}
  . = ALIGN(32);
  .bss : {{ *(.sbss .sbss.*) *(.bss .bss.*) *(COMMON) }}
  /DISCARD/ : {{ *(.eh_frame*) *(.comment) *(.note*) *(.gnu*) *(.PPC.EMB*) }}
}}
"""


def elf_sections(data):
    """(entry address, [(address, contents or None for zeroed memory, size, runnable)]) of a 32-bit
    big-endian program: the sections that are in memory."""
    if data[:6] != b'\x7fELF\x01\x02':
        raise ValueError('not a 32-bit big-endian ELF file')
    entry, _, shoff = struct.unpack_from('>III', data, 0x18)
    entsize, count = struct.unpack_from('>HH', data, 0x2E)
    out = []
    for i in range(count):
        _, kind, flags, addr, off, size = struct.unpack_from('>IIIIII', data, shoff + i * entsize)
        if flags & 2 and size:   # SHF_ALLOC
            out.append((addr, None if kind == 8 else data[off:off + size], size, bool(flags & 4)))
    return entry, sorted(out)


def make_dol(elf):
    """The program as a .dol: a 0x100-byte header (7 code and 11 data sections: file offsets,
    addresses, sizes; then the zeroed area and the entry point) and the sections."""
    entry, sections = elf_sections(elf)
    header, body = bytearray(0x100), bytearray()
    code, data = 0, 7
    zero = []
    for addr, contents, size, runnable in sections:
        if contents is None:
            zero.append((addr, size))
            continue
        slot = code if runnable else data
        if runnable:
            code += 1
        else:
            data += 1
        if code > 7 or data > 18:
            raise ValueError('too many sections for a .dol')
        contents += bytes(-len(contents) % 32)
        struct.pack_into('>I', header, slot * 4, 0x100 + len(body))
        struct.pack_into('>I', header, 0x48 + slot * 4, addr)
        struct.pack_into('>I', header, 0x90 + slot * 4, len(contents))
        body += contents
    if zero:
        start = min(a for a, _ in zero)
        struct.pack_into('>II', header, 0xD8, start, max(a + n for a, n in zero) - start)
    struct.pack_into('>I', header, 0xE0, entry)
    return bytes(header + body)


def make_fst(files, first_offset):
    """A disc's file table for files in one folder: 12 bytes per entry (the root first), then the names."""
    names, entries, at = b'', b'', first_offset
    for name, contents in files:
        entries += struct.pack('>III', len(names), at, len(contents))
        names += name.encode('ascii') + b'\0'
        at += (len(contents) + 31) & ~31
    return struct.pack('>III', 0x01000000, 0, len(files) + 1) + entries + names


def make_boot(dol_offset, fst_offset, fst_size):
    """The disc header (0x440 bytes): game ID, magic number, title, where main.dol and the file table are."""
    boot = bytearray(0x440)
    boot[0:6] = GAME_ID.encode('ascii')
    struct.pack_into('>I', boot, 0x1C, GC_MAGIC)
    title = TITLE.encode('ascii')
    boot[0x20:0x20 + len(title)] = title
    struct.pack_into('>IIII', boot, 0x420, dol_offset, fst_offset, fst_size, fst_size)
    return bytes(boot)


def build_elf(llvm, work):
    """Compiles and links program.c; returns the ELF file's bytes."""
    import build_game_dll
    if os.name == 'nt' or llvm:
        llvm = build_game_dll.find_llvm(llvm)
        clang, lld = (os.path.join(llvm, build_game_dll.exe(n)) for n in ('clang', 'ld.lld'))
    else:
        dev = build_game_dll.find_llvm(None)
        clang, lld = (os.path.join(dev, n) for n in ('clang', 'ld.lld'))
    if not os.path.exists(lld):
        lld = shutil.which('ld.lld') or lld
    script, obj, elf = (os.path.join(work, 'program.' + e) for e in ('ld', 'o', 'elf'))
    with open(script, 'w') as f:
        f.write(LINKER_SCRIPT)
    subprocess.run([clang, '--target=powerpc-unknown-eabi', '-mcpu=750', '-O2', '-ffreestanding', '-nostdlibinc',
                    '-fno-pic', '-fno-builtin', '-ffp-contract=off', '-fno-asynchronous-unwind-tables', '-Wall',
                    '-c', os.path.join(HERE, 'program.c'), '-o', obj], check=True)
    subprocess.run([lld, '-m', 'elf32ppc', '-T', script, '--no-dynamic-linker', '-static', '-o', elf, obj], check=True)
    with open(elf, 'rb') as f:
        return f.read()


def make(hub, llvm=None):
    """The whole install; returns its folder (see the top)."""
    install = os.path.join(os.path.abspath(hub), 'games', NAME, 'game', GAME_ID)
    work = os.path.join(os.path.abspath(hub), 'games', NAME, 'program')
    for d in (work, os.path.join(install, 'sys'), os.path.join(install, 'files')):
        os.makedirs(d, exist_ok=True)
    dol = make_dol(build_elf(llvm, work))
    readme = b'RecompArch\'s own test program (tools/console_test of its source).\n'
    dol_offset = 0x2460
    fst_offset = (dol_offset + len(dol) + 0xFF) & ~0xFF
    fst_size = len(make_fst([('readme.txt', readme)], 0))
    fst = make_fst([('readme.txt', readme)], (fst_offset + fst_size + 0x7FF) & ~0x7FF)
    for name, contents in (('sys/main.dol', dol), ('sys/boot.bin', make_boot(dol_offset, fst_offset, fst_size)),
                           ('sys/bi2.bin', bytes(0x2000)), ('sys/apploader.img', bytes(0x20)), ('sys/fst.bin', fst),
                           ('files/readme.txt', readme)):
        with open(os.path.join(install, *name.split('/')), 'wb') as f:
            f.write(contents)
    return install


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--hub', required=True, help='the folder that gets games/ (the program\'s own)')
    ap.add_argument('--llvm', help='folder with clang and lld')
    a = ap.parse_args()
    print(make(a.hub, a.llvm))


if __name__ == '__main__':
    main()
