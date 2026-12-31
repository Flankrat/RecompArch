# SPDX-License-Identifier: GPL-3.0-or-later
"""Finds the SDK functions and variables the runtime needs (game_addrs.txt) in a game's main.dol.

  python tools/sdk_find.py <main.dol> <functions.json> [--console gc|wii] [--exclude GAME ...]
                           [--no-pack | --pack-only]
  python tools/sdk_find.py --help

The references are the SDK masters, recipes/sdk_masters/*.txt: one game per SDK build with
its SDK addresses (load_masters). A master's game whose release is analysed on this PC is read
from its main.dol, the others from the reference pack, tools/data/sdk_refs.json
(tools/ref_pack.py: only function places, sizes, names and hashes of their normalized code,
so a player needs none of those games). --no-pack: the games here only; --pack-only: the pack
only.

The runtime replaces or calls a few Nintendo SDK functions in every game (thread switching,
logging, the controller libraries) and reads one SDK variable (the exception table). Their
names are the same in every game; only the addresses differ. This looks them up in a new
game by comparing it with the masters' games (the master file says where each name is in
that game, out/<id>/functions.json lists its functions):

  signature   the function's name from Dolphin's signature database (tools/sigdb.py; the
              "sig" of functions.json)
  same code   a known game's function with the same instructions (branch targets and
              address immediates masked, as tools/region_map.py does, plus small-data
              offsets, which differ between games); only when exactly one function matches
  position    the function at the same distance from a neighbour both games have (a named
              or same-code function): tiny functions (VIGetRetraceCount is two instructions)
              and functions of another SDK version are found like this. A position found
              from one side only, without same code, is marked "check"
  OSExceptionTable  the small-data variable the known games' exception code reads: the
              same instruction in the new game's copy of that code, plus the new game's r13

Every reference game votes; disagreements are printed. A result is a list of
(name, kind, address or None, how), used by tools/new_game.py to write game_addrs.txt; run on
its own it prints that list. --exclude leaves games out of the references (to test this on a
game that already has a recipe: it must find what was written down by hand).
"""
import hashlib
import json
import os
import re
import struct
import sys

TOOLS = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, TOOLS)
import blood_library           # noqa: E402  (the slow part in Blood; falls back to what is here)
import blood_run               # noqa: E402
from dol import Dol            # noqa: E402
from recipes import HUB_GAMES, ROOT   # noqa: E402

# the SDK libraries the runtime uses, by name prefix; data: OSExceptionTable only
SDK_PREFIXES = ('OS', 'VI', 'PAD', 'WPAD', 'KPAD')
# without these the runtime can't run the game; the others are optional (a game may not have
# OSPanic/OSFatal, an older WPAD library lacks some functions)
REQUIRED = ('OSSaveContext', 'OSLoadContext', 'OSInitContext', 'OSEnableInterrupts', 'OSReport',
            'VIGetRetraceCount', 'OSExceptionTable')
# Old SDK functions no reference game has (their KPAD reads samples WPAD wrote into a buffer:
# Twilight Princess), found without references: WPADSetAutoSamplingBuf prints its own name
# (Game.self_named), WPADGetLatestIndexInBuf is the small function right after it in WPAD.c
# (AFTER_AUTO_EV). runtime/input/wpad_hle.cpp overrides them; recipes/runtime_names.txt has
# the names.
OLD_SDK_NAMES = ('WPADSetAutoSamplingBuf', 'WPADGetLatestIndexInBuf')
AFTER_AUTO_EV = '+the small function right after WPADSetAutoSamplingBuf'
# WPADControlLed (the player LEDs) is WPAD.c's function between WPADIsMotorEnabled and
# WPADSaveConfig: Brawl's symbols (recipes/wii/brawl/symbols/main.txt), and an unnamed 0x1E8-byte
# function in that one place in the reference pack's other Wii games of that SDK (an older WPAD,
# Super Paper Mario's, has nothing between them). Only Brawl's recipe names it, so a position
# alone stayed a "check" comment, and the game's own WPADControlLed ran on the WPAD state the
# runtime never sets up (it replaces WPADInit): its callback never came, Angry Birds Trilogy
# waited for it at profile creation with the Wii Remote ignored (Sentry RECOMPARCH-H).
BETWEEN_MOTOR_EV = '+the function between WPADIsMotorEnabled and WPADSaveConfig'

# Code shapes a function has in every SDK version, whatever other functions sit around it: a
# candidate without its shape isn't it, however many references place it there. The references
# are newer SDKs (2004-2010) than the oldest GameCube games, whose libraries are laid out
# otherwise: Melee (2001) has VISetBlack where they have VIGetRetraceCount, and PADSetSpec where
# they have PADControlMotor, and both went in by position (checked against the Melee
# decompilation's symbols). Star Wars Rogue Squadron II got a VI register reader as
# VIGetRetraceCount the same way: the runtime's replacement answered the game's question about
# the video mode with a frame count.
BLR = 0x4E800020

# ---------------------------------------------------------------- SDK builds and vote weights
# Every SDK library leaves "<< Dolphin SDK - OS\trelease build: Apr  5 2004 03:56:20 (0x2301) >>"
# (GameCube) or "<< RVL_SDK - OS \trelease build: ... >>" (Wii) in a game's data: the OS one
# says which SDK build the game was linked with ("OS Apr 5 2004 03:56:20 (0x2301)", the form of
# a master's @build line). The oldest GameCube games have none.
BUILD_RE = re.compile(rb'<< (?:Dolphin SDK|RVL_SDK) - OS\s*\t?(?:release|debug) build: ([^>]*?)\s*>>')
# How references vote by position (find_func, decide):
# - a reference of the game's own SDK build (the same @build string) has the same libraries laid
#   out the same way, so its strong position votes decide on their own (SAME_BUILD_EV,
#   SAME_BUILD_SCORE);
# - the hand-checked masters (the checkout's own recipes' games) vote by position for every
#   game, as before;
# - a master made from a hub game (not checked by hand) votes only for games of its own SDK
#   build: elsewhere its same-code votes only repeat the hand-checked masters' (its names are
#   the ones it shares code with them), and a dozen repeats out-weighed a signature (Midway
#   Arcade Treasures' PADReset, Super Mario Galaxy 2's VIGetRetraceCount).
# Tried and dropped (Dec 9 2026): with 34 masters all voting, 22 GameCube masters out-voted the
# Wii ones on Wii Sports' OSReport; weighing votes by console and build date instead lost
# results the hand-checked masters agree on (the old GameCube games' PADRecalibrate: the PAD
# library is the GameCube's on both consoles) and let weighted positions beat the same code
# (Midway Arcade Treasures' PADRead).
SAME_BUILD_EV = ' (same SDK build)'
SAME_BUILD_SCORE = 20   # (at 10 the old GameCube games' PADReset stayed a disagreement)


def build_of_dol(data):
    """'OS <date> (<version>)' from a main.dol's bytes, or None (no OS build string)."""
    m = BUILD_RE.search(data)
    return 'OS ' + ' '.join(m.group(1).decode(errors='replace').split()) if m else None


def tag_ref(ref, master):
    """Gives a reference (Game or PackRef) its master's console, SDK build and whether its game
    is one of the checkout's recipes (checked by hand): how it votes (the note at SAME_BUILD_EV)."""
    ref.console = master.get('console')
    ref.build = master.get('build')
    ref.checked = os.path.exists(os.path.join(ROOT, 'recipes', master.get('console', ''), master['label'], 'recipe.json'))
    return ref


