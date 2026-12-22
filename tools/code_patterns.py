# SPDX-License-Identifier: GPL-3.0-or-later
"""Finds a game's own low-level routines that the runtime has to take over, by their code,
so a game needs no recipe entry for them:

  GameSetjmp / GameLongjmp     setjmp/longjmp (no bl; saves or loads r1, r14-r31 and LR
  (and ...2: a second pair)    through the buffer in r3; setjmp ends "li r3,0; blr"), the C
                               library's or the game's own. A recompiled longjmp can't
                               return into another function's frame, so the runtime takes
                               both over. Hot Wheels: World Race's task system longjmps
                               between task stacks.
  GameFiberSwitch / GameFiberJump
                               a task switch that pushes a 232-byte frame (f14-f31 at 16,
                               r14-r31 at 156, LR at 4, CR at 8 in the new frame), saves r1
                               into the old task (stw r1,4(r4)) and falls into the jump,
                               which loads r1 from the new one (lwz r1,4(r3)) and pops the
                               frame (Dragon Ball Z: Sagas). runtime/kernel/threads.cpp
                               knows that exact frame.
  Link                         the SDK's Link() (OSLink.c), which OSLink and OSLinkFixed
                               call with a code module as it was loaded; in the first SDKs
                               OSLink itself, with the same arguments. Told by what linking a
                               module means: it reads the word where the OS keeps the module
                               name table (0x800030D0), makes the module's section and import
                               tables addresses (stores at 0x10 and 0x28 of the module) and
                               clears its .bss (reads its size at 0x20), which OSUnlink, the
                               other one that uses that word, doesn't. The runtime saves a
                               module there that no build recompiled, because the game unpacked
                               or decrypted it itself, and the next build recompiles it
                               (runtime/cpu/cpu.cpp PPC_OVERRIDE(Link)).

  python tools/code_patterns.py <main.dol | .tgc | .elf>
  python tools/code_patterns.py --help

find(dol_bytes) returns {name: address}; tools/game_addrs.py adds what it finds to a
release's addresses when the recipe doesn't list the name (the runtime's names are in
recipes/runtime_names.txt).
"""
import struct
import sys

from code_shape import CodeShape

BLR = 0x4E800020


def _words(dol):
    """[(address, [words])] of a DOL's text sections."""
    offs = struct.unpack_from('>7I', dol, 0)
    addrs = struct.unpack_from('>7I', dol, 0x48)
    sizes = struct.unpack_from('>7I', dol, 0x90)
    return [(a, list(struct.unpack_from(f'>{s // 4}I', dol, o))) for o, a, s in zip(offs, addrs, sizes) if s]


def _op(w):
    return w >> 26


def _rd(w):
    return (w >> 21) & 31


def _ra(w):
    return (w >> 16) & 31


def _d(w):
    d = w & 0xFFFF
    return d - 0x10000 if d & 0x8000 else d


def _is_bl(w):
    return _op(w) == 18 and (w & 1)


def _mflr(w):
    return (w & 0xFC1FFFFF) == 0x7C0802A6


def _mtlr(w):
    return (w & 0xFC1FFFFF) == 0x7C0803A6


def _gpr_stores(body, base_not_r1):
    """Registers r14-r31 stored by stw/stwu/stmw (with a base that is or isn't r1)."""
    got = set()
    for w in body:
        if _op(w) in (36, 37) and (_ra(w) != 1) == base_not_r1:   # stw, stwu
            got.add(_rd(w))
        elif _op(w) == 47 and (_ra(w) != 1) == base_not_r1:       # stmw rS..r31
            got.update(range(_rd(w), 32))
    return got


def _gpr_loads(body, base_not_r1):
    got = set()
    for w in body:
        if _op(w) in (32, 33) and (_ra(w) != 1) == base_not_r1:   # lwz, lwzu
            got.add(_rd(w))
        elif _op(w) == 46 and (_ra(w) != 1) == base_not_r1:       # lmw
            got.update(range(_rd(w), 32))
    return got


