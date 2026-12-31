# SPDX-License-Identifier: GPL-3.0-or-later
"""Starts the Blood lifter program (tools/blood/) for the build scripts, and writes its job files.

The program does the slow part of a lifter and writes exactly what the Python one writes, byte for byte. The
Python lifters stay: they are the reference it is tested against, and they do the work whenever the program
is missing, fails, or hands something back. Each lifter's bridge (tools/blood_<name>.py) uses this.

  RECOMP_BLOOD=0        don't use it: Python does everything
  RECOMP_BLOOD=check    do everything both ways, and stop at the first difference
  RECOMP_BLOOD_EXE      the program (default: tools/blood/recomparch-lift[.exe], made by tools/build_lifter.py)

  python tools/blood_run.py [--help]    says which program would be used
"""
import functools
import hashlib
import os
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
TIME_LIMIT = 1800   # seconds; a run takes a few at most
# Raise it when a mistake is mended in tools/blood/ alone: this file is one of those a saved build is dated by, tools/blood/ isn't.
REVISION = 1
MADE_FOR, MADE_FOR_END = b'RECOMPARCH-LIFT MADE FOR ', b' THAT IS ALL'


def text_hash(path):
    """A source file's SHA-256, the same with either kind of line end."""
    with open(path, 'rb') as f:
        return hashlib.sha256(f.read().replace(b'\r\n', b'\n')).hexdigest()


@functools.lru_cache(maxsize=None)
def _refused(path, _changed):
    """Why the program at `path` can't do the work of the Python files here, or None. It holds the hashes of those it was made
    for (tools/build_lifter.py): one made for others could write something else than they do. Files that aren't here don't count
    (a console's kit has only its own)."""
    with open(path, 'rb') as f:
        data = f.read()
    at = data.find(MADE_FOR)
    end = data.find(MADE_FOR_END, at)
    if at < 0 or end < 0:
        return 'it does not say what it was made for'
    for word in data[at + len(MADE_FOR):end].decode('ascii', 'replace').split():
        want, _, name = word.partition(':')
        source = os.path.join(HERE, *name.split('/'))
        if os.path.isfile(source) and text_hash(source) != want:
            return f'tools/{name} changed since it was made: python tools/build_lifter.py makes it again'
    return None


def program():
    """The lifter program, or None: Python does the work."""
    path = _path()
    if path is not None:
        seen = os.stat(path)
        why = _refused(path, (seen.st_mtime_ns, seen.st_size))
        if why is None:
            return path
        if (path, why) not in _told:
            _told.add((path, why))
            print(f'blood lifter not used ({why}); the Python one does the work', file=sys.stderr)
    if checking():
        sys.exit('RECOMP_BLOOD=check: there is no lifter program to compare with (python tools/build_lifter.py)')
    return None


_told = set()


def _path():
    if os.environ.get('RECOMP_BLOOD', '') == '0':
        return None
    path = os.environ.get('RECOMP_BLOOD_EXE')
    if not path and sys.platform == 'android':
        # (the app: programs only run from its native library folder, where Python's own is)
        path = os.path.join(os.path.dirname(sys.executable or ''), 'librecomparch_lift.so')
    elif not path:
        path = os.path.join(HERE, 'blood', 'recomparch-lift' + ('.exe' if sys.platform == 'win32' else ''))
    return path if os.path.isfile(path) else None


def checking():
    """Whether both lifters do the work and are compared."""
    return os.environ.get('RECOMP_BLOOD') == 'check'


class Job:
    """A job file's bytes: 32-bit little-endian numbers and padded blobs (tools/blood/job.blood reads them)."""

    def __init__(self):
        self.parts = []

    def u32(self, *values):
        self.parts.append(struct.pack(f'<{len(values)}I', *values))

    def list(self, values):
        values = list(values)
        self.u32(len(values), *values)

    def blob(self, data):
        self.parts.append(struct.pack('<I', len(data)) + bytes(data) + bytes(-len(data) % 4))

    def text(self, value):
        self.blob(str(value).encode('utf-8'))

    def data(self):
        return b''.join(self.parts)


def start(what, data):
    """Runs the program's command `what` on a job's bytes: the result's bytes, or None (why goes to standard error)."""
    exe = program()
    if exe is None:
        return None
    hidden = {'creationflags': subprocess.CREATE_NO_WINDOW} if sys.platform == 'win32' else {}
    try:
        with tempfile.TemporaryDirectory(prefix='recomparch_lift_') as folder:
            source, result = os.path.join(folder, 'job.bin'), os.path.join(folder, 'result.bin')
            with open(source, 'wb') as fp:
                fp.write(data)
            run = subprocess.run([exe, what, source, result], capture_output=True, timeout=TIME_LIMIT, **hidden)
            if run.returncode == 0:
                with open(result, 'rb') as fp:
                    made = fp.read()
                # (its last 12 bytes: a mark and how many come before it. main.blood)
                if len(made) >= 12 and made[-12:] == b'RLND' + struct.pack('<Q', len(made) - 12):
                    return made[:-12]
                why = 'a result that was cut off'
            else:
                why = f'exit code {run.returncode}: {run.stderr.decode("utf-8", "replace").strip()[-300:]}'
    except (OSError, subprocess.SubprocessError) as e:
        why = str(e)
    print(f'blood lifter not used ({why}); the Python one does the work', file=sys.stderr)
    return None


def read_result(data, read):
    """read(data), or None (with a word why) when the result is none or cut off: Python then does the work."""
    if data is None:
        return None
    try:
        return read(data)
    except (ValueError, IndexError, KeyError, struct.error) as e:
        print(f'blood lifter not used (a damaged result: {type(e).__name__}: {e}); the Python one does the work', file=sys.stderr)
        return None


if __name__ == '__main__':
    print(__doc__)
    print('program:', program())