def same_build(ref, tgt_build):
    """Whether a reference is of the game's own SDK build (both have the same OS build string)."""
    rb = getattr(ref, 'build', None)
    return bool(rb and tgt_build and rb.startswith('OS ') and rb == tgt_build)


def retrace_getter_off(tgt, a):
    """d of a function that is exactly "lwz r3,d(r13); blr" (VIGetRetraceCount: return
    retraceCount), else None."""
    ws = tgt.words(a)
    if len(ws) < 2 or ws[1] != BLR or any(w not in (0, 0x60000000) for w in ws[2:]):
        return None
    w = ws[0]
    if w >> 26 != 32 or (w >> 21) & 31 != 3 or (w >> 16) & 31 != 13:
        return None
    return struct.unpack('>h', struct.pack('>H', w & 0xFFFF))[0]


def counted_offsets(tgt):
    """The r13 offsets a function that touches the hardware registers adds 1 to (lwz
    rX,d(r13); addi rY,rX,1; stw rY,d(r13) within a few instructions, in a function with "lis
    rN,0xCC00"): the VI retrace interrupt handler's count (__VIRetraceHandler reads and writes
    the VI registers at CC002000). Games count their own frames the same way, so only such a
    function's counts: Sonic Heroes has two "lwz r3,d(r13); blr" getters of counted values,
    one of them its own."""
    if getattr(tgt, '_counted', None) is None:
        out = set()
        for f in tgt.funcs:
            ws = tgt.words(f['start'])
            if not any(w >> 26 == 15 and (w >> 16) & 31 == 0 and w & 0xFFFF == 0xCC00 for w in ws):
                continue
            for i, w in enumerate(ws):
                if w >> 26 != 32 or (w >> 16) & 31 != 13:
                    continue
                d, rx = w & 0xFFFF, (w >> 21) & 31
                for j in range(i + 1, min(i + 4, len(ws))):
                    a = ws[j]
                    if a >> 26 == 14 and (a >> 16) & 31 == rx and a & 0xFFFF == 1:   # addi ry,rx,1
                        ry = (a >> 21) & 31
                        if any(s >> 26 == 36 and (s >> 21) & 31 == ry and (s >> 16) & 31 == 13 and s & 0xFFFF == d
                               for s in ws[j + 1:j + 4]):   # stw ry,d(r13)
                            out.add(struct.unpack('>h', struct.pack('>H', d))[0])
                        break
        tgt._counted = out
    return tgt._counted


def shifts_by_first_arg(tgt, a):
    """Whether the function shifts by its first argument early on (srw with r3, or a copy of it
    made by "mr" / "addi rD,r3,0", as the shift amount): PADControlMotor's PAD_CHAN0_BIT >> chan.
    PADSetSpec, at its place in older SDKs, compares its argument with 11 instead."""
    copies = {3}
    for w in tgt.words(a)[:24]:
        op, rd, ra, rb = w >> 26, (w >> 21) & 31, (w >> 16) & 31, (w >> 11) & 31
        if op == 14 and ra in copies and w & 0xFFFF == 0:   # addi rd,ra,0
            copies.add(rd)
        elif op == 31 and (w >> 1) & 0x3FF == 444 and rd == rb and rd in copies:   # or ra,rs,rs (mr)
            copies.add(ra)
        elif op == 31 and (w >> 1) & 0x3FF == 536 and rb in copies:   # srw ra,rs,rb
            return True
    return False


LI_R3 = 0x38600000   # addi r3,r0,0 ("li r3,0"); | n for li r3,n


def is_bl(w):
    """Whether w is a relative bl (branch with link, not absolute)."""
    return w >> 26 == 18 and w & 1 and not w & 2


def stops_the_machine(tgt, a):
    """Whether the function has OSFatal's start-up of the screen and sound it stops on, in
    every SDK the references have: __OSUnmaskInterrupts(0x80), VISetBlack(1), VIFlush(),
    AIRegisterDMACallback(0) twice, one call after the other (li r3,0x80; bl; li r3,1; bl; bl;
    li r3,0; bl; li r3,0; bl). Xenoblade Chronicles' OSFatal has a reference's code but sits
    elsewhere, and the position votes named a Shift-JIS font converter OSFatal: the runtime's
    OSFatal then ran it, saying its arguments weren't colours and a message."""
    ws = tgt.words(a)
    for i in range(len(ws) - 8):
        if ws[i] == LI_R3 | 0x80 and is_bl(ws[i + 1]) and ws[i + 2] == LI_R3 | 1 and is_bl(ws[i + 3]) \
                and is_bl(ws[i + 4]) and ws[i + 5] == LI_R3 and is_bl(ws[i + 6]) and ws[i + 7] == LI_R3 \
                and is_bl(ws[i + 8]):
            return True
    return False


def returns_a_channel_byte(tgt, a):
    """Whether the function does what WPADGetRadioSensitivity does in every SDK the references have:
    two calls (interrupts off and back on) and between them one byte read from the channel's own
    state, stored nowhere. The function after it reads a byte of small data (r13) the same way, and
    one of a newer SDK before it copies an address out: by position alone, Super Mario Galaxy 2
    and Wii Sports' updater got one or the other."""
    ws = tgt.words(a)
    calls = [i for i, w in enumerate(ws) if is_bl(w)]
    if len(calls) != 2:
        return False
    between = ws[calls[0] + 1:calls[1]]
    return (sum(w >> 26 == 34 for w in ws) == 1
            and any(w >> 26 == 34 and (w >> 16) & 31 not in (0, 1, 2, 13) for w in between)
            and not any(36 <= w >> 26 <= 45 and (w >> 26 < 40 or w >> 26 > 43) and (w >> 16) & 31 != 1 for w in ws))


SHAPES = {
    'WPADGetRadioSensitivity': returns_a_channel_byte,
    'VIGetRetraceCount': lambda tgt, a: retrace_getter_off(tgt, a) is not None,
    'PADControlMotor': shifts_by_first_arg,
    'OSFatal': stops_the_machine,
}
# the one "lwz r3,d(r13); blr" whose d the game adds 1 to: as sure as a signature
RETRACE_EV = '+returns the count the retrace interrupt adds 1 to'
# the one function with OSFatal's shape (stops_the_machine): as sure as a signature
FATAL_EV = '+the one function that blanks the screen and stops the sound as OSFatal'


# libraries a game may not link at all: (group prefix, the console that has it)
GROUPS = (('PAD', None), ('WPAD', 'wii'), ('KPAD', 'wii'))

# raised when the search finds things differently: an experimental game's recipe made by an
# older one is made again on its next build (tools/new_game.py writes it as "finder_version",
# tools/build_game_code.py compares). 2: KPADReadCore from what it calls (find_kpad_read).
# 3: a signature on a much smaller function than the references' is only a hint (find_func)
# 4: functions that print their own name, the old SDK's sample-ring functions, one name per
# function (Twilight Princess's controls)
# 5: WPADControlLed from its place between WPADIsMotorEnabled and WPADSaveConfig
# 6: WPADGetStatus from what KPADReadCore calls (Super Mario Galaxy 1 and 2 had the stub next
# to it: KPAD never saw WPAD ready, so the remote did nothing)
# 7: PADInit no longer required (a guess at it went in: LEGO Indiana Jones 2's IPC allocator)
# 8: code shapes (SHAPES): VIGetRetraceCount is "lwz r3,d(r13); blr" and the getter of the count
# the retrace interrupt adds 1 to, PADControlMotor shifts the channel bit by its first argument
# (Melee's and Rogue Leader's places differ from the newer SDKs' the references have)
# 9: OSFatal's shape (stops_the_machine): the one function that blanks the screen and stops
# the sound as it does (Xenoblade Chronicles got a Shift-JIS font converter by position)
# 10: the SDK masters made from hub games, which vote only for games of their own SDK build,
# where their position decides (SAME_BUILD_EV); anchors are no conflict for other evidence
# 11: WPADGetRadioSensitivity's shape (returns_a_channel_byte); a Wii game's PAD library only when
# one of its functions is recognised by its code (recognised); the analysis' version 5
# (runtime/cpu/game_build.cpp kSdkFinderVersion is the same number: the hub offers to build an
# experimental game again when its recipe is older; raise both together)
VERSION = 11

