#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Fetches the compiler and Python that ship with the program, so a player builds the
game's code from their own disc without installing anything (tools/build_game_dll.py,
tools/build_generated.py). Only what the build needs is kept:

  <dest>/tools/llvm/bin/       clang, lld (LLVM's official release; Apache-2.0 WITH
                               LLVM-exception)
  <dest>/tools/llvm/lib/clang/<v>/include/   clang's own headers (stdint.h, ...)
  <dest>/python/               Python's embeddable package on Windows, a standalone
                               CPython build from python-build-standalone on Linux (PSF
                               licence; standard library only: the build tools need
                               nothing else)
  <dest>/licenses/             LLVM-LICENSE.txt, Python-LICENSE.txt

Both are separate programs the game program runs, not part of it, so their licences sit
beside this GPL program's without combining with it. Every download is pinned by version
and SHA-256 and kept in a cache (default build/toolchain-cache), so packaging is repeatable
and offline after the first time.

The same pinned LLVM release also builds the program itself (one compiler everywhere: bump
LLVM_VERSION and its SHA-256s below and the program, CI, releases and players' game code all
move together). --developer unpacks the full compiler set the program's build needs (clang,
clang-cl, clang++, lld-link / ld.lld, llvm-mt, llvm-rc, llvm-lib / llvm-ar, clang-scan-deps
..., with clang's headers and runtime libraries) from the same release archive into
<cache>/llvm-<version>-<platform>-dev/, which cmake/llvm-toolchain.cmake (the windows-clang
and linux-clang presets) uses.

Usage:
  python tools/fetch_toolchain.py --dest <folder> [--cache build/toolchain-cache]
      [--platform windows|linux|macos]
  python tools/fetch_toolchain.py --developer [--cache ...] [--platform windows|linux|macos]
  python tools/fetch_toolchain.py --print-developer-dir [--cache ...] [--platform ...]
  python tools/fetch_toolchain.py --mingw [--cache ...]          (Windows, after --developer)
  python tools/fetch_toolchain.py --print-mingw-dir [--cache ...]

--mingw: what the Xbox and Xbox 360 cores build with on Windows without Visual Studio (see
MINGW_FILES below; cmake/llvm-mingw-toolchain.cmake). The Windows build kit gets the same, with
CMake and Ninja (stage_mingw_kit, from tools/stage_build_kit.py --cores-build).

The cache defaults to $RECOMP_TOOLCHAIN_CACHE when set (several checkouts can share one
download), else build/toolchain-cache in this checkout.
"""
import argparse
import contextlib
import hashlib
import os
import shutil
import subprocess
import sys
import tarfile
import urllib.parse
import urllib.request
import zipfile

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

LLVM_VERSION = '23.1.7'
LLVM_MAJOR = LLVM_VERSION.split('.')[0]
# macOS: LLVM's project publishes no macOS build of 23.1.7 (its last one is 23.1.5, looked up Dec 22
# 2026), so the Mac uses that one: the same release series, two bug-fix releases older. Drop this
# line when a pin exists for all systems again.
LLVM_VERSION_MACOS = '23.1.5'
PYTHON_VERSION = '3.15.2'
# the Android app's CMake and Ninja (built for the phone from their source with the patches in
# tools/android-toolchain/, tools/build_android_toolchain.sh): the Xbox 360 build kit's
ANDROID_CMAKE_VERSION = '3.31.6'
ANDROID_NINJA_VERSION = '1.12.1'

# what to download per platform: (url, sha256)
FILES = {
    'windows': {
        'llvm': (f'https://github.com/llvm/llvm-project/releases/download/llvmorg-{LLVM_VERSION}/'
                 f'clang+llvm-{LLVM_VERSION}-x86_64-pc-windows-msvc.tar.zst',
                 '525654af41500b4ead89a02f1657d23fc1351ffb3950a936155fd19bf77c5322'),
        # (the SHA-256 python.org lists for it)
        'python': (f'https://www.python.org/ftp/python/{PYTHON_VERSION}/python-{PYTHON_VERSION}-embed-amd64.zip',
                   'd012f3aa29cf07436dae8aea1fec0fd195c2612a0b059b1f915ae0afb9ad1f62'),
    },
    # Linux: LLVM's own release (built for glibc 2.x on x86-64, like the program), and, as
    # python.org has no ready-made Python for Linux, python-build-standalone's CPython (the
    # build uv and others ship; https://github.com/astral-sh/python-build-standalone): one
    # folder that runs anywhere with glibc 2.17+, so a player needs no Python of their own.
    # (SHA-256s as GitHub lists them for the release files.)
    'linux': {
        'llvm': (f'https://github.com/llvm/llvm-project/releases/download/llvmorg-{LLVM_VERSION}/'
                 f'LLVM-{LLVM_VERSION}-Linux-X64.tar.zst',
                 'bfee2ae6c504a25959214f4af7bfaa7e29b4aaef54f98f59daa3385449c5baf0'),
        'python': ('https://github.com/astral-sh/python-build-standalone/releases/download/20261201/'
                   f'cpython-{PYTHON_VERSION}%2B20261201-x86_64-unknown-linux-gnu-install_only_stripped.tar.gz',
                   '45b4e4173efa8ffffa57af181517e4d62fed031c26e6dcff7962b356a0e34e21'),
    },
    # macOS on Apple silicon: the same two sources as Linux. (SHA-256s as GitHub lists them.)
    'macos': {
        'llvm': (f'https://github.com/llvm/llvm-project/releases/download/llvmorg-{LLVM_VERSION_MACOS}/'
                 f'LLVM-{LLVM_VERSION_MACOS}-macOS-ARM64.tar.zst',
                 '503de30ef90311e0b143623801b19af2250adac6d69faed65ad0051170202e3b'),
        'python': ('https://github.com/astral-sh/python-build-standalone/releases/download/20261201/'
                   f'cpython-{PYTHON_VERSION}%2B20261201-aarch64-apple-darwin-install_only_stripped.tar.gz',
                   'ac90c9e182067ede2a0d1d7009002a10863d3c3ae2ed1a6bf89335c5b055455c'),
    },
}


def llvm_version(platform):
    """The LLVM release a platform uses: the one pin, except on macOS (LLVM_VERSION_MACOS)."""
    return LLVM_VERSION_MACOS if platform == 'macos' else LLVM_VERSION



# Licence texts shipped with them (licenses/<name>): LLVM's own (its Windows release has none
# at the top), and the libraries LLVM's binaries link in: zlib and zstd (both), rpmalloc
# (clang), libxml2 (lld). BSD/MIT terms ask for the notice to go with the binaries.
_LLVM_SRC = f'https://raw.githubusercontent.com/llvm/llvm-project/llvmorg-{LLVM_VERSION}'
LICENSES = {
    'LLVM-LICENSE.txt': (f'{_LLVM_SRC}/llvm/LICENSE.TXT',
                         '8d85c1057d742e597985c7d4e6320b015a9139385cff4cbae06ffc0ebe89afee'),
    'clang-LICENSE.txt': (f'{_LLVM_SRC}/clang/LICENSE.TXT',
                          'ebcd9bbf783a73d05c53ba4d586b8d5813dcdf3bbec50265860ccc885e606f47'),
    'lld-LICENSE.txt': (f'{_LLVM_SRC}/lld/LICENSE.TXT',
                        'f7891568956e34643eb6a0db1462db30820d40d7266e2a78063f2fe233ece5a0'),
    'zlib-LICENSE.txt': ('https://raw.githubusercontent.com/madler/zlib/v1.3.1/LICENSE',
                         '845efc77857d485d91fb3e0b884aaa929368c717ae8186b66fe1ed2495753243'),
    'zstd-LICENSE.txt': ('https://raw.githubusercontent.com/facebook/zstd/v1.5.7/LICENSE',
                         '7055266497633c9025b777c78eb7235af13922117480ed5c674677adc381c9d8'),
    'rpmalloc-LICENSE.txt': ('https://raw.githubusercontent.com/mjansson/rpmalloc/1.4.5/LICENSE',
                             '992dc09524f6c215f1ae0ff7d26e8ce548b7212df65a09919dbafc98e2323b41'),
    'libxml2-Copyright.txt': ('https://raw.githubusercontent.com/GNOME/libxml2/v2.13.8/Copyright',
                              'c99aae1afe013e50b8b3701e089222b351258043c3025b64053a233fd25b4be7'),
}
README = f"""The tools in tools/llvm and python/ are separate programs that {{app}} runs to build the
game's code on this PC from your own disc. They are not part of {{app}} itself.

