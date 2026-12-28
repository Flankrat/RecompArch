#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Writes stand-ins for the Wii U's Mii parts files, FFLResMiddle.dat, FFLResHigh.dat and the same with LG, in which every part is empty.

Games that draw Miis stop when these files are missing or have no parts. In ours all textures are the same small transparent
one and all shapes the same triangle without any area, so Miis stay invisible and the games go on. They are made from public
notes of the format alone (github.com/jaames/mii-assets, archive layout by Kinnay); nothing of the console's file is in them,
and none was looked at.

usage: python tools/wiiu/blank_mii_parts.py [--out data/wiiu/mlc/sys/title/0005001b/10056000/content]
"""
import argparse
import pathlib
import struct

NAMES = ("FFLResMiddle.dat", "FFLResMiddleLG.dat", "FFLResHigh.dat", "FFLResHighLG.dat")
TEXTURE_KINDS, TEXTURES = 11, 317
SHAPE_KINDS, SHAPES = 12, 857
RAW = 5  # how a part is stored: not compressed


def up(size, to):
    return (size + to - 1) // to * to


def blank_texture():
    """8 x 8 dots, one byte each, all 0, with room to spare. What it is stands in the last 12 bytes."""
    return bytes(0x400 - 12) + struct.pack(">IHHBBH", 0, 8, 8, 1, 0, 0)


def blank_shape():
    """One triangle whose corners are the same point. Header: where the six lists are, their sizes, a box, transforms."""
    corners = 3
    lists = [
        bytes(16 * corners),  # positions
        bytes(4 * corners),  # normals
        bytes(8 * corners),  # texture coordinates
        bytes(4 * corners),  # tangents
        bytes(4 * corners),  # colours
        struct.pack(">3H", 0, 1, 2),
    ]
    sizes = [len(x) for x in lists]
    sizes[5] = corners  # (the indices are counted, not measured)
    at, places, data = 0xC0, [], b""
    for x in lists:
        places.append(at + len(data))
        data += x.ljust(up(len(x), 0x40), b"\0")
    return struct.pack(">6I6I", *places, *sizes).ljust(at, b"\0") + data


def blank_file():
    """Header, then for textures and shapes the largest size of each kind and a table of the parts; then the two parts."""
    texture, shape = blank_texture(), blank_shape()
    tables = 0x14 + 4 * TEXTURE_KINDS + 16 * TEXTURES + 4 * SHAPE_KINDS + 16 * SHAPES
    texture_at = up(tables, 0x1000)
    shape_at = texture_at + len(texture)

    def table(kinds, count, part, at):
        entry = struct.pack(">IIIBBBB", at, len(part), len(part), 0, 0, 0, RAW)
        return struct.pack(">I", len(part)) * kinds + entry * count

    # Games make room for the whole file with every part unpacked, each on its own: ours share one place in the file
    unpacked = texture_at + TEXTURES * up(len(texture), 0x800) + SHAPES * up(len(shape), 0x400)
    head = struct.pack(">4sIIII", b"FFRA", 0x00070000, 0, unpacked, 0)
    head += table(TEXTURE_KINDS, TEXTURES, texture, texture_at) + table(SHAPE_KINDS, SHAPES, shape, shape_at)
    return head.ljust(texture_at, b"\0") + texture + shape


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    root = pathlib.Path(__file__).resolve().parents[2]
    parser.add_argument("--out", type=pathlib.Path, default=root / "data/wiiu/mlc/sys/title/0005001b/10056000/content")
    out = parser.parse_args().out
    out.mkdir(parents=True, exist_ok=True)
    for name in NAMES:
        (out / name).write_bytes(blank_file())
        print(out / name)


if __name__ == "__main__":
    main()
