# SPDX-License-Identifier: GPL-2.0-or-later
"""Reads a program on a disc as a DOL: a .dol as it is, the DOL inside a .tgc file (the disc
image inside a disc that Nintendo's collection discs use for each game: Zelda: Collector's
Edition, the Ocarina of Time multi-pack; a small GameCube disc with its own header, file
table and main program), or an .elf turned into a DOL (its loadable segments).

  python tools/tgc.py <file.tgc|file.dol|file.elf> [<out.dol>]
  python tools/tgc.py --help

  python tools/tgc.py --files <file.tgc>

Prints the program's sections and entry point; with <out.dol>, writes the DOL there. --files
lists the files of the .tgc's own disc (its file table), with their sizes.
tools/regions.py (Executable) uses program_of() for a release's other programs (every
.dol/.tgc/.elf on the disc that is a program, recipe "executables", and the ones the runtime
noted), which are recompiled like releases of their own; text_hash() tells copies apart.

The .tgc header (big-endian; the layout Dolphin's DiscIO/TGCBlob.cpp reads):
  0x00 magic AE0F38A2, 0x08 header size (the embedded disc image starts after it),
  0x10/0x14 file table offset and size, 0x1C/0x20 the DOL's offset and size (offsets from the
  start of the .tgc file), 0x24 file area offset, 0x34 file area "virtual" offset.
"""
import hashlib
import struct
import sys

TGC_MAGIC = 0xAE0F38A2
ELF_MAGIC = b'\x7fELF'
# where a program's sections can be: MEM1 (GameCube and Wii) and MEM2 (Wii), cached addresses
_RAM = ((0x80000000, 0x81800000), (0x90000000, 0x94000000))


def dol_size(dol):
    """A DOL's size from its header: the end of its furthest section (text 0-6, data 0-10)."""
    offs = struct.unpack_from('>18I', dol, 0)
    sizes = struct.unpack_from('>18I', dol, 0x90)
    return max([0x100] + [o + s for o, s in zip(offs, sizes) if s])


def dol_of(path):
    """The DOL bytes of a .tgc file (or of a .dol file, unchanged)."""
    with open(path, 'rb') as fp:
        head = fp.read(0x38)
        if len(head) < 0x38 or struct.unpack_from('>I', head, 0)[0] != TGC_MAGIC:
            fp.seek(0)
            return fp.read()   # a plain .dol
        dol_off = struct.unpack_from('>I', head, 0x1C)[0]
        fp.seek(dol_off)
        header = fp.read(0x100)
        size = dol_size(header)
        fp.seek(dol_off)
        data = fp.read(size)
    if len(data) != size:
        raise ValueError(f'{path}: the DOL at {dol_off:#x} is cut off ({len(data)} of {size} bytes)')
    return data


def files(path):
    """The files of a .tgc's own disc, as {path: (offset in the .tgc file, size)} ('/' between
    folders, as the file table has them); {} for a file that isn't a .tgc. The file table gives
    "virtual" offsets (where the file would be on a disc of its own); the file is at
    offset - virtual file area offset (0x34) + file area offset (0x24), as Dolphin's
    DiscIO/TGCBlob.cpp works it out."""
    with open(path, 'rb') as fp:
        head = fp.read(0x38)
        if len(head) < 0x38 or struct.unpack_from('>I', head, 0)[0] != TGC_MAGIC:
            return {}
        fst_off, fst_size = struct.unpack_from('>2I', head, 0x10)
        area, virt = struct.unpack_from('>I', head, 0x24)[0], struct.unpack_from('>I', head, 0x34)[0]
        fp.seek(fst_off)
        fst = fp.read(fst_size)
    # the usual GameCube file table: 12-byte entries (entry 0: the root, its "size" is the
    # count), then the names; a folder entry's size is the index after its last entry
    count = struct.unpack_from('>I', fst, 8)[0]
    names = count * 12
    out, folders = {}, []   # folders: (path, index after its last entry)
    for i in range(1, count):
        word, off, size = struct.unpack_from('>3I', fst, i * 12)
        while folders and i >= folders[-1][1]:
            folders.pop()
        start = names + (word & 0xFFFFFF)
        name = fst[start:fst.index(b'\0', start)].decode('latin-1')
        full = '/'.join([f for f, _ in folders] + [name])
        if word >> 24:
            folders.append((name, size))
        else:
            out[full] = (off - virt + area, size)
    return out


