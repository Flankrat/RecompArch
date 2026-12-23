# SPDX-License-Identifier: GPL-3.0-or-later
"""What a PSP program is told about a file (families/psp/file_facts.h) doesn't depend on the PC: two PCs' answers
about the same file become one. Built with a small stand-in for PPSSPP's File::FileInfo."""
import os
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, os.path.join(ROOT, 'tools', 'psp'))
import ppsspp_cuts as cuts          # noqa: E402
from test_psp_vfpu import CXX       # noqa: E402

STAND_IN = '''#pragma once
#include <cstdint>
namespace File { struct FileInfo { bool isDirectory, isWritable; uint64_t size, atime, mtime, ctime; int atimeUs, mtimeUs, ctimeUs; uint32_t access; }; }
'''
PROGRAM = '''#include <cstdio>
#include "file_facts.h"
static void say(File::FileInfo f)
{
    same_on_every_pc(f);
    printf("%d %d %d %d %d %d %d %o\\n", (int)f.size, (int)f.atime, (int)f.mtime, (int)f.ctime, f.atimeUs, f.mtimeUs, f.ctimeUs, f.access);
}
int main()
{
    say({ false, true, 700, 50, 40, 60, 1, 2, 3, 0666 });       // a file on Windows
    say({ false, true, 700, 90, 40, 80, 0, 0, 0, 0644 });       // the same on Linux
    say({ false, false, 700, 90, 40, 80, 0, 0, 0, 0555 });      // one that can't be written
    say({ true, true, 0, 50, 40, 60, 1, 2, 3, 0777 });          // a folder on Windows
    say({ true, true, 4096, 90, 40, 80, 0, 0, 0, 0755 });       // the same on Linux
}
'''


class FileFacts(unittest.TestCase):
    @unittest.skipUnless(CXX, 'no C++ compiler')
    def test_two_pcs_say_the_same(self):
        with tempfile.TemporaryDirectory() as folder:
            os.makedirs(os.path.join(folder, 'Common', 'File'))
            for name, text in (('Common/File/DirListing.h', STAND_IN), ('test.cpp', PROGRAM)):
                with open(os.path.join(folder, *name.split('/')), 'w', encoding='utf-8') as f:
                    f.write(text)
            exe = os.path.join(folder, 'test.exe')
            built = subprocess.run([*CXX, '-std=c++20', f'-I{folder}', '-I' + os.path.join(ROOT, 'families', 'psp'), os.path.join(folder, 'test.cpp'), '-o', exe],
                                   capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stderr[-2000:])
            lines = subprocess.run([exe], capture_output=True, text=True, check=True).stdout.split('\n')[:-1]
        self.assertEqual(lines, ['700 40 40 40 0 0 0 666'] * 2 + ['700 40 40 40 0 0 0 444'] + ['0 40 40 40 0 0 0 777'] * 2)

    def test_both_ways_to_ask(self):
        """One file by its name, and a folder's list."""
        put_in = [instead for name, _, _, instead in cuts.CUTS if name == 'Core/FileSystems/DirectoryFileSystem.cpp' and 'same_on_every_pc(' in instead]
        self.assertEqual([text.split('(')[1].split(')')[0] for text in put_in], ['info', 'file'])


if __name__ == '__main__':
    unittest.main()
