# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests for tools/hot_entry.py code_unit: which unit a piece compiled while playing is made from.
The release's one module recompiled at its link address (out/<ID>/rso_*: Black Knight's HOME
menu .rso, Zero Gravity's _MAIN.REL; runtime/cpu/cpu.cpp Cpu_ModuleAt reports it as "rso") is
part of the release's own analysis, so --module rso gives the release itself, for an address in
that module's code only; the modules that take turns at one place, and those recompiled for any
load address, stay found by name, and main.dol's code (no --module) stays the release's.

  python -m unittest discover -s tools/tests      (from the repo root)
"""
import os
import sys
import types
import unittest

TOOLS = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, TOOLS)
import hot_entry   # noqa: E402

RSO_TEXT, RSO_SIZE = 0x900022E0, 0x5E428   # (Black Knight USA's module: where it is linked, its size)


def fake_release(rso=True, mods=()):
    """A Release with what code_unit looks at: its module's info (rel.rso), its other modules
    (rel.mods, each with a name) and its functions (main.dol's and the module's)."""
    rel = types.SimpleNamespace()
    rel.rso = {'text': RSO_TEXT, 'size': RSO_SIZE} if rso else None
    rel.mods = [types.SimpleNamespace(name=n, funcs=[]) for n in mods]
    rel.funcs = [{'start': 0x80004000, 'end': 0x80004100}, {'start': RSO_TEXT, 'end': RSO_TEXT + 0x80}]
    return rel


class CodeUnit(unittest.TestCase):
    def test_rso_is_the_release(self):
        rel = fake_release()
        self.assertIs(hot_entry.code_unit(rel, 'RENE8P', RSO_TEXT + 0x10, 'rso'), rel)
        # (the module's last word too)
        self.assertIs(hot_entry.code_unit(rel, 'RENE8P', RSO_TEXT + RSO_SIZE - 4, 'rso'), rel)

    def test_rso_outside_its_code(self):
        # main.dol's address with --module rso: not the module's code (a wrong piece otherwise)
        with self.assertRaises(LookupError):
            hot_entry.code_unit(fake_release(), 'RENE8P', 0x80004010, 'rso')
        with self.assertRaises(LookupError):
            hot_entry.code_unit(fake_release(), 'RENE8P', RSO_TEXT + RSO_SIZE, 'rso')

    def test_no_rso_in_release(self):
        # a release without such a module: "rso" is just a module name it doesn't have
        with self.assertRaises(LookupError):
            hot_entry.code_unit(fake_release(rso=False), 'GALE01', RSO_TEXT, 'rso')

    def test_named_module_wins(self):
        # a module of rel.mods that is really named rso stays that module
        rel = fake_release(mods=('rso',))
        self.assertIs(hot_entry.code_unit(rel, 'RENE8P', RSO_TEXT, 'rso'), rel.mods[0])

    def test_other_modules_unchanged(self):
        rel = fake_release(mods=('area1', 'sora_melee'))
        self.assertIs(hot_entry.code_unit(rel, 'X', 0x80600000, 'sora_melee'), rel.mods[1])
        with self.assertRaises(LookupError):
            hot_entry.code_unit(rel, 'X', 0x80600000, 'nope')

    def test_main_dol(self):
        rel = fake_release()
        self.assertIs(hot_entry.code_unit(rel, 'RENE8P', 0x80004010), rel)


if __name__ == '__main__':
    unittest.main()
