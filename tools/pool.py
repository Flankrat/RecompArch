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


if __name__ == '__main__':
    sys.exit(__doc__)