def read_file(path, inner):
    """The bytes of file `inner` (a path from files()) of a .tgc's own disc."""
    off, size = files(path)[inner]
    with open(path, 'rb') as fp:
        fp.seek(off)
        data = fp.read(size)
    if len(data) != size:
        raise ValueError(f'{path}: {inner} is cut off ({len(data)} of {size} bytes)')
    return data


def elf_to_dol(elf):
    """A DOL made of a big-endian 32-bit PowerPC ELF's loadable segments (program headers,
    type PT_LOAD): executable ones become text sections, the others data sections, and the
    memory past their file bytes (p_memsz > p_filesz) the .bss; ValueError if it doesn't fit
    a DOL (7 text, 11 data sections) or isn't such an ELF."""
    if elf[:4] != ELF_MAGIC or elf[4] != 1 or elf[5] != 2:
        raise ValueError('not a big-endian 32-bit ELF')
    entry, phoff = struct.unpack_from('>II', elf, 0x18)
    phentsize, phnum = struct.unpack_from('>HH', elf, 0x2A)
    text, data, bss = [], [], []
    for i in range(phnum):
        p_type, p_off, p_vaddr, p_paddr, p_filesz, p_memsz, p_flags = struct.unpack_from(
            '>7I', elf, phoff + i * phentsize)
        if p_type != 1 or not p_memsz:   # PT_LOAD only
            continue
        if p_filesz:
            (text if p_flags & 1 else data).append((p_vaddr, elf[p_off:p_off + p_filesz]))
        if p_memsz > p_filesz:
            bss.append((p_vaddr + p_filesz, p_vaddr + p_memsz))
    if not text or len(text) > 7 or len(data) > 11:
        raise ValueError(f'{len(text)} code and {len(data)} data segments don\'t fit a DOL')
    head = bytearray(0x100)
    body = bytearray()
    for slot, (addr, b) in [(i, s) for i, s in enumerate(text)] + [(7 + i, s) for i, s in enumerate(data)]:
        off = 0x100 + len(body)
        body += b + bytes(-len(b) % 32)   # (sections 32-byte aligned in the file)
        struct.pack_into('>I', head, slot * 4, off)
        struct.pack_into('>I', head, 0x48 + slot * 4, addr)
        struct.pack_into('>I', head, 0x90 + slot * 4, len(b))
    if bss:
        lo, hi = min(b[0] for b in bss), max(b[1] for b in bss)
        struct.pack_into('>II', head, 0xD8, lo, hi - lo)
    struct.pack_into('>I', head, 0xE0, entry)
    return bytes(head + body)


def is_program(dol):
    """A DOL whose sections are in RAM, inside the file, with code, and whose entry point is in
    its code: a program the console can run (not some other file named .dol)."""
    if len(dol) < 0x100:
        return False
    offs = struct.unpack_from('>18I', dol, 0)
    addrs = struct.unpack_from('>18I', dol, 0x48)
    sizes = struct.unpack_from('>18I', dol, 0x90)
    entry = struct.unpack_from('>I', dol, 0xE0)[0]
    in_ram = lambda a, s: any(lo <= a and a + s <= hi for lo, hi in _RAM)
    has_text = False
    entry_ok = False
    for i in range(18):
        if not sizes[i]:
            continue
        if offs[i] < 0x100 or offs[i] + sizes[i] > len(dol) or not in_ram(addrs[i], sizes[i]):
            return False
        if i < 7:
            has_text = True
            entry_ok = entry_ok or addrs[i] <= entry < addrs[i] + sizes[i]
    return has_text and entry_ok


