# SPDX-License-Identifier: GPL-3.0-or-later
"""A few MIPS instructions as words, so that tests can say what they mean. Registers are numbers. And where the tests'
data is. Not a program: import it. (python words.py --help prints this.)"""
import atexit
import os
import sys
import tempfile
import unittest
import zipfile

ZERO, AT, V0, V1, A0, A1, T0, T1, S0, S1, SP, RA = 0, 1, 2, 3, 4, 5, 8, 9, 16, 17, 29, 31
NOP, RETURN, ERET = 0, 0x03E00008, 0x42000018


def i(opcode, rs, rt, imm):
    return opcode << 26 | rs << 21 | rt << 16 | imm & 0xFFFF


def r(funct, rs=0, rt=0, rd=0, sa=0):
    return rs << 21 | rt << 16 | rd << 11 | sa << 6 | funct


def addiu(rt, rs, n): return i(9, rs, rt, n)
def lui(rt, n): return i(15, 0, rt, n)
def ori(rt, rs, n): return i(13, rs, rt, n)
def andi(rt, rs, n): return i(12, rs, rt, n)
def sltiu(rt, rs, n): return i(11, rs, rt, n)
def lw(rt, n, rs): return i(35, rs, rt, n)
def sw(rt, n, rs): return i(43, rs, rt, n)
def ld(rt, n, rs): return i(55, rs, rt, n)
def beq(rs, rt, n): return i(4, rs, rt, n)       # n: words from the delay slot
def bne(rs, rt, n): return i(5, rs, rt, n)
def beql(rs, rt, n): return i(20, rs, rt, n)
def bnel(rs, rt, n): return i(21, rs, rt, n)
def addu(rd, rs, rt): return r(0x21, rs, rt, rd)
def sll(rd, rt, n): return r(0, 0, rt, rd, n)
def sltu(rd, rs, rt): return r(0x2B, rs, rt, rd)
def jr(rs): return r(8, rs)
def j(address): return 2 << 26 | address >> 2 & 0x3FFFFFF
def jal(address): return 3 << 26 | address >> 2 & 0x3FFFFFF


def high(address):
    """The LUI part of an address whose low half is added with its sign."""
    return address + 0x8000 >> 16 & 0xFFFF


def data(words, order='big'):
    return b''.join((w & 0xFFFFFFFF).to_bytes(4, order) for w in words)


def folder(variable, name):
    """The folder an environment variable names, or else `name` beside the tests, or what `name`.zip there holds."""
    path = os.environ.get(variable) or os.path.join(os.path.dirname(os.path.abspath(__file__)), name)
    if not os.path.isdir(path) and os.path.isfile(path + '.zip'):
        made = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        atexit.register(made.cleanup)
        with zipfile.ZipFile(path + '.zip') as z:
            z.extractall(made.name)
        return made.name
    return path


TESTS, BENCH = folder('N64_TESTS', 'n64-tests'), folder('N64_BENCH', 'n64-bench')
_said = set()


def needs(path):
    """For a test or a class of tests: left out, and that is said, when this folder isn't there."""
    why = f'no folder {path} (N64_TESTS and N64_BENCH name others)'
    if not os.path.isdir(path) and path not in _said:
        _said.add(path)
        print(f'left out what needs it: {why}', file=sys.stderr)
    return unittest.skipUnless(os.path.isdir(path), why)


if __name__ == '__main__':
    print(__doc__)
