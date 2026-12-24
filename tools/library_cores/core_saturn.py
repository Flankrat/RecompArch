# SPDX-License-Identifier: GPL-3.0-or-later
"""The Saturn's entry for tools/build_rom_code.py. The hub installs ELF files only (runtime/saturn/saturn_console.h), so
anything else here is a damaged install: tools/saturn_sh2.py by itself would take it for plain code and build nothing useful."""
import saturn_sh2


def recompile(rom, out_dir, missed):
    if rom[:4] != b'\x7fELF':
        raise OSError("this isn't a Saturn program (an ELF file), or it is damaged")
    return saturn_sh2.recompile(rom, out_dir, missed)


CORE = {**saturn_sh2.CORE, 'recompile': recompile}
