# SPDX-License-Identifier: GPL-3.0-or-later
"""Makes PSP program files (PRX) for the tests out of nothing: a few words of our own code, data, a
module info block, import and export tables and relocations in either format. No game or system file
is involved."""
import random
import struct

from psp import prx

PRX_TYPE = 0xFFA0


def packed(entries, own_segment):
    """Relocations [(place segment, place, type, address segment, low half or None)] as a PT_PSPREL2 list, in the
    plainest way the format allows: a 'go to' command with a full 32-bit place before every relocation."""
    flags = [0x04, 0x01, 0x11]          # go to a 32-bit place; relocate here; the same with a low half following
    types = [0, 1, 2, 3, 4, 5, 6, 7]
    seg_bits = 1
    while 1 << seg_bits < own_segment:
        seg_bits += 1
    out = bytearray(b'\0\0' + bytes([2, 4]) + bytes([len(flags) + 1] + flags) + bytes([len(types) + 1] + types))

    def command(flag, segment, kind):
        out.extend(struct.pack('<H', flag + 1 | segment << 2 | (kind + 1) << (2 + seg_bits)))
    for place_segment, place, kind, segment, low in entries:
        command(0, place_segment, 0)
        out.extend(struct.pack('<I', place))
        command(1 if low is None else 2, segment, kind)
        if low is not None:
            out.extend(struct.pack('<H', low & 0xFFFF))
    return bytes(out)


def packed_short(entries, own_segment):
    """The same in the short forms real programs use: a place as the distance from the one before, forwards
    or backwards, in what is left of the command or with 16 more bits; and one low half for several high ones."""
    flags = [0x04, 0x01, 0x03, 0x11, 0x13, 0x09, 0x0B]     # go to; here: small step, large step; each with its low half; with the last one
    types = [0, 1, 2, 3, 4, 5, 6, 7]
    seg_bits = 1
    while 1 << seg_bits < own_segment:
        seg_bits += 1
    head = 3 + seg_bits + 4
    small = 1 << 15 - head
    out = bytearray(b'\0\0' + bytes([3, 4]) + bytes([len(flags) + 1] + flags) + bytes([len(types) + 1] + types))
    at_segment, at, last = None, 0, None
    for place_segment, place, kind, segment, low in entries:
        if place_segment != at_segment:
            out += struct.pack('<HI', 1 | place_segment << 3, 0)
            at_segment, at = place_segment, 0
        step = place - at
        short = -small <= step < small
        again = kind == 4 and last == (4, low)
        form = (1 if short else 2) + (0 if low is None else 4 if again else 2)
        rest = step if short else step >> 16
        out += struct.pack('<H', (rest << head | (kind + 1) << 3 + seg_bits | segment << 3 | form + 1) & 0xFFFF)
        if not short:
            out += struct.pack('<H', step & 0xFFFF)
        if low is not None and not again:
            out += struct.pack('<H', low & 0xFFFF)
        at, last = place, (kind, low)
    return bytes(out)


def clean_packed_program(seed, pack):
    """A program with a packed list and nothing broken in it; pack: packed or packed_short."""
    rng = random.Random(seed)
    segments = [(0, rng.randbytes(0x24000), 5), (0x24000, rng.randbytes(0x800), 6)]
    entries, low = [], 0
    for _ in range(300):
        s = rng.randrange(2)
        near = [e for e in entries[-1:] if e[0] == s]
        place = rng.randrange(0, len(segments[s][1]), 4)
        if near and rng.random() < 0.7:         # mostly close to the one before, on either side
            place = max(0, min(len(segments[s][1]) - 4, near[0][1] + 4 * rng.randrange(-40, 60)))
        kind = rng.randrange(1, 8)
        if kind == 4 and not (entries and entries[-1][2] == 4 and rng.random() < 0.6):
            low = rng.getrandbits(16)
        entries.append((s, place, kind, rng.randrange(2), low if kind == 4 else None))
        if kind == 4 and rng.random() < 0.6:
            entries.append((s, min(place + 4, len(segments[s][1]) - 4), 4, rng.randrange(2), low))
    return build(segments, relocs2=pack(entries, 2), entry=0x10)