def program_of(path):
    """The program in a .dol, .tgc or .elf file, as DOL bytes; None if the file isn't one."""
    with open(path, 'rb') as fp:
        magic = fp.read(4)
    try:
        if magic == ELF_MAGIC:
            with open(path, 'rb') as fp:
                dol = elf_to_dol(fp.read())
        else:
            dol = dol_of(path)
    except (ValueError, struct.error):
        return None
    return dol if is_program(dol) else None


def text_hash(dol):
    """SHA-1 of a DOL's code (text sections, with their addresses): the same for copies of one
    program, whatever container or data they come with."""
    h = hashlib.sha1()
    offs = struct.unpack_from('>7I', dol, 0)
    addrs = struct.unpack_from('>7I', dol, 0x48)
    sizes = struct.unpack_from('>7I', dol, 0x90)
    for o, a, s in zip(offs, addrs, sizes):
        if s:
            h.update(struct.pack('>II', a, s))
            h.update(dol[o:o + s])
    return h.hexdigest()


def _sections(dol, text_only):
    """(address, file offset, size) of a DOL's sections (text only, or all)."""
    offs = struct.unpack_from('>18I', dol, 0)
    addrs = struct.unpack_from('>18I', dol, 0x48)
    sizes = struct.unpack_from('>18I', dol, 0x90)
    return [(addrs[i], offs[i], sizes[i]) for i in range(7 if text_only else 18) if sizes[i]]


def code_in(a, b, step=64):
    """How much of DOL a's code is in DOL b at the same addresses (0..1), from a sample of
    words every `step` bytes. A debug .elf left on a disc holds main.dol's code with a few
    words changed and its sections cut differently, so whole-section hashes differ while
    this says 1.0."""
    secs = _sections(b, False)
    total = same = 0
    for addr, off, size in _sections(a, True):
        for k in range(0, size - 3, step):
            total += 1
            at = addr + k
            for baddr, boff, bsize in secs:
                if baddr <= at < baddr + bsize - 3:
                    same += b[boff + at - baddr:boff + at - baddr + 4] == a[off + k:off + k + 4]
                    break
    return same / total if total else 0.0


def same_program(a, b):
    """The two DOLs are the same program (98% of each one's code is in the other)."""
    return code_in(a, b) >= 0.98 and code_in(b, a) >= 0.98


def describe(dol):
    """Lines describing a DOL's sections and entry point."""
    offs = struct.unpack_from('>18I', dol, 0)
    addrs = struct.unpack_from('>18I', dol, 0x48)
    sizes = struct.unpack_from('>18I', dol, 0x90)
    bss, bss_size, entry = struct.unpack_from('>3I', dol, 0xD8)
    lines = [f'entry {entry:08X}, bss {bss:08X}+{bss_size:X}, {len(dol)} bytes']
    for i in range(18):
        if sizes[i]:
            kind = f'text{i}' if i < 7 else f'data{i - 7}'
            lines.append(f'  {kind:6} {addrs[i]:08X}-{addrs[i] + sizes[i]:08X} (file {offs[i]:#x})')
    return lines


def main(argv):
    if not argv or argv[0] in ('-h', '--help'):
        print(__doc__)
        return 0
    if argv[0] == '--files':
        for name, (off, size) in sorted(files(argv[1]).items()):
            print(f'{off:#010x} {size:9,} {name}')
        return 0
    dol = program_of(argv[0])
    if dol is None:
        print(f'{argv[0]}: not a program (no DOL with code in RAM and its entry point in it)')
        return 1
    print('\n'.join(describe(dol)))
    print(f'code hash {text_hash(dol)}')
    if len(argv) > 1:
        with open(argv[1], 'wb') as fp:
            fp.write(dol)
        print(f'wrote {argv[1]}')
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
