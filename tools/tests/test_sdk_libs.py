"""tools/sdk_libs.py: library functions named by their exact code (EXACT), for the ones whose
masked code ("same code") another library function shares."""
import os
import sys
import types
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
import sdk_libs   # noqa: E402


def fake_game(funcs):
    """An object like sdk_find.Game with the functions' code: [(start, [words])]."""
    mem = {}
    for start, words in funcs:
        for i, w in enumerate(words):
            mem[start + 4 * i] = w
    g = types.SimpleNamespace()
    g.funcs = [{'start': s, 'end': s + 4 * len(w)} for s, w in funcs]
    g.dol = types.SimpleNamespace(read32=lambda a: mem[a])
    return g


TO = list(sdk_libs.EXACT['DSPCheckMailToDSP'])
FROM = list(sdk_libs.EXACT['DSPCheckMailFromDSP'])


class ExactTest(unittest.TestCase):
    def test_dsp_mail_checks_named(self):
        # (Melee's: the two checks right before DSPReadMailFromDSP)
        g = fake_game([(0x80335FC8, TO), (0x80335FD8, FROM), (0x80335FE8, [0x3C60CC00, 0x4E800020])])
        self.assertEqual(sdk_libs._exact(g, set()),
                         {0x80335FC8: 'DSPCheckMailToDSP', 0x80335FD8: 'DSPCheckMailFromDSP'})

    def test_twice_left_out(self):
        # a code the game has twice names neither copy
        g = fake_game([(0x80001000, TO), (0x80002000, TO), (0x80003000, FROM)])
        self.assertEqual(sdk_libs._exact(g, set()), {0x80003000: 'DSPCheckMailFromDSP'})

    def test_longer_function_not_named(self):
        # the same first instructions in a longer function aren't the check
        g = fake_game([(0x80001000, TO + [0x60000000])])
        self.assertEqual(sdk_libs._exact(g, set()), {})

    def test_hash_name_kept(self):
        # a name the hash already gave stays where the hash put it
        g = fake_game([(0x80001000, TO)])
        self.assertEqual(sdk_libs._exact(g, {'DSPCheckMailToDSP'}), {})


if __name__ == '__main__':
    unittest.main()
