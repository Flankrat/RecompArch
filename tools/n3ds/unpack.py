# SPDX-License-Identifier: GPL-3.0-or-later
"""Takes a Nintendo 3DS program apart for the recompiler: the same pieces as recomparch_n3ds_unpack (tools/n3ds_unpack,
runtime/n3ds/loader/n3ds_program.cpp, whose rules these are), for the player's PC, where a build has only Python.

  python tools/n3ds/unpack.py GAME FOLDER

GAME: a .3dsx, or a .cxi, .3ds or .cci that is readable. Nothing is decrypted here and nothing may be added that does:
an encrypted file is refused with a sentence. FOLDER gets text.bin, readonly.bin, data.bin, the code modules and
program.json (recompile.py reads them).
"""
import argparse
import contextlib
import hashlib
import json
import mmap
import os
import struct
import sys

PAGE = 0x1000
MOST = 128 << 20
BASE = 0x100000         # where every program starts


class Unreadable(OSError):
    """str(e) is a sentence for the player"""


def _damaged(what):
    return Unreadable(f'This 3DS file is damaged or incomplete ({what}).')


def _u32(data, at):
    return struct.unpack_from('<I', data, at)[0]


def _pages(size):
    return (size + PAGE - 1) & ~(PAGE - 1)


def _part(data, at, size):
    if at + size > len(data):
        raise _damaged('it ends too early')
    return bytes(data[at:at + size])


def _names(smdh):
    """The icon file's title, in English if there is one"""
    if len(smdh) < 8 + 16 * 0x200 or smdh[:4] != b'SMDH':
        return ''
    for language in (1, 0, *range(2, 16)):
        at = 8 + language * 0x200
        for start, size in ((at, 0x80), (at + 0x80, 0x100)):
            text = smdh[start:start + size].decode('utf-16-le', 'replace').split('\0')[0].replace('\n', ' ')
            if text:
                return text
    return ''


def _modules(data, at, end):
    """Code modules (.cro, .crs) among the files of the RomFS that lies in data[at:end]: [(name, bytes)]"""
    head = data[at:min(at + 0x28, end)]
    if len(head) < 0x28 or _u32(head, 0) != 0x28:
        return []
    table, size, files = _u32(head, 0x1C), _u32(head, 0x20), _u32(head, 0x24)
    entries, found, k, room = data[at + table:min(at + table + size, end)], [], 0, end - at
    while k + 0x20 <= len(entries):
        offset, length = struct.unpack_from('<QQ', entries, k + 8)
        name_size = _u32(entries, k + 28)
        name = bytes(entries[k + 0x20:k + 0x20 + name_size]).decode('utf-16-le', 'replace')
        if at + files + offset + length > end and length:
            raise _damaged("some of the program's files are missing")
        if name.lower().endswith(('.cro', '.crs')):
            room -= length                  # (many names for the same bytes would grow without end)
            if room < 0:
                raise _damaged('its files overlap')
            found.append((name, bytes(data[at + files + offset:at + files + offset + length])))
        k += 0x20 + ((name_size + 3) & ~3)
    return found


