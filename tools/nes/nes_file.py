# SPDX-License-Identifier: GPL-3.0-or-later
"""Reads .nes files (iNES and NES 2.0), for the recompiler. The program itself reads them with
runtime/nes/nes_file.h; recomparch_nes_test checks that both say the same of the same files.

    f = read(data)          raises BadFile with a reason a player understands

A .nes file is a header of 16 bytes, perhaps 512 bytes called trainer, the program (PRG), the
pictures (CHR) and perhaps more. It has no checksum: what can be noticed is a header that makes no
sense, a file that is shorter than its header says or longer by a bank or more, and a program that is
empty. A wrong byte in the middle can't be. Written from the format's description in the NESdev
wiki ("INES", "NES 2.0"). Disk files (.fds) are a format of their own and need a file from the
console, so they are refused by name.
"""

from dataclasses import dataclass

LARGEST = 64 << 20

# the same order as NesFileResult in nes_file.h
OK, NOT_NES, OTHER_FORMAT, CUT_OFF, NO_PROGRAM, TOO_LARGE, TOO_LONG, EMPTY = range(8)
MESSAGES = (
    "",
    "This isn't a .nes file.",
    "This is a disk image, a music file or a UNIF file. Only .nes files are supported.",
    "This .nes file is cut off: it is shorter than its header says.",
    "This .nes file is damaged: its header names no program.",
    "This .nes file is damaged: its header names an impossible size.",
    "This .nes file is damaged: it holds more than its header says.",
    "This .nes file is damaged: its program is empty.",
)


class BadFile(ValueError):
    def __init__(self, result):
        super().__init__(MESSAGES[result])
        self.result = result


@dataclass
class NesFile:
    version: int      # 2: NES 2.0; 1: iNES; 0: iNES from before the header's second half meant anything
    mapper: int       # the number of the cartridge's board
    submapper: int
    trainer: bytes
    prg: bytes
    chr: bytes
    misc: int         # bytes of other chips behind them (only some NES 2.0 files and arcade games)
    extra: int        # bytes that belong to nothing
    prg_ram: int      # sizes in bytes; "save": keeps its contents when switched off
    prg_save_ram: int
    chr_ram: int
    chr_save_ram: int
    mirroring: int    # 0 horizontal, 1 vertical, 2 four screens
    battery: int
    console: int      # 0 NES/Famicom, 1 Vs. System, 2 PlayChoice-10, others: see the wiki's list
    timing: int       # 0 NTSC, 1 PAL, 2 both, 3 Dendy
    expansion: int    # what is plugged in, by the wiki's list


def _size(low, high, unit):
    """A size in the header; NES 2.0 can also give it as a power of two times 1, 3, 5 or 7."""
    if high == 15:
        return (1 << (low >> 2)) * ((low & 3) * 2 + 1)
    return (high << 8 | low) * unit


def _ram(shift):
    return 64 << shift if shift else 0


def read(data) -> NesFile:
    if data[:4] in (b"FDS\x1a", b"UNIF", b"NESM"):
        raise BadFile(OTHER_FORMAT)
    if len(data) < 16 or data[:4] != b"NES\x1a":
        raise BadFile(NOT_NES)
    h = data[:16]
    if h[7] & 0x0C == 8:
        version = 2
    else:  # old tools wrote their name over bytes 7 to 15
        version = 1 if h[7] & 0x0C == 0 and not any(h[12:]) else 0
    upper = h[7] if version else 0
    new = version == 2
    prg_size = _size(h[4], h[9] & 15 if new else 0, 0x4000)
    chr_size = _size(h[5], h[9] >> 4 if new else 0, 0x2000)
    if prg_size == 0:
        raise BadFile(NO_PROGRAM)
    if prg_size + chr_size > LARGEST:
        raise BadFile(TOO_LARGE)
    prg_at = 16 + (512 if h[6] & 4 else 0)
    chr_at, end = prg_at + prg_size, prg_at + prg_size + chr_size
    if len(data) < end:
        raise BadFile(CUT_OFF)
    rest, battery, console = len(data) - end, h[6] >> 1 & 1, upper & 3
    has_misc = console == 2 or (new and h[14] & 3)
    if rest >= 0x2000 and not has_misc:
        raise BadFile(TOO_LONG)
    prg = bytes(data[prg_at:chr_at])
    if prg == prg[:1] * prg_size:
        raise BadFile(EMPTY)
    old_ram = (h[8] or 1) * 0x2000 if version == 1 else 0x2000  # not said: 8 KB, as everyone assumes
    return NesFile(
        version=version, mapper=h[6] >> 4 | upper & 0xF0 | ((h[8] & 15) << 8 if new else 0), submapper=h[8] >> 4 if new else 0,
        trainer=bytes(data[16:prg_at]), prg=prg, chr=bytes(data[chr_at:end]), misc=rest if has_misc else 0,
        extra=0 if has_misc else rest,
        prg_ram=_ram(h[10] & 15) if new else 0 if battery else old_ram,
        prg_save_ram=_ram(h[10] >> 4) if new else old_ram if battery else 0,
        chr_ram=_ram(h[11] & 15) if new else 0 if chr_size else 0x2000, chr_save_ram=_ram(h[11] >> 4) if new else 0,
        mirroring=2 if h[6] & 8 else h[6] & 1, battery=battery, console=h[13] & 15 if new and console == 3 else console,
        timing=h[12] & 3 if new else h[9] & 1 if version else 0, expansion=h[15] & 0x3F if new else 0)
