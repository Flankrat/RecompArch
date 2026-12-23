# SPDX-License-Identifier: GPL-3.0-or-later
"""The recorded shapes themselves (tools/code_shape.py, runtime/cpu/code_shape.h) haven't changed
by accident. A wrong digit in a hash, a wrong length or two exchanged names give no error anywhere:
the function simply isn't recognised any more (the game's own code runs, slower), or a native
function takes the place of another. The other tests can't see that, because they use shapes of
made-up code. So a fingerprint of every file's shapes is kept here.

A shape was changed or added on purpose: check it against the games first (toolbox: sdk_match_ab),
then take the new fingerprint from

  python tools/tests/test_code_shape_tables.py --print

  python -m unittest discover -s tools/tests      (from the repo root)
"""
import glob
import hashlib
import os
import re
import sys
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import code_patterns   # noqa: E402
import sdk_libs   # noqa: E402

FINGERPRINTS = {
    'runtime/audio/native_irq.cpp': '78829a4ce14996b5',
    'runtime/gx/native_gx.cpp': '2c3f194709a8bbb2',
    'runtime/hw/native_dvd.cpp': '76dce46bde1fe31e',
    'runtime/hw/native_exi.cpp': '88b4c8c6793185cc',
    'runtime/hw/native_ipc.cpp': 'e276b63d49d9ef08',
    'runtime/hw/native_si.cpp': '7507acae0db635bd',
    'runtime/hw/native_vi.cpp': '03eadc0677a7c286',
    'runtime/kernel/native_os.cpp': 'a1aad4791b623421',
    'tools/sdk_libs.py EXACT': '42dd4a650aca568c',
    'tools/code_patterns.py _FIBER': '445124cef0e703ed',
}

# constexpr CodeShape kName(words, "varying " "words", 0x<16 digits>, 0x<16 digits>)
SHAPE = re.compile(r'CodeShape\s+(k\w+)\(\s*(\d+),\s*((?:"[^"]*"\s*)+),\s*0x([0-9a-f]{16}),\s*0x([0-9a-f]{16})\)')


def runtime_shapes(path):
    """[(name, words, varying words, hash)] of a C++ file, in its order."""
    with open(path, encoding='utf-8') as f:
        text = re.sub(r'//[^\n]*', '', f.read())
    found = [(m[1], int(m[2]), ''.join(re.findall(r'"([^"]*)"', m[3])), m[4] + m[5]) for m in SHAPE.finditer(text)]
    assert len(found) == len(re.findall(r'\bconstexpr CodeShape\s+k', text)), f'{path}: a shape is written in a way this test cannot read'
    return found


def tables():
    """{where: its shapes}"""
    out = {}
    for path in sorted(glob.glob(os.path.join(ROOT, 'runtime', '**', '*.cpp'), recursive=True)):
        with open(path, encoding='utf-8') as f:
            if 'constexpr CodeShape' not in f.read():
                continue
        out[os.path.relpath(path, ROOT).replace(os.sep, '/')] = runtime_shapes(path)
    out['tools/sdk_libs.py EXACT'] = [(name, s.words, s.vary, s.digest) for name in sorted(sdk_libs.EXACT) for s in sdk_libs.EXACT[name]]
    fiber = code_patterns._FIBER
    out['tools/code_patterns.py _FIBER'] = [('_FIBER', fiber.words, fiber.vary, fiber.digest), code_patterns._FIBER_FIRST,
                                            code_patterns._FIBER_LOAD_AT]
    return out


def fingerprint(shapes):
    return hashlib.sha256(repr(shapes).encode()).hexdigest()[:16]


class CodeShapeTablesTest(unittest.TestCase):
    def test_unchanged(self):
        now = {where: fingerprint(shapes) for where, shapes in tables().items()}
        self.assertEqual(now, FINGERPRINTS, 'recorded shapes changed: see the top of this file')


if __name__ == '__main__':
    if '--print' in sys.argv:
        print('FINGERPRINTS = {')
        for where, shapes in tables().items():
            print(f'    {where!r}: {fingerprint(shapes)!r},   # {len(shapes)}')
        print('}')
        sys.exit(0)
    unittest.main()
