# SPDX-License-Identifier: GPL-3.0-or-later
"""The end of a program with Wii U system code in it (runtime/cafe/common/CafeStaticVar.cpp).

The console's own variables are static objects in many files, and each signs in and out of one list behind one
mutex. Whether that mutex is still there when the last of them signs out depends on the order of the files, and
only macOS notices when it isn't. Here std::mutex is replaced by one that notices on every system, and the files
are linked in both orders.

  python -m unittest discover -s tools/tests -p test_cafe_static_var.py -v
"""
import os
import subprocess
import tempfile
import unittest

from cxx_compiler import find_cxx

CXX = find_cxx()
ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
WINDOWS = os.name == 'nt'

# Like macOS's: made before any code runs, and an error once its destructor has run
MUTEX = r'''
#include "cafe/cafe_base.h"
#include <cstdio>
#include <cstdlib>
namespace std
{
struct mutex_with_an_end
{
    constexpr mutex_with_an_end() {}
    ~mutex_with_an_end() { gone = true; }
    void lock()
    {
        if (!gone) return;
        std::puts("a mutex is locked after its end");
        std::fflush(stdout);
        std::_Exit(9);
    }
    void unlock() {}
    volatile bool gone = false;
};
}
#define mutex mutex_with_an_end
'''
PROGRAM = r'''
#include "cafe/cafe_base.h"
#include <cstdio>
#include <cstdlib>
void Fatal(const std::string& text) { std::printf("fatal: %s\n", text.c_str()); std::fflush(stdout); std::_Exit(3); }
void Log_Write(int, const std::string&) {}
static uint8 s_memory[4096];
uint8* memory_base = s_memory;
uint32 cafe::AllocSystem(uint32, uint32) { return 256; }

static CafeStaticVar<uint32> s_count{coreinit::g_coreinitStaticData, 7};
COSStaticData coreinit::g_coreinitStaticData;
static CafeStaticVar<uint8, 16> s_bytes{coreinit::g_coreinitStaticData};
int main()
{
    coreinit::g_coreinitStaticData.Allocate();
    std::printf("%u %u\n", (unsigned)*s_count, (unsigned)s_bytes[15]);
    coreinit::g_coreinitStaticData.Deallocate();
}
'''


@unittest.skipUnless(CXX, 'no C++ compiler on PATH')
class StaticVarTest(unittest.TestCase):
    def test_the_program_ends_in_either_order(self):
        runtime = os.path.join(ROOT, 'runtime')
        with tempfile.TemporaryDirectory() as folder:
            mutex = os.path.join(folder, 'mutex.h')
            program = os.path.join(folder, 'program.cpp')
            for path, text in ((mutex, MUTEX), (program, PROGRAM)):
                with open(path, 'w', encoding='utf-8') as f:
                    f.write(text)
            system = ['-DNOMINMAX', '-DWIN32_LEAN_AND_MEAN', '-D_CRT_SECURE_NO_WARNINGS'] if WINDOWS else \
                ['-pthread', '-include', os.path.join(runtime, 'platform', 'compat.h')]
            objects = []
            for source, extra in ((program, []), (os.path.join(runtime, 'cafe', 'common', 'CafeStaticVar.cpp'), ['-include', mutex])):
                objects.append(os.path.join(folder, f'{len(objects)}.o'))
                subprocess.run([*CXX, '-std=c++20', '-O1', '-w', '-DCAFE_CHECKS', *system, '-include', os.path.join(runtime, 'cpu', 'host_fma.h'),
                                '-I', runtime, '-I', os.path.join(runtime, 'cpu'), *extra, '-c', source, '-o', objects[-1]], check=True)
            for order in (objects, objects[::-1]):
                exe = os.path.join(folder, 'program.exe')
                subprocess.run([*CXX, *(['-pthread'] if not WINDOWS else []), '-o', exe, *order], check=True)
                done = subprocess.run([exe], capture_output=True, text=True, timeout=60)
                self.assertEqual((done.stdout, done.returncode), ('7 0\n', 0), done.stderr)


if __name__ == '__main__':
    unittest.main()
