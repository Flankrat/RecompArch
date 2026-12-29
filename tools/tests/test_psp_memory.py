# SPDX-License-Identifier: GPL-3.0-or-later
"""Where PPSSPP puts the console's memory (Core/MemMap.cpp and Common/MemArena*.cpp as tools/psp/fetch_ppsspp.py leaves them): it looks
for free room, gives it back and then uses it, and another thread of the program can be faster. Then it looks again, and what the other one
has there stays. Needs the fetched source ($RECOMP_TOOLCHAIN_CACHE or build/toolchain-cache); without it nothing is tested.
"""
import os
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [HERE, os.path.dirname(HERE), os.path.join(os.path.dirname(HERE), 'psp')]
import fetch_ppsspp                             # noqa: E402
from cxx_compiler import find_cxx               # noqa: E402

CACHE = os.path.abspath(os.environ.get('RECOMP_TOOLCHAIN_CACHE') or os.path.join(fetch_ppsspp.REPO, 'build', 'toolchain-cache'))
CXX = find_cxx()
# What the two files name of the rest of PPSSPP
STAND_INS = {
    'Common/Log.h': '#pragma once\n#include <cstdio>\n#include <cstdlib>\n#define INFO_LOG(...) (void)0\n#define NOTICE_LOG(...) (void)0\n#define WARN_LOG(...) (void)0\n'
                    '#define ERROR_LOG(...) (void)0\n#define _assert_msg_(ok, ...) ((ok) ? (void)0 : std::abort())\n',
    'Common/File/FileUtil.h': '#pragma once\n#include <string>\nstruct Path { explicit Path(const std::string&) {} };\nnamespace File { inline bool Exists(const Path&) { return true; } }\n',
    'Common/MemoryUtil.h': '#pragma once\n',
}
PROGRAM = r'''
#include "ppsspp_config.h"
#include ARENA
#include <cstring>
#define ERROR_LOG(...) (void)0
#define ARRAY_SIZE(a) (int)(sizeof(a) / sizeof((a)[0]))
enum { MV_MIRROR_PREVIOUS = 1, MV_IS_PRIMARY_RAM = 0x100, MV_IS_EXTRA1_RAM = 0x200, MV_IS_EXTRA2_RAM = 0x400, MV_KERNEL = 0x800, MV_NULL_PAGE = 0x1000 };
struct MemoryView { u8** out_ptr; u32 virtual_address, size, flags; };
enum class MemMapSetupFlags { Default = 0, AllocNullPage = 1 };
static int operator&(MemMapSetupFlags a, MemMapSetupFlags b) { return (int)a & (int)b; }
static u8* s_taken[200];
static int s_times, s_took;
// Another thread takes a piece of the room that was just found, so many times
static u8* Take(u8* at)
{
#ifdef _WIN32
    u8* p = (u8*)VirtualAlloc(at, 0x10000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
#else
    u8* p = (u8*)mmap(at, 0x10000, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
#endif
    if (p != at) std::printf("the piece could not be taken\n"), std::exit(3);
    std::memset(p, 0x5A, 0x10000);
    return p;
}
struct Arena : MemArena
{
    u8* Find4GBBase()
    {
        u8* const b = MemArena::Find4GBBase();
        if (b && s_took < s_times) s_taken[s_took++] = Take(b + 0x08800000);
        return b;
    }
};
static u8* base;
static Arena g_arena;
static u8 *m_pNullPage, *m_pPhysicalScratchPad, *m_pUncachedScratchPad, *m_pPhysicalRAM[3], *m_pUncachedRAM[3], *m_pKernelRAM[3], *m_pUncachedKernelRAM[3];
static u8 *m_pPhysicalVRAM[4], *m_pUncachedVRAM[4];
enum { SCRATCHPAD_SIZE = 0x10000 };
static const u32 g_MemorySize = 0x01F00000;
static MemMapSetupFlags g_setupFlags;
PIECE
int main(int, char** v)
{
    s_times = std::atoi(v[1]);
    const bool started = MemoryMap_Setup(MemMapSetupFlags::Default);
    int kept = 0;
    for (int i = 0; i < s_took; i++) kept += s_taken[i][0] == 0x5A && s_taken[i][0xFFFF] == 0x5A;
    bool mirrored = started;
    if (started) m_pPhysicalRAM[0][0x800000] = 77, mirrored = m_pKernelRAM[0][0x800000] == 77 && m_pPhysicalRAM[0] == base + 0x08000000;
    std::printf("started %d, mirrored %d, kept %d of %d\n", started, mirrored, kept, s_took);
}
'''


@unittest.skipUnless(CXX and fetch_ppsspp.is_fetched(CACHE) and sys.platform in ('win32', 'linux'), "needs a C++ compiler and PPSSPP's fetched source, on Windows or Linux")
class Memory(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        d = tempfile.TemporaryDirectory(prefix='psp-memory-', ignore_cleanup_errors=True)
        cls.addClassCleanup(d.cleanup)
        root = fetch_ppsspp.folder(CACHE)
        with open(os.path.join(root, 'Core', 'MemMap.cpp'), encoding='utf-8') as f:
            text = f.read()
        piece = text[text.index('static MemoryView views[]'):text.index('void MemoryMap_Shutdown()')]
        for name, content in {**STAND_INS, 'memory.cpp': PROGRAM.replace('PIECE', piece)}.items():
            path = os.path.join(d.name, *name.split('/'))
            os.makedirs(os.path.dirname(path), exist_ok=True)
            with open(path, 'w', encoding='utf-8') as f:
                f.write(content)
        cls.exe = os.path.join(d.name, 'memory.exe')
        arena = 'Common/MemArenaWin32.cpp' if os.name == 'nt' else 'Common/MemArenaPosix.cpp'
        r = subprocess.run([*CXX, '-std=c++17', '-O1', '-w', f'-I{d.name}', f'-I{root}', f'-I{os.path.join(root, "Common")}', f'-DARENA="{arena}"', os.path.join(d.name, 'memory.cpp'), '-o', cls.exe],
                           capture_output=True, text=True, errors='replace')
        if r.returncode:
            raise AssertionError(r.stderr[-3000:])

    def start(self, times):
        return subprocess.run([self.exe, str(times)], capture_output=True, text=True, timeout=60).stdout.strip()

    def test_nobody_in_the_way(self):
        self.assertEqual(self.start(0), 'started 1, mirrored 1, kept 0 of 0')

    def test_the_room_is_taken(self):
        for times in (1, 5):
            self.assertEqual(self.start(times), f'started 1, mirrored 1, kept {times} of {times}')

    def test_always_taken(self):
        """It gives up instead of trying for ever"""
        self.assertEqual(self.start(200), 'started 0, mirrored 0, kept 100 of 100')


if __name__ == '__main__':
    unittest.main()