ADDR_IMM_OPS = {14, 15, 24, 25} | set(range(32, 56))   # addi addis ori oris, loads/stores
POSITION_REACH = 12   # how many functions away a neighbour may be


def norm(w):
    """Instruction word with what differs between games masked out: branch displacements
    and every address immediate (also r2/r13 small-data offsets: each game lays them out
    differently)."""
    op = w >> 26
    if op == 18:                      # b, bl
        return w & 0xFC000003
    if op == 16:                      # bc
        return w & 0xFFFF0003
    if op in ADDR_IMM_OPS and ((w >> 16) & 31) != 1:   # keep stack offsets
        return w & 0xFFFF0000
    return w


def base_name(sig):
    """'VISetBlack \tvi.a vi.o' (newer databases add the library) -> 'VISetBlack'."""
    return sig.split()[0] if sig else None


def code_hash(words):
    """16 hex digits of the SHA-1 of a function's normalized instructions (norm): the same in
    every game with the same code, and nothing of the code itself."""
    return hashlib.sha1(struct.pack(f'>{len(words)}I', *(norm(w) for w in words))).hexdigest()[:16]


class Game:
    """One main.dol with its function list: lookups by name, by code and by position."""

    def __init__(self, label, dol_path, funcs_path):
        self.label = label
        self.dol = Dol(dol_path)
        with open(dol_path, 'rb') as f:
            self.build = build_of_dol(f.read())   # its SDK build ('OS <date> ...'), or None
        self.funcs = sorted(json.load(open(funcs_path)), key=lambda f: f['start'])
        self.index = {f['start']: i for i, f in enumerate(self.funcs)}
        self.by_sig = {}
        for f in self.funcs:
            n = base_name(f.get('sig')) or f.get('name')
            if n:
                self.by_sig.setdefault(n, []).append(f['start'])
        self._words = {}
        self._keys = {}
        prints = blood_library.prints(self.dol, self.funcs)   # (the same hashes, much faster; None: key() makes them)
        if prints is not None:
            self._keys = {f['start']: k for f, k in zip(self.funcs, prints[0]) if k is not None}
            if blood_run.checking() and any(k != code_hash(self.words(a)) for a, k in self._keys.items()):
                sys.exit('tools/sdk_find.py: Blood and Python give a function different hashes (RECOMP_BLOOD=check)')
        self.by_key = {}
        for f in self.funcs:
            self.by_key.setdefault(self.key(f['start']), []).append(f['start'])
        self.r13 = self._find_r13()
        self._self_named = None

    def self_named(self):
        """{name: [function starts]} of the functions that load a string starting with a C name
        and "(" (lis/addi of one address in their first 24 instructions): older SDKs' WPAD
        functions print their own name ("WPADSetConnectCallback()\n", Twilight Princess)."""
        if self._self_named is None:
            import re
            self._self_named = {}
            for f in self.funcs:
                hi = {}
                for a in range(f['start'], min(f['end'], f['start'] + 96), 4):
                    w = self.dol.read32(a)
                    if w is None:
                        break
                    op, rd, ra, imm = w >> 26, (w >> 21) & 31, (w >> 16) & 31, w & 0xFFFF
                    if op == 15 and ra == 0:   # lis rd, hi
                        hi[rd] = imm << 16
                    elif op == 14 and ra in hi:   # addi rd, ra, lo
                        addr = (hi[ra] + (imm - 0x10000 if imm & 0x8000 else imm)) & 0xFFFFFFFF
                        sec = self.dol.section_at(addr)
                        if sec is None or sec.kind != 'data':
                            continue
                        text = sec.data[addr - sec.addr:addr - sec.addr + 64].split(b'\0')[0]
                        m = re.match(rb'([A-Za-z_][A-Za-z0-9_]*)\(', text)
                        if m:
                            self._self_named.setdefault(m.group(1).decode(), []).append(f['start'])
        return self._self_named

    def words(self, start):
        if start not in self._words:
            self._words[start] = self._read_words(self.funcs[self.index[start]])
        return self._words[start]

    def _read_words(self, f):
        # (in one go; a function that runs out of its section word by word, None for what isn't there)
        whole = self.dol.words_at(f['start'], (f['end'] - f['start'] + 3) // 4)
        return list(whole) if whole is not None else [self.dol.read32(a) for a in range(f['start'], f['end'], 4)]

    def key(self, start):
        """The function's code with what differs between games masked out (norm), as a hash:
        equal for the same code in two games (the reference pack keeps only these hashes)."""
        k = self._keys.get(start)
        if k is None:
            k = self._keys[start] = code_hash(self.words(start))
        return k

    def size(self, start):
        f = self.funcs[self.index[start]]
        return f['end'] - f['start']

    def calls(self, start):
        """The targets of the function's bl instructions."""
        out = set()
        for i, w in enumerate(self.words(start)):
            if w >> 26 == 18 and w & 1:   # bl (b with link)
                li = w & 0x03FFFFFC
                if li & 0x02000000:
                    li -= 0x04000000
                out.add((li if w & 2 else start + 4 * i + li) & 0xFFFFFFFF)
        return out

    # what the matching asks of a reference: this game itself, or its entry in the reference
    # pack (PackRef, the same questions answered from tools/data/sdk_refs.json)
    @property
    def count(self):
        return len(self.funcs)

    def pos(self, start):
        """Index of the function starting there, or None."""
        return self.index.get(start)

    def start_at(self, i):
        return self.funcs[i]['start']

    def func_name(self, start):
        f = self.funcs[self.index[start]]
        return base_name(f.get('sig')) or f.get('name')

    def sig_count(self, name):
        return len(self.by_sig.get(name, ()))

    def key_count(self, key):
        return len(self.by_key.get(key, ()))

    def readers(self, off):
        """[(function start, [instruction indexes])]: the functions that read r13+off."""
        out = []
        for f in self.funcs:
            ws = self.words(f['start'])
            hits = [i for i, w in enumerate(ws)
                    if (w >> 26) in ADDR_IMM_OPS and (w >> 16) & 31 == 13
                    and struct.unpack('>h', struct.pack('>H', w & 0xFFFF))[0] == off]
            if hits:
                out.append((f['start'], hits))
        return out

    def _find_r13(self):
        """r13 (small data base) as __init_registers sets it: lis r13,hi then ori/addi r13,r13,lo."""
        for s in self.dol.text:
            ws = self.dol.words(s)
            for i, w in enumerate(ws[:-4]):
                if w >> 26 == 15 and (w >> 21) & 31 == 13 and (w >> 16) & 31 == 0:   # lis r13,hi
                    for w2 in ws[i + 1:i + 4]:
                        op = w2 >> 26
                        if (w2 >> 21) & 31 == 13 and (w2 >> 16) & 31 == 13 and op in (24, 14):
                            lo = w2 & 0xFFFF
                            hi = (w & 0xFFFF) << 16
                            return (hi | lo) if op == 24 else (hi + (lo - 0x10000 if lo & 0x8000 else lo)) & 0xFFFFFFFF
        return None


PACK = os.path.join(TOOLS, 'data', 'sdk_refs.json')   # the reference pack (tools/ref_pack.py)


def pack_entry(ref, addrs):
    """What the matching needs of one reference game, without its code (tools/ref_pack.py
    writes these to the pack): for each SDK function its recipe names, it and the functions
    up to POSITION_REACH away with their place in the function list, size, signature name and
    code hash (code_hash); the functions reading the exception table with the instructions
    that read it; r13; how often each kept name and hash occurs in the whole game."""
    keep = set()
    for name, (kind, addr) in addrs.items():
        i = ref.pos(addr) if kind == 'func' else None
        if i is not None and (name.startswith(SDK_PREFIXES)):
            keep.update(range(max(0, i - POSITION_REACH), min(ref.count, i + POSITION_REACH + 1)))
    readers = []
    if 'OSExceptionTable' in addrs and ref.r13 is not None:
        off = addrs['OSExceptionTable'][1] - ref.r13
        if -0x8000 <= off < 0x8000:
            readers = ref.readers(off)
            keep.update(ref.pos(s) for s, _ in readers)
    funcs = {}
    for i in sorted(keep):
        s = ref.start_at(i)
        funcs[f'{s:08X}'] = [i, ref.size(s), ref.func_name(s) or '', ref.key(s)]
    names = {f[2] for f in funcs.values() if f[2]}
    keys = {f[3] for f in funcs.values()}
    return {
        'count': ref.count,
        'r13': ref.r13,
        'funcs': funcs,
        'sig_counts': {n: ref.sig_count(n) for n in sorted(names)},
        'key_counts': {k: ref.key_count(k) for k in sorted(keys)},
        'readers': {'off': addrs['OSExceptionTable'][1] - ref.r13 if readers else None,
                    'funcs': [[f'{s:08X}', hits] for s, hits in readers]},
        # (the SDK names only: what sdk_names reads)
        'addrs': {n: [k, f'{a:08X}'] for n, (k, a) in addrs.items()
                  if (k == 'func' and n.startswith(SDK_PREFIXES)) or n == 'OSExceptionTable'},
    }


class PackRef:
    """A reference game from the reference pack: answers what sdk_find asks of a reference
    (count, pos, start_at, func_name, sig_count, key, key_count, size, r13, readers) from the
    pack's entry, so players without that game installed still match against it."""

    def __init__(self, label, entry):
        self.label = label
        self.count = entry['count']
        self.r13 = entry['r13']
        self._funcs = {int(s, 16): f for s, f in entry['funcs'].items()}
        self._at = {f[0]: s for s, f in self._funcs.items()}
        self._sig = entry['sig_counts']
        self._key = entry['key_counts']
        self._readers = entry['readers']

    def pos(self, start):
        f = self._funcs.get(start)
        return f[0] if f else None

    def start_at(self, i):
        return self._at.get(i)

    def func_name(self, start):
        return self._funcs[start][2] or None

    def sig_count(self, name):
        return self._sig.get(name, 0)

    def key(self, start):
        f = self._funcs.get(start)
        return f[3] if f else None

    def key_count(self, key):
        return self._key.get(key, 0)

    def size(self, start):
        return self._funcs[start][1]

    def readers(self, off):
        if off != self._readers['off']:
            return []
        return [(int(s, 16), hits) for s, hits in self._readers['funcs']]


def pack_addrs(entry):
    """The reference's {name: (kind, address)} from its pack entry."""
    return {n: (k, int(a, 16)) for n, (k, a) in entry['addrs'].items()}


def load_pack():
    """{game: entry} of the reference pack, or {} without one."""
    try:
        with open(PACK, encoding='utf-8') as f:
            return json.load(f)['games']
    except (OSError, ValueError, KeyError):
        return {}


MASTERS = os.path.join(ROOT, 'recipes', 'sdk_masters')   # one file per SDK build


def load_masters():
    """The SDK masters, recipes/sdk_masters/*.txt, sorted by the game that stands for each:
    [{'label', 'game_id', 'folder', 'console', 'build', 'path', 'addrs': {name: (kind, address)}}].

    The SDK functions the runtime replaces are the same code in every game linked with the
    same SDK build; only their addresses differ. So the references for finding them are one
    game per SDK build (its "@build" line: the OS library's build string), with that game's
    SDK addresses written down in its master file ("@from <label> <game ID> <hub folder>"),
    not in its recipe: a recipe keeps only what is its own (tools/recipe_guard.py)."""
    out = []
    if not os.path.isdir(MASTERS):
        return out
    for fn in sorted(os.listdir(MASTERS)):
        if not fn.endswith('.txt'):
            continue
        m = {'path': os.path.join(MASTERS, fn), 'addrs': {}, 'build': '', 'console': 'wii'}
        for ln in open(m['path'], encoding='utf-8'):
            p = ln.split('#', 1)[0].split()
            if not p:
                continue
            if p[0] == '@from':      # @from <label> <game ID> <hub folder>
                m['label'], m['game_id'], m['folder'] = p[1], p[2], p[3]
            elif p[0] == '@console':
                m['console'] = p[1]
            elif p[0] == '@build':
                m['build'] = ' '.join(p[1:])
            elif len(p) >= 3 and not p[2].startswith('?'):
                m['addrs'][p[0]] = (p[1], int(p[2], 16))
        if 'label' not in m:
            sys.exit(f'{fn}: no "@from <label> <game ID> <hub folder>" line')
        out.append(m)
    return sorted(out, key=lambda m: m['label'])


def references_stamp():
    """A short hash of what the references are made of (the masters and the reference pack):
    part of the keys of the results tools/game_addrs.py saves (out/<id>/sdk_fill.json,
    sdk_addrs.json), so a changed master or pack finds again instead of reusing old answers."""
    h = hashlib.sha1()
    for path in [m['path'] for m in load_masters()] + [PACK]:
        if os.path.exists(path):
            h.update(open(path, 'rb').read())
    return h.hexdigest()[:12]


def reference_files(gid, folder_name):
    """(main.dol, functions.json) of a game's reference release analysed on this PC, or None:
    in the checkout (out/<id>/, game/<id>/), or in the hub where a player built it
    (games/<folder>/build/out/<id>/, games/<folder>/game/<id>/; tools/build_game_code.py
    --work), so a player's own built games are the references for an experimental one."""
    folder = os.path.join(HUB_GAMES, folder_name)
    for out, game in ((os.path.join(ROOT, 'out'), os.path.join(ROOT, 'game')),
                      (os.path.join(folder, 'build', 'out'), os.path.join(folder, 'game'))):
        fj = os.path.join(out, gid, 'functions.json')
        for dol in (os.path.join(out, gid, 'staging', 'main.dol'), os.path.join(game, gid, 'sys', 'main.dol')):
            if os.path.exists(dol) and os.path.exists(fj):
                return dol, fj
    return None


def recipe_addrs(d):
    """A recipe's game_addrs.txt as {name: (kind, address)} (the ones written down)."""
    addrs = {}
    for ln in open(os.path.join(d, 'game_addrs.txt'), encoding='utf-8'):
        p = ln.split('#', 1)[0].split()
        if len(p) >= 3 and not p[2].startswith('?'):
            addrs[p[0]] = (p[1], int(p[2], 16))
    return addrs


def load_references(exclude=(), pack=True, local=True):
    """The reference games, one per SDK build (load_masters): [(label, Game or PackRef,
    {name: (kind, address)})], the addresses from the master file. A master of one of the
    checkout's recipes whose release is analysed here (local) is read from its main.dol
    (masters made from hub games always from the pack); the others come from the
    reference pack (pack, tools/data/sdk_refs.json), so a player needs none of them installed.
    exclude: labels left out (to test the search on a master's own game, as for a new one)."""
    refs = []
    entries = load_pack() if pack else {}
    # (read from main.dol only for masters of the checkout's own recipes, as before the masters
    # from hub games: reading a game hashes all its functions, and a hub with every master's
    # game built would read 35 for each search; the pack answers the same, ref_pack.py --check)
    for m in load_masters():
        label = m['label']
        if label in exclude:
            continue
        checkout = os.path.exists(os.path.join(ROOT, 'recipes', m['console'], label, 'recipe.json'))
        found = reference_files(m['game_id'], m['folder']) if local and checkout else None
        if found:
            refs.append((label, tag_ref(Game(label, *found), m), m['addrs']))
        elif label in entries:
            refs.append((label, tag_ref(PackRef(label, entries[label]), m), pack_addrs(entries[label])))
    return refs


def sdk_names(refs):
    """The SDK names the references list, in the order of their master files."""
    seen = []
    for _, _, addrs in refs:
        for n, (kind, _) in addrs.items():
            if n in seen:
                continue
            if (kind == 'func' and n.startswith(SDK_PREFIXES)) or n == 'OSExceptionTable':
                seen.append(n)
    return seen


def anchor(ref, tgt, start, known=None):
    """The new game's counterpart of one of a reference's functions when it is certain: the
    same signature name (one function), the same code (one function), or an SDK name already
    found for sure (known: {reference address: new game's address}); else None."""
    if known and start in known:
        return known[start]
    n = ref.func_name(start)
    if n and len(tgt.by_sig.get(n, ())) == 1 and ref.sig_count(n) == 1:
        return tgt.by_sig[n][0]
    k = ref.key(start)
    hits = tgt.by_key.get(k, ()) if k else ()
    if len(hits) == 1 and ref.key_count(k) == 1:
        return hits[0]
    return None


def find_func(name, tgt, refs, known=None):
    """Votes for one function: {address: [evidence]}; strong evidence starts with '+'.
    known: {game: {reference address: new game's address}} of names already found for sure,
    which serve as neighbours too (the second pass)."""
    votes = {}

    def vote(a, why):
        votes.setdefault(a, []).append(why)

    # the function prints its own name (an older SDK's WPAD): as sure as a signature
    named = tgt.self_named().get(name, []) if hasattr(tgt, 'self_named') else []
    if len(named) == 1:
        vote(named[0], NAMES_ITSELF_EV)
    sig = tgt.by_sig.get(name, ())
    for a in sig:
        # functions with the same code all get the same name from the database (the three
        # WPADSet*Callback): then the name alone doesn't say which one it is
        vote(a, '+signature' if len(sig) == 1 else f'signature shared by {len(sig)} functions')
    ref_sizes = []
    for game, ref, addrs in refs:
        if addrs.get(name, ('', 0))[0] != 'func' or ref.pos(addrs[name][1]) is None:
            continue
        ra = addrs[name][1]
        # a master made from a hub game votes only for games of its own SDK build (the note at
        # SAME_BUILD_EV); a position as in a reference of the game's own SDK build is marked so
        # it decides on its own (SAME_BUILD_EV, decide)
        sb = same_build(ref, getattr(tgt, 'build', None))
        if getattr(ref, 'checked', True) is False and not sb:
            continue
        ref_sizes.append(ref.size(ra))
        same = tgt.by_key.get(ref.key(ra), [])
        if len(same) == 1:
            vote(same[0], f'+same code as {game}')

        def pv(a, why, sb=sb):
            vote(a, why + (SAME_BUILD_EV if sb and why.startswith('+') else ''))
        # position: neighbours both games have, on each side
        i = ref.pos(ra)
        sides = {}
        for d in range(1, POSITION_REACH + 1):
            for sign in (-1, 1):
                j = i + sign * d
                if not 0 <= j < ref.count or sign in sides:
                    continue
                rs = ref.start_at(j)
                if rs is None:   # (a pack keeps only the functions near the SDK names)
                    continue
                kg = (known or {}).get(game)
                t = anchor(ref, tgt, rs, kg)
                if t is None:
                    continue
                k = tgt.index[t] - sign * d
                if 0 <= k < len(tgt.funcs):
                    # an SDK name found for sure is a better neighbour than any other
                    # function (same library, laid out the same): it counts as half as far
                    sides[sign] = (tgt.funcs[k]['start'], d / 2 if kg and rs in kg else d)
        near = {}
        for a, d in sides.values():   # each candidate with the distance of its nearest neighbour
            near[a] = min(d, near.get(a, d))
        sides = {sign: a for sign, (a, _) in sides.items()}
        cands = set(sides.values())
        agree = len(cands) == 1
        # a hint (position only, other code) can't be a tiny function (under 16 instructions)
        # standing for one at least three times its size. Without this an older SDK, where
        # another function sits in that place, got it named: Hot Wheels Velocity X's 0x1C-byte
        # OSSetErrorHandler and Beyond Good & Evil's 8-byte stub were both called OSFatal
        # (0x204 bytes in the references) by four references' hints, and the runtime's
        # OSFatal stopped the games at boot. Sizes otherwise vary a lot between SDK versions
        # (WPADInit: 0x254 bytes in Super Paper Mario, 0x54 in Brawl, 0x70 in Black Knight),
        # so a larger difference alone doesn't rule a function out.
        plausible = lambda a: tgt.size(a) >= 0x40 or 3 * tgt.size(a) >= ref.size(ra)
        for a in cands:
            similar = abs(tgt.size(a) - ref.size(ra)) <= ref.size(ra) // 2
            if not agree:
                # the neighbours before and after point to different functions (a function
                # more or less in between). The candidate from a clearly nearer neighbour is
                # it, if its code is the same or its size similar; with neighbours equally far,
                # the one with the same code or clearly the closest size. Otherwise a hint.
                others = [b for b in cands if b != a]
                diff = lambda b: abs(tgt.size(b) - ref.size(ra))
                nearest = all(2 * near[a] <= near[b] for b in others)
                farther = any(2 * near[b] <= near[a] for b in others)
                if nearest and (a in same or diff(a) <= ref.size(ra) // 2):
                    pv(a, f'+position next to the nearer neighbour as in {game}')
                elif not nearest and not farther and a in same and not any(b in same for b in others):
                    pv(a, f'+position and same code as {game}')
                elif not nearest and not farther and diff(a) <= ref.size(ra) // 4 and all(diff(a) < diff(b) for b in others):
                    pv(a, f'+position and size as in {game}')
                elif plausible(a):
                    pv(a, f'position next to a neighbour as in {game} (check)')
            elif a in same:
                pv(a, f'+position and same code as {game}')
            elif len(sides) == 2 and similar:
                # between two neighbours and about the same size (another SDK version)
                pv(a, f'+position between neighbours as in {game}')
            elif plausible(a):
                # one side only, other code: a hint
                pv(a, f'position next to a neighbour as in {game} (check)')
    # A signature on a function under a quarter the size of every reference's is only a hint:
    # the database matched a few instructions of something else. Sonic Colors' "WPADDisconnect"
    # by signature is 0x20 bytes starting in another function's epilogue, while Black Knight's
    # code (0xC0 bytes) is at 803A1330; the two disagreed, neither went in, and the game's own
    # WPADDisconnect crashed it at boot.
    for a in sig:
        if ref_sizes and '+signature' in votes.get(a, ()) and 4 * tgt.size(a) < min(ref_sizes):
            votes[a] = [('signature on a much smaller function (check)' if e == '+signature' else e) for e in votes[a]]
    # a function the signature database names as another function, and as the only one with
    # that name, isn't this one, whatever its place says (4x4 Evolution 2 has no OSInitContext
    # where other games have it: its neighbours there are named OSClearContext and
    # OSDumpContext). A name several functions share says less (same code, other names).
    for a in list(votes):
        other = base_name(tgt.funcs[tgt.index[a]].get('sig')) if a in tgt.index else None
        if other and other != name and len(tgt.by_sig.get(other, ())) == 1 \
                and not any('same code' in e for e in votes[a]):
            del votes[a]
    # the function's own shape (SHAPES): a candidate without it is another function
    shape = SHAPES.get(name)
    if shape:
        for a in list(votes):
            if a in tgt.index and not shape(tgt, a):
                del votes[a]
    if name == 'VIGetRetraceCount':
        counted = counted_offsets(tgt)
        getters = [f['start'] for f in tgt.funcs if retrace_getter_off(tgt, f['start']) in counted]
        if len(getters) == 1:
            vote(getters[0], RETRACE_EV)
    if name == 'OSFatal':
        fatal = [f['start'] for f in tgt.funcs if stops_the_machine(tgt, f['start'])]
        if len(fatal) == 1:
            vote(fatal[0], FATAL_EV)
    # a newer SDK's function can print its name from a helper it calls (Brawl's WPADInit at
    # 80218D00 calls the 80218AF0 that prints "WPADInit()\n"): when another candidate calls
    # the function that names itself, that one only does part of the work, so the vote goes
    for a in [a for a, ev in votes.items() if NAMES_ITSELF_EV in ev]:
        if any(b != a and b in tgt.index and a in tgt.calls(b) for b in votes):
            votes[a] = [e for e in votes[a] if e != NAMES_ITSELF_EV]
            if not votes[a]:
                del votes[a]
    return votes


def find_exception_table(tgt, refs):
    """OSExceptionTable: the r13 offset the known games' code reads it at, in the new game's
    copy of that code."""
    votes = {}
    if tgt.r13 is None:
        return votes
    for game, ref, addrs in refs:
        if 'OSExceptionTable' not in addrs or ref.r13 is None:
            continue
        # (a master made from a hub game: only for games of its own SDK build, as in find_func)
        if getattr(ref, 'checked', True) is False and not same_build(ref, getattr(tgt, 'build', None)):
            continue
        off = addrs['OSExceptionTable'][1] - ref.r13
        if not -0x8000 <= off < 0x8000:
            continue
        for start, hits in ref.readers(off):
            t = anchor(ref, tgt, start)
            if t is None:
                continue
            tw = tgt.words(t)
            for i in hits:
                if i < len(tw) and (tw[i] >> 16) & 31 == 13:
                    d = struct.unpack('>h', struct.pack('>H', tw[i] & 0xFFFF))[0]
                    a = (tgt.r13 + d) & 0xFFFFFFFF
                    votes.setdefault(a, []).append(f'+read by the same code as {game} (r13 {d:+d})')
    return votes


KPAD_READ_EV = '+calls WPADProbe at or before KPAD\'s WPADSetSamplingCallback caller'
# WPADGetStatus is a one-instruction stub (a branch to the stack's own function), and the WPAD
# code has more stubs just like it: Super Mario Galaxy 2's two at 805EA170 and 805EA180 are the
# "same code" as the references', so the finder took the wrong one and SMG2's KPAD read never
# saw WPAD ready (KPADReadCore gave no samples: its title ignored A and B). KPAD's read calls
# WPADGetStatus and compares the answer with 3 (WPAD_STATE_SETUP) right after.
KPAD_STATUS_EV = '+what KPADReadCore calls and compares with 3 (WPAD_STATE_SETUP)'


def find_wpad_status(tgt, kpad):
    """WPADGetStatus from KPADReadCore: the target of its first bl that is followed by
    cmpwi r3,3 (within the next two instructions). None if there is no such call."""
    ws = tgt.words(kpad)
    for i, w in enumerate(ws):
        if w >> 26 != 18 or not w & 1 or w & 2:   # a relative bl
            continue
        for nxt in ws[i + 1:i + 3]:
            if nxt == 0x2C030003:   # cmpwi cr0,r3,3
                li = w & 0x03FFFFFC
                if li & 0x02000000:
                    li -= 0x04000000
                return (kpad + 4 * i + li) & 0xFFFFFFFF
    return None


def find_kpad_read(tgt, probe, sampling):
    """KPADReadCore from what it calls: KPAD's read is the last function that calls WPADProbe
    at or before the first function that calls WPADSetSamplingCallback (KPAD's reset). In the
    2007 KPAD (Brawl, Super Paper Mario, Zero Gravity) KPADRead calls both itself; in the 2009
    one (Black Knight, Kirby's Epic Yarn) KPADReadEx comes a few functions before KPADReset.
    Kirby's KPAD matches no reference's code, and the position hint named
    SCGetWpadSpeakerVolume, so the game never got its remotes (WPAD_Pump runs in the
    KPADReadCore override). None if either isn't called or they are more than POSITION_REACH
    functions apart (another library's caller)."""
    probers, setters = [], []
    for f in tgt.funcs:
        c = tgt.calls(f['start'])
        if probe in c:
            probers.append(f['start'])
        if sampling in c:
            setters.append(f['start'])
    if not probers or not setters:
        return None
    first = min(setters)
    before = [a for a in probers if a <= first and tgt.index[first] - tgt.index[a] <= POSITION_REACH]
    return max(before) if before else None


# the function loads a string that starts with its own name (Game.self_named): it outweighs
# every other kind of evidence (Twilight Princess: three references' "same code" pointed at the
# setter of another callback, whose field offsets other SDK versions use for this one)
NAMES_ITSELF_EV = '+names itself'


def evidence_score(e):
    """What one piece of evidence counts in decide: a unique signature 5, other strong evidence
    3, a hint 1; a position as in a reference of the game's own SDK build SAME_BUILD_SCORE."""
    # what a function calls (KPAD_READ_EV) and WPADControlLed's place (BETWEEN_MOTOR_EV) are as
    # sure as a signature; KPAD_STATUS_EV outweighs "same code" (a one-branch stub's code is
    # the same as every other stub's)
    if e.startswith('+') and e.endswith(SAME_BUILD_EV):
        return SAME_BUILD_SCORE
    return ((50 if e in (NAMES_ITSELF_EV, KPAD_STATUS_EV) else 5 if e in ('+signature', KPAD_READ_EV, BETWEEN_MOTOR_EV, RETRACE_EV, FATAL_EV) else 3)
            if e.startswith('+') else 1)


def decide(votes):
    """(address, evidence, conflict) of the best-supported address, or (None, [], False).
    Scores: evidence_score. conflict: another address has strong evidence too and at least half
    the winner's score."""
    if not votes:
        return None, [], False
    score = {a: sum(evidence_score(e) for e in ev) for a, ev in votes.items()}
    best = max(votes, key=lambda a: (score[a], -a))
    # an anchor (the function names itself; what KPADReadCore calls and compares with 3)
    # outweighs every other kind of evidence: another address without one is no conflict for
    # it (a same-build position elsewhere made Super Mario Galaxy 2's WPADGetStatus one)
    anchors = (NAMES_ITSELF_EV, KPAD_STATUS_EV)
    anchored = lambda v: any(e in anchors for e in v)
    conflict = any(a != best and any(e.startswith('+') for e in v) and 2 * score[a] >= score[best]
                   and (anchored(v) or not anchored(votes[best]))
                   for a, v in votes.items())
    return best, votes[best], conflict


def summarize(ev):
    """Short evidence text for game_addrs.txt: 'signature; same code as A, B; position as in C;
    hint from D (check)'."""
    if not ev:
        return ''
    game = lambda e: e.rsplit(' as ', 1)[1].replace('in ', '', 1).split(' ')[0]
    parts = []
    if NAMES_ITSELF_EV in ev:
        parts.append('prints its own name')
    if AFTER_AUTO_EV in ev:
        parts.append(AFTER_AUTO_EV[1:])
    if BETWEEN_MOTOR_EV in ev:
        parts.append(BETWEEN_MOTOR_EV[1:])
    if RETRACE_EV in ev:
        parts.append(RETRACE_EV[1:])
    if FATAL_EV in ev:
        parts.append(FATAL_EV[1:])
    if '+signature' in ev:
        parts.append('signature')
    if KPAD_READ_EV in ev:
        parts.append('calls WPADProbe, before KPAD\'s WPADSetSamplingCallback caller')
    if KPAD_STATUS_EV in ev:
        parts.append('KPADReadCore calls it and compares with 3')
    shared = [e for e in ev if e.startswith('signature shared')]
    if shared:
        parts.append(shared[0])
    build = sorted({game(e) for e in ev if e.startswith('+') and e.endswith(SAME_BUILD_EV)})
    if build:
        parts.append('position as in the same SDK build\'s ' + ', '.join(build))
    same = sorted({game(e) for e in ev if e.startswith('+') and 'same code' in e and 'read by' not in e})
    pos = sorted({game(e) for e in ev if e.startswith('+') and 'position' in e and 'same code' not in e})
    hint = sorted({game(e) for e in ev if not e.startswith('+') and ' as in ' in e})
    exc = [e.lstrip('+') for e in ev if 'read by' in e]
    if same:
        parts.append('same code as ' + ', '.join(same))
    if pos:
        parts.append('position as in ' + ', '.join(pos))
    if hint:
        parts.append('position hint from ' + ', '.join(hint))
    if exc:
        games = sorted({e.split(' as ')[1].split(' ')[0] for e in exc})
        parts.append(f'read by the same code as {", ".join(games)} ({exc[0].rsplit("(", 1)[1]}')
    return '; '.join(parts)


def is_sure(name, addr, votes, required):
    """Whether a result can go in without a person looking at it: a unique signature or the
    same code; a position confirmed by two references (or by one, for a name the runtime
    needs); or hints of two references that all point to it and nowhere else."""
    if addr is None:
        return False
    ev = votes[addr]
    # (a position as in a reference of the game's own SDK build: the same library laid out the same)
    if any(e in ('+signature', KPAD_READ_EV, KPAD_STATUS_EV, NAMES_ITSELF_EV, AFTER_AUTO_EV, BETWEEN_MOTOR_EV, RETRACE_EV, FATAL_EV) or 'same code' in e
           or e.endswith(SAME_BUILD_EV) for e in ev if e.startswith('+')):
        return True
    games = lambda es: {e.rsplit(' as in ', 1)[1].split(' ')[0] for e in es if ' as in ' in e}
    strong_pos = games(e for e in ev if e.startswith('+'))
    if len(strong_pos) >= 2 or (strong_pos and name in required):
        return True
    hints = games(e for e in ev if not e.startswith('+'))
    elsewhere = any(' as in ' in e for a, v in votes.items() if a != addr for e in v)
    return len(hints | strong_pos) >= 2 and not elsewhere


def one_name_per_function(rows, dec=decide):
    """Two names on one function can't both be right (the runtime would replace it with two
    different things: Twilight Princess got WPADSetConnectCallback and WPADGetDataFormat on one).
    The name with a unique signature or its own name printed there keeps it; each other one
    takes its next best place, or none. Without such an owner every name there is marked as a
    disagreement (then written only if the runtime requires it). rows: {name: ((address,
    evidence, conflict), votes)}, changed in place."""
    for _ in range(4):   # (a name that moved may land on another taken function)
        by_addr = {}
        for name, ((addr, _, _), _) in rows.items():
            if addr is not None and name != 'OSExceptionTable':
                by_addr.setdefault(addr, []).append(name)
        clashes = {a: ns for a, ns in by_addr.items() if len(ns) > 1}
        moved = False
        for addr, names in clashes.items():
            owners = [n for n in names if {'+signature', NAMES_ITSELF_EV} & set(rows[n][1].get(addr, []))]
            for n in names:
                (a, ev, conflict), votes = rows[n]
                if len(owners) == 1 and n == owners[0]:
                    continue
                if len(owners) == 1:
                    rest = {x: v for x, v in votes.items() if x != addr}
                    rows[n] = (dec(rest), rest)
                    moved = True
                elif not conflict:
                    rows[n] = ((a, ev, True), votes)
        if not moved:
            return


def recognised(rows, group):
    """Whether any of a library's functions (names starting with group) was found by what it is, its
    signature, the same code or its own name, and not only by where it is. A Wii game may not
    link the GameCube pad library at all, and places alone vouch for each other: Super Mario
    Galaxy's three WPAD helpers of about the right sizes became PADRecalibrate, PADInit and
    PADRead (the middle one is WPADiCheckContInputs)."""
    return any(e in ('+signature', NAMES_ITSELF_EV) or e.startswith('+') and 'same code' in e
               for name, ((addr, _, _), votes) in rows.items() if name.startswith(group) for e in votes.get(addr, ()))


def find_all(tgt, refs, console, with_strength=False):
    """[(name, kind, address or None, how, active)] for every SDK name the references list.

    Two passes: the second also uses the names the first found for sure as neighbours (Super
    Paper Mario's WPADInit is five functions before WPADGetStatus, which only the first pass
    finds). Groups the game doesn't link are left out: PAD without PADRead, WPAD/KPAD on a
    GameCube or without any WPAD function. active: the line is written as an address (found
    for sure, or required: the runtime can't do without it, so even a "check" result goes in
    to be confirmed); else it is written as a comment to look at. with_strength: each tuple also
    ends with strong, whether its address has evidence of its own (a signature, the same code, a
    position as in a reference, an anchor), not only position hints that agree: what the build's
    own fill of a written-down recipe takes (tools/game_addrs.py finder_fill; Super Paper Mario's
    "OSPanic" of three agreeing hints returns where OSPanic never does)."""
    # (plus the names found without references: the old SDK's, WPADControlLed by its place)
    names = sdk_names(refs) + [n for n in OLD_SDK_NAMES + ('WPADControlLed',) if n not in sdk_names(refs)]
    known = {}
    rows = {}
    dec = decide
    for pass_no in (1, 2):
        for name in names:
            if name == 'OSExceptionTable':
                votes = find_exception_table(tgt, refs)
            else:
                votes = find_func(name, tgt, refs, known if pass_no == 2 else None)
            rows[name] = (dec(votes), votes)
        # names found for sure become neighbours for the second pass
        for name, ((addr, ev, conflict), _) in rows.items():
            if addr is None or conflict or not any(e.startswith('+') for e in ev) or name == 'OSExceptionTable':
                continue
            for game, _, addrs in refs:
                if addrs.get(name, ('', None))[0] == 'func':
                    known.setdefault(game, {})[addrs[name][1]] = addr
    # WPADGetLatestIndexInBuf: the function after WPADSetAutoSamplingBuf, when it is small (it
    # reads one field of the channel's control block; 0x58 bytes in Twilight Princess)
    auto = rows.get('WPADSetAutoSamplingBuf', ((None, [], False), {}))[0]
    if auto[0] is not None and NAMES_ITSELF_EV in auto[1] and 'WPADGetLatestIndexInBuf' in rows:
        i = tgt.index.get(auto[0])
        if i is not None and i + 1 < len(tgt.funcs) and tgt.size(tgt.funcs[i + 1]['start']) <= 0x80:
            votes = {tgt.funcs[i + 1]['start']: [AFTER_AUTO_EV]}
            rows['WPADGetLatestIndexInBuf'] = (dec(votes), votes)
    one_name_per_function(rows, dec)
    found = lambda n: n in rows and rows[n][0][0] is not None
    sure = lambda n: found(n) and is_sure(n, rows[n][0][0], rows[n][1], ())
    # WPADControlLed: the one function between WPADIsMotorEnabled (found for sure) and
    # WPADSaveConfig (its signature, on one function only), when there is exactly one
    if 'WPADControlLed' in rows and sure('WPADIsMotorEnabled') and not rows['WPADIsMotorEnabled'][0][2]:
        saves = tgt.by_sig.get('WPADSaveConfig', [])
        i = tgt.index.get(rows['WPADIsMotorEnabled'][0][0])
        if len(saves) == 1 and i is not None and i + 2 < len(tgt.funcs) and tgt.funcs[i + 2]['start'] == saves[0]:
            led = tgt.funcs[i + 1]['start']
            votes = rows['WPADControlLed'][1]
            votes.setdefault(led, []).append(BETWEEN_MOTOR_EV)
            rows['WPADControlLed'] = (dec(votes), votes)
    # KPADReadCore from what it calls, once the two WPAD functions it is found by are sure
    if 'KPADReadCore' in rows and sure('WPADProbe') and sure('WPADSetSamplingCallback') \
            and not any(c for (_, _, c), _ in [rows['WPADProbe'], rows['WPADSetSamplingCallback']]):
        a = find_kpad_read(tgt, rows['WPADProbe'][0][0], rows['WPADSetSamplingCallback'][0][0])
        if a is not None:
            votes = rows['KPADReadCore'][1]
            votes.setdefault(a, []).append(KPAD_READ_EV)
            rows['KPADReadCore'] = (dec(votes), votes)
    # WPADGetStatus from what KPADReadCore calls (KPAD_STATUS_EV), once KPADReadCore is sure
    if 'WPADGetStatus' in rows and sure('KPADReadCore') and not rows['KPADReadCore'][0][2]:
        a = find_wpad_status(tgt, rows['KPADReadCore'][0][0])
        if a is not None:
            votes = rows['WPADGetStatus'][1]
            votes.setdefault(a, []).append(KPAD_STATUS_EV)
            rows['WPADGetStatus'] = (dec(votes), votes)
    drop = set()
    if not sure('PADRead') or console == 'wii' and not recognised(rows, 'PAD'):
        # Super Paper Mario has the PAD code but doesn't use it
        drop.add('PAD')
    if console != 'wii' or not any(found(n) for n in names if n.startswith('WPAD')):
        drop |= {'WPAD', 'KPAD'}
    required = set(REQUIRED)
    if 'PAD' not in drop:
        # (not PADInit: the runtime's does nothing, so the game's own may as well run, and a
        # guess is worse than none. LEGO Indiana Jones 2's position hint put "PADInit" on its
        # IPC request allocator (800103C8, iosAllocAligned(hid, 64, 32)) next to ISFS: the
        # runtime's PADInit returned 1, every IOS request was made at 0x80000001 over the OS
        # globals, the second of two disc reads overwrote the first, and the DVD layer spun in
        # newContext. Found for sure it still goes in.)
        required |= {'PADRead'}
    if 'WPAD' not in drop:
        required |= {'WPADInit', 'WPADRead', 'KPADReadCore'}
    out = []
    for name in names:
        if any(name.startswith(g) for g in drop):
            continue
        (addr, ev, conflict), votes = rows[name]
        kind = 'data' if name == 'OSExceptionTable' else 'func'
        how = summarize(ev)
        strong = is_sure(name, addr, votes, required)
        others = [a for a in votes if a != addr]
        if conflict:
            how += '; DISAGREEMENT, also ' + ', '.join(f'{a:08X}' for a in others) + ' (check)'
        elif others and not strong:
            how += '; or ' + ', '.join(f'{a:08X}' for a in others)
        if addr is not None and not strong and '(check)' not in how:
            how += ' (check)'
        active = addr is None and name in required or (addr is not None and (strong and not conflict or name in required))
        if with_strength:
            ev_strong = addr is not None and any(e.startswith('+') for e in votes.get(addr, []))
            out.append((name, kind, addr, how, active, ev_strong))
        else:
            out.append((name, kind, addr, how, active))
    return out


def format_rows(rows):
    """game_addrs.txt lines. Found for sure: the address. Required but not found: ????????
    (tools/game_addrs.py stops until it is filled in). Found without certainty (optional) or
    not found (optional): a comment, so nothing unconfirmed is replaced by the runtime."""
    out = []
    for name, kind, addr, how, active in rows:
        if addr is not None and active:
            out.append(f'{name:24} {kind} {addr:08X}   {how}')
        elif active:
            out.append(f'{name:24} {kind} ????????   NOT FOUND: find it by hand (docs/adding-a-game.md)')
        elif addr is not None and '; or ' in how:
            # several candidates (a function more or less between the neighbours): list them
            ev, alts = how.split('; or ', 1)
            alts = alts.replace(' (check)', '')
            out.append(f'# {name:22} {kind} {addr:08X}   possible, not confirmed (optional; one of {addr:08X}, {alts}; '
                       f'uncomment the right one): {ev}')
        elif addr is not None:
            out.append(f'# {name:22} {kind} {addr:08X}   possible, not confirmed (optional; uncomment if right): {how}')
        else:
            out.append(f'# {name:22} {kind} not found (optional: the runtime works without it)')
    return out


def main():
    args = sys.argv[1:]
    if not args or args[0] in ('-h', '--help') or len(args) < 2:
        print(__doc__)
        return
    console = args[args.index('--console') + 1] if '--console' in args else 'wii'
    exclude = []
    if '--exclude' in args:
        exclude = [a for a in args[args.index('--exclude') + 1:] if not a.startswith('--')]
    # --no-pack: only the games analysed here; --pack-only: only the reference pack (to check
    # that the pack finds what the games themselves find)
    refs = load_references(exclude, pack='--no-pack' not in args, local='--pack-only' not in args)
    print('references: ' + (', '.join(f'{g}{" (pack)" if isinstance(r, PackRef) else ""}' for g, r, _ in refs)
                            or 'none'), file=sys.stderr)
    tgt = Game('new', args[0], args[1])
    for line in format_rows(find_all(tgt, refs, console)):
        print(line)


if __name__ == '__main__':
    main()
