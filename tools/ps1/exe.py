# SPDX-License-Identifier: GPL-3.0-or-later
"""PlayStation programs ("PS-X EXE"): a 2048-byte header, then the bytes loaded at one address.

  exe = PsxExe.read(data)       raises ExeError with a sentence for the player when it isn't one
  exe.base, exe.data, exe.entry, exe.gp, exe.stack, exe.bss
  build(...)                    makes one (the tests' programs)
"""
import struct
from dataclasses import dataclass

MAGIC = b'PS-X EXE'
HEADER = 0x800
RAM = 0x200000


class ExeError(Exception):
    pass


@dataclass
class PsxExe:
    entry: int
    gp: int
    base: int       # where the bytes go
    data: bytes
    bss: tuple      # (address, size) the loader clears
    stack: int      # what sp and fp start as; 0: left as they are
    region: str     # the header's own line ("... for North America area")

    @staticmethod
    def read(data):
        if data[:8] != MAGIC:
            raise ExeError('This is not a PlayStation program (its first bytes are not "PS-X EXE").')
        if len(data) < HEADER:
            raise ExeError('This PlayStation program is cut off inside its header.')
        entry, gp, base, size = struct.unpack_from('<4I', data, 0x10)
        bss, bss_size, stack, stack_add = struct.unpack_from('<4I', data, 0x28)
        region = data[0x4C:HEADER].split(b'\0')[0].decode('ascii', 'replace')
        body = data[HEADER:HEADER + size]
        if len(body) < size:
            raise ExeError(f'This PlayStation program is cut off: its header promises {size} bytes, '
                           f'the file has {len(body)}.')
        at = base & 0x1FFFFFFF
        if base & 3 or entry & 3 or size & 3 or not size or at >= RAM or at + size > RAM:
            raise ExeError(f'This PlayStation program has an impossible header (load address {base:08X}, '
                           f'{size} bytes, start {entry:08X}).')
        if not base <= entry < base + size:
            raise ExeError(f'This PlayStation program starts at {entry:08X}, outside its own bytes.')
        return PsxExe(entry, gp, base, bytes(body), (bss, bss_size), (stack + stack_add) & 0xFFFFFFFF if stack else 0,
                      region)


def build(base, entry, code, gp=0, stack=0x801FFFF0, region='RecompArch test program'):
    code = bytes(code) + b'\0' * (-len(code) % 0x800)
    head = bytearray(HEADER)
    head[:8] = MAGIC
    struct.pack_into('<4I', head, 0x10, entry, gp, base, len(code))
    struct.pack_into('<2I', head, 0x30, stack, 0)
    head[0x4C:0x4C + len(region)] = region.encode('ascii')
    return bytes(head) + code
