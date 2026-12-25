# SPDX-License-Identifier: GPL-3.0-or-later
"""Makes runtime/vita/gpu/known_shaders.inc from known_shaders.glsl beside it, with glslangValidator.

    python tools/vita/known_shaders.py [GLSLANG]          after a change of the .glsl
    python tools/vita/known_shaders.py --check [GLSLANG]  exit code 1 if the .inc is no longer what the .glsl gives

Only a developer runs this: the result is in the repository, so building the program needs no glslang for it.
"""
import os
import re
import struct
import subprocess
import sys
import tempfile

HERE = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'runtime', 'vita', 'gpu')


def make(glslang):
    path = os.path.join(HERE, 'known_shaders.glsl')
    with open(path, encoding='utf-8') as f:
        names = re.findall(r'defined\((\w+)\)', f.read())
    out = ['// Written by tools/vita/known_shaders.py from known_shaders.glsl. Do not edit']
    with tempfile.TemporaryDirectory() as d:
        for name in names:
            vertex, spv = name.endswith('_V'), os.path.join(d, 'x.spv')
            r = subprocess.run([glslang, '-V', '--target-env', 'vulkan1.0', '-g0', '-S', 'vert' if vertex else 'frag', *(['-DVERTEX=1'] if vertex else []), f'-D{name}=1', path, '-o', spv], capture_output=True, text=True)
            if r.returncode:
                sys.exit(r.stdout + r.stderr)
            with open(spv, 'rb') as f:
                words = [w for w, in struct.iter_unpack('<I', f.read())]
            words[2] = 0            # (which compiler made it: nobody's business, and it changes)
            out.append(f'constexpr uint32_t k{name}[] = {{')
            out += ['    ' + ' '.join(f'0x{w:08x},' for w in words[i:i + 12]) for i in range(0, len(words), 12)] + ['};']
    return '\n'.join(out) + '\n'


def main(argv):
    if '--help' in argv or '-h' in argv:
        print(__doc__)
        return 2
    check = '--check' in argv
    rest = [a for a in argv if a != '--check']
    text, path = make(rest[0] if rest else 'glslangValidator'), os.path.join(HERE, 'known_shaders.inc')
    if check:
        with open(path, encoding='utf-8') as f:
            return f.read() != text
    with open(path, 'w', encoding='utf-8', newline='\n') as f:
        f.write(text)
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
