# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/pool.py each(): what the workers print comes in order, and whatever stops one stops the whole."""
import os
import subprocess
import sys
import tempfile
import textwrap
import unittest

TOOLS = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..')
SCRIPT = textwrap.dedent("""
    import os, sys, time
    sys.path.insert(0, sys.argv[1])
    import pool

    def work(item):
        time.sleep(0.05 * (4 - item))
        print('item', item)
        if item == 2 and sys.argv[2] == 'exit':
            sys.exit('program 2 differs')
        if item == 2 and sys.argv[2] == 'error':
            raise ValueError('a mistake')

    if __name__ == '__main__':
        os.cpu_count = lambda: 8
        pool.each(work, range(4))
        print('all done')
""")


class EachTest(unittest.TestCase):
    def ended(self, how):
        with tempfile.TemporaryDirectory() as folder:
            script = os.path.join(folder, 'script.py')
            with open(script, 'w', encoding='utf-8') as f:
                f.write(SCRIPT)
            return subprocess.run([sys.executable, script, TOOLS, how], capture_output=True, text=True, timeout=120)

    def test_in_order(self):
        run = self.ended('well')
        self.assertEqual((run.returncode, run.stdout.split('\n')), (0, ['item 0', 'item 1', 'item 2', 'item 3', 'all done', '']))

    def test_a_worker_that_stops_the_build(self):
        run = self.ended('exit')
        self.assertEqual((run.returncode, run.stdout, run.stderr), (1, 'item 0\nitem 1\nitem 2\n', 'program 2 differs\n'))

    def test_a_worker_with_an_error(self):
        run = self.ended('error')
        self.assertNotEqual(run.returncode, 0)
        self.assertIn('ValueError: a mistake', run.stderr)


if __name__ == '__main__':
    unittest.main()
