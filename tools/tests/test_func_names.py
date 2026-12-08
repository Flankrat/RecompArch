"""Tests for tools/recomp.py func_names: the function-name table the program puts in crash
and hang reports (runtime/cpu/cpu.cpp Cpu_NameLabel, which looks names up by binary search,
so the table must be sorted and hold only named functions).

  python -m unittest discover -s tools/tests      (from the repo root)
"""
import os
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
os.environ.setdefault('RECOMP_GAME', 'brawl')   # game_config needs a game to import
import recomp   # noqa: E402


class FuncNamesTest(unittest.TestCase):
    def test_named_sorted(self):
        m = []
        funcs = [
            {'start': 0x80005000, 'end': 0x80005040, 'name': 'OSReport'},
            {'start': 0x80004000, 'end': 0x80004010},                         # no name: left out
            {'start': 0x80003100, 'end': 0x80003120, 'sym': 'memcpy'},        # a recipe symbol
            {'start': 0x80006000, 'end': 0x80006008, 'name': 'Obj<"x">::f'},  # quote escaped
        ]
        init = recomp.func_names(m, 'FuncNames', funcs)
        self.assertEqual(init, 'FuncNames, 3')
        text = ''.join(m)
        self.assertIn('static const PPCFuncName FuncNames[] = {', text)
        rows = [ln.strip() for ln in text.splitlines() if ln.strip().startswith('{ 0x')]
        self.assertEqual(rows, [
            '{ 0x80003100u, 0x80003120u, "memcpy" },',
            '{ 0x80005000u, 0x80005040u, "OSReport" },',
            '{ 0x80006000u, 0x80006008u, "Obj<\\042x\\042>::f" },',
        ])

    def test_none_named(self):
        m = []
        self.assertEqual(recomp.func_names(m, 'Names_x', [{'start': 0x80003100, 'end': 0x80003104}]), 'nullptr, 0')
        self.assertEqual(m, [])

    def test_missing_end(self):
        m = []
        recomp.func_names(m, 'N', [{'start': 0x80003100, 'name': 'f'}])
        self.assertIn('{ 0x80003100u, 0x80003104u, "f" }', ''.join(m))


class NamesStayOutOfCodeTest(unittest.TestCase):
    """A function's name goes into a comment and the crash-report table, never into its C++
    name (fn_<address>): a renamed function then changes one file, not every file calling it."""

    def test_display_name_order(self):
        self.assertEqual(recomp.display_name({'name': 'strcpy', 'sym': 's', 'sig': 'x'}), 'strcpy')
        self.assertEqual(recomp.display_name({'sym': 'memcpy', 'sig': 'x'}), 'memcpy')
        self.assertEqual(recomp.display_name({'sig': 'VISetBlack \tvi.a vi.o'}), 'VISetBlack')
        self.assertIsNone(recomp.display_name({'start': 0x80003100}))

    def test_name_is_a_one_line_comment(self):
        text = recomp.Generator.func_text('fn_803FA280', 'strcpy', frozenset(), ['', '\tctx.r[3] = 0;'])
        self.assertTrue(text.startswith('// strcpy\nPPC_GEN_FUNC(fn_803FA280) {'))
        text = recomp.Generator.func_text('fn_803FA280', 'a\nb', frozenset(), [''])
        self.assertTrue(text.startswith('// a b\nPPC_GEN_FUNC(fn_803FA280) {'))

    def test_group_names_carry_no_names(self):
        # the generator's naming code: every group name is fn_[<ns>_[<module>_]]<address>
        src = open(recomp.__file__, encoding='utf-8').read()
        names = [ln.strip() for ln in src.splitlines() if 'self.groups.append((f\'fn_' in ln]
        self.assertEqual(len(names), 3)
        for ln in names:
            self.assertRegex(ln, r"""08X\}',""")


if __name__ == '__main__':
    unittest.main()
