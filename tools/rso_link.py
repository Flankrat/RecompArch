# SPDX-License-Identifier: GPL-3.0-or-later
"""Links a Wii .rso module at build time, the way the SDK's RSO linker does at run time.

  python tools/rso_link.py <module.rso> <base> <bss> <stubs> <static.sel> <main.dol> [--verify <mem2_dump.bin>]
  python tools/rso_link.py --help

.rso modules (Black Knight's HOME menu, hbm_part.rso) link by symbol name instead of by
module number: the module imports names (OSReport, ...) that the static module exports,
and the static module is the disc's .sel file (the main program's export table). Layout
(all big-endian; the header is 0x58 bytes):
  sections:     (offset in the file, size) per index; offset 0 with a size is the .bss
  relocations:  12 bytes each: offset of the spot from the start of the loaded file,
                info = symbol << 8 | type, addend. Internal ones target a section of the
                module (symbol = section index); external ones target an import.
  imports:      (name offset, value, offset of its first external relocation)
  .sel exports: (name offset, value, section, hash); section k is main.dol's k-th section
                counted from 1 (text 1-7, data 8-18), 0xFFF1 means the value is absolute
base is where the file is loaded, bss the block the game gives its .bss, stubs the block of
jump stubs to main.dol (see link()); all three depend on the game's memory use, so they are
recorded once per release in the recipe (tools/modules.py).
--verify compares the result with a MEM2 dump taken after the game linked it.
"""
import struct
import sys

import rel_link
from rel_link import LinkedModule, apply_reloc

SHN_ABS = 0xFFF1


def _cstr(b, o):
    return b[o:b.index(b'\0', o)].decode('ascii', 'replace')


def dol_section_addrs(dol):
    """main.dol's 18 section addresses (text 0-6, data 7-17); 0 for unused ones."""
    return list(struct.unpack_from('>18I', dol, 72))


def sel_exports(sel, dol):
    """{name: (address, index in the export table)} of everything the static module
    (.sel) exports."""
    addrs = dol_section_addrs(dol)
    off, size, names = struct.unpack_from('>III', sel, 0x40)
    out = {}
    for k in range(size // 16):
        n, value, sec, _hash = struct.unpack_from('>IIII', sel, off + 16 * k)
        out[_cstr(sel, names + n)] = (value if sec == SHN_ABS else (addrs[sec - 1] + value) & 0xFFFFFFFF, k)
    return out


STUB_SIZE = 24   # stw r12,4(r1); lis r12,hi; addi r12,lo; mtctr r12; lwz r12,4(r1); bctr


def link(rso, base, bss, exports, stubs):
    """Links the .rso file `rso` (bytes) loaded at `base`, its .bss at `bss`, importing
    names from `exports` (sel_exports). A branch reaches only +-32 MB, too little from MEM2
    to main.dol, so the game's linker writes a jump stub per export of the static module
    (in export-table order, 24 bytes each) into a block at `stubs`, and branches (REL24)
    to an import go to its stub; other relocations use the real address."""
    nsec, secoff = struct.unpack_from('>II', rso, 8)
    prolog_sec = rso[0x20]   # the code section (the module's prolog lives there)
    int_off, int_size, ext_off, ext_size = struct.unpack_from('>IIII', rso, 0x30)
    imp_off, imp_size, imp_names = struct.unpack_from('>III', rso, 0x4C)
    secs = []
    for i in range(nsec):
        off, size = struct.unpack_from('>II', rso, secoff + 8 * i)
        execu = bool(off & 1) or i == prolog_sec
        off &= ~1
        if off:
            secs.append([base + off, size, execu, bytearray(rso[off:off + size])])
        elif size:
            secs.append([bss, size, False, None])
        else:
            secs.append([0, 0, False, None])

    def locate(addr):
        for i, (a, size, _, data) in enumerate(secs):
            if data is not None and a <= addr < a + size:
                return i, addr - a
        raise ValueError(f'relocation at {addr:08x} is outside the module')

    def apply_all(off, size, target):
        for k in range(size // 12):
            at, info, addend = struct.unpack_from('>III', rso, off + 12 * k)
            sym, typ = info >> 8, info & 0xFF
            sec, pos = locate(base + at)
            S = (target(sym, typ) + addend) & 0xFFFFFFFF
            apply_reloc(secs[sec], pos, typ, S, secs[sec][0] + pos)

    # internal: symbol = a section of the module
    apply_all(int_off, int_size, lambda sym, typ: secs[sym][0])
    # external: symbol = an import, found by name in the static module
    names = []
    for k in range(imp_size // 12):
        n, _value, _rel = struct.unpack_from('>III', rso, imp_off + 12 * k)
        names.append(_cstr(rso, imp_names + n))
    missing = sorted({n for n in names if n not in exports})
    if missing:
        raise ValueError(f'imports the static module doesn\'t export: {", ".join(missing[:8])}')
    def import_target(sym, typ):
        addr, index = exports[names[sym]]
        return stubs + STUB_SIZE * index if typ == rel_link.R_PPC_REL24 else addr
    apply_all(ext_off, ext_size, import_target)
    return LinkedModule(0, [(i, a, s, x, d) for i, (a, s, x, d) in enumerate(secs)])


def main(argv):
    if len(argv) < 6 or '-h' in argv or '--help' in argv:
        print(__doc__)
        return 0
    rso = open(argv[0], 'rb').read()
    exports = sel_exports(open(argv[4], 'rb').read(), open(argv[5], 'rb').read())
    m = link(rso, int(argv[1], 16), int(argv[2], 16), exports, int(argv[3], 16))
    begin, end, img = m.code_range()
    print(f'code {begin:08x}-{end:08x}, hash {rel_link.fnv1a64(img):016x}')
    if '--verify' in argv:
        dump = open(argv[argv.index('--verify') + 1], 'rb').read()
        return rel_link.verify(m, dump, 0x90000000)
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
