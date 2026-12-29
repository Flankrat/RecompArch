# SPDX-License-Identifier: GPL-3.0-or-later
"""A console's library that lists for Linux' linker what may be seen of it (cmake/*.cmake) lists all that the program looks for
(runtime/family/family_library.cpp). What is missing there fails without a word: without ra_family_saves the program doesn't know
that the library is writing a save, and may end in the middle of it (runtime/platform/save_gate.h).

  python -m unittest discover -s tools/tests -p test_library_exports.py -v
"""
import glob
import os
import re
import unittest

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..')


def read(path):
    with open(path, encoding='utf-8') as f:
        return f.read()


class Exports(unittest.TestCase):
    def test_every_list_is_whole(self):
        wanted = set(re.findall(r'"(ra_family_\w+)"', read(os.path.join(ROOT, 'runtime', 'family', 'family_library.cpp')))) | {'ra_family_get'}
        self.assertLessEqual({'ra_family_get', 'ra_family_build', 'ra_family_saves'}, wanted)
        lists = 0
        for path in glob.glob(os.path.join(ROOT, 'cmake', '*.cmake')) + glob.glob(os.path.join(ROOT, 'families', '*', 'CMakeLists.txt')):
            for names in re.findall(r'\{\s*global:([^}]*?)local:', read(path)):
                if 'ra_family_get' in names:
                    lists += 1
                    self.assertEqual(wanted - set(re.findall(r'\w+', names)), set(), os.path.basename(path))
        self.assertGreaterEqual(lists, 4)   # (dreamcast, n64, pce, sms)


if __name__ == '__main__':
    unittest.main()
