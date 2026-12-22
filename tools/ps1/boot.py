# SPDX-License-Identifier: GPL-3.0-or-later
"""What a PlayStation disc starts: SYSTEM.CNF, a text file in the root, names the program.

  boot = read_boot(fs)     fs: disc.iso9660.FileSystem; raises BootError with a sentence for the player
  boot.program             the file's path on the disc ('SCUS_000.00')
  boot.game_id             'SCUS-00000' from that name, '' when it isn't in the usual form
"""
import re
from dataclasses import dataclass, field


class BootError(Exception):
    pass


@dataclass
class Boot:
    program: str
    game_id: str
    settings: dict = field(default_factory=dict)   # the other lines: TCB, EVENT, STACK...


def parse_system_cnf(data):
    """{name: value} of `NAME = value` lines, names in upper case. A disc's file may end in the
    padding of its sector."""
    out = {}
    for line in data.split(b'\0')[0].decode('ascii', 'replace').splitlines():
        name, eq, value = line.partition('=')
        if eq:
            out.setdefault(name.strip().upper(), value.strip())
    return out


def disc_path(value):
    r"""'cdrom:\DIR\NAME.EXE;1 args' -> 'DIR/NAME.EXE'"""
    parts = value.split()
    if not parts:
        return ''
    path = re.sub(r'^cdrom0?:', '', parts[0], flags=re.I)
    return re.sub(r';\d*$', '', path).replace('\\', '/').strip('/')


def game_id(path):
    m = re.fullmatch(r'([A-Z]{4})[_-]?(\d{3})\.?(\d{2})', path.rsplit('/', 1)[-1].upper())
    return f'{m[1]}-{m[2]}{m[3]}' if m else ''


def read_boot(fs):
    entry = fs.find('SYSTEM.CNF')
    if entry is None:
        if fs.find('PSX.EXE'):   # (what the console starts when there is no SYSTEM.CNF)
            return Boot('PSX.EXE', '')
        raise BootError('This disc has no SYSTEM.CNF and no PSX.EXE, so it is not a PlayStation game.')
    settings = parse_system_cnf(fs.read(entry))
    if 'BOOT2' in settings:
        raise BootError('This is a PlayStation 2 disc.')
    program = disc_path(settings.get('BOOT', ''))
    if not program:
        raise BootError("This disc's SYSTEM.CNF doesn't say which program to start.")
    if fs.find(program) is None:
        raise BootError(f"This disc's SYSTEM.CNF starts {program}, which isn't on the disc.")
    settings.pop('BOOT')
    return Boot(program, game_id(program), settings)
