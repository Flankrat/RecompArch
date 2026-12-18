#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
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

Usage:
  python tools/fetch_toolchain.py --dest <folder> [--cache build/toolchain-cache]
      [--platform windows|linux]
"""
import argparse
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
    ap.add_argument('--dest', required=True, help='the folder the toolchain goes into')
    ap.add_argument('--cache', default=os.path.join(REPO, 'build', 'toolchain-cache'))
    ap.add_argument('--platform', choices=sorted(FILES), default='windows')
    ap.add_argument('--app', default='the program', help='its name, for licenses/README-tools.txt')
    a = ap.parse_args()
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
