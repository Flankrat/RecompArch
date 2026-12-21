# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests for cores/xbox/generate.py (xboxrecomp's pipeline for an original Xbox game): every step
is told to read and write inside the game's own build folder, never the toolkit's own
tools/*/output/ folders (a packaged build kit stays read-only). The steps themselves are not run.

  python -m unittest discover -s tools/tests      (from the repo root)
"""
import importlib.util
import os
import shutil
import sys
import tempfile
import unittest
from unittest import mock

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
_spec = importlib.util.spec_from_file_location('xbox_generate', os.path.join(ROOT, 'cores', 'xbox', 'generate.py'))
generate = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(generate)


class PipelineFoldersTest(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.dir)
        self.toolkit = os.path.join(self.dir, 'toolkit')
        os.makedirs(os.path.join(self.toolkit, 'tools', 'recomp'))
        self.xbe = os.path.join(self.dir, 'default.xbe')
        with open(self.xbe, 'wb') as f:
            f.write(b'XBEH')
        self.out_root = os.path.join(self.dir, 'out')
        self.steps = []

    def run_generate(self, extra=()):
        with mock.patch.object(generate, 'run', side_effect=lambda toolkit, args: self.steps.append(args)), \
                mock.patch.object(sys, 'argv', ['generate.py', 'sonicriders', '--toolkit', self.toolkit,
                                                '--xbe', self.xbe, '--out-root', self.out_root, *extra]):
            generate.main()

    def test_every_step_writes_into_the_games_folder(self):
        self.run_generate()
        pipe = os.path.join(self.out_root, 'sonicriders', 'pipeline')
        names = [s[0] for s in self.steps]
        self.assertEqual(names, ['tools.xbe_parser', 'tools.disasm', 'tools.func_id', 'tools.abi_analysis', 'tools.recomp'])
        by = {s[0]: s for s in self.steps}
        self.assertEqual(by['tools.disasm'][by['tools.disasm'].index('-o') + 1], os.path.join(pipe, 'disasm'))
        self.assertEqual(by['tools.func_id'][by['tools.func_id'].index('-o') + 1], os.path.join(pipe, 'func_id'))
        self.assertEqual(by['tools.abi_analysis'][by['tools.abi_analysis'].index('--output-dir') + 1],
                         os.path.join(pipe, 'abi_analysis'))
        self.assertEqual(by['tools.recomp'][by['tools.recomp'].index('-o') + 1], os.path.join(pipe, 'recomp'))
        # and they read each other's files from there, not from <toolkit>/tools/<step>/output
        for flag, step in (('--functions', 'tools.func_id'), ('--strings', 'tools.func_id'), ('--xrefs', 'tools.func_id'),
                           ('--disasm-dir', 'tools.abi_analysis'), ('--func-id-dir', 'tools.abi_analysis'),
                           ('--disasm-dir', 'tools.recomp'), ('--func-id-dir', 'tools.recomp'), ('--abi-dir', 'tools.recomp')):
            value = by[step][by[step].index(flag) + 1]
            self.assertTrue(value.startswith(pipe), f'{step} {flag} {value}')
        for step in self.steps:
            for arg in step:
                self.assertNotIn(os.path.join(self.toolkit, 'tools'), arg)

    def test_the_indirect_call_merge_uses_the_games_own_function_list(self):
        with open(os.path.join(os.path.dirname(self.xbe), 'icall_targets.dump'), 'w') as f:
            f.write('{}')
        self.run_generate()
        merge = self.steps[0]
        self.assertEqual(merge[0], 'tools.recomp.icall_feedback')
        self.assertEqual(merge[merge.index('--functions') + 1],
                         os.path.join(self.out_root, 'sonicriders', 'pipeline', 'disasm', 'functions.json'))


if __name__ == '__main__':
    unittest.main()
