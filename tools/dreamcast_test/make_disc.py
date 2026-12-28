# SPDX-License-Identifier: GPL-3.0-or-later
"""Makes a Dreamcast disc image from a homebrew program, for tests: the hub installs, builds and plays it like a game's disc.

  python tools/dreamcast_test/make_disc.py program.elf out.gdi     a GD-ROM of five tracks: music in the second and the fourth, the
                                                                  game's files in the last one, as on discs with music
  python tools/dreamcast_test/make_disc.py program.elf out.cue     an ordinary CD of two sessions: music, then the program, out of
                                                                  order as a console wants it there
  python tools/dreamcast_test/make_disc.py program.elf out.cdi     the same CD in another kind of file
  python tools/dreamcast_test/make_disc.py program.elf out.iso     only that CD's second session, 2048-byte sectors
      [--title "MY PROGRAM"] [--disc 1/2] [--file NAME=PATH]...

(A .chd: chdman createcd -i out.gdi -o out.chd.) The program is an ELF file or the plain image from 8C010000 on. The disc has the console's
header with our own values, a file system with the program and DATA.BIN (100,000 made-up bytes), and nothing of the console maker's:
the place for its start-up code stays empty, because RecompArch's own system calls need none.
"""
import argparse
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from dreamcast import program as dreamcast_program      # noqa: E402

SECTOR, RAW = 2048, 2352
HIGH, SECOND = 45000, 11702         # where a GD-ROM's game begins, and a CD's second session behind 302 sectors of music
DATA = bytes((i * 2654435761 >> 24) & 255 for i in range(100000))