def _functions(dol, functions=None):
    """(start address, words) of each function: the analysis' (functions.json entries,
    {"start", "end"}) when given, else each stretch of code that ends in an unconditional
    blr (a function after one that ends in a branch would start too early then)."""
    secs = _words(dol)
    if functions:
        for f in functions:
            for base, words in secs:
                if base <= f['start'] and f['end'] <= base + 4 * len(words):
                    yield f['start'], words[(f['start'] - base) // 4:(f['end'] - base) // 4]
                    break
        return
    for base, words in secs:
        start = 0
        for i, w in enumerate(words):
            if w == BLR:
                yield base + start * 4, words[start:i + 1]
                start = i + 1


SAVED = set(range(14, 32))

# bumped whenever a pattern changes, so tools/game_addrs.py's cached results are redone
VERSION = 3   # 3: Link


def _is_context_routine(body):
    """The OS's OSSaveContext/OSLoadContext (and the like): they save or load the paired-single
    halves (psq_st/psq_l) and the quantization registers (mfspr/mtspr GQR1-7), which a
    setjmp/longjmp doesn't. Otherwise they look alike (save r1, r13-r31, LR; return 0)."""
    for w in body:
        if _op(w) in (56, 57, 60, 61):   # psq_l, psq_lu, psq_st, psq_stu
            return True
        if _op(w) == 31 and ((w >> 1) & 0x3FF) in (339, 467):   # mfspr / mtspr
            spr = ((w >> 16) & 31) | (((w >> 11) & 31) << 5)
            if 912 <= spr <= 919:
                return True
    return False


def _is_setjmp(body):
    if len(body) < 8 or len(body) > 120 or body[-2] != 0x38600000:   # ... li r3,0 ; blr
        return False
    if any(_is_bl(w) for w in body):
        return False
    stores_r1 = any(_op(w) in (36, 37) and _rd(w) == 1 and _ra(w) != 1 for w in body)
    # no frame of its own: nothing sets r1 (addi/addis/lwz/lwzu into it, stwu r1,...(r1))
    writes_r1 = any((_op(w) in (14, 15, 32, 33) and _rd(w) == 1) or (_op(w) == 37 and _ra(w) == 1) for w in body)
    return stores_r1 and not writes_r1 and any(_mflr(w) for w in body) and SAVED <= _gpr_stores(body, True)


def _is_longjmp(body):
    if len(body) < 8 or len(body) > 120 or any(_is_bl(w) for w in body):
        return False
    loads_r1 = any(_op(w) in (32, 33) and _rd(w) == 1 and _ra(w) != 1 for w in body)
    return loads_r1 and any(_mtlr(w) for w in body) and SAVED <= _gpr_loads(body, True)


# The fiber switch runtime/kernel/threads.cpp (GameFiberSwitch / FreshFiberProc) knows: the save
# (GameFiberSwitch, 42 words, starting with its frame: addi r1,r1,-232), followed at once by the load
# (GameFiberJump)
_FIBER = CodeShape(79, '', 'e41b7e6bcbe95430374a78b536680f68')
_FIBER_FIRST = 0x3821FF18
_FIBER_LOAD_AT = 42


def _fiber(dol):
    """GameFiberSwitch and GameFiberJump."""
    for base, words in _words(dol):
        for i in range(len(words) - _FIBER.words):
            if words[i] == _FIBER_FIRST and _FIBER.at(lambda at, n: words[at:at + n], i):
                return {'GameFiberSwitch': base + i * 4, 'GameFiberJump': base + (i + _FIBER_LOAD_AT) * 4}
    return {}


MODULE_NAME_TABLE = 0x800030D0   # OSStringTable (OSModule.h's low-memory words)


def _reads_word(body, address):
    """Whether the code loads the word at a constant address: lis rX, then lwz at an offset of it
    (or of what an addi made of it)."""
    made = {}
    for w in body:
        op, d, a = _op(w), _rd(w), _ra(w)
        if op == 15 and a == 0:                      # lis
            made[d] = (w & 0xFFFF) << 16
        elif op == 14 and a in made:                 # addi
            made[d] = (made[a] + _d(w)) & 0xFFFFFFFF
        elif op == 32:                               # lwz
            if a in made and (made[a] + _d(w)) & 0xFFFFFFFF == address:
                return True
            made.pop(d, None)
        elif op in (14, 15, 33, 34, 35, 40, 41, 42, 43):
            made.pop(d, None)
    return False


def _links_module(body):
    if not 60 <= len(body) <= 600 or not any(_is_bl(w) for w in body):
        return False
    module = {(_op(w), w & 0xFFFF) for w in body if _op(w) in (32, 36) and _ra(w) not in (0, 1, 2, 13)}
    return {(36, 0x10), (36, 0x28), (32, 0x20)} <= module and _reads_word(body, MODULE_NAME_TABLE)


JMP_PAIRS = [('GameSetjmp', 'GameLongjmp'), ('GameSetjmp2', 'GameLongjmp2')]


def find(dol, functions=None):
    """{name: address} of the routines above found in a DOL (functions: the analysis'
    function list, tools/analyze.py functions.json, for exact function starts). setjmp and
    longjmp come in pairs, a longjmp right after its setjmp: a game can have two (Hot Wheels:
    World Race has the C library's and its own), named GameSetjmp/GameLongjmp and
    GameSetjmp2/GameLongjmp2 in address order; more than that are left out."""
    found = {}
    marks = []   # (address, 'set' | 'long')
    linkers = []
    for addr, body in _functions(dol, functions):
        if _links_module(body):
            linkers.append(addr)
            continue
        if _is_context_routine(body):
            continue
        if _is_setjmp(body):
            marks.append((addr, 'set'))
        elif _is_longjmp(body):
            marks.append((addr, 'long'))
    marks.sort()
    pairs = [(a, b) for (a, ka), (b, kb) in zip(marks, marks[1:]) if ka == 'set' and kb == 'long']
    for (s, l), (sname, lname) in zip(pairs, JMP_PAIRS):
        found[sname] = s
        found[lname] = l
    found.update(_fiber(dol))
    if len(linkers) == 1:
        found['Link'] = linkers[0]
    return found


def main(argv):
    if not argv or argv[0] in ('-h', '--help'):
        print(__doc__)
        return 0
    import tgc
    dol = tgc.program_of(argv[0])
    if dol is None:
        print(f'{argv[0]}: not a program')
        return 1
    for name, addr in sorted(find(dol).items()):
        print(f'{name:16} {addr:08X}')
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
