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
      [--platform windows|linux]
  python tools/fetch_toolchain.py --developer [--cache ...] [--platform windows|linux]
  python tools/fetch_toolchain.py --print-developer-dir [--cache ...] [--platform ...]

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
}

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

tools/llvm: clang and lld from LLVM {LLVM_VERSION} (https://github.com/llvm/llvm-project/releases/tag/llvmorg-{LLVM_VERSION}),
  unchanged (on Linux with their symbol tables stripped), with clang's headers. Licence: Apache-2.0 WITH LLVM-exception (LLVM-LICENSE.txt,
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

# the LLVM files the game-code build uses (paths inside the release, after its top folder),
# each with the name it gets. In the Linux release bin/clang and bin/ld.lld are symbolic links
# (to clang-<major> and lld): the files they point to are taken under the links' names (lld
# picks what it links for by the name it is started as, ld.lld: ELF)
LLVM_KEEP = {
    'windows': {'bin/clang.exe': 'bin/clang.exe', 'bin/lld-link.exe': 'bin/lld-link.exe'},
    'linux': {f'bin/clang-{LLVM_MAJOR}': 'bin/clang', 'bin/lld': 'bin/ld.lld'},
}

# --developer: the programs the program's own build uses, by the name each is started as, with
# the other names it answers to. Each is one program that picks what it does by the name it
# was started as (clang: clang++ / clang-cl drivers; lld: lld-link = COFF, ld.lld = ELF;
# llvm-ar: ranlib / lib / dlltool; ...), so the other names are hard links to it (copies where
# the file system has none). Required ones must be in the release; the rest are taken if there.
# On Windows the release has them as separate identical files, on Linux as symbolic links.
DEV_TOOLS = {   # program: (other names, required on windows, required on linux)
    'clang': (('clang++', 'clang-cl', 'clang-cpp'), True, True),
    'lld': (('lld-link', 'ld.lld'), True, True),
    'llvm-ar': (('llvm-ranlib', 'llvm-lib', 'llvm-dlltool'), True, True),
    'llvm-mt': ((), True, False),          # the Windows manifest tool (CMAKE_MT)
    'llvm-rc': ((), False, False),         # resource compilers (the build uses the SDK's rc.exe)
    'llvm-cvtres': ((), False, False),
    'clang-scan-deps': ((), True, True),   # CMake's C++20 module scan
    'llvm-nm': ((), False, False),
    'llvm-objcopy': (('llvm-strip',), False, False),
    'llvm-objdump': ((), False, False),
    'llvm-readobj': (('llvm-readelf',), False, False),
    'llvm-symbolizer': (('llvm-addr2line',), False, False),   # sanitizer stack traces
}
DEV_MARK = 'fetched-from.txt'   # written last: the folder is complete (archive name and SHA-256)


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
    return 'windows' if os.name == 'nt' else 'linux'


def developer_dir(cache, platform):
    """Where --developer puts the compiler set of this pin: changing LLVM_VERSION moves it."""
    return os.path.join(os.path.abspath(cache), f'llvm-{LLVM_VERSION}-{platform}-dev')


def extract_llvm_developer(archive, out, platform, want_sha):
    """The compiler set the program's build uses (DEV_TOOLS) and lib/clang/<major>/ (clang's
    headers and runtime libraries) out of the release archive into out/. Unpacked into
    out.part first, renamed when complete; an existing complete folder of the same archive
    is kept as it is."""
    mark = os.path.join(out, DEV_MARK)
    stamp = f'{os.path.basename(archive)} {want_sha}\n'
    if os.path.exists(mark) and open(mark, encoding='utf-8').read() == stamp:
        print(f'LLVM {LLVM_VERSION} developer tools: {out} (already there)')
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
            if platform == 'linux' and rel.startswith('bin/'):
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
    print(f'LLVM {LLVM_VERSION} developer tools: {copied} files in {out}')
    return out


def sha256(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for block in iter(lambda: f.read(1 << 20), b''):
            h.update(block)
    return h.hexdigest()


def fetch(url, want, cache):
    """The file at url, from the cache or downloaded; checked against its SHA-256."""
    os.makedirs(cache, exist_ok=True)
    path = os.path.join(cache, urllib.parse.unquote(url.rsplit('/', 1)[1]))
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
                if platform == 'linux' and rel.startswith('bin/'):
                    os.chmod(target, 0o755)
                found.add(rel)
    missing = set(keep) - found
    if missing or not any(f.startswith(inc) for f in found):
        sys.exit(f'fetch_toolchain: the LLVM release lacks {sorted(missing) or "clang headers"}')
    if platform == 'linux':
        strip_symbols([os.path.join(out, *keep[rel].split('/')) for rel in keep])
    print(f'LLVM {LLVM_VERSION}: {len(found)} files in {out}')


def strip_symbols(files):
    """LLVM's Linux release keeps its symbol tables in clang and ld.lld ("not stripped"): names
    only someone debugging LLVM itself needs, 36 MB of clang and 68 MB of lld. The Windows
    release keeps them in separate .pdb files that aren't shipped. strip takes them out; the
    code is the same. (Without a strip command they stay: bigger, nothing else changes.)"""
    tool = shutil.which('strip')
    if not tool:
        print('note: no strip command: clang and ld.lld keep their symbol tables')
        return
    for f in files:
        before = os.path.getsize(f)
        subprocess.run([tool, '--strip-all', f], check=True)
        print(f'stripped {os.path.basename(f)}: {before >> 20} -> {os.path.getsize(f) >> 20} MB')


# What the Linux Python leaves out (paths inside it, after python/): the Tk GUI toolkit (Tcl/Tk
# and tkinter), headers and build files (include/, share/, pkgconfig, the config-* folder with
# a static libpython), Python's own tests and test modules, IDLE, the turtle demo, pip with
# its installer (ensurepip), venv and pydoc's topic data: the build scripts (tools/*.py) use
# none of them. That is about 70 of its 113 MB. (The Windows embeddable package has none of
# these to begin with.)
_PY = 'lib/python' + PYTHON_VERSION.rsplit('.', 1)[0]
PYTHON_SKIP = (
    'include/', 'share/', 'lib/pkgconfig/', 'lib/tcl', 'lib/tk', 'lib/itcl', 'lib/thread', 'lib/libtcl',
    'bin/idle', 'bin/pydoc', 'bin/pip', 'bin/2to3',
    f'{_PY}/test/', f'{_PY}/idlelib/', f'{_PY}/tkinter/', f'{_PY}/turtledemo/', f'{_PY}/turtle.py',
    f'{_PY}/ensurepip/', f'{_PY}/venv/', f'{_PY}/pydoc_data/', f'{_PY}/__phello__/',
    f'{_PY}/site-packages/pip', f'{_PY}/config-', f'{_PY}/lib-dynload/_tkinter',
    f'{_PY}/lib-dynload/_test', f'{_PY}/lib-dynload/xxlimited', f'{_PY}/lib-dynload/_xxtestfuzz',
)


def python_skipped(member):
    """True for a file of the Linux Python the kit leaves out (PYTHON_SKIP); member is its name
    in the archive (python/...)."""
    rel = member.split('/', 1)[1] if '/' in member else ''
    return rel.startswith(PYTHON_SKIP) or (rel.startswith('bin/python') and rel.endswith('-config'))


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
    a = ap.parse_args()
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
            print(f'LLVM {LLVM_VERSION} developer tools: {out} (already there)')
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
        f.write(README.format(app=a.app, python=PYTHON_README[a.platform]))
    print(f'licences: {lic}')


if __name__ == '__main__':
    main()
