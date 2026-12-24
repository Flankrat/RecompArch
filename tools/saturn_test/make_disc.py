# SPDX-License-Identifier: GPL-3.0-or-later
"""Makes a Saturn disc image from a homebrew program (an ELF file), for tests: the hub installs, builds and plays it like a game's disc.

  python tools/saturn_test/make_disc.py program.elf out.cue [--title "MY PROGRAM"] [--disc 1/2] [--music] [--file name=path]...
  python tools/saturn_test/make_disc.py program.elf out.iso        2048-byte sectors, one track
  python tools/saturn_test/make_disc.py program.elf out.chd        not packed

The disc has the console's header with our own values, a file system with the program as its first file, and nothing of the
console maker's: the places for its start-up and security code stay empty, because RecompArch's own start-up program needs neither.
"""
import argparse
import os
import struct
import sys

SECTOR, RAW = 2048, 2352


def flat(elf):
    """(address, bytes) of an ELF program whose parts lie in one of the console's memories, as a disc loads it"""
    if elf[:6] != b'\x7fELF\x01\x02' or struct.unpack('>H', elf[18:20])[0] != 42:
        sys.exit('make_disc: this is not an ELF program for the Saturn')
    entry, table = struct.unpack('>II', elf[24:32])
    size, count = struct.unpack('>HH', elf[42:46])
    parts = [struct.unpack('>6I', elf[table + i * size:table + i * size + 24]) for i in range(count)]
    # (0x26000000 is the same memory as 0x06000000, past the processor's cache)
    entry &= 0x1FFFFFFF
    parts = [(address & 0x1FFFFFFF, elf[offset:offset + in_file]) for kind, offset, address, _, in_file, _ in parts if kind == 1 and in_file]
    start = min(a for a, _ in parts)
    out = bytearray(max(a + len(d) for a, d in parts) - start)
    for a, d in parts:
        out[a - start:a - start + len(d)] = d
    if entry != start:
        # a disc's program starts at its first byte: mov.l @(4,pc),r0; jmp @r0; nop; nop; the address
        out[:0] = struct.pack('>4HII', 0xD001, 0x402B, 9, 9, entry, 0)
        start -= 16
    return start, bytes(out)


def both(v, bytes_):
    return v.to_bytes(bytes_, 'little') + v.to_bytes(bytes_, 'big')


def record(name, sector, size, folder=False):
    data = struct.pack('BB', 0, 0) + both(sector, 4) + both(size, 4) + bytes([126, 12, 23, 0, 0, 0, 0]) + bytes([2 if folder else 0, 0, 0])
    data += both(1, 2) + bytes([len(name)]) + name
    data += b'\0' * (len(data) % 2)
    return bytes([len(data)]) + data[1:]


def make_iso(address, program, title, number, files=(), room=150):
    """The data track's sectors"""
    def text(value, size):
        return value.encode('ascii', 'replace')[:size].ljust(size)
    header = b'SEGA SEGASATURN ' + text('RECOMPARCH TEST', 16) + text('TEST-0001 V1.000', 16) + text('20261223CD-' + number, 16)
    header += text('JTUBKAEL', 16) + text('J', 16) + text(title, 112) + bytes(16)
    # (0xE0: the header's size; 0xE8, 0xEC: the stacks, 0: the usual ones, below 0x06002000 and 0x06001000; 0xF0: where the program goes)
    stack = address if 0x06001000 < address < 0x06002000 else 0
    header = header[:0xE0] + struct.pack('>8I', 0x1000, 0, stack, 0, address, 0, 0, 0)
    entries = [(b'0PROGRAM.BIN;1', program)] + [(name.encode() + b';1', data) for name, data in files]
    root, at = 20, 21
    listing = record(b'\0', root, SECTOR, True) + record(b'\1', root, SECTOR, True)
    body = b''
    for name, data in entries:
        listing += record(name, at, len(data))
        padded = data + bytes(-len(data) % SECTOR)
        body += padded
        at += len(padded) // SECTOR
    assert len(listing) <= SECTOR
    total = at + room
    volume = b'\1CD001\1\0' + text('SEGA SEGASATURN', 32) + text(title.upper().replace(' ', '_'), 32) + bytes(8) + both(total, 4) + bytes(32)
    volume += both(1, 2) + both(1, 2) + both(SECTOR, 2) + both(10, 4) + struct.pack('<II', 18, 0) + struct.pack('>II', 19, 0)
    volume += record(b'\0', root, SECTOR, True)
    volume = volume.ljust(881, b' ') + b'\1'
    table = bytes([1, 0]) + struct.pack('<IH', root, 1) + b'\0\0'
    table_be = bytes([1, 0]) + struct.pack('>IH', root, 1) + b'\0\0'
    sectors = [header.ljust(SECTOR, b'\0')] + [bytes(SECTOR)] * 15
    sectors += [volume.ljust(SECTOR, b'\0'), (b'\xffCD001\1').ljust(SECTOR, b'\0'), table.ljust(SECTOR, b'\0'), table_be.ljust(SECTOR, b'\0')]
    sectors += [listing.ljust(SECTOR, b'\0')]
    return b''.join(sectors) + body + bytes(room * SECTOR)


