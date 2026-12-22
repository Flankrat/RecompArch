# SPDX-License-Identifier: GPL-3.0-or-later
"""Reads a PBP package (EBOOT.PBP: how homebrew and downloaded PSP programs come).

  python tools/psp/pbp.py FILE        prints what is in it

A PBP is a header and up to eight files one after the other: the title block (PARAM.SFO), pictures, a
sound, the program and a data archive. read() gives them by name; sfo() reads a title block. Nothing
is decrypted: tools/psp/prx.py says so when the program inside is encrypted.
"""
import argparse
import struct
import sys

PARTS = ('PARAM.SFO', 'ICON0.PNG', 'ICON1.PMF', 'PIC0.PNG', 'PIC1.PNG', 'SND0.AT3', 'DATA.PSP', 'DATA.PSAR')


class PackageError(Exception):
    """The file can't be used; the text is for the player."""


def read(data):
    """{part name: bytes} of the parts that aren't empty."""
    if data[:4] != b'\0PBP':
        raise PackageError('This is not a PBP package.')
    if len(data) < 40:
        raise PackageError('The PBP package is cut off.')
    offsets = list(struct.unpack_from('<8I', data, 8)) + [len(data)]
    parts = {}
    for name, start, end in zip(PARTS, offsets, offsets[1:]):
        if not 40 <= start <= end <= len(data):
            raise PackageError('The PBP package is cut off or damaged.')
        if end > start:
            parts[name] = data[start:end]
    return parts


def sfo(data):
    """A PARAM.SFO's values: {'TITLE': 'text', 'DISC_ID': 'text', 'PARENTAL_LEVEL': number, ...}"""
    if data[:4] != b'\0PSF' or len(data) < 20:
        raise PackageError('This is not a PSP title block (PARAM.SFO).')
    keys, values, count = struct.unpack_from('<3I', data, 8)
    if 20 + 16 * count > len(data):
        raise PackageError('The title block (PARAM.SFO) is damaged.')
    result, budget = {}, len(data)       # (a damaged block can name the same bytes again and again)
    for i in range(count):
        key, kind, used, _room, value = struct.unpack_from('<HHIII', data, 20 + 16 * i)
        end = data.find(b'\0', keys + key, keys + key + 256)
        at = values + value
        budget -= used
        if keys + key >= len(data) or end < 0 or at + used > len(data) or budget < 0:
            raise PackageError('The title block (PARAM.SFO) is damaged.')
        name = data[keys + key:end].decode('ascii', 'replace')
        raw = data[at:at + used]
        if kind == 0x0404 and used >= 4:
            result[name] = struct.unpack_from('<I', raw)[0]
        elif kind == 0x0204:
            result[name] = raw.split(b'\0')[0].decode('utf-8', 'replace')
        else:
            result[name] = raw
    return result


def main(argv=None):
    parser = argparse.ArgumentParser(description='Shows what is in a PSP package (EBOOT.PBP).')
    parser.add_argument('file')
    args = parser.parse_args(argv)
    try:
        with open(args.file, 'rb') as f:
            parts = read(f.read())
        for name, part in parts.items():
            print(f'{name}: {len(part)} bytes')
        for key, value in sfo(parts['PARAM.SFO']).items() if 'PARAM.SFO' in parts else ():
            print(f'  {key} = {value!r}')
    except (OSError, PackageError) as error:
        print(error, file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