def table(entries):
    """The same relocations as the older table (types: prx.R_*)."""
    return b''.join(struct.pack('<II', place, kind | place_segment << 8 | segment << 16)
                    for place_segment, place, kind, segment, _low in entries)


def build(segments, info_at=None, relocs=(), relocs2=None, entry=0, kind=PRX_TYPE, with_sections=False, bss=0):
    """An ELF file. segments: [(vaddr, bytes, flags)]; info_at: (segment, offset in it) of the module info;
    relocs: an older table; relocs2: a packed list; with_sections: the table hangs on a section, as the
    free toolchain does it, instead of on a program header, as retail programs do."""
    extra = 0 if with_sections else bool(relocs) + bool(relocs2)
    phnum = len(segments) + extra
    at = 52 + 32 * phnum
    body, headers = b'', []
    for i, (vaddr, data, flags) in enumerate(segments):
        body += bytes(-(at + len(body)) % 16)
        offset = at + len(body)
        memory = len(data) + (bss if i == len(segments) - 1 else 0)
        paddr = 0
        if i == 0 and info_at is not None:
            paddr = info_at
        headers.append([prx.PT_LOAD, offset, vaddr, paddr, len(data), memory, flags, 16])
        body += data
    if info_at is not None:
        segment, offset = info_at
        headers[0][3] = headers[segment][1] + offset
    sections = b''
    lists = [(prx.PT_PSPREL1, relocs), (prx.PT_PSPREL2, relocs2)]
    for ptype, data in lists:
        if not data:
            continue
        offset = at + len(body)
        body += data
        if not with_sections:
            headers.append([ptype, offset, 0, 0, len(data), 0, 0, 16])
        elif ptype == prx.PT_PSPREL1:
            names = b'\0.text\0.rel.text\0.shstrtab\0'
            names_at = at + len(body)
            body += names
            text = headers[0]
            sections = (bytes(40) +
                        struct.pack('<10I', 1, 1, 6, text[2], text[1], text[4], 0, 0, 16, 0) +
                        struct.pack('<10I', 7, prx.SHT_PSPREL, 0, 0, offset, len(data), 0, 1, 4, 8) +
                        struct.pack('<10I', 17, 3, 0, 0, names_at, len(names), 0, 0, 1, 0))
    body += bytes(-(at + len(body)) % 4)
    shoff = at + len(body) if sections else 0
    header = b'\x7fELF\x01\x01\x01' + bytes(9) + struct.pack(
        '<HHIIIIIHHHHHH', kind, prx.EM_MIPS, 1, entry, 52, shoff, 0x10A23001, 52, 32, phnum, 40, len(sections) // 40, 3 if sections else 0)
    return header + b''.join(struct.pack('<8I', *h) for h in headers) + body + sections


def random_program(seed):
    """A program of random words with random relocations, right and wrong ones, in one of the two formats."""
    rng = random.Random(seed)
    segments, vaddr = [], 0
    for i in range(rng.choice((1, 2, 2, 3))):
        size = rng.randrange(16, 120) * 4
        segments.append((vaddr, rng.randbytes(size), 5 if i == 0 else 6))
        vaddr += size + rng.randrange(0, 64) * 4
        vaddr = (vaddr + 15) & ~15
    use_packed = seed % 2 == 1
    entries, own = [], len(segments)
    for _ in range(rng.randrange(1, 80)):
        s = rng.randrange(len(segments)) if rng.random() < 0.97 else rng.randrange(8 if not use_packed else 2)
        size = len(segments[s][1]) if s < len(segments) else 64
        place = rng.randrange(0, size, 4) if rng.random() < 0.97 else rng.randrange(0, size - 4)
        to = rng.randrange(len(segments))
        if use_packed:
            entries.append((s, place, rng.choice((0, 1, 2, 3, 4, 4, 5, 5, 6, 7)), to, rng.getrandbits(16) if rng.random() < 0.5 else None))
        else:
            entries.append((s, place, rng.choice((0, 1, 2, 2, 4, 4, 5, 5, 5, 6, 6, 6, 7)), to, None))
    if use_packed:
        return build(segments, relocs2=packed(entries, own), entry=0x10, bss=64)
    return build(segments, relocs=table(entries), entry=0x10, with_sections=seed % 4 == 0, bss=64)