tools/llvm: clang and lld from LLVM {{llvm}} (https://github.com/llvm/llvm-project/releases/tag/llvmorg-{{llvm}}),
  unchanged (on Linux and macOS with their symbol tables stripped), with clang's headers. Licence: Apache-2.0 WITH LLVM-exception (LLVM-LICENSE.txt,
  clang-LICENSE.txt, lld-LICENSE.txt). They contain zlib (zlib-LICENSE.txt), zstd
  (zstd-LICENSE.txt), rpmalloc (rpmalloc-LICENSE.txt) and libxml2 (libxml2-Copyright.txt).
{{python}}
"""
PYTHON_README = {
    'windows': f"""python: Python {PYTHON_VERSION}'s embeddable package (https://www.python.org/downloads/release/python-{PYTHON_VERSION.replace('.', '')}/),
  unchanged. Licence: Python-LICENSE.txt (PSF License Agreement and the licences of what it contains).""",
    'linux': f"""python: CPython {PYTHON_VERSION} as built by python-build-standalone
  (https://github.com/astral-sh/python-build-standalone/releases/tag/20261201), without the
  parts the build doesn't use (Tcl/Tk and tkinter, tests, IDLE, pip, headers); otherwise
  unchanged.
  Licence: Python-LICENSE.txt (PSF License Agreement and the licences of what it contains).""",
}
PYTHON_README['macos'] = PYTHON_README['linux']   # (the same project's build, without the same parts)

# the LLVM files the game-code build uses (paths inside the release, after its top folder),
# each with the name it gets. In the Linux release bin/clang and bin/ld.lld are symbolic links
# (to clang-<major> and lld): the files they point to are taken under the links' names (lld
# picks what it links for by the name it is started as, ld.lld: ELF, ld64.lld: macOS's Mach-O)
LLVM_KEEP = {
    'windows': {'bin/clang.exe': 'bin/clang.exe', 'bin/lld-link.exe': 'bin/lld-link.exe'},
    'linux': {f'bin/clang-{LLVM_MAJOR}': 'bin/clang', 'bin/lld': 'bin/ld.lld'},
    'macos': {f'bin/clang-{LLVM_MAJOR}': 'bin/clang', 'bin/lld': 'bin/ld64.lld'},
}

# --developer: the programs the program's own build uses, by the name each is started as, with
# the other names it answers to. Each is one program that picks what it does by the name it
# was started as (clang: clang++ / clang-cl drivers; lld: lld-link = COFF, ld.lld = ELF;
# llvm-ar: ranlib / lib / dlltool; ...), so the other names are hard links to it (copies where
# the file system has none). Required ones must be in the release; the rest are taken if there.
# On Windows the release has them as separate identical files, on Linux as symbolic links.
DEV_TOOLS = {   # program: (other names, required on windows, required on linux)
    'clang': (('clang++', 'clang-cl', 'clang-cpp'), True, True),
    'lld': (('lld-link', 'ld.lld', 'ld64.lld'), True, True),
    'llvm-ar': (('llvm-ranlib', 'llvm-lib', 'llvm-dlltool'), True, True),
    'llvm-mt': ((), True, False),          # the Windows manifest tool (CMAKE_MT)
    # resource compilers (the program's build uses the SDK's rc.exe; llvm-windres, llvm-rc's GNU
    # form, the cores' MinGW build: cmake/llvm-mingw-toolchain.cmake)
    'llvm-rc': (('llvm-windres',), False, False),
    'llvm-cvtres': ((), False, False),
    'clang-scan-deps': ((), True, True),   # CMake's C++20 module scan
    'llvm-nm': ((), False, False),
    'llvm-objcopy': (('llvm-strip',), False, False),
    'llvm-objdump': ((), False, False),
    'llvm-readobj': (('llvm-readelf',), False, False),
    'llvm-symbolizer': (('llvm-addr2line',), False, False),   # sanitizer stack traces
}
DEV_MARK = 'fetched-from.txt'   # written last: the folder is complete (archive name and SHA-256)

# ---- the Xbox / Xbox 360 build kit on Windows: nothing for the player to install ----
# The cores' code is C++ against ReXGlue's SDK and xboxrecomp, which needs a C++ standard library,
# a C runtime, Windows headers and import libraries. Microsoft's (the MSVC STL's runtime side, the
# UCRT headers, the Windows SDK) may not be shipped, so the cores are built for x86_64-w64-mingw32
# instead, with the pinned clang (cmake/llvm-mingw-toolchain.cmake) and these, all of which may be:
#   llvm-mingw   the MinGW-w64 headers, start-up code and import libraries (ZPL-2.1 / public domain
#                / MIT-style), LLVM's libc++, libc++abi, libunwind and compiler-rt's builtins
#                (Apache-2.0 WITH LLVM-exception), from the llvm-mingw release built on this LLVM
#                (its clang is not used: one compiler everywhere)
#   DirectX-Headers  Microsoft's current Direct3D 12 / DXGI headers (MIT; MinGW-w64's lag behind)
#   CMake, Ninja     the build tools the cores' CMake projects need (BSD-3-Clause; Apache-2.0)
# The programs built this way use the C runtime Windows carries itself (the UCRT, Windows 10+).
LLVM_MINGW = '20261202'      # llvm-mingw's release built on LLVM 23.1.7 (LLVM_VERSION)
DXH_VERSION = '1.721.2'
CMAKE_VERSION = '4.5.2'
NINJA_VERSION = '1.13.2'
MINGW_FILES = {   # name: (url, sha256, file name in the cache)
    'llvm-mingw': (f'https://github.com/mstorsjo/llvm-mingw/releases/download/{LLVM_MINGW}/'
                   f'llvm-mingw-{LLVM_MINGW}-ucrt-x86_64.zip',
                   '89853ceeae5863c9e69b13576d0da910b586aff5b250a3a4c2951cd71b497158', None),
    'directx-headers': (f'https://github.com/microsoft/DirectX-Headers/archive/refs/tags/v{DXH_VERSION}.tar.gz',
                        'b736c311057f2b426eb465d4e7867da4eb4e76d69be27f45bfa359189f97c0b0',
                        f'DirectX-Headers-{DXH_VERSION}.tar.gz'),
    'cmake': (f'https://github.com/Kitware/CMake/releases/download/v{CMAKE_VERSION}/'
              f'cmake-{CMAKE_VERSION}-windows-x86_64.zip',
              '146cb18047db605762c0ac1297fc52236d6d03ac0b866a40bbd680534d96d01d', None),
    'ninja': (f'https://github.com/ninja-build/ninja/releases/download/v{NINJA_VERSION}/ninja-win.zip',
              '07fc8261b42b20e71d1720b39068c2e14ffcee6396b76fb7a795fb460b78dc65', f'ninja-{NINJA_VERSION}-win.zip'),
}
MINGW_TRIPLE = 'x86_64-w64-mingw32'
BUILTINS = 'libclang_rt.builtins-x86_64.a'   # compiler-rt's builtins for the target
MINGW_MARK = 'fetched-from.txt'


@contextlib.contextmanager
def open_release(archive):
    """The release archive as a tarfile read front to back. LLVM compresses with zstd's long
    window (zstd --long): Python 3.14's compression.zstd reads it; an older Python (Debian 13
    has 3.13) uses the zstd command instead, when installed."""
    if not archive.endswith('.zst'):
        with tarfile.open(archive, 'r:*') as t:
            yield t
        return
    try:
        from compression.zstd import DecompressionParameter
    except ImportError:
        tool = shutil.which('zstd')
        if not tool:
            sys.exit('fetch_toolchain: reading LLVM\'s .tar.zst needs Python 3.14 or newer, or the zstd command')
        p = subprocess.Popen([tool, '-d', '-c', '--long=31', archive], stdout=subprocess.PIPE)
        try:
            with tarfile.open(fileobj=p.stdout, mode='r|') as t:
                yield t
        finally:
            p.stdout.close()
            if p.wait() not in (0, -13, 141):   # (stopped early: broken pipe)
                sys.exit(f'fetch_toolchain: zstd failed on {archive}')
        return
    kw = {'options': {DecompressionParameter.window_log_max: 31}}
    with tarfile.open(archive, 'r:zst', **kw) as t:
        yield t


def default_cache():
    """$RECOMP_TOOLCHAIN_CACHE, else build/toolchain-cache in this checkout."""
    return os.environ.get('RECOMP_TOOLCHAIN_CACHE') or os.path.join(REPO, 'build', 'toolchain-cache')


def host_platform():
    return 'windows' if os.name == 'nt' else 'macos' if sys.platform == 'darwin' else 'linux'


def developer_dir(cache, platform):
    """Where --developer puts the compiler set of this pin: changing LLVM_VERSION moves it."""
    return os.path.join(os.path.abspath(cache), f'llvm-{llvm_version(platform)}-{platform}-dev')


def extract_llvm_developer(archive, out, platform, want_sha):
    """The compiler set the program's build uses (DEV_TOOLS) and lib/clang/<major>/ (clang's
    headers and runtime libraries) out of the release archive into out/. Unpacked into
    out.part first, renamed when complete; an existing complete folder of the same archive
    is kept as it is."""
    mark = os.path.join(out, DEV_MARK)
    stamp = f'{os.path.basename(archive)} {want_sha}\n'
    if os.path.exists(mark) and open(mark, encoding='utf-8').read() == stamp:
        print(f'LLVM {llvm_version(platform)} developer tools: {out} (already there)')
        return out
    if os.path.exists(out):
        sys.exit(f'fetch_toolchain: {out} exists but is not a complete copy of {os.path.basename(archive)}: '
                 'move it away and run again')
    ext = '.exe' if platform == 'windows' else ''
    res = f'lib/clang/{LLVM_MAJOR}/'
    tmp = out + '.part'
    if os.path.exists(tmp):
        sys.exit(f'fetch_toolchain: {tmp} is left from an interrupted run: move it away and run again')
    # pass 1: names and links (the Linux release's bin/clang is a link to clang-<major>)
    with open_release(archive) as t:
        members = {}
        for m in t:
            rel = m.name.split('/', 1)[1] if '/' in m.name else m.name
            members[rel] = (m.issym(), m.linkname)

    def resolve(rel):
        for _ in range(8):
            sym, link = members.get(rel, (False, ''))
            if not sym:
                return rel if rel in members else None
            rel = os.path.normpath(os.path.join(os.path.dirname(rel), link)).replace(os.sep, '/')
        return None
    wanted = {}   # archive path of the file -> the program's name in bin/
    for prog, (_, req_win, req_linux) in DEV_TOOLS.items():
        src = resolve(f'bin/{prog}{ext}')
        if src:
            wanted[src] = prog
        elif req_win if platform == 'windows' else req_linux:
            sys.exit(f'fetch_toolchain: the LLVM release lacks bin/{prog}{ext}')
    # pass 2: the files
    copied = 0
    with open_release(archive) as t:
        for m in t:
            if not m.isfile():
                continue
            rel = m.name.split('/', 1)[1] if '/' in m.name else m.name
            if rel in wanted:
                target = os.path.join(tmp, 'bin', wanted[rel] + ext)
            elif rel.startswith(res):
                target = os.path.join(tmp, *rel.split('/'))
            else:
                continue
            os.makedirs(os.path.dirname(target), exist_ok=True)
            with t.extractfile(m) as src, open(target, 'wb') as dst:
                shutil.copyfileobj(src, dst, 1 << 20)
            if platform != 'windows' and rel.startswith('bin/'):
                os.chmod(target, 0o755)
            copied += 1
    if not os.path.isdir(os.path.join(tmp, *res.split('/'), 'include')):
        sys.exit('fetch_toolchain: the LLVM release lacks clang headers')
    # the other names of each program
    for prog in wanted.values():
        first = os.path.join(tmp, 'bin', prog + ext)
        for alias in DEV_TOOLS[prog][0]:
            other = os.path.join(tmp, 'bin', alias + ext)
            try:
                os.link(first, other)
            except OSError:
                shutil.copy2(first, other)
    with open(os.path.join(tmp, DEV_MARK), 'w', encoding='utf-8', newline='\n') as f:
        f.write(stamp)
    os.replace(tmp, out)
    print(f'LLVM {llvm_version(platform)} developer tools: {copied} files in {out}')
    return out


def sha256(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for block in iter(lambda: f.read(1 << 20), b''):
            h.update(block)
    return h.hexdigest()


def fetch(url, want, cache, name=None):
    """The file at url, from the cache or downloaded; checked against its SHA-256. name: its
    file name in the cache (default: the URL's last part)."""
    os.makedirs(cache, exist_ok=True)
    path = os.path.join(cache, name or urllib.parse.unquote(url.rsplit('/', 1)[1]))
    if not os.path.exists(path):
        print(f'downloading {url}', flush=True)
        tmp = path + '.part'
        with urllib.request.urlopen(url) as r, open(tmp, 'wb') as f:
            shutil.copyfileobj(r, f, 1 << 20)
        os.replace(tmp, path)
    got = sha256(path)
    if want and got != want:
        sys.exit(f'fetch_toolchain: {path} has SHA-256 {got}, expected {want} (delete it to download again)')
    if not want:
        print(f'note: {os.path.basename(path)} is not pinned yet; its SHA-256 is {got}')
    return path


MINGW_LICENSES = {   # licences of the Windows build kit's tools that their archives don't carry
    'ninja-LICENSE.txt': (f'https://raw.githubusercontent.com/ninja-build/ninja/v{NINJA_VERSION}/COPYING',
                          'eb7e9ab9690124c5c9f42bdc81383d886a3dede26345b6ed15bbad7caf81f7ea'),
}
MINGW_README = f"""The Xbox and Xbox 360 games' code is built on this PC with these (tools/build_xbox_code.py),
so nothing has to be installed. They are separate programs and files the build uses, not part of
{{app}} itself, and none of Microsoft's C++ libraries or SDKs are among them.

tools/mingw: the MinGW-w64 headers, start-up code and import libraries, and LLVM's libc++, libc++abi,
  libunwind and compiler-rt builtins (in tools/llvm/lib/clang), for the x86_64-w64-mingw32 target, from
  llvm-mingw {LLVM_MINGW} (https://github.com/mstorsjo/llvm-mingw/releases/tag/{LLVM_MINGW}), unchanged;
  only the 64-bit Windows parts are kept. Licences: mingw-w64/ (Zope Public License 2.1, public
  domain and MIT-style parts), llvm-mingw-LICENSE.txt (Apache-2.0 WITH LLVM-exception: libc++,
  libunwind, compiler-rt).
tools/mingw/directx: Microsoft's DirectX-Headers {DXH_VERSION} (https://github.com/microsoft/DirectX-Headers),
  include/directx and include/dxguids, unchanged. Licence: DirectX-Headers-LICENSE.txt (MIT).
tools/cmake: CMake {CMAKE_VERSION} (https://cmake.org), its program and modules, unchanged. Licence:
  cmake/ (BSD-3-Clause, with the licences of the libraries it contains).
tools/ninja: Ninja {NINJA_VERSION} (https://ninja-build.org), unchanged. Licence: ninja-LICENSE.txt (Apache-2.0).
tools/llvm/bin/llvm-ar.exe: LLVM's archiver, from the same LLVM release as clang (Apache-2.0 WITH
  LLVM-exception).

The games' libraries built with them use the C runtime Windows itself carries (the Universal C
Runtime of Windows 10 and later).
"""


def mingw_dir(cache):
    """Where the MinGW-w64 sysroot of this pin goes (--mingw): changing a pin moves it."""
    return os.path.join(os.path.abspath(cache), f'mingw-{LLVM_MINGW}-dxh{DXH_VERSION}')


def _mingw_stamp():
    return ''.join(f'{n} {MINGW_FILES[n][0]} {MINGW_FILES[n][1]}\n' for n in ('llvm-mingw', 'directx-headers'))


def extract_mingw(cache):
    """The MinGW-w64 sysroot (cmake/llvm-mingw-toolchain.cmake's RECOMP_MINGW_DIR) in the cache,
    from llvm-mingw's release and DirectX-Headers:
      include/                      MinGW-w64's headers, libc++'s in include/c++/v1
      x86_64-w64-mingw32/lib/       start-up code, import libraries, libc++ / libunwind
      directx/                      DirectX-Headers' include/directx, and dxguids/
      clang-rt/                     compiler-rt's builtins (BUILTINS) for clang's resource folder
      licenses/                     their licences
    Unpacked into <folder>.part and renamed when complete; a complete folder of the same pins is
    kept. Returns the folder."""
    out = mingw_dir(cache)
    mark = os.path.join(out, MINGW_MARK)
    stamp = _mingw_stamp()
    if os.path.exists(mark) and open(mark, encoding='utf-8').read() == stamp:
        return out
    if os.path.exists(out):
        sys.exit(f'fetch_toolchain: {out} exists but is not complete: move it away and run again')
    tmp = out + '.part'
    if os.path.exists(tmp):
        sys.exit(f'fetch_toolchain: {tmp} is left from an interrupted run: move it away and run again')
    url, want, name = MINGW_FILES['llvm-mingw']
    archive = fetch(url, want, cache, name)
    lib = f'{MINGW_TRIPLE}/lib/'
    builtins = f'lib/clang/{LLVM_MAJOR}/lib/windows/{BUILTINS}'
    copying = f'{MINGW_TRIPLE}/share/mingw32/'
    n = 0
    with zipfile.ZipFile(archive) as z:
        for info in z.infolist():
            if info.is_dir() or '/' not in info.filename:
                continue
            rel = info.filename.split('/', 1)[1]   # after the top folder
            if rel.startswith(('include/', lib)):
                target = rel
            elif rel == builtins:
                target = f'clang-rt/{BUILTINS}'
            elif rel.startswith(copying) and os.path.basename(rel).startswith('COPYING'):
                target = f'licenses/mingw-w64/{os.path.basename(rel)}'
            elif rel == 'LICENSE.TXT':
                target = 'licenses/llvm-mingw-LICENSE.txt'
            else:
                continue
            dst = os.path.join(tmp, *target.split('/'))
            os.makedirs(os.path.dirname(dst), exist_ok=True)
            with z.open(info) as src, open(dst, 'wb') as f:
                shutil.copyfileobj(src, f, 1 << 20)
            n += 1
    if not os.path.exists(os.path.join(tmp, 'clang-rt', BUILTINS)) or \
            not os.path.isdir(os.path.join(tmp, 'include', 'c++', 'v1')):
        sys.exit(f'fetch_toolchain: {os.path.basename(archive)} lacks compiler-rt\'s builtins or libc++\'s headers')
    url, want, name = MINGW_FILES['directx-headers']
    top = f'DirectX-Headers-{DXH_VERSION}/'
    with tarfile.open(fetch(url, want, cache, name), 'r:gz') as t:
        for m in t:
            if not m.isfile() or not m.name.startswith(top):
                continue
            rel = m.name[len(top):]
            if rel.startswith('include/directx/'):
                target = 'directx/' + rel[len('include/directx/'):]
            elif rel.startswith('include/dxguids/'):
                target = 'directx/dxguids/' + rel[len('include/dxguids/'):]
            elif rel == 'LICENSE':
                target = 'licenses/DirectX-Headers-LICENSE.txt'
            else:
                continue
            dst = os.path.join(tmp, *target.split('/'))
            os.makedirs(os.path.dirname(dst), exist_ok=True)
            with t.extractfile(m) as src, open(dst, 'wb') as f:
                shutil.copyfileobj(src, f, 1 << 20)
            n += 1
    if not os.path.exists(os.path.join(tmp, 'directx', 'd3d12.h')):
        sys.exit('fetch_toolchain: DirectX-Headers lacks include/directx/d3d12.h')
    with open(os.path.join(tmp, MINGW_MARK), 'w', encoding='utf-8', newline='\n') as f:
        f.write(stamp)
    os.replace(tmp, out)
    print(f'MinGW-w64 sysroot (llvm-mingw {LLVM_MINGW}, DirectX-Headers {DXH_VERSION}): {n} files in {out}')
    return out


def add_mingw_to_llvm(llvm, mingw):
    """What the pinned LLVM folder llvm (bin/, lib/clang/<major>/) needs for MinGW builds that its
    release doesn't have: compiler-rt's builtins for x86_64-w64-mingw32 in clang's resource
    folder (clang looks for them only there), and llvm-windres (llvm-rc by its GNU name; resource
    scripts in the SDK's build) where llvm-rc is. Only adds files."""
    res = os.path.join(llvm, 'lib', 'clang', LLVM_MAJOR, 'lib', 'windows')
    dst = os.path.join(res, BUILTINS)
    src = os.path.join(mingw, 'clang-rt', BUILTINS)
    if not os.path.exists(dst) or sha256(dst) != sha256(src):
        os.makedirs(res, exist_ok=True)
        shutil.copy2(src, dst)
    rc = os.path.join(llvm, 'bin', 'llvm-rc.exe')
    windres = os.path.join(llvm, 'bin', 'llvm-windres.exe')
    if os.path.exists(rc) and not os.path.exists(windres):
        try:
            os.link(rc, windres)
        except OSError:
            shutil.copy2(rc, windres)


def developer_mingw(cache):
    """--mingw: the sysroot in the cache, and the developer LLVM folder made ready for it."""
    if sys.platform != 'win32':
        sys.exit('fetch_toolchain: --mingw is for Windows (the Xbox cores\' MinGW-w64 build)')
    out = extract_mingw(cache)
    dev = developer_dir(cache, 'windows')
    if not os.path.exists(os.path.join(dev, DEV_MARK)):
        sys.exit(f'fetch_toolchain: the pinned LLVM is not in {dev}: run with --developer first')
    add_mingw_to_llvm(dev, out)
    return out


def stage_mingw_kit(dest, cache, app='the program'):
    """The Windows build kit's part for the Xbox cores (tools/stage_build_kit.py --cores-build):
    tools/mingw (the sysroot), the builtins and llvm-ar in tools/llvm, tools/cmake and tools/ninja,
    and their licences. Run after (or before) main()'s --dest: it only adds files. Returns the
    number of files."""
    mingw = extract_mingw(cache)
    tools = os.path.join(dest, 'tools')
    lic = os.path.join(dest, 'licenses')
    n = 0
    for root, dirs, files in os.walk(mingw):
        rel_root = os.path.relpath(root, mingw)
        if rel_root == 'licenses' or rel_root.startswith('licenses' + os.sep):
            continue
        for f in files:
            if f == MINGW_MARK and rel_root == '.':
                continue
            src = os.path.join(root, f)
            dst = os.path.join(tools, 'mingw', os.path.relpath(src, mingw))
            os.makedirs(os.path.dirname(dst), exist_ok=True)
            shutil.copy2(src, dst)
            n += 1
    for root, dirs, files in os.walk(os.path.join(mingw, 'licenses')):
        for f in files:
            src = os.path.join(root, f)
            dst = os.path.join(lic, os.path.relpath(src, os.path.join(mingw, 'licenses')))
            os.makedirs(os.path.dirname(dst), exist_ok=True)
            shutil.copy2(src, dst)
    # builtins into the kit's clang resource folder; llvm-ar from the pinned release
    llvm_kit = os.path.join(tools, 'llvm')
    res = os.path.join(llvm_kit, 'lib', 'clang', LLVM_MAJOR, 'lib', 'windows')
    os.makedirs(res, exist_ok=True)
    shutil.copy2(os.path.join(mingw, 'clang-rt', BUILTINS), os.path.join(res, BUILTINS))
    url, want = FILES['windows']['llvm']
    with open_release(fetch(url, want, cache)) as t:
        for m in t:
            rel = m.name.split('/', 1)[1] if '/' in m.name else m.name
            if m.isfile() and rel == 'bin/llvm-ar.exe':
                os.makedirs(os.path.join(llvm_kit, 'bin'), exist_ok=True)
                with t.extractfile(m) as src, open(os.path.join(llvm_kit, 'bin', 'llvm-ar.exe'), 'wb') as f:
                    shutil.copyfileobj(src, f, 1 << 20)
                n += 1
                break
        else:
            sys.exit('fetch_toolchain: the LLVM release lacks bin/llvm-ar.exe')
    # CMake: its program, its modules and its licences (no GUI, ctest, cpack, manual or editor files)
    url, want, name = MINGW_FILES['cmake']
    top = f'cmake-{CMAKE_VERSION}-windows-x86_64/'
    share = f'share/cmake-{CMAKE_VERSION.rsplit(".", 1)[0]}/'
    with zipfile.ZipFile(fetch(url, want, cache, name)) as z:
        for info in z.infolist():
            if info.is_dir() or not info.filename.startswith(top):
                continue
            rel = info.filename[len(top):]
            # (share/cmake-<v>/Help: the reference pages behind cmake --help-*, 2470 files the
            # build never reads)
            if rel == 'bin/cmake.exe' or (rel.startswith(share) and not rel.startswith(share + 'Help/')):
                dst = os.path.join(tools, 'cmake', *rel.split('/'))
            elif rel.startswith('doc/cmake/') and not rel.startswith('doc/cmake/html/') and not rel.endswith(('.qch', '.html')):
                dst = os.path.join(lic, 'cmake', *rel[len('doc/cmake/'):].split('/'))
            else:
                continue
            os.makedirs(os.path.dirname(dst), exist_ok=True)
            with z.open(info) as src, open(dst, 'wb') as f:
                shutil.copyfileobj(src, f, 1 << 20)
            n += 1
    if not os.path.exists(os.path.join(tools, 'cmake', 'bin', 'cmake.exe')):
        sys.exit('fetch_toolchain: the CMake release lacks bin/cmake.exe')
    url, want, name = MINGW_FILES['ninja']
    with zipfile.ZipFile(fetch(url, want, cache, name)) as z:
        os.makedirs(os.path.join(tools, 'ninja'), exist_ok=True)
        with z.open('ninja.exe') as src, open(os.path.join(tools, 'ninja', 'ninja.exe'), 'wb') as f:
            shutil.copyfileobj(src, f, 1 << 20)
        n += 1
    for lname, (url, want) in MINGW_LICENSES.items():
        shutil.copyfile(fetch(url, want, os.path.join(cache, 'licenses', lname)), os.path.join(lic, lname))
    with open(os.path.join(lic, 'README-build-kit.txt'), 'w', encoding='utf-8', newline='\n') as f:
        f.write(MINGW_README.format(app=app))
    print(f'Xbox cores\' Windows build kit (MinGW-w64, CMake, Ninja): {n} files in {tools}')
    return n


def extract_llvm(archive, dest, platform):
    """Copies clang, lld, clang's headers and the licence out of the release archive."""
    keep = LLVM_KEEP[platform]   # release path -> path in the kit
    inc = f'lib/clang/{LLVM_MAJOR}/include/'
    out = os.path.join(dest, 'tools', 'llvm')
    found = set()
    licence = None
    kw = {}
    if archive.endswith('.zst'):
        # LLVM compresses with a long window (zstd --long): allow the largest
        from compression.zstd import DecompressionParameter
        kw = {'options': {DecompressionParameter.window_log_max: 31}}
    with tarfile.open(archive, 'r:zst' if kw else 'r:*', **kw) as t:
        for m in t:
            if not m.isfile():
                continue
            rel = m.name.split('/', 1)[1] if '/' in m.name else m.name   # after the top folder
            if rel in keep or rel.startswith(inc):
                target = os.path.join(out, *keep.get(rel, rel).split('/'))
                os.makedirs(os.path.dirname(target), exist_ok=True)
                with t.extractfile(m) as src, open(target, 'wb') as dst:
                    shutil.copyfileobj(src, dst, 1 << 20)
                if platform != 'windows' and rel.startswith('bin/'):
                    os.chmod(target, 0o755)
                found.add(rel)
    missing = set(keep) - found
    if missing or not any(f.startswith(inc) for f in found):
        sys.exit(f'fetch_toolchain: the LLVM release lacks {sorted(missing) or "clang headers"}')
    if platform != 'windows':
        strip_symbols([os.path.join(out, *keep[rel].split('/')) for rel in keep], platform)
    print(f'LLVM {llvm_version(platform)}: {len(found)} files in {out}')


def strip_symbols(files, platform):
    """LLVM's Linux release keeps its symbol tables in clang and ld.lld ("not stripped"): names
    only someone debugging LLVM itself needs, 36 MB of clang and 68 MB of lld. The Windows
    release keeps them in separate .pdb files that aren't shipped. strip takes them out; the
    code is the same. (Without a strip command they stay: bigger, nothing else changes.)"""
    # (the Mac's: strip changes the file, so its signature no longer fits, and Apple silicon runs
    # nothing without a valid one. Apple's strip signs a linker-signed file again by itself; the
    # codesign after it is for every other case. Both come with macOS's developer tools: packaging
    # happens on a machine that has them, never on a player's)
    flags = ['-x'] if platform == 'macos' else ['--strip-all']
    tool = shutil.which('strip')
    if platform == 'macos' and sys.platform != 'darwin':
        tool = None
    if not tool:
        print('note: no strip command: clang and ld.lld keep their symbol tables')
        return
    for f in files:
        before = os.path.getsize(f)
        subprocess.run([tool, *flags, f], check=True)
        if platform == 'macos':
            subprocess.run(['codesign', '--force', '--sign', '-', f], check=True)
        print(f'stripped {os.path.basename(f)}: {before >> 20} -> {os.path.getsize(f) >> 20} MB')


# What the Linux Python leaves out (paths inside it, after python/): the Tk GUI toolkit (Tcl/Tk
# and tkinter), headers and build files (include/, share/, pkgconfig, the config-* folder with
# a static libpython), Python's own tests and test modules, IDLE, the turtle demo, pip with
# its installer (ensurepip), venv, pydoc's topic data and _dbm (with Berkeley DB in it): the build scripts (tools/*.py) use
# none of them. That is about 70 of its 113 MB. (The Windows embeddable package has none of
# these to begin with.)
_PY = 'lib/python' + PYTHON_VERSION.rsplit('.', 1)[0]
PYTHON_SKIP = (
    'include/', 'share/', 'lib/pkgconfig/', 'lib/tcl', 'lib/tk', 'lib/itcl', 'lib/thread', 'lib/libtcl',
    'bin/idle', 'bin/pydoc', 'bin/pip', 'bin/2to3',
    f'{_PY}/test/', f'{_PY}/idlelib/', f'{_PY}/tkinter/', f'{_PY}/turtledemo/', f'{_PY}/turtle.py',
    f'{_PY}/ensurepip/', f'{_PY}/venv/', f'{_PY}/pydoc_data/', f'{_PY}/__phello__/',
    f'{_PY}/site-packages/pip', f'{_PY}/config-', f'{_PY}/lib-dynload/_tkinter',
    f'{_PY}/lib-dynload/_dbm.', f'{_PY}/lib-dynload/_test', f'{_PY}/lib-dynload/xxlimited', f'{_PY}/lib-dynload/_xxtestfuzz',
)


def python_skipped(member):
    """True for a file of the Linux Python the kit leaves out (PYTHON_SKIP); member is its name
    in the archive (python/...)."""
    rel = member.split('/', 1)[1] if '/' in member else ''
    return rel.startswith(PYTHON_SKIP) or (rel.startswith('bin/python') and rel.endswith('-config'))


def copy_python_parts(lic):
    """The licences of the libraries built into Python (OpenSSL, libffi ...): its own LICENSE.txt doesn't have them."""
    shutil.copyfile(os.path.join(REPO, *'data/licenses/python-parts.txt'.split('/')), os.path.join(lic, 'python-parts.txt'))


def android_licences(lic, cache):
    """The licences of the tools in the Android app's build kit, which come from elsewhere (tools/package_android.sh): LLVM's, built
    without the libraries its own releases have in them, and Python's libraries."""
    os.makedirs(lic, exist_ok=True)
    for name in ('LLVM-LICENSE.txt', 'clang-LICENSE.txt', 'lld-LICENSE.txt'):
        shutil.copyfile(fetch(*LICENSES[name], os.path.join(cache, 'licenses', name)), os.path.join(lic, name))
    copy_python_parts(lic)


def extract_python(archive, dest):
    """Python as it comes: the embeddable package (Windows, a .zip) or python-build-standalone's
    install_only build (Linux, a .tar.gz with one top folder, python/)."""
    out = os.path.join(dest, 'python')
    if archive.endswith('.zip'):
        with zipfile.ZipFile(archive) as z:
            z.extractall(out)
        # The embeddable package only searches the folders its ._pth file lists, not a script's
        # own folder: add tools/ (next to python/), where the build scripts import each other from
        for pth in (f for f in os.listdir(out) if f.endswith('._pth')):
            with open(os.path.join(out, pth), 'a', newline='\n') as f:
                f.write('\n# the build scripts (tools/fetch_toolchain.py)\n../tools\n')
        licence = os.path.join(out, 'LICENSE.txt')
    else:
        # a normal Python (it searches the script's folder itself); its files keep their
        # modes (bin/python3 executable) and links (bin/python3 -> python3.15)
        with tarfile.open(archive, 'r:*') as t:
            # members are python/...: they land in dest/python, without what the build
            # scripts never use (PYTHON_SKIP)
            kept = [m for m in t.getmembers() if not python_skipped(m.name)]
            t.extractall(dest, members=kept, filter='tar')
        licence = os.path.join(out, 'lib', f'python{PYTHON_VERSION.rsplit(".", 1)[0]}', 'LICENSE.txt')
    os.makedirs(os.path.join(dest, 'licenses'), exist_ok=True)
    if not archive.endswith('.zip'):   # (the Windows one's LICENSE.txt has them)
        copy_python_parts(os.path.join(dest, 'licenses'))
    shutil.copyfile(licence, os.path.join(dest, 'licenses', 'Python-LICENSE.txt'))
    print(f'Python {PYTHON_VERSION}: {out}')


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--dest', help='the folder the toolchain goes into (the build kit)')
    ap.add_argument('--developer', action='store_true',
                    help="the full compiler set for building the program itself, into the cache's "
                         "llvm-<version>-<platform>-dev folder (no --dest, no Python)")
    ap.add_argument('--print-developer-dir', action='store_true',
                    help='print where --developer puts it and stop (nothing downloaded)')
    ap.add_argument('--cache', default=default_cache(),
                    help='download cache (default: $RECOMP_TOOLCHAIN_CACHE, else build/toolchain-cache)')
    ap.add_argument('--platform', choices=sorted(FILES),
                    help='default: windows for the build kit, this computer for --developer')
    ap.add_argument('--app', default='the program', help='its name, for licenses/README-tools.txt')
    ap.add_argument('--mingw', action='store_true',
                    help="Windows: the MinGW-w64 sysroot the Xbox cores build with (llvm-mingw + DirectX-Headers) "
                         "into the cache's mingw-<pins> folder, and compiler-rt's builtins and llvm-windres into "
                         "the --developer LLVM folder (run --developer first); prints the folder")
    ap.add_argument('--print-mingw-dir', action='store_true', help='print where --mingw puts it and stop')
    ap.add_argument('--android-licences', metavar='FOLDER', help="only the licences of the tools in the Android app's build kit")
    a = ap.parse_args()
    if a.android_licences:
        android_licences(a.android_licences, a.cache)
        return
    if a.print_mingw_dir:
        print(mingw_dir(a.cache))
        return
    if a.mingw:
        print(developer_mingw(a.cache))
        return
    if a.developer or a.print_developer_dir:
        platform = a.platform or host_platform()
        out = developer_dir(a.cache, platform)
        if a.print_developer_dir:
            print(out)
            return
        url, want = FILES[platform]['llvm']
        mark = os.path.join(out, DEV_MARK)
        name = urllib.parse.unquote(url.rsplit('/', 1)[1])
        if os.path.exists(mark) and open(mark, encoding='utf-8').read() == f'{name} {want}\n':
            # complete already: the archive itself isn't needed (CI caches only this folder)
            print(f'LLVM {llvm_version(platform)} developer tools: {out} (already there)')
            return
        extract_llvm_developer(fetch(url, want, a.cache), out, platform, want)
        return
    if not a.dest:
        ap.error('--dest is required (or --developer)')
    a.platform = a.platform or 'windows'
    if sys.version_info < (3, 14):
        sys.exit('fetch_toolchain: needs Python 3.14 or newer (it reads .tar.zst)')
    files = FILES[a.platform]
    url, want = files['llvm']
    extract_llvm(fetch(url, want, a.cache), a.dest, a.platform)
    url, want = files['python']
    extract_python(fetch(url, want, a.cache), a.dest)
    # the licences of what ships, and what it is
    lic = os.path.join(a.dest, 'licenses')
    for name, (url, want) in LICENSES.items():
        shutil.copyfile(fetch(url, want, os.path.join(a.cache, 'licenses', name)), os.path.join(lic, name))
    with open(os.path.join(lic, 'README-tools.txt'), 'w', newline='\n') as f:
        f.write(README.format(app=a.app, llvm=llvm_version(a.platform), python=PYTHON_README[a.platform]))
    print(f'licences: {lic}')


if __name__ == '__main__':
    main()
