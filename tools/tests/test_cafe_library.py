# SPDX-License-Identifier: GPL-3.0-or-later
"""What a player's Wii U file or folder is (tools/cafe_library.py, and the same in C++ for the hub and the family:
runtime/cafe/cafe_program_file.h). Everything here is made up. Playing such a program: test_cafe_family.py.

  python -m unittest discover -s tools/tests -p test_cafe_library.py -v
"""
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [os.path.dirname(HERE), HERE]
sys.path.insert(1, os.path.join(os.path.dirname(HERE), 'library_cores'))
import build_game_dll                                   # noqa: E402
import cafe_library                                     # noqa: E402
import core_wiiu                                        # noqa: E402
import make_rpx as m                                    # noqa: E402
import rpx                                              # noqa: E402
import test_cafe_game as game                           # noqa: E402

LOOK = '''#include <cstdio>
#include <vector>
#include "../../runtime/cafe/cafe_program_file.h"
int main(int argc, char** argv)
{
    for (int i = 1; i < argc; i++)
    {
        std::error_code e;
        std::vector<uint8_t> bytes;
        if (!std::filesystem::is_directory(argv[i], e))
        {
            std::ifstream in(argv[i], std::ios::binary);
            bytes.assign(std::istreambuf_iterator<char>(in), {});
        }
        const char* instead = cafe::InsteadOfRpx(bytes.data(), bytes.size());
        const cafe::ProgramFolder parts = cafe::FindParts(argv[i]);
        std::printf("%d|%s|%s|%s|%llx|%s\\n", cafe::IsRpx(bytes.data(), bytes.size()), instead ? instead : "", parts.code.filename().string().c_str(),
                    parts.content.filename().string().c_str(), (unsigned long long)parts.title, parts.name.c_str());
        for (const std::string& argument : parts.arguments) std::printf("  %s\\n", argument.c_str());
    }
}
'''


def program(is_program=True):
    a = game.Assembler(is_program)
    a.label('main')
    a.code(m.li(3, 0), m.BLR)
    a.file.entry = m.TEXT
    return a.build()


