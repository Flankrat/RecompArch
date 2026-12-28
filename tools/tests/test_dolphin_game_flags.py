# SPDX-License-Identifier: GPL-3.0-or-later
"""Checks runtime/dolphin_game_flags.inc and dolphin_game_values.inc (tools/dolphin_flags.py)
against what Dolphin's per-game settings say for a few games, layered as the runtime and
tools/recomp.py layer them (first letter, first three characters, whole ID; later ones win).
The games are the ones the table gained in its update to Dolphin f783484 (Dec 23 2026), plus
games whose entries must not change: a regenerated table that loses one of them fails here.

  python -m unittest discover -s tools/tests -p test_dolphin_game_flags.py
"""
import os
import re
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))


def read_flags():
    """{file stem: (settings the file sets, needs)} from dolphin_game_flags.inc"""
    out = {}
    with open(os.path.join(ROOT, 'runtime', 'dolphin_game_flags.inc'), encoding='utf-8') as f:
        for line in f:
            m = re.match(r'\{ "(\w+)", ([^,]+), ([^}]+) \}', line)
            if m:
                out[m.group(1)] = (set(re.findall(r'DF_\w+', m.group(2))), set(re.findall(r'DF_\w+', m.group(3))))
    return out


def read_values():
    """{(file stem, value name): value} from dolphin_game_values.inc"""
    out = {}
    with open(os.path.join(ROOT, 'runtime', 'dolphin_game_values.inc'), encoding='utf-8') as f:
        for line in f:
            m = re.match(r'\{ "(\w+)", (DV_\w+), 0x([0-9A-Fa-f]+)u \}', line)
            if m:
                out[(m.group(1), m.group(2))] = int(m.group(3), 16)
    return out


FLAGS = read_flags()
VALUES = read_values()


def needs(game_id, flag):
    need = False
    for n in (1, 3, 6):
        sets, wanted = FLAGS.get(game_id[:n], (set(), set()))
        if flag in sets:
            need = flag in wanted
    return need


def value(game_id, which):
    v = None
    for n in (1, 3, 6):
        v = VALUES.get((game_id[:n], which), v)
    return v


class DolphinGameFlags(unittest.TestCase):
    def test_new_in_f783484(self):
        # GoldenEye 007 (Wii): EFB copies at native resolution, besides its copies to RAM
        for gid in ('SJBE52', 'SJBP52', 'SJBJ01'):
            self.assertTrue(needs(gid, 'DF_NO_SCALED_EFB_COPY'), gid)
            self.assertTrue(needs(gid, 'DF_EFB_COPY_TO_RAM'), gid)
        # Star Wars Rogue Squadron III, Japanese release (its own game ID, GWXJ13): a file of its own,
        # new in Dolphin, with what the other releases (GLR) already had
        for flag in ('DF_SINGLE_CORE', 'DF_MMU', 'DF_NO_IMMEDIATE_XFB'):
            self.assertTrue(needs('GWXJ13', flag), flag)
        self.assertEqual(value('GWXJ13', 'DV_SUGGESTED_ASPECT'), 2)
        # texture cache samples: Cosmo Gang the Video, Gakuen Toshi Vara Noir Roses, Paint Works
        self.assertEqual(value('E7LJAF', 'DV_TEX_SAMPLES'), 512)
        self.assertEqual(value('GVWJDQ', 'DV_TEX_SAMPLES'), 0)
        self.assertEqual(value('RRIPTV', 'DV_TEX_SAMPLES'), 0)

    def test_unchanged(self):
        # Melee: nothing beyond Dolphin's defaults for these
        for flag in ('DF_SINGLE_CORE', 'DF_MMU', 'DF_NO_SCALED_EFB_COPY', 'DF_NO_IMMEDIATE_XFB'):
            self.assertFalse(needs('GALE01', flag), flag)
        # Star Wars Rogue Squadron III (US, GLRE64): real MMU page faults
        self.assertTrue(needs('GLRE64', 'DF_MMU'))
        # Paper Mario: The Thousand-Year Door: bounding box
        self.assertTrue(needs('G8ME01', 'DF_BBOX'))

    def test_same_dolphin_commit(self):
        # the two tables come from one run of tools/dolphin_flags.py
        heads = []
        for name in ('dolphin_game_flags.inc', 'dolphin_game_values.inc'):
            with open(os.path.join(ROOT, 'runtime', name), encoding='utf-8') as f:
                heads.append(re.search(r'\(commit (\w+)\)', f.read(400)).group(1))
        self.assertEqual(heads[0], heads[1])


if __name__ == '__main__':
    unittest.main()
