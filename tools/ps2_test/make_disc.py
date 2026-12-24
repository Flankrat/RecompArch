# SPDX-License-Identifier: GPL-3.0-or-later
"""Makes a PlayStation 2 disc image from a homebrew program (an ELF file), for tests: the hub installs, builds and plays it like a game's disc.

  python tools/ps2_test/make_disc.py program.elf out.cue [--name MAIN.ELF] [--file NAME=path]... [--file FOLDER/NAME=path]...
  python tools/ps2_test/make_disc.py program.elf out.iso        2048-byte sectors
  python tools/ps2_test/make_disc.py program.elf out.chd        not packed

The disc has a SYSTEM.CNF that names the program, and the program's own files. Nothing of the console maker's is on it.
"""
import argparse
import importlib.util
import os
import struct
import sys

# (whole sectors, the CHD file and the list's entries are made as for the Saturn's test discs)
_SPEC = importlib.util.spec_from_file_location("saturn_make_disc", os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "saturn_test", "make_disc.py"))
saturn = importlib.util.module_from_spec(_SPEC)
_SPEC.loader.exec_module(saturn)
SECTOR = saturn.SECTOR


def make_iso(files, room=150):
    """The data track's sectors. files: [(name, bytes)]; a name may begin with one folder."""
    folders = sorted({name.split("/")[0] for name, _ in files if "/" in name})
    place = {folder: 20 + n for n, folder in enumerate([""] + folders)}
    lists = {folder: saturn.record(b"\0", at, SECTOR, True) + saturn.record(b"\1", 20, SECTOR, True) for folder, at in place.items()}
    for folder in folders:
        lists[""] += saturn.record(folder.encode(), place[folder], SECTOR, True)
    at, body = 20 + len(place), b""
    for name, data in files:
        folder, _, last = name.rpartition("/")
        lists[folder] += saturn.record(last.encode() + b";1", at, len(data))
        padded = data + bytes(-len(data) % SECTOR)
        body += padded
        at += len(padded) // SECTOR
    if any(len(v) > SECTOR for v in lists.values()):
        sys.exit("make_disc: too many files for this small maker")
    both = saturn.both
    total = at + room
    volume = b"\1CD001\1\0" + b"PLAYSTATION".ljust(32) + b"OWN_PROGRAM".ljust(32) + bytes(8) + both(total, 4) + bytes(32)
    volume += both(1, 2) + both(1, 2) + both(SECTOR, 2) + both(10, 4) + struct.pack("<II", 18, 0) + struct.pack(">II", 19, 0)
    volume = (volume + saturn.record(b"\0", 20, SECTOR, True)).ljust(881, b" ") + b"\1"
    table, table_be = (bytes([1, 0]) + struct.pack(order + "IH", 20, 1) + b"\0\0" for order in "<>")
    sectors = [bytes(16 * SECTOR)] + [s.ljust(SECTOR, b"\0") for s in (volume, b"\xffCD001\1", table, table_be, *(lists[f] for f in place))]
    return b"".join(sectors) + body + bytes(room * SECTOR)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("program")
    ap.add_argument("out")
    ap.add_argument("--name", default="MAIN.ELF", help="what the program is called on the disc")
    ap.add_argument("--file", action="append", default=[], metavar="NAME=PATH")
    a = ap.parse_args(argv)
    files = [("SYSTEM.CNF", f"BOOT2 = cdrom0:\\{a.name};1\r\nVER = 1.00\r\nVMODE = NTSC\r\n".encode())]
    for name, path in [(a.name, a.program)] + [tuple(spec.split("=", 1)) for spec in a.file]:
        with open(path, "rb") as f:
            files.append((name.upper(), f.read()))
    if files[1][1][:7] != b"\x7fELF\x01\x01\x01":
        sys.exit("make_disc: this is not a program for the PlayStation 2")
    iso = make_iso(files)
    base, ending = os.path.splitext(a.out)
    if ending == ".iso":
        out = {a.out: iso}
    elif ending == ".chd":
        out = {a.out: saturn.chd([("MODE1_RAW", saturn.raw(iso))])}
    elif ending == ".cue":
        out = {base + ".bin": saturn.raw(iso), a.out: f'FILE "{os.path.basename(base)}.bin" BINARY\n  TRACK 01 MODE1/2352\n    INDEX 01 00:00:00\n'.encode()}
    else:
        sys.exit("make_disc: the image must be a .cue, .iso or .chd")
    for path, data in out.items():
        with open(path, "wb") as f:
            f.write(data)
        print(f"{path}: {len(data)} bytes")


if __name__ == "__main__":
    main()