def out_of_order(data):
    """The program's file as an ordinary CD holds it (runtime/dreamcast/dc_disc.h DcDisc_InOrder, the other way round)"""
    out, at, random, block = bytearray(data), 0, len(data) & 0xFFFF, 2 << 20
    while block >= 32:
        while len(data) - at >= block:
            place, to = list(range(block // 32)), at
            for i in reversed(range(len(place))):
                random = (random * 2109 + 9273) & 0x7FFF
                other = ((random + 0xC000) & 0xFFFF) * i >> 16
                place[i], place[other] = place[other], place[i]
                out[to:to + 32] = data[at + place[i] * 32:at + place[i] * 32 + 32]
                to += 32
            at += block
        block //= 2
    return bytes(out)


def both(v, size):
    return v.to_bytes(size, 'little') + v.to_bytes(size, 'big')


def record(name, sector, size, folder=False):
    data = bytes(2) + both(sector, 4) + both(size, 4) + bytes([126, 12, 23, 0, 0, 0, 0, 2 if folder else 0, 0, 0]) + both(1, 2) + bytes([len(name)]) + name
    data += b'\0' * (len(data) % 2)
    return bytes([len(data)]) + data[1:]


def text(value, size):
    return value.encode('ascii', 'replace')[:size].ljust(size)


def area(base, title, number, files, elsewhere=None, boot='1ST_READ.BIN'):
    """(the area's first track, the files' sectors): the files begin at `elsewhere`, another track, or right behind the lists"""
    header = b'SEGA SEGAKATANA ' + text('RECOMPARCH TEST', 16) + text('0000 GD-ROM' + number, 16) + text('JUE', 8) + text('0000000', 8)
    header += text('TEST-0001', 10) + text('V1.000', 6) + text('20261223', 16) + text(boot, 16) + text('RECOMPARCH', 16) + text(title, 128)
    root = base + 20
    at = elsewhere if elsewhere is not None else base + 21
    listing = record(b'\0', root, SECTOR, True) + record(b'\1', root, SECTOR, True)
    body = b''
    for name, data in files:
        listing += record(name.encode() + b';1', at + len(body) // SECTOR, len(data))
        body += data + bytes(-len(data) % SECTOR)
    assert len(listing) <= SECTOR
    end = at + len(body) // SECTOR
    volume = b'\1CD001\1\0' + text('', 32) + text(title.upper().replace(' ', '_'), 32) + bytes(8) + both(end - base, 4) + bytes(32)
    volume += both(1, 2) + both(1, 2) + both(SECTOR, 2) + both(10, 4) + struct.pack('<II', base + 18, 0) + struct.pack('>II', base + 19, 0)
    volume = (volume + record(b'\0', root, SECTOR, True)).ljust(881, b' ') + b'\1'
    table = [bytes([1, 0]) + struct.pack(order + 'IH', root, 1) + b'\0\0' for order in '<>']
    sectors = [header] + [b''] * 15 + [volume, b'\xffCD001\1', *table, listing]
    return b''.join(s.ljust(SECTOR, b'\0') for s in sectors), body


def raw(first, data, mode=1):
    """Whole sectors, of Mode 1 or Mode 2 Form 1; their check bytes stay zero"""
    def bcd(v):
        return v // 10 << 4 | v % 10
    out = []
    for n in range(len(data) // SECTOR):
        t = first + n + 150
        out.append(b'\0' + b'\xff' * 10 + b'\0' + bytes([bcd(t // 4500), bcd(t // 75 % 60), bcd(t % 75), mode]) + (bytes([0, 0, 8, 0] * 2) if mode == 2 else b'')
                   + data[n * SECTOR:(n + 1) * SECTOR] + bytes(280 if mode == 2 else 288))
    return b''.join(out)


def tone(sectors, half, left=6000, right=3000):
    """Music: a square wave, `half` samples up and `half` down, the right side quieter than the left"""
    return b''.join(struct.pack('<hh', left, right) if i // half % 2 else struct.pack('<hh', -left, -right) for i in range(sectors * 588))


def gdi(name, title, number, files):
    """A GD-ROM: {file: bytes}. The tracks lie as the discs' do: two seconds without data between data and music"""
    low = 600                                       # the first area's data track; then 150 sectors of nothing and the music
    song = HIGH + 750
    last = song + 450 + 150
    boot, body = area(HIGH, title, number, files, elsewhere=last)
    tracks = [(0, 4, raw(0, b'\x31' * SECTOR * low)), (low + 150, 0, tone(300, 60)), (HIGH, 4, raw(HIGH, boot.ljust(600 * SECTOR, b'\0'))),
              (song, 0, tone(450, 50)), (last, 4, raw(last, body))]
    out = {f'{name}-track{i:02d}.{"bin" if kind else "raw"}': data for i, (_, kind, data) in enumerate(tracks, 1)}
    lines = [f'{i} {start} {kind} {RAW} "{file}" 0' for i, ((start, kind, _), file) in enumerate(zip(tracks, out), 1)]
    out[f'{name}.gdi'] = '\n'.join([str(len(tracks)), *lines, '']).encode()
    return out


def cue(name, music, data):
    sheet = (f'REM SESSION 01\nFILE "{name} (Track 1).bin" BINARY\n  TRACK 01 AUDIO\n    INDEX 01 00:00:00\n'
             f'REM SESSION 02\nFILE "{name} (Track 2).bin" BINARY\n  TRACK 02 MODE2/2352\n    PREGAP 00:02:00\n    INDEX 01 00:00:00\n')
    return {f'{name} (Track 1).bin': music, f'{name} (Track 2).bin': raw(SECOND, data, 2), f'{name}.cue': sheet.encode()}


def cdi(music, data, version=0x80000006):
    """DiscJuggler's kind of file: the tracks one after the other, each with two seconds of nothing in front, then the list of them
    (what its fields are: runtime/disc/disc_sheets.cpp OpenCdi). Mode 2 without the first 16 bytes of each sector."""
    whole = raw(SECOND, data, 2)
    forms = b''.join(whole[i + 16:i + RAW] for i in range(0, len(whole), RAW))
    out, listed = b'', struct.pack('<H', 2)
    for first, kind, code, size, content in ((0, 0, 2, RAW, music), (SECOND, 2, 1, 2336, forms)):
        count = len(content) // size
        out += bytes(150 * size) + content
        listed += struct.pack('<HI', 1, 0) + bytes([0, 0, 1, 0, 0, 0, 255, 255, 255, 255]) * 2 + bytes(4) + b'\x07own.cdi' + bytes(19 + 4 + 2)
        listed += struct.pack('<II6xI12xII16xI29x', 150, count, kind, first, 150 + count, code)
        listed += bytes(12) if version == 0x80000004 else bytes(5 + 4 + 13)
    return out + listed + struct.pack('<II', version, len(listed) + 8 if version == 0x80000006 else len(out))


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('program')
    ap.add_argument('out')
    ap.add_argument('--title', default='OWN PROGRAM')
    ap.add_argument('--disc', default='1/1')
    ap.add_argument('--file', action='append', default=[], metavar='NAME=PATH')
    a = ap.parse_args(argv)
    with open(a.program, 'rb') as f:
        code = dreamcast_program.image_of(f.read())
    files = [('DATA.BIN', DATA)]
    for spec in a.file:
        name, _, path = spec.partition('=')
        with open(path, 'rb') as f:
            files.append((name, f.read()))
    folder, file = os.path.split(a.out)
    name, ending = os.path.splitext(file)
    if ending == '.gdi':
        out = gdi(name, a.title, a.disc, [('1ST_READ.BIN', code), *files])
    elif ending in ('.cue', '.iso', '.cdi'):
        boot, body = area(SECOND, a.title, a.disc, [('1ST_READ.BIN', out_of_order(code)), *files])
        out = {file: boot + body} if ending == '.iso' else {file: cdi(tone(302, 50), boot + body)} if ending == '.cdi' else cue(name, tone(302, 50), boot + body)
    else:
        sys.exit('make_disc: the image must be a .gdi, .cue, .cdi or .iso')
    for path, data in out.items():
        with open(os.path.join(folder, path), 'wb') as f:
            f.write(data)
        print(f'{os.path.join(folder, path)}: {len(data)} bytes')


if __name__ == '__main__':
    main()