def _homebrew(data):
    """3DSX: a program that can be moved, put at BASE"""
    head, table_head = struct.unpack_from('<HH', data, 4)
    sizes = [_u32(data, 0x10 + 4 * i) for i in range(3)]        # (data: with the zeroed part)
    zeroed = _u32(data, 0x1C)
    if head < 0x20 or table_head < 8 or table_head & 3 or sizes[0] < 4 or max(sizes) > MOST or zeroed > sizes[2]:
        raise _damaged('its header makes no sense')
    starts = [0, _pages(sizes[0]), _pages(sizes[0]) + _pages(sizes[1])]
    end = starts[2] + _pages(sizes[2])
    tables = _part(data, head, 3 * table_head)
    at, parts = head + len(tables), []
    for i in range(3):
        parts.append(bytearray(_part(data, at, sizes[i] - (zeroed if i == 2 else 0))))
        at += len(parts[i])
    # words that hold an offset into the program and need its address (first table) or their distance to it (second):
    # "skip so many words, patch so many"
    for i, part in enumerate(parts):
        for table in range(table_head // 4):
            count = _u32(tables, i * table_head + 4 * table)
            entries = _part(data, at, 4 * count)
            at += len(entries)
            if table > 1:
                continue
            word = 0
            for skip, patch in struct.iter_unpack('<HH', entries):
                word += skip
                for word in range(word, word + patch):
                    if word * 4 + 4 > len(part):
                        raise _damaged('a relocation points outside the program')
                    value = _u32(part, word * 4)
                    kind, target = value >> 28, value & 0x0FFFFFFF
                    if target > end:
                        raise _damaged('a relocation points outside the program')
                    if kind > table:
                        raise _damaged('it has an unknown kind of relocation')
                    value = BASE + target - ((BASE + starts[i] + word * 4) if table else 0)
                    struct.pack_into('<I', part, word * 4, value & (0x7FFFFFFF if kind else 0xFFFFFFFF))
                word += bool(patch)
    name, found = '', []
    if head >= 0x2C:
        icon, icon_size, files = struct.unpack_from('<III', data, 0x20)
        name = _names(bytes(data[icon:icon + icon_size])) if icon_size <= 0x10000 else ''
        if files and files < len(data):
            found = _modules(data, files, len(data))
    return {'name': name, 'parts': [(BASE + starts[i], _pages(sizes[i]), bytes(parts[i])) for i in range(3)], 'modules': found}


def decompress(code):
    """The code of a program from a game card: LZ77 written from the end backwards"""
    bad = _damaged("the program's code can't be unpacked")
    if len(code) < 8:
        raise bad
    packed, grows = _u32(code, len(code) - 8), _u32(code, len(code) - 4)
    foot, packed = packed >> 24, packed & 0xFFFFFF
    if foot < 8 or foot > packed or packed > len(code) or grows > MOST or packed + grows > 9 * (packed - foot):
        raise bad
    out = bytearray(len(code) + grows)
    start = len(code) - packed
    out[:start] = code[:start]
    at, to = len(code) - foot, len(out)
    while at > start:
        at -= 1
        kinds = code[at]
        for _ in range(8):
            if at <= start:
                break
            if not kinds & 0x80:
                if to <= start:
                    raise bad
                at, to = at - 1, to - 1
                out[to] = code[at]
            else:
                if at < start + 2:
                    raise bad
                at -= 2
                pair = code[at] | code[at + 1] << 8
                length, distance = (pair >> 12) + 3, (pair & 0xFFF) + 3
                if to < start + length or to - 1 + distance >= len(out):
                    raise bad
                for to in range(to - 1, to - 1 - length, -1):
                    out[to] = out[to + distance]
            kinds <<= 1
    if to != start:
        raise bad
    return bytes(out)


def _card(data, base):
    """NCCH: the container of one program"""
    head = _part(data, base, 0x200)
    if head[0x100:0x104] != b'NCCH':
        raise _damaged("the program's header isn't one")
    flags = head[0x188:0x190]
    if flags[6] > 8:
        raise _damaged('the header has an impossible unit size')
    unit = 0x200 << flags[6]
    exefs, exefs_size, exefs_hashed = (_u32(head, k) * unit for k in (0x1A0, 0x1A4, 0x1A8))
    romfs, romfs_size, romfs_hashed = (_u32(head, k) * unit for k in (0x1B0, 0x1B4, 0x1B8))
    if not flags[5] & 2 or not _u32(head, 0x180) or not exefs_size:
        raise Unreadable('This 3DS file holds no game that can be run, only data (a manual or an add-on).')
    extended = _part(data, base + 0x200, 0x800)
    files = _part(data, base + exefs, 0x200)

    # (as the loader: a file without the mark "not encrypted" is only taken if every hash says that it is readable)
    def matches(at, size, expected):
        return at + size <= len(data) and hashlib.sha256(data[at:at + size]).digest() == expected
    readable = matches(base + 0x200, 0x400, head[0x160:0x180]) and matches(base + exefs, exefs_hashed, head[0x1C0:0x1E0])
    code = icon = None
    for i in range(8):
        name, offset, size = struct.unpack_from('<8sII', files, 0x10 * i)
        if not size:
            continue
        if 0x200 + offset + size > exefs_size:
            readable = False
            continue
        at = base + exefs + 0x200 + offset
        readable &= matches(at, size, files[0x1E0 - 0x20 * i:0x200 - 0x20 * i])
        if name.rstrip(b'\0') == b'.code':
            code = _part(data, at, size)
        elif name.rstrip(b'\0') == b'icon' and size <= 0x10000:
            icon = _part(data, at, size)
    has_files = not flags[7] & 2 and romfs_size > PAGE
    if not flags[7] & 4:
        if has_files:
            readable &= matches(base + romfs, romfs_hashed, head[0x1E0:0x200])
        if not readable or code is None:
            raise Unreadable('This 3DS game file is encrypted, and RecompArch can\'t read encrypted files. It takes decrypted files made from '
                             'games you own.')
    if code is None:
        raise _damaged("the program's code is missing")
    if has_files and data[base + romfs:base + romfs + 4] != b'IVFC':
        raise _damaged("the game's files aren't readable")
    if extended[0x0D] & 1:
        code = decompress(code)
    parts, at = [], 0
    for i in range(3):
        address, pages, size = struct.unpack_from('<III', extended, 0x10 * (i + 1))
        zeroed = _pages(_u32(extended, 0x3C)) if i == 2 else 0
        if address & (PAGE - 1) or size > pages * PAGE or pages * PAGE > MOST or zeroed > MOST or address + pages * PAGE + zeroed > 0x40000000 or at + size > len(code):
            raise _damaged("the program's memory layout makes no sense")
        parts.append((address, pages * PAGE + zeroed, code[at:at + size]))
        at += pages * PAGE
    return {'name': _names(icon or b''), 'parts': parts, 'modules': _modules(data, base + romfs + PAGE, min(base + romfs + romfs_size, len(data))) if has_files else []}


@contextlib.contextmanager
def opened(path):
    """The file's bytes for take_apart, not read into memory: a game may have 4 GB, and most of it is never looked at"""
    with open(path, 'rb') as f:
        if not os.fstat(f.fileno()).st_size:
            yield b''
            return
        with mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as data:
            yield data


def take_apart(data):
    """The file's bytes -> {'name', 'parts': [(address, size in memory, bytes)] of code, read-only data and data, 'modules': [(name, bytes)]}"""
    if data[:4] == b'3DSX' and len(data) >= 0x20:
        return _homebrew(data)
    if len(data) >= 0x200 and data[0x100:0x104] == b'NCCH':
        return _card(data, 0)
    if len(data) >= 0x200 and data[0x100:0x104] == b'NCSD':     # (the first partition is the game; the others are never opened)
        offset, size = struct.unpack_from('<II', data, 0x120)
        if not size or data[0x18E] > 8:
            raise Unreadable('This 3DS card image has no game in it.')
        return _card(data, offset * (0x200 << data[0x18E]))
    if data[:12] == struct.pack('<III', 0x2020, 0, 0xA00):
        raise Unreadable("This is an installable package (CIA), which RecompArch can't read. It takes decrypted .3ds, .cci and .cxi files made from games "
                         'you own.')
    raise Unreadable("This isn't a Nintendo 3DS game file.")


def write(program, folder):
    """What recomparch_n3ds_unpack writes, as far as recompile.py reads it"""
    os.makedirs(folder, exist_ok=True)
    info = {'name': program['name'], 'entry': program['parts'][0][0], 'modules': []}

    def put(name, data):
        with open(os.path.join(folder, name), 'wb') as f:
            f.write(data)
        return name
    for key, name, (address, size, data) in zip(('text', 'readOnly', 'data'), ('text.bin', 'readonly.bin', 'data.bin'), program['parts']):
        info[key] = {'address': address, 'memorySize': size, 'file': put(name, data)}
    for k, (name, data) in enumerate(program['modules']):       # (numbered: a name inside a game is not to be trusted as a file name)
        info['modules'].append({'name': name, 'file': put(f'module_{k}.bin', data)})
    with open(os.path.join(folder, 'program.json'), 'w', encoding='utf-8', newline='\n') as f:
        json.dump(info, f, indent=1)
    return info


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('game')
    ap.add_argument('folder')
    args = ap.parse_args()
    try:
        with opened(args.game) as data:
            info = write(take_apart(data), args.folder)
    except Unreadable as e:
        sys.exit(str(e))
    print(f'{info["name"]}: {len(info["modules"])} modules')


if __name__ == '__main__':
    main()
