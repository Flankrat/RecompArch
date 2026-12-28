#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Writes the notices of the libraries that are built into the PSP's library (recomparch_psp) into one file for the packages.

  python tools/psp/licences.py PPSSPP_FOLDER OUT.txt       PPSSPP_FOLDER: what tools/psp/fetch_ppsspp.py fetched

The notices are read from the fetched source itself: a licence file where the library has one, else the comment that
opens one of its files. families/psp/CMakeLists.txt runs this when it builds the library. A notice that isn't where it
is expected stops the build: a package must not go out without it.
"""
import argparse
import os
import re
import sys

# (what it is and what it does here, the file, whether the whole file is the notice or only its first comment)
PARTS = (
    ('at3_standalone: FFmpeg\'s ATRAC3 and ATRAC3+ decoders. LGPL-2.1-or-later; the licence\'s text is blip_buf-LICENSE.txt '
     'beside this file', 'ext/at3_standalone/atrac3.cpp', False),
    ('at3_standalone, ATRAC3+', 'ext/at3_standalone/atrac3plusdec.cpp', False),
    ('at3_standalone, FFT', 'ext/at3_standalone/fft.cpp', False),
    ('at3_standalone, reading bits', 'ext/at3_standalone/get_bits.cpp', False),
    ('Basis Universal. Apache-2.0; the licence\'s text stands below, under cpu_features', 'ext/basis_universal/basisu_transcoder.cpp', False),
    ('CityHash', 'ext/cityhash/COPYING', True),
    ('cpu_features. Apache-2.0', 'ext/cpu_features/LICENSE', True),
    ('gason', 'ext/gason/LICENSE', True),
    ('jpge', 'ext/jpge/jpge.cpp', False),
    ('libchdr', 'ext/libchdr/LICENSE.txt', True),
    ('LZMA SDK (inside libchdr)', 'ext/libchdr/deps/lzma-*/LICENSE', True),
    ('libpng', 'ext/libpng17/png.h', 2),
    ('libzip', 'ext/libzip/zip_open.c', False),
    ('minimp3', 'ext/minimp3/minimp3.h', False),
    ('RapidJSON', 'ext/rapidjson/license.txt', True),
    ('SFMT', 'ext/sfmt19937/SFMT.c', False),
    ('SHA-1 by Dominik Reichl', 'ext/sha1/sha1.cpp', False),
    ('snappy', 'ext/snappy/COPYING', True),
    ('udis86', 'ext/udis86/LICENSE', True),
    ('xBRZ', 'ext/xbrz/xbrz.cpp', False),
    ('xxHash', 'ext/xxhash.c', False),
    ('zlib', 'ext/zlib/LICENSE', True),
    ('Zstandard', 'ext/zstd/LICENSE', True),
)
# (SFMT's files name a LICENSE.txt that PPSSPP doesn't bring along: the 3-clause BSD licence they speak of)
BSD3 = '''Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions are met:

    * Redistributions of source code must retain the above copyright notice,
      this list of conditions and the following disclaimer.
    * Redistributions in binary form must reproduce the above copyright notice,
      this list of conditions and the following disclaimer in the documentation
      and/or other materials provided with the distribution.
    * Neither the names of Hiroshima University, The University of Tokyo nor the
      names of its contributors may be used to endorse or promote products
      derived from this software without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND
ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT OWNER OR CONTRIBUTORS BE LIABLE FOR
ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES
(INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES;
LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON
ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
(INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.'''


def comments(text, count):
    """The first `count` comments of a C file: /* ... */, or // lines that follow each other."""
    found = re.findall(r'/\*.*?\*/|(?:^[ \t]*//[^\n]*\n)+', text, re.S | re.M)
    return '\n'.join(c.strip('\n') for c in found[:count])


def notice(root, name, how):
    import glob
    paths = glob.glob(os.path.join(root, *name.split('/')))
    if len(paths) != 1:
        sys.exit(f'{name}: the notice of a library in the PSP\'s part is not there once ({len(paths)} times)')
    with open(paths[0], encoding='utf-8', errors='replace') as f:
        text = f.read().replace('\r\n', '\n')
    if how is not True:
        text = comments(text, how or 1)
    if not re.search(r'copyright|public domain|licen[sc]e', text, re.I):
        sys.exit(f'{name}: no notice found in it')
    return text.strip('\n')


def written(root):
    out = ['The PSP in RecompArch (recomparch_psp) is built with parts of PPSSPP (PPSSPP.txt, PPSSPP-SOURCE.txt) and with these\n'
           'libraries out of PPSSPP\'s source. Their notices, as they stand there:\n']
    for title, name, how in PARTS:
        out.append(f'{"=" * 100}\n{title}\n({name})\n{"-" * 100}\n{notice(root, name, how)}\n' + (f'\n{BSD3}\n' if title == 'SFMT' else ''))
    return '\n'.join(out)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('source')
    parser.add_argument('out')
    args = parser.parse_args()
    text = written(args.source)
    with open(args.out, 'w', encoding='utf-8', newline='\n') as f:
        f.write(text)
    return 0


if __name__ == '__main__':
    sys.exit(main())
