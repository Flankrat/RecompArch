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
import os
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
TIME_LIMIT = 1800   # seconds; a run takes a few at most


def program():
    """The lifter program, or None."""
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
    with tempfile.TemporaryDirectory(prefix='recomparch_lift_') as folder:
        source, result = os.path.join(folder, 'job.bin'), os.path.join(folder, 'result.bin')
        with open(source, 'wb') as fp:
            fp.write(data)
        hidden = {'creationflags': subprocess.CREATE_NO_WINDOW} if sys.platform == 'win32' else {}
        try:
            run = subprocess.run([exe, what, source, result], capture_output=True, timeout=TIME_LIMIT, **hidden)
            if run.returncode == 0:
                with open(result, 'rb') as fp:
                    return fp.read()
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
