# SPDX-License-Identifier: GPL-3.0-or-later
"""The C++ compiler the tests that build a small program use (test_mmio_order.py, test_fp_flags.py).

find_cxx() returns the command as a list, or None when there is none (the tests skip then). The
order is the one the project builds with, so a test checks what the shipped code does:
  1. $RECOMP_LLVM/bin or $RECOMP_LLVM, the project's pinned LLVM (the one tools/build_game_dll.py uses)
  2. the pinned LLVM's developer copy (tools/fetch_toolchain.py --developer), when it was fetched
  3. clang++ on PATH
  4. g++ on PATH
On macOS LLVM's own clang++ is told where Apple's SDK is (Xcode's clang++ knows by itself).
"""
import os
import shutil
import subprocess
import sys

TOOLS = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def _in_folder(folder):
    """clang++ (or clang as a C++ driver) in folder, as a command; None if it has neither."""
    ext = '.exe' if os.name == 'nt' else ''
    for sub in ('', 'bin'):
        d = os.path.join(folder, sub)
        path = os.path.join(d, 'clang++' + ext)
        if os.path.isfile(path):
            return [path]
        path = os.path.join(d, 'clang' + ext)
        if os.path.isfile(path):
            return [path, '--driver-mode=g++']
    return None


def _with_sdk(command):
    """command with macOS's SDK named, when there is one; elsewhere as it is."""
    if sys.platform != 'darwin':
        return command
    r = subprocess.run(['xcrun', '--sdk', 'macosx', '--show-sdk-path'], capture_output=True, text=True)
    return [*command, '-isysroot', r.stdout.strip()] if r.returncode == 0 and r.stdout.strip() else command


def find_cxx():
    candidates = []
    if os.environ.get('RECOMP_LLVM'):
        candidates.append(os.environ['RECOMP_LLVM'])
    sys.path.insert(0, TOOLS)
    try:
        import fetch_toolchain
        candidates.append(fetch_toolchain.developer_dir(fetch_toolchain.default_cache(),
                                                        fetch_toolchain.host_platform()))
    except (ImportError, AttributeError, OSError):
        pass   # an older tree, or no cache folder
    finally:
        sys.path.remove(TOOLS)
    for folder in candidates:
        found = _in_folder(folder)
        if found:
            return _with_sdk(found)
    for name in ('clang++', 'g++'):
        path = shutil.which(name)
        if path:
            return [path]
    return None


if __name__ == '__main__':
    print(find_cxx() or 'no C++ compiler found')
