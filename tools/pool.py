# SPDX-License-Identifier: GPL-3.0-or-later
"""A pool of workers for the build scripts (tools/recomp.py, tools/rel_modules.py):
multiprocessing's process pool where there is one, else a pool of threads.

Android's Python (python.org's Android release, which the app's build kit runs) has no
_multiprocessing module, which every multiprocessing pool needs (its process pools and even its
ThreadPool, for their locks and queues). So there (the Android app building a game's code on
the phone, sys.platform == 'android') the work runs on concurrent.futures' threads, which need
none of it: the same results, with the work functions taking turns on Python's lock.

Usage:  from pool import process_pool
        with process_pool(n) as p:
            results = p.map(fn, items)        # a list, in order
            for r in p.imap(fn, items): ...   # one at a time, in order
        each(fn, items)                       # for programs that don't depend on each other
"""
import sys


class _Threads:
    """The part of multiprocessing.Pool the scripts use (map, imap, with), on threads."""

    def __init__(self, n):
        from concurrent.futures import ThreadPoolExecutor
        self._ex = ThreadPoolExecutor(max(1, n))

    def map(self, fn, items):
        return list(self._ex.map(fn, items))

    def imap(self, fn, items):
        return self._ex.map(fn, items)

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self._ex.shutdown()
        return False


def process_pool(n):
    """A Pool of n workers (map, imap, as multiprocessing.Pool's)."""
    if sys.platform == 'android':
        return _Threads(n)
    import multiprocessing
    return multiprocessing.Pool(n)


FEWEST = 3   # fewer programs than this are done one after another: starting workers takes longer than it saves


def _said(job):
    """fn(item), and what it printed."""
    import contextlib
    import io
    fn, item = job
    out, stopped = io.StringIO(), None
    with contextlib.redirect_stdout(out):
        try:
            fn(item)
        except SystemExit as e:     # (it would end the worker, and the others would wait for its answer for ever)
            stopped = (e.code,)
    return out.getvalue(), stopped


def each(fn, items):
    """fn(item) for independent items (the programs of one disc: Call of Duty 2 has one for every level), several at a time.
    What each prints comes out whole and in the items' order. fn: a function of a module, for its files, not its result.
    (On Windows the workers read the running script again: it needs its `if __name__ == '__main__'`.)"""
    import os
    items = list(items)
    # (each reads a whole program: a worker for every two processors, and no more than eight, for the memory)
    n = min(len(items), 8, (os.cpu_count() or 2) // 2)
    if len(items) < FEWEST or n < 2 or sys.platform == 'android':
        for item in items:
            fn(item)
        return
    with process_pool(n) as p:
        for text, stopped in p.imap(_said, [(fn, item) for item in items]):
            print(text, end='', flush=True)
            if stopped is not None:
                sys.exit(*stopped)


if __name__ == '__main__':
    sys.exit(__doc__)