class LibraryTest(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.here = folder.name

    def put(self, name, content):
        path = os.path.join(self.here, *name.split('/'))
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, 'wb') as out:
            out.write(content)
        return path

    def test_what_is_refused_and_why(self):
        for name, content, words in (('a/title.tmd', b'', 'still encrypted'), ('b/00000000.app', b'', 'still encrypted'), ('disc.wud', b'', 'encrypted'),
                                     ('disc', b'WUX0', 'encrypted'), ('bundle.wuhb', b'WUHB', r'\.rpx file instead'), ('archive.wua', b'', 'Unpack it'),
                                     ('c/readme.txt', b'', 'no program'), ('library.rpl', program(False), 'not the program itself'), ('text.rpx', b'hello', '.')):
            path = self.put(name, content)
            problem = cafe_library.build(os.path.dirname(path) if '/' in name else path, os.path.join(self.here, 'out'), os.path.join(self.here, 'work'))
            with self.subTest(name=name):
                self.assertRegex(problem or '', words)

    def test_the_program_among_several(self):
        for name in 'first', 'second':
            self.put(f'game/code/{name}.rpx', program())
        folder = os.path.join(self.here, 'game', 'code')
        with self.assertRaisesRegex(rpx.RpxError, 'several programs'):
            cafe_library.main_program(folder)
        self.put('game/code/cos.xml', b'<?xml version="1.0"?><app><argstr type="string">Second.rpx -x</argstr></app>')
        self.assertEqual(os.path.basename(cafe_library.main_program(folder)), 'second.rpx')
        self.assertEqual(cafe_library.code_folder(os.path.join(self.here, 'game')), folder)
        self.assertEqual(cafe_library.code_folder(folder), folder)

    @unittest.skipUnless(game.CXX, 'no C++ compiler on PATH')
    def test_the_hubs_step_with_the_build_kits_files_alone(self):
        # (as on a player's PC: only the files the list names)
        kit = os.path.join(self.here, "the player's kit")
        # (and recipes/, which every kit has)
        for name in (*core_wiiu.CORE['files'], *(f for f in cafe_library.FILES if f.startswith('recipes/'))):
            os.makedirs(os.path.dirname(os.path.join(kit, name)), exist_ok=True)
            shutil.copy(os.path.join(game.ROOT, name), os.path.join(kit, name))
        rom, library = self.put('install/rom.bin', program()), os.path.join(self.here, "the game's code")
        script = self.put('step.py', b'''import sys, types
sys.path.insert(0, sys.argv[1] + '/tools/library_cores')
import core_wiiu
steps = []
rom, out, work = sys.argv[2:]
print(core_wiiu.CORE['build'](types.SimpleNamespace(rom=rom, out=out, work=work, missed=None, llvm=None, target=None, jobs=2, stamp='rom:core_wiiu:1',
                                                    progress=lambda *step: steps.append(step))), steps[0][0], steps[-1])
''')
        done = subprocess.run([sys.executable, '-B', script, kit, rom, library, os.path.join(self.here, 'work')], capture_output=True, text=True,
                              env={k: v for k, v in os.environ.items() if k != 'RECOMP_GAME'})
        self.assertEqual(done.returncode, 0, done.stdout + done.stderr)
        self.assertRegex(done.stdout.splitlines()[-1], r"^None 1 \(2, (\d+), \1, ", done.stdout + done.stderr)
        with open(library, 'rb') as f:
            self.assertIn(b'rom:core_wiiu:1\0', f.read())

    @unittest.skipUnless(game.CXX, 'no C++ compiler on PATH')
    def test_the_memory_is_in_the_library_of_every_system(self):
        # (each has its own way to say where bytes go, and its own names for them; no system's own files are needed to build one)
        rom, llvm = self.put('install/rom.bin', program()), build_game_dll.find_llvm(None)
        if os.name != 'nt' and os.path.exists(os.path.join(llvm, 'lld')) and not os.path.exists(os.path.join(llvm, 'ld64.lld')):
            # (lld links for a Mac when it is started by this name, which only a Mac's own LLVM gives it)
            named = os.path.join(self.here, 'llvm')
            os.mkdir(named)
            for name in os.listdir(llvm):
                os.symlink(os.path.join(llvm, name), os.path.join(named, name))
            os.symlink(os.path.join(llvm, 'lld'), os.path.join(named, 'ld64.lld'))
            llvm = named
        for target, linker in ('windows', 'lld-link'), ('linux', 'ld.lld'), ('macos', 'ld64.lld'):
            with self.subTest(target=target):
                if not os.path.exists(os.path.join(llvm, build_game_dll.exe(linker))):
                    self.skipTest(f'no {linker} here')
                library, work = os.path.join(self.here, target + '.library'), os.path.join(self.here, 'work ' + target)
                self.assertIsNone(cafe_library.build(rom, library, work, stamp='made by a test', llvm=llvm, target=target))
                with open(library, 'rb') as built, open(os.path.join(work, 'generated', 'cafe_image.bin'), 'rb') as image:
                    self.assertIn(image.read() + b'\0', built.read())

    @unittest.skipUnless(game.CXX, 'no C++ compiler on PATH')
    def test_the_same_in_cpp(self):
        source, tool = self.put('look.cpp', LOOK.replace('../../runtime', os.path.join(game.ROOT, 'runtime').replace('\\', '/')).encode()), os.path.join(self.here, 'look.exe')
        subprocess.run([*game.CXX, '-std=c++20', '-o', tool, source], check=True)
        file = self.put('game/code/game.rpx', program())
        self.put('game/code/app.xml', b'<?xml version="1.0"?>\n<app type="complex"><os_version type="hexBinary">0</os_version><title_id type="hexBinary" length="8">0005000F12345678</title_id></app>')
        self.put('game/Content/x', b'')
        self.put('game/meta/meta.xml', b'<menu><longname_ja type="string">No</longname_ja><longname_en type="string" length="512">Salt &amp;\nPepper</longname_en></menu>')
        # (a disk that doesn't tell the two apart, as Windows' and most Macs', finds it by the name asked for)
        found = 'content' if os.path.exists(os.path.join(self.here, 'game', 'content')) else 'Content'
        whole = f"|code|{found}|5000f12345678|Salt & Pepper"
        looked = [(file, '1|' + whole), (os.path.dirname(file), '0|' + whole), (os.path.join(self.here, 'game'), '0|' + whole),
                  (self.put('alone/library.rpl', program(False)), '0|a library of a program (.rpl), not the program itself (.rpx)|||0|'),
                  (self.put('alone/cut.rpx', program()[:0x40]), '0|a library of a program (.rpl), not the program itself (.rpx)|||0|'),
                  (self.put('alone/disc', b'WUX0'), '0|an image of a disc, which is encrypted|||0|'), (self.put('alone/none', b''), '0||||0|')]
        def look(*paths):
            return subprocess.run([tool, *paths], capture_output=True, text=True, check=True).stdout.splitlines()
        self.assertEqual(look(*(path for path, _ in looked)), [wanted for _, wanted in looked])
        # what the console starts the program with: cos.xml's words after its name, whichever way it was picked
        self.put('game/code/cos.xml', b'<app><argstr type="string" length="4096">Game.rpx --one  -t=a&amp;b</argstr></app>')
        for picked in file, os.path.dirname(file), os.path.join(self.here, 'game'):
            self.assertEqual(look(picked)[1:], ['  --one', '  -t=a&b'])
        self.assertEqual(look(self.put('game/code/other.rpx', program()))[1:], [])         # (it is the other one's line)
        self.put('game/code/cos.xml', b'<app><argstr type="string">game.rpx</argstr></app>')
        self.assertEqual(look(file)[1:], [])
        # a copy without cos.xml: only a game known to need it is told something
        for title, wanted in (b'0005000E1019C800', ['  --nodevelop']), (b'000500001019E500', ['  --nodevelop']), (b'000500001019E400', []):
            self.put('bare/code/zelda.rpx', program())
            self.put('bare/meta/meta.xml', b'<menu><title_id type="hexBinary" length="8">' + title + b'</title_id></menu>')
            self.assertEqual(look(os.path.join(self.here, 'bare', 'code', 'zelda.rpx'))[1:], wanted)
        self.put('bare/code/cos.xml', b'<app><argstr type="string">zelda.rpx --develop</argstr></app>')
        self.put('bare/meta/meta.xml', b'<menu><title_id>000500001019E500</title_id></menu>')
        self.assertEqual(look(os.path.join(self.here, 'bare', 'code', 'zelda.rpx'))[1:], ['  --develop'])


if __name__ == '__main__':
    unittest.main()
