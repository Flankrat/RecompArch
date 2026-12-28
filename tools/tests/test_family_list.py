# SPDX-License-Identifier: GPL-3.0-or-later
"""Every small console the hub installs games of (runtime/install/rom_games.cpp kConsoles, the hidden ones too)
has its family in the hub's own list (runtime/family/family_host.cpp FamilyHost_List). Without it the hub
lists, installs and builds the console's games, and only starting one shows that nobody plays it. Read
from the sources: the list is part of the hub program, which no test program links.

  python -m unittest discover -s tools/tests -p test_family_list.py -v
"""
import glob
import os
import re
import unittest

RUNTIME = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'runtime')


def source(*path):
    """A C++ file without its comments (what is commented out isn't there)"""
    with open(os.path.join(RUNTIME, *path), encoding='utf-8') as f:
        text = f.read()
    return re.sub(r'"(?:\\.|[^"\\\n])*"|//[^\n]*|/\*.*?\*/', lambda m: m[0] if m[0][0] == '"' else ' ', text, flags=re.S)


def between(text, start, end):
    at = text.index(start) + len(start)
    return text[at:text.index(end, at)]


def console_families():
    """{console: its family's id}, from kConsoles' rows: { "gbc", "Game Boy Color", "core_gb", "gb", ..."""
    rows = between(source('install', 'rom_games.cpp'), 'constexpr RomConsole kConsoles[] = {', '\n};')
    return dict(re.findall(r'\{\s*"([^"]+)",\s*"[^"]+",\s*"core_[^"]+",\s*"([^"]+)"', rows))


def family_ids():
    """{X_Family: the id in its table}, from the file that defines it: f.id = "nds"; or a RetroFamilyDef's first text"""
    out = {}
    for path in glob.glob(os.path.join(RUNTIME, '**', '*_family.cpp'), recursive=True):
        text = source(os.path.relpath(path, RUNTIME))
        for name in re.findall(r'const RaFamily\* (\w+_Family)\(uint32_t', text):
            # (or the name of a text its settings' header defines: #define RA_GBA_FAMILY "advance")
            for header in glob.glob(os.path.join(os.path.dirname(path), '*.h')):
                for word, value in re.findall(r'(?m)^#define (\w+) ("[^"]+")', source(os.path.relpath(header, RUNTIME))):
                    text = re.sub(rf'(RetroFamilyDef \w+ = \{{ ){word}\b', lambda m: m[1] + value, text)
            ids = set(re.findall(r'\bf\.id = "([^"]+)"|RetroFamilyDef \w+ = \{ "([^"]+)"', text))
            out[name] = {a or b for a, b in ids}
    return out


class FamilyListTest(unittest.TestCase):
    def test_every_console_has_its_family_in_the_hub(self):
        consoles, ids = console_families(), family_ids()
        listed = re.findall(r'(\w+_Family)\(RA_FAMILY_ABI\)',
                            between(source('family', 'family_host.cpp'), 'static const RaFamily* const list[] = {', '};'))
        # (the sources are still written the way this test reads them)
        rows = between(source('install', 'rom_games.cpp'), 'constexpr RomConsole kConsoles[] = {', '\n};')
        self.assertEqual(len(consoles), rows.count('"core_'))
        self.assertIn('gb', consoles)
        self.assertEqual(len(listed), len(set(listed)), 'a family is listed twice')
        playable = set()
        for name in listed:
            if name != 'GcWii_Family':   # (GameCube and Wii: discs, not in kConsoles)
                self.assertEqual(len(ids.get(name, ())), 1, f'{name}: no one id found in its *_family.cpp')
                playable |= ids[name]
        for console, family in consoles.items():
            self.assertIn(family, playable, f'the hub installs "{console}" games, but the family "{family}" that plays '
                                            'them is not in FamilyHost_List (runtime/family/family_host.cpp)')


if __name__ == '__main__':
    unittest.main()