def raw(iso):
    """Whole Mode 1 sectors; their check bytes stay zero"""
    def bcd(v):
        return v // 10 << 4 | v % 10
    out = []
    for n in range(len(iso) // SECTOR):
        t = n + 150
        out.append(b'\0' + b'\xff' * 10 + b'\0' + bytes([bcd(t // 4500), bcd(t // 75 % 60), bcd(t % 75), 1]) + iso[n * SECTOR:(n + 1) * SECTOR] + bytes(288))
    return b''.join(out)


def tone(seconds):
    samples = [6000 if i // 50 % 2 else -6000 for i in range(44100 * seconds)]
    return b''.join(struct.pack('<hh', s, s) for s in samples)


def chd(tracks):
    """tracks: [(kind, sectors of 2352 bytes)]. A CHD of version 5 that isn't packed"""
    unit, hunk = 2448, 2448 * 8
    data, texts = bytearray(), []
    for number, (kind, content) in enumerate(tracks, 1):
        frames = len(content) // RAW
        for n in range(frames):
            s = content[n * RAW:(n + 1) * RAW]
            if kind == 'AUDIO':
                s = bytearray(s)
                s[0::2], s[1::2] = s[1::2], s[0::2]
            data += s + bytes(96)
        data += bytes(unit * (-frames % 4))
        texts.append(f'TRACK:{number} TYPE:{kind} SUBTYPE:NONE FRAMES:{frames} PREGAP:0 PGTYPE:MODE1 PGSUB:RW POSTGAP:0'.encode() + b'\0')
    logical = len(data)
    data += bytes(-len(data) % hunk)
    hunks = len(data) // hunk
    first = (124 + 4 * hunks + hunk - 1) // hunk
    table = b''.join(struct.pack('>I', first + k) for k in range(hunks)).ljust(first * hunk - 124, b'\0')
    meta_at = 124 + len(table) + len(data)
    meta = b''
    for k, t in enumerate(texts):
        after = meta_at + len(meta) + 16 + len(t)
        meta += b'CHT2' + struct.pack('>IQ', 0x01000000 | len(t), 0 if k + 1 == len(texts) else after) + t
    head = b'MComprHD' + struct.pack('>II4IQQQII', 124, 5, 0, 0, 0, 0, logical, 124, meta_at, hunk, unit)
    return head.ljust(124, b'\0') + table + data + meta


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('program')
    ap.add_argument('out')
    ap.add_argument('--title', default='OWN PROGRAM')
    ap.add_argument('--disc', default='1/1')
    ap.add_argument('--music', action='store_true', help='a second track with a tone of four seconds')
    ap.add_argument('--file', action='append', default=[], metavar='NAME=PATH')
    a = ap.parse_args(argv)
    with open(a.program, 'rb') as f:
        address, program = flat(f.read())
    files = []
    for spec in a.file:
        name, _, path = spec.partition('=')
        with open(path, 'rb') as f:
            files.append((name, f.read()))
    iso = make_iso(address, program, a.title, a.disc, files)
    base, ending = os.path.splitext(a.out)
    if ending == '.iso':
        out = {a.out: iso}
    elif ending == '.chd':
        out = {a.out: chd([('MODE1_RAW', raw(iso))] + ([('AUDIO', tone(4))] if a.music else []))}
    elif ending == '.cue':
        name = os.path.basename(base)
        sheet = f'FILE "{name} (Track 1).bin" BINARY\n  TRACK 01 MODE1/2352\n    INDEX 01 00:00:00\n'
        out = {f'{base} (Track 1).bin': raw(iso)}
        if a.music:
            sheet += f'FILE "{name} (Track 2).bin" BINARY\n  TRACK 02 AUDIO\n    INDEX 00 00:00:00\n    INDEX 01 00:02:00\n'
            out[f'{base} (Track 2).bin'] = bytes(150 * RAW) + tone(4)
        out[a.out] = sheet.encode()
    else:
        sys.exit('make_disc: the image must be a .cue, .iso or .chd')
    for path, data in out.items():
        with open(path, 'wb') as f:
            f.write(data)
        print(f'{path}: {len(data)} bytes')
    print(f'{len(program)} bytes at 0x{address:08X}')


if __name__ == '__main__':
    main()
