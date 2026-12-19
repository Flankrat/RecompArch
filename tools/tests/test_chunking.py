# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/recomp.py Chunker: where the generated code's files end. A change in one place must
leave the other files as they were (same functions, same name), so a build after it compiles
only the file with the change."""
import os
import random
import sys
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), '..'))
os.environ.setdefault('RECOMP_GAME', 'brawl')   # game_config needs a game to import
import recomp  # noqa: E402


def split(funcs, per_file=6000):
    """{file name: [function bases]} as Generator.write cuts them (named after the first)."""
    cutter, files, cur = recomp.Chunker(per_file), {}, []
    for base, lines in funcs:
        cur.append(base)
        if cutter.add(base, lines):
            files[cur[0]] = cur
            cur = []
    if cur:
        files[cur[0]] = cur
    return files


class ChunkerTest(unittest.TestCase):
    def setUp(self):
        rnd = random.Random(1)
        # 8000 functions of 5-200 lines at 4-byte-aligned addresses, like a mid-size game
        addr, self.funcs = 0x80005000, []
        for _ in range(8000):
            self.funcs.append((f'fn_{addr:08X}', rnd.randint(5, 200)))
            addr += 4 * rnd.randint(4, 120)

    def changed(self, a, b):
        """Files of b that a doesn't have exactly (same name, same functions)."""
        return [n for n, fs in b.items() if a.get(n) != fs]

    def test_sizes(self):
        files = split(self.funcs)
        sizes = dict(self.funcs)
        lines = [sum(sizes[f] for f in fs) for fs in files.values()]
        self.assertTrue(all(n <= 2 * 6000 + 200 for n in lines))
        self.assertTrue(all(n >= 3000 for n in lines[:-1]))
        self.assertTrue(40 < len(files) < 140, len(files))   # about per_file each

    def test_same_input_same_files(self):
        self.assertEqual(split(self.funcs), split(list(self.funcs)))

    def test_inserted_functions_change_few_files(self):
        before = split(self.funcs)
        after = list(self.funcs)
        for i in (1000, 4000, 7000):   # three new functions in three places
            after.insert(i, (f'fn_{int(after[i][0][3:], 16) - 4:08X}', 80))
        changed = self.changed(before, split(after))
        self.assertLessEqual(len(changed), 6, changed)   # each in its file, maybe its neighbour

    def test_removed_and_resized_functions_change_few_files(self):
        before = split(self.funcs)
        after = [f for i, f in enumerate(self.funcs) if i != 2500]
        after[5000] = (after[5000][0], after[5000][1] + 150)   # one function got longer
        self.assertLessEqual(len(self.changed(before, split(after))), 4)

    def test_many_small_edits(self):
        # 200 single edits (a function added, removed or grown) anywhere: never more than a
        # few files change. Counting from the start (files numbered ppc_recomp.0, .1 ...) did
        # well in the middle case but badly in the tail: an edit that changed how many files
        # came before renumbered every later one (in this test: 37 files or more for one edit
        # in ten, up to 130 of 135), and all of those compiled again.
        def old_split(funcs, per_file=6000):
            files, cur, count = [], [], 0
            for base, lines in funcs:
                cur.append(base)
                count += lines
                if count >= per_file:
                    files.append(cur)
                    cur, count = [], 0
            if cur:
                files.append(cur)
            return {f'ppc_recomp.{i}.cpp': fs for i, fs in enumerate(files)}
        new_worst = old_worst = 0
        base_new, base_old = split(self.funcs), old_split(self.funcs)
        for t in range(200):
            rnd = random.Random(t)
            g = list(self.funcs)
            i = rnd.randrange(len(g))
            op = rnd.choice(['add', 'remove', 'grow'])
            if op == 'add':
                g.insert(i, (f'fn_{int(g[i][0][3:], 16) - 4:08X}', rnd.randint(5, 200)))
            elif op == 'remove':
                del g[i]
            else:
                g[i] = (g[i][0], g[i][1] + rnd.randint(20, 150))
            new_worst = max(new_worst, len(self.changed(base_new, split(g))))
            old_worst = max(old_worst, len(self.changed(base_old, old_split(g))))
        self.assertLessEqual(new_worst, 8)
        self.assertGreater(old_worst, 50)


if __name__ == '__main__':
    unittest.main()
