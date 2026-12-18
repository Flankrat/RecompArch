# SPDX-License-Identifier: GPL-2.0-or-later
"""Gecko code lists: reading them, sorting each code, and baking the static ones into a DOL.

  python tools/gecko.py CODES [CODES ...] --dol main.dol [--out patched.dol]
      reads Gecko code files, prints what each enabled code becomes (baked / runtime /
      unsupported) and, with --out, writes main.dol with the baked writes applied
  python tools/gecko.py --help

Code files: Dolphin game INI files ([Gecko] section; only the codes named in
[Gecko_Enabled] are used, like Dolphin), plain lists ("$Name" lines followed by
"XXXXXXXX YYYYYYYY" lines; every code is used), and binary .gct files (00D0C0DE header).
Lines starting with '*' are notes and are skipped.

Why codes are sorted: a real Gecko code handler runs EVERY code again on every frame. A
write into the game's code (.text) is the same every frame, so it can be applied once to
main.dol before recompiling: the patched instructions are then recompiled like the rest
("baked"). A write into data, BSS or heap memory cannot: the game overwrites those, so
the handler's every-frame rewrite matters ("runtime"). Conditional codes, codes that use
or change the base address/pointer, and anything inside an if-block also depend on the
game's state, so they are runtime codes too. Inserted assembly (C2, "insert ASM") is
recompiled into the function it hooks ("inserted"): tools/recomp.py puts the code's PowerPC
in place of the hooked instruction, and the code's last word, which the real handler
overwrites with a branch back, becomes a jump to the next instruction. Assembly run every
frame (C0) is not supported yet ("unsupported").

A game option's codes (Code.option set: recipe "options", tools/stage.py) are never baked:
their writes into the code are "switched" (compiled both ways, the option picks the
instruction while playing), their C2 codes are inserted with the option as the switch, and
their data writes stay runtime codes, with main.dol's bytes there kept ("restores") so the
program can put them back when the option is turned off.

The runtime and unsupported codes are listed in the result (tools/stage.py writes them to
out/<id>/staging/staged.json) so they are never silently dropped. The program itself runs
runtime codes every frame from gecko/<game ID>.ini/.txt/.gct next to the exe
(runtime/gecko/gecko_engine.cpp); the same file can hold both kinds, since the program
skips writes into the game's code and this tool bakes them in.

Code types handled (first byte, "po" = pointer variants 0x10 higher):
  00/02/04 8/16/32-bit write (00 and 02 with a repeat count), 06 string write  -> baked when
      static and entirely inside one .text section, else runtime
  08 serial write, 0x 1x po writes                                        -> runtime
  20-2E/30-3E if-conditionals (until E2 endif / E0 terminator)             -> runtime block
  40-4E base address / pointer codes, 60-6E repeat/goto/gosub, 80-8E/A0-AE register codes
                                                                          -> runtime
  C6 branch write                                                         -> baked like 04
  C2 insert assembly, F2 the same when a checksum of main.dol's code there matches
      (into a code module too, where the recipe's "module_addresses" says it is loaded)
      -> inserted when the address is static and in main.dol's code; inside an if-block
         "guarded": compiled with a switch the program's code engine turns on when it runs
         the code with the execution on (so the same code file must be in gecko/ next to
         the program for the if to run)
  C0 execute assembly                                                     -> runtime (the
      list in guest memory, its PowerPC run in the interpreter each frame)
  D2/F4 (insert at the pointer), C2/F2 after a base address change        -> runtime (done
      in memory; the code there runs in the interpreter until the next build checks it)
  CC on/off switch, CE/DE address range ifs, F6 memory search (if)        -> runtime
  D6 branch write through the pointer                                     -> runtime
  E0 full terminator (closes if-blocks, may reset the base address), E2 endif, F0 end of list
Any other type: the line count of such codes is not known, so that code and every code
after it in the same list are reported as unsupported (nothing after it is baked).
"""
import hashlib
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from dol import Dol   # noqa: E402

DEFAULT_BA = 0x80000000          # base address after boot and after every E0 terminator
GCT_MAGIC = b'\x00\xd0\xc0\xde\x00\xd0\xc0\xde'
CAVE_BASE = 0x80001800           # where inserted (C2) assembly is placed (see Result.caves)
CAVE_END = 0x80003000            # the OS's globals start here: the caves must end before it


class Code:
    """One named Gecko code: its 64-bit lines as (high word, low word) pairs."""

    def __init__(self, name, lines, source=''):
        self.name = name
        self.lines = lines
        self.source = source     # file it came from, for reports
        self.placeholder = None  # a line with a value still to fill in ("0000XXXX"), if any
        self.option = None       # index of the game option it belongs to (switched while playing)

    def __repr__(self):
        return f'<Code {self.name!r} {len(self.lines)} lines>'


# ---------------------------------------------------------------- reading code files

def _hex_line(text):
    """(hi, lo) for an 'XXXXXXXX YYYYYYYY' line, or None for anything else. Like Dolphin,
    whatever follows the two words is ignored (Slippi's lists end lines with "#<file>")."""
    parts = text.split()[:2]
    if len(parts) != 2 or any(len(p) != 8 for p in parts):
        return None
    try:
        return int(parts[0], 16), int(parts[1], 16)
    except ValueError:
        return None


def parse_text(text, source=''):
    """Codes from a Dolphin INI or a plain list; only the enabled ones (see module doc)."""
    codes = []                 # every code in a [Gecko] section or plain list, in order
    enabled = None             # names in [Gecko_Enabled]; None: no such section (plain list)
    section = None             # current INI section name, lower case; None before any
    has_sections = False
    cur = None
    for raw in text.splitlines():
        line = raw.strip()
        if not line or line.startswith('*') or line.startswith('#') or line.startswith(';'):
            continue           # notes and comments
        if line.startswith('[') and line.endswith(']'):
            has_sections = True
            section = line[1:-1].strip().lower()
            cur = None
            if section == 'gecko_enabled' and enabled is None:
                enabled = []
            continue
        if has_sections and section == 'gecko_enabled':
            if line.startswith('$'):
                enabled.append(_name_only(line[1:]))
            continue
        if has_sections and section != 'gecko':
            continue           # other INI sections ([OnFrame], [ActionReplay], ...)
        if line.startswith('$'):
            cur = Code(line[1:].strip(), [], source)
            codes.append(cur)
            continue
        hl = _hex_line(line)
        if hl is not None and cur is not None:
            cur.lines.append(hl)
        elif cur is not None and cur.placeholder is None and _placeholder_line(line):
            cur.placeholder = line
    if has_sections:
        # Dolphin uses only the codes named in [Gecko_Enabled], by the name without the
        # "[creator]" after it
        names = set(enabled or [])
        return [c for c in codes if _name_only(c.name) in names]
    return codes


def _name_only(s):
    """'Name [Creator]' -> 'Name' (how Dolphin's [Gecko_Enabled] names a code)."""
    return s.split('[', 1)[0].strip()


def _placeholder_line(text):
    """Two 8-character words of letters and digits that aren't all hex: a code database line
    with a value to fill in, e.g. '04B07BD0 0000XXXX'."""
    parts = text.split()
    return (len(parts) == 2 and all(len(p) == 8 and p.isalnum() for p in parts)
            and _hex_line(text) is None)


def parse_gct(data, source=''):
    """The codes of a binary .gct file, as one code (a .gct has no names)."""
    if not data.startswith(GCT_MAGIC):
        raise ValueError(f'{source or "data"}: not a .gct file (no 00D0C0DE header)')
    lines = []
    for o in range(len(GCT_MAGIC), len(data) - 7, 8):
        hi, lo = struct.unpack_from('>II', data, o)
        if hi == 0xF0000000:
            break              # end of the code list
        lines.append((hi, lo))
    return [Code(os.path.basename(source) or 'gct', lines, source)]


def find_embedded(dol_bytes):
    """A code list built into a modded disc's main.dol (Gecko-patched ISOs): the mod puts a
    Gecko code handler at 80001800 and a .gct in a data section, and hooks the handler
    into the game by overwriting one of its blr with a branch there. Returns None or
    {'codes': [Code], 'gct_addr': where the .gct is loaded, 'hooks': [(address, word
    there, word to put back)]}. The hooks are undone (blr put back) so the
    handler never runs: the codes are baked, compiled in or run by the program's own code
    engine instead (a handler patching code in memory would go unseen by recompiled code)."""
    dol = Dol(dol_bytes)
    gct_addr = None
    for s in dol.sections:
        if s.kind == 'data' and bytes(s.data[:8]) == GCT_MAGIC:
            gct_addr, data = s.addr, bytes(s.data)
            break
    if gct_addr is None:
        return None
    handler = [s for s in dol.text if CAVE_BASE <= s.addr < CAVE_END]
    hooks = []
    for s in dol.text:
        if s in handler:
            continue
        for o in range(0, s.size, 4):
            w = struct.unpack_from('>I', s.data, o)[0]
            if (w >> 26) != 18 or (w & 3):
                continue   # not a plain "b"
            li = w & 0x03FFFFFC
            li -= 0x04000000 if li & 0x02000000 else 0
            t = (s.addr + o + li) & 0xFFFFFFFF
            if any(h.addr <= t < h.addr + h.size for h in handler):
                hooks.append((s.addr + o, w, 0x4E800020))   # the handler returns with blr
    codes = parse_gct(data, 'code list built into main.dol')
    for c in codes:
        c.gct_addr = gct_addr
    return {'codes': codes, 'gct_addr': gct_addr, 'hooks': hooks}


def unhook(dol_bytes, hooks):
    """main.dol bytes with the code handler hooks (find_embedded) undone."""
    out = bytearray(dol_bytes)
    for s in Dol(dol_bytes).text:
        for a, _, back in hooks:
            if s.addr <= a < s.end:
                struct.pack_into('>I', out, s.offset + a - s.addr, back)
    return bytes(out)


class ModulePlace:
    """A code module where a code list expects it (recipe "module_addresses": the addresses
    the game's own memory layout gives it, which code lists written for the game assume):
    its code at [lo, hi) there, at canon_lo in the recompiled module (tools/rel_modules.py),
    and its linked code (img, at canon_lo) for the original instructions."""

    def __init__(self, name, lo, canon_lo, img):
        self.name, self.lo, self.hi, self.canon_lo, self.img = name, lo, lo + len(img), canon_lo, img

    def word(self, a):
        o = a - self.lo
        return struct.unpack_from('>I', self.img, o)[0]

    def canon(self, a):
        return a - self.lo + self.canon_lo


def _module_at(modules, addr, size):
    for m in modules or ():
        if m.lo <= addr and addr + size <= m.hi:
            return m
    return None


def _module_branch(m, addr, word):
    """A branch instruction written at addr (where the code list expects the module) as it
    must read at the stand-in address: a target outside the module keeps its address."""
    if (word >> 26) != 18 or (word & 2):
        return word
    li = word & 0x03FFFFFC
    li -= 0x04000000 if li & 0x02000000 else 0
    t = (addr + li) & 0xFFFFFFFF
    if m.lo <= t < m.hi:
        return word                      # inside the module: the same distance
    return (word & ~0x03FFFFFC) | ((t - m.canon(addr)) & 0x03FFFFFC)


def _module_words(m, addr, data):
    """Bytes written at addr into module m, with each whole instruction that is a branch out of
    the module made to keep its target at the stand-in address (_module_branch); a 32-bit
    write or a string write (06) of several instructions alike."""
    out = bytearray(data)
    for o in range((-addr) & 3, len(out) - 3, 4):
        w = struct.unpack_from('>I', out, o)[0]
        struct.pack_into('>I', out, o, _module_branch(m, addr + o, w))
    return bytes(out)


def load(path):
    """Enabled codes of a .gct, .ini or .txt code file."""
    data = open(path, 'rb').read()
    if data.startswith(GCT_MAGIC):
        return parse_gct(data, path)
    return parse_text(data.decode('utf-8', 'replace'), path)


# ---------------------------------------------------------------- sorting the codes

class Result:
    """What the codes became: baked writes, runtime codes, unsupported codes."""

    def __init__(self):
        self.baked = []        # (code name, address, bytes) applied to main.dol
        # (code name, address, [words], guard) C2/F2 assembly, lifted into the function.
        # guard: None (always), 'hook' (inside an if-block: the code engine turns it on) or
        # the index of the game option that switches it
        self.inserted = []
        # (code name, address, new word, option index): a game option's write into the
        # game's code, compiled both ways (the option picks the instruction while playing)
        self.switched = []
        self.restores = []     # (option index, address, bytes): main.dol's data an option writes
        self.runtime = []      # (code name, [(hi, lo), ...] of the entry, reason)
        self.unsupported = []  # (code name, reason)
        # writes and inserted assembly into a code module where the code list expects it
        # (ModulePlace): (code name, module, stand-in address, bytes) baked into the module's
        # recompiled code; (code name, module, stand-in address, words, guard, cave or None)
        self.module_baked = []
        self.module_inserted = []
        # writes inside an if-block into a module's code: (code name, module, stand-in
        # address, bytes, guard key), compiled both ways (_switch_guarded)
        self.module_switched = []
        # inserted codes' own place in memory (a code list loaded with main.dol, find_embedded):
        # {(code name, address): cave address}
        self.cave_at = {}

    def _cave_end(self):
        """Where the code handler's area is free after main.dol's inserted codes (caves)."""
        cave = CAVE_BASE
        for n, a, words, guard in self.inserted:
            if not self.cave_at.get((n, a)):
                cave += 4 * len(words)
        return cave

    def module_caves(self):
        """module_inserted with a cave for each: a code from a list built into main.dol where
        that list puts it; a player's code file's in the code handler's area after main.dol's
        inserted codes (the program writes their words there too, PPCRegionCode::caveWords)."""
        out, cave = [], self._cave_end()
        for n, m, a, ws, g, c, orig in self.module_inserted:
            if c is None:
                c = cave
                cave += 4 * len(ws)
            out.append((n, m, a, ws, g, c, orig))
        return out

    def caves(self):
        """(code name, address, cave address, words, guard) of each inserted code. The cave
        address is where the inserted PowerPC "is" for the recompiler: its own branch targets
        and return addresses. A code from a list built into main.dol is where that list puts
        it (its lines are in memory there, as the real handler branches to them); the others
        are given addresses in the Gecko code handler's area (from 80001800), which no game's
        code uses, and the program writes their words there. guard: see inserted."""
        out, cave = [], CAVE_BASE
        for n, a, words, guard in self.inserted:
            own = self.cave_at.get((n, a))
            out.append((n, a, own if own else cave, words, guard))
            if not own:
                cave += 4 * len(words)
        return out

    def to_json(self):
        return {
            'baked': [{'code': n, 'addr': f'{a:08X}', 'size': len(b)} for n, a, b in self.baked],
            'inserted': [{'code': n, 'addr': f'{a:08X}', 'cave': f'{c:08X}', 'words': [f'{w:08X}' for w in ws],
                          'guard': f'{hook_key(a, ws):08X}' if g == 'hook' else None,
                          'option': g if isinstance(g, int) else None}
                         for n, a, c, ws, g in self.caves()],
            # option: a game option's index; guard: a write inside an if-block (_switch_guarded)
            'switched': [{'code': n, 'addr': f'{a:08X}', 'word': f'{w:08X}',
                          'option': o if isinstance(o, int) else None,
                          'guard': f'{o[1]:08X}' if isinstance(o, tuple) else None}
                         for n, a, w, o in self.switched],
            'module_switched': [{'code': n, 'module': m, 'addr': f'{a:08X}', 'bytes': b.hex().upper(),
                                 'guard': f'{k:08X}'} for n, m, a, b, k in self.module_switched],
            'restores': [{'option': o, 'addr': f'{a:08X}', 'bytes': b.hex().upper()} for o, a, b in self.restores],
            'runtime': [{'code': n, 'lines': [f'{h:08X} {l:08X}' for h, l in ls], 'reason': r}
                        for n, ls, r in self.runtime],
            'unsupported': [{'code': n, 'reason': r} for n, r in self.unsupported],
            'module_baked': [{'code': n, 'module': m, 'addr': f'{a:08X}', 'bytes': b.hex().upper()}
                             for n, m, a, b in self.module_baked],
            'module_inserted': [{'code': n, 'module': m, 'addr': f'{a:08X}', 'cave': f'{c:08X}',
                                 'words': [f'{w:08X}' for w in ws],
                                 'guard': f'{hook_key(orig, ws):08X}' if g == 'hook' else None}
                                for n, m, a, ws, g, c, orig in self.module_caves()],
        }


def _write_bytes(hi, lo, extra):
    """Bytes written by a 00/02/04/06 code (address offset not included)."""
    op = (hi >> 24) & 0xEE
    if op == 0x00:             # 8-bit fill: value lo & 0xFF, (lo >> 16) + 1 times
        return bytes([lo & 0xFF]) * ((lo >> 16) + 1)
    if op == 0x02:             # 16-bit fill: value lo & 0xFFFF, (lo >> 16) + 1 times
        return struct.pack('>H', lo & 0xFFFF) * ((lo >> 16) + 1)
    if op == 0x04:             # 32-bit write
        return struct.pack('>I', lo)
    # 06: string write of lo bytes, from the following lines
    data = b''.join(struct.pack('>II', h, l) for h, l in extra)
    return data[:lo]


def write_key(addr, data):
    """The switch of a write inside an if-block: hook_key over its address and the bytes it
    writes as big-endian words (the last one padded with zeros), as the code engine computes
    it for each write into the game's code (GeckoEngine::Write)."""
    data = bytes(data) + b'\0' * (-len(data) % 4)
    return hook_key(addr, struct.unpack(f'>{len(data) // 4}I', data))


def _switch_guarded(res, dol, modules, name, addr, data):
    """A 04/06 write inside an if-block into main.dol's or a module's code: each word compiled
    both ways (staged.json "switched" / "module_switched" with the write's guard key)."""
    key = write_key(addr, data)
    data = bytes(data)[:len(data) & ~3]   # whole instructions only (a partial one stays as is)
    if not data:
        return
    if _text_target(dol, addr, len(data)):
        for k in range(0, len(data), 4):
            res.switched.append((name, addr + k, struct.unpack_from('>I', data, k)[0], ('hook', key)))
        return
    m = _module_at(modules, addr, len(data))
    if m:
        words = _module_words(m, addr, data)
        res.module_switched.append((name, m.name, m.canon(addr), words, key))


def hook_key(addr, words):
    """The key of an insert-assembly code: FNV-1a over its address and words, big-endian.
    The same as Gecko_HookKey in runtime/gecko/gecko_engine.cpp: the generated code asks
    Gecko_HookOn(key) whether the program's code engine has turned that code on."""
    h = 2166136261
    for v in [addr] + list(words):
        for s in (24, 16, 8, 0):
            h ^= (v >> s) & 0xFF
            h = (h * 16777619) & 0xFFFFFFFF
    return h


def _checksum_ok(dol, addr, lo):
    """F2 codes: the YY (signed) halfwords after (YY > 0) or before (YY < 0) the address XOR to
    ZZZZ (F2______ YYZZZZNN). Whether the halfword at the address itself counts isn't clear
    from the documentation; either reading is accepted (the runtime does the same)."""
    yy = lo >> 24
    yy = yy - 256 if yy & 0x80 else yy
    want = (lo >> 8) & 0xFFFF
    step, count = (2, yy) if yy >= 0 else (-2, -yy)

    def xor_from(first):
        v = 0
        for k in range(count):
            a = first + step * k
            s = dol.section_at(a)
            if s is None or a + 2 > s.end:
                return None
            v ^= struct.unpack_from('>H', s.data, a - s.addr)[0]
        return v
    return want in (xor_from(addr), xor_from(addr + step))


def _text_target(dol, addr, size):
    """True when [addr, addr+size) lies inside one .text section."""
    s = dol.section_at(addr)
    return s is not None and s.kind == 'text' and addr + size <= s.end


def _switch_words(dol, addr, data):
    """A write of data at addr into the game's code, as whole instructions: [(address, new
    word)], each the original instruction with the written bytes laid over it."""
    out = []
    first, last = addr & ~3, (addr + len(data) + 3) & ~3
    for a in range(first, last, 4):
        s = dol.section_at(a)
        word = bytearray(s.data[a - s.addr:a - s.addr + 4])
        for k in range(4):
            if addr <= a + k < addr + len(data):
                word[k] = data[a + k - addr]
        out.append((a, struct.unpack('>I', bytes(word))[0]))
    return out


def _dol_bytes(dol, addr, size):
    """main.dol's bytes at [addr, addr+size), or None when not all in one section (memory
    the DOL doesn't fill: BSS, the heap)."""
    s = dol.section_at(addr)
    if s is None or addr + size > s.end or addr - s.addr + size > len(s.data):
        return None
    return bytes(s.data[addr - s.addr:addr - s.addr + size])


def classify(codes, dol, modules=None):
    """Sort the codes (in order, as one list like the code handler runs them) into a Result.

    State that carries from code to code like in the real handler: the base address (changed
    by 4x codes, reset by E0) and if-block nesting.

    modules: [ModulePlace] code modules where the code list expects them; static writes and
    inserted assembly into their code go into the modules' recompiled code like main.dol's.
    """
    res = Result()
    ba_static = True           # base address is still DEFAULT_BA (no 4x code changed it)
    depth = 0                  # open if-blocks
    poisoned = None            # set after an unknown code type: nothing after it is baked
    for code in codes:
        if poisoned:
            res.unsupported.append((code.name, f'after an unknown code type in {poisoned!r}'))
            continue
        if getattr(code, 'placeholder', None):
            res.unsupported.append((code.name, f'line {code.placeholder!r} has a value to fill in; edit it in the '
                                               'code file first'))
            continue
        lines = code.lines
        i = 0
        while i < len(lines):
            hi, lo = lines[i]
            ct = hi >> 24
            kind = ct & 0xFE   # the low bit of the first byte is address bit 24
            po = bool(ct & 0x10) and ct < 0x40     # 1x/3x: pointer instead of base address
            group = ct & 0xE0                      # 40-5F, 60-7F, 80-9F, A0-BF families
            if ct < 0x20 and (ct & 0xEE) in (0x00, 0x02, 0x04, 0x06, 0x08):
                op = ct & 0xEE
                n = 1
                if op == 0x06:
                    n = 1 + (lo + 7) // 8          # string data lines follow
                elif op == 0x08:
                    n = 2                          # serial write: one more line
                entry = lines[i:i + n]
                addr = DEFAULT_BA + (hi & 0x01FFFFFF)
                # the handler writes words and halfwords aligned (the address's low bits are
                # ignored): Project+'s "0407935A 3B7B0010" is an instruction at 8007935C
                if op == 0x04:
                    addr &= ~3
                elif op == 0x02:
                    addr &= ~1
                if op == 0x08:
                    res.runtime.append((code.name, entry, 'serial write (08)'))
                elif po:
                    res.runtime.append((code.name, entry, 'write through the pointer (po)'))
                elif depth:
                    res.runtime.append((code.name, entry, 'inside an if-block'))
                    # into game code (main.dol or a module): also compiled both ways, the
                    # change switched on the first time the code engine makes this write
                    # (Gecko_HookOn, like an insert inside an if-block)
                    if ba_static and op in (0x04, 0x06) and not (addr & 3) and code.option is None:
                        _switch_guarded(res, dol, modules, code.name, addr, _write_bytes(hi, lo, entry[1:]))
                elif not ba_static:
                    res.runtime.append((code.name, entry, 'base address changed by an earlier code'))
                else:
                    data = _write_bytes(hi, lo, entry[1:])
                    m = None if _text_target(dol, addr, len(data)) else _module_at(modules, addr, len(data))
                    if m and code.option is None:
                        # a module's code: baked into its recompiled code (a branch keeps
                        # its target when the module is recompiled at its stand-in address)
                        res.module_baked.append((code.name, m.name, m.canon(addr), _module_words(m, addr, data)))
                    elif _text_target(dol, addr, len(data)):
                        if code.option is None:
                            res.baked.append((code.name, addr, data))
                        else:      # compiled both ways
                            for a, w in _switch_words(dol, addr, data):
                                res.switched.append((code.name, a, w, code.option))
                    else:
                        res.runtime.append((code.name, entry, 'writes data memory (re-applied every frame)'))
                        orig = _dol_bytes(dol, addr, len(data))
                        if code.option is not None and orig is not None:
                            # main.dol's value, put back when the option is turned off
                            res.restores.append((code.option, addr, orig))
                i += n
            elif 0x20 <= ct < 0x40:
                # if-conditional; address bit 0 set means "endif, then if" (depth unchanged)
                if not (hi & 1):
                    depth += 1
                res.runtime.append((code.name, [lines[i]], 'if-conditional'))
                i += 1
            elif group in (0x40, 0x60, 0x80, 0xA0) and ct < 0xC0:
                # base address/pointer, repeat/goto/gosub, Gecko register codes: game state
                if kind in (0x40, 0x42, 0x46, 0x50, 0x52, 0x56):
                    ba_static = False      # base address no longer the default
                if ct >= 0xA0 and not (hi & 1):
                    depth += 1             # register/counter ifs open a block (bit 0: endif first)
                always_goto = kind == 0x66 and (hi >> 20) & 0xF == 2
                if group == 0x60 and not always_goto:
                    ba_static = False      # control flow (repeat/goto/gosub): be safe
                # (a goto that always jumps over data, below, changes nothing: Project+
                # keeps its tables that way, and the codes after it keep static addresses)
                # (Gecko register codes, 80-8E, only use the 16 Gecko registers and memory:
                # they never change the base address or pointer, so codes after them keep
                # their static addresses. Code lists often set registers before their codes.)
                res.runtime.append((code.name, [lines[i]], f'code type {ct:02X} depends on game state'))
                i += 1
                # "goto" that always jumps (66 with T = 2) forward over N lines: what it jumps
                # over is data the codes use (by address), never run as codes (Project+ keeps
                # tables there): not read as codes, or a table would look like broken codes
                n = hi & 0xFFFF
                if always_goto and 0 < n < 0x8000:
                    i += n
            elif kind == 0xC6:
                # branch write: "b target" at the address
                addr = DEFAULT_BA + (hi & 0x01FFFFFF)
                insn = 0x48000000 | ((lo - addr) & 0x03FFFFFC)
                target_ok = dol.section_at(lo) is not None and dol.section_at(lo).kind == 'text'
                m = _module_at(modules, addr, 4)
                if depth or not ba_static:
                    res.runtime.append((code.name, [lines[i]], 'branch write depends on game state'))
                elif m and code.option is None:
                    res.module_baked.append((code.name, m.name, m.canon(addr), struct.pack('>I', _module_branch(m, addr, insn))))
                elif _text_target(dol, addr, 4) and target_ok and code.option is not None:
                    res.switched.append((code.name, addr, insn, code.option))
                elif _text_target(dol, addr, 4) and target_ok:
                    res.baked.append((code.name, addr, struct.pack('>I', insn)))
                else:
                    res.unsupported.append((code.name, f'C6 branch {addr:08X} -> {lo:08X} outside the game code'))
                i += 1
            elif kind in (0xC2, 0xD2, 0xF2, 0xF4):
                # insert assembly (F2/F4: only when a checksum of the code there matches): the
                # instruction at the address becomes a branch to the code's PowerPC, whose last
                # word becomes a branch back to address + 4. Inside an if-block the real handler
                # installs it the first time the block runs: compiled with a switch the
                # program's code engine turns on then ("guarded").
                n = (lo & 0xFF) if kind in (0xF2, 0xF4) else lo
                addr = DEFAULT_BA + (hi & 0x01FFFFFF)
                body = lines[i + 1:i + 1 + n]
                words = [w for h, l in body for w in (h, l)]
                if n == 0 or len(body) < n:
                    res.unsupported.append((code.name, f'{kind:02X} at {addr:08X}: {n} lines announced, {len(body)} there'))
                elif kind in (0xD2, 0xF4) or not ba_static:
                    # at an address only known while playing (the pointer, or a base address a
                    # code changed): the program's code engine inserts it in memory as the real
                    # handler does, and the recompiled code there runs in the interpreter until
                    # the next build checks that instruction (runtime/gecko/gecko_engine.cpp
                    # InsertInMemory, cpu/discovered.h)
                    res.runtime.append((code.name, lines[i:i + 1 + n], 'insert assembly at an address known while '
                                                                       'playing (done in memory)'))
                elif not _text_target(dol, addr, 4) and _module_at(modules, addr, 4) and code.option is None:
                    # a code module's: compiled into its recompiled code; its PowerPC runs
                    # from where the code list puts it in memory (a list built into main.dol)
                    m = _module_at(modules, addr, 4)
                    cave = getattr(code, 'gct_addr', None)
                    if cave is not None:
                        cave += 8 + 8 * (i + 1)   # the code's first assembly line, after the header
                    # (None: a player's code file; given a place in the code handler's area
                    # after main.dol's inserted codes, as those are: Result.module_caves)
                    res.module_inserted.append((code.name, m.name, m.canon(addr), words,
                                                'hook' if depth else None, cave, addr))
                elif not _text_target(dol, addr, 4):
                    res.unsupported.append((code.name, f'{kind:02X} at {addr:08X}: not in main.dol\'s code '
                                                       '(a module, or data)'))
                elif kind == 0xF2 and not _checksum_ok(dol, addr, lo):
                    res.unsupported.append((code.name, f'F2 at {addr:08X}: checksum doesn\'t match this main.dol '
                                                       '(a console wouldn\'t insert it either)'))
                else:
                    # inside an if-block the code engine turns it on; a game option's code is
                    # switched by its option (both: the engine, which runs only while it's on)
                    guard = 'hook' if depth else code.option
                    for old in [x for x in res.inserted if x[1] == addr and x[3] == guard]:
                        # like the real handler: the later code wins. Codes with other
                        # switches stay: tools/recomp.py runs the latest one switched on
                        res.inserted.remove(old)
                        res.unsupported.append((old[0], f'insert assembly at {addr:08X} replaced by {code.name!r} '
                                                        '(same address)'))
                    res.inserted.append((code.name, addr, words, guard))
                    if getattr(code, 'gct_addr', None) is not None:
                        # a list built into main.dol: its PowerPC is in memory already
                        res.cave_at[(code.name, addr)] = code.gct_addr + 8 + 8 * (i + 1)
                i += 1 + n
            elif kind == 0xCC:
                res.runtime.append((code.name, [lines[i]], 'on/off switch'))
                i += 1
            elif kind in (0xCE, 0xDE):
                if not (hi & 1):
                    depth += 1             # address range check: an if (T = 1: endif first)
                res.runtime.append((code.name, [lines[i]], 'address range check (if)'))
                i += 1
            elif kind == 0xF6:
                n = hi & 0xFF
                depth += 1                 # search: an if
                res.runtime.append((code.name, lines[i:i + 1 + n], 'memory search (if)'))
                i += 1 + n
            elif kind == 0xC0:
                # the program's code engine runs the assembly every frame (in the interpreter)
                # from the list in memory: a list built into main.dol is there already, a code
                # file's is copied into the code handler's area (runtime/gecko/gecko_engine.cpp)
                res.runtime.append((code.name, lines[i:i + 1 + lo], 'execute assembly (run from the list in memory)'))
                i += 1 + lo                        # the assembly lines
            elif kind in (0xE0, 0xE2):
                # E0000000 XXXXYYYY full terminator: closes every if-block;
                # E2T000VV XXXXYYYY endif: closes VV if-blocks. Both then set the base address
                # high half to XXXX (and the pointer to YYYY) when XXXX is not 0.
                if kind == 0xE0:
                    depth = 0
                elif (hi >> 20) & 0xF == 1:
                    depth = max(0, depth - (hi & 0xFF))   # else: ends VV ifs, the last one goes on
                else:
                    depth = max(0, depth - max(1, hi & 0xFF))
                x = lo >> 16
                if x == DEFAULT_BA >> 16:
                    ba_static = True               # back to the default base address
                elif x:
                    ba_static = False
                i += 1
            elif kind == 0xD6:
                res.runtime.append((code.name, [lines[i]], 'branch write through the pointer (po)'))
                i += 1
            elif ct == 0xF0:
                break                              # end of the code list
            else:
                res.unsupported.append((code.name, f'unknown code type {ct:02X} (line {hi:08X} {lo:08X})'))
                poisoned = code.name
                break
    return res


# ---------------------------------------------------------------- applying baked writes

def apply(dol_bytes, dol, baked):
    """main.dol bytes with the baked writes applied (file offsets from the section table)."""
    out = bytearray(dol_bytes)
    for _, addr, data in baked:
        s = dol.section_at(addr)
        o = s.offset + (addr - s.addr)
        out[o:o + len(data)] = data
    return bytes(out)


def sha1(data):
    return hashlib.sha1(data).hexdigest()


def main(argv):
    if not argv or '-h' in argv or '--help' in argv:
        print(__doc__)
        return 0
    files, dol_path, out_path = [], None, None
    it = iter(argv)
    for a in it:
        if a == '--dol':
            dol_path = next(it)
        elif a == '--out':
            out_path = next(it)
        else:
            files.append(a)
    if not dol_path:
        print('--dol main.dol is required', file=sys.stderr)
        return 2
    codes = [c for f in files for c in load(f)]
    dol = Dol(dol_path)
    res = classify(codes, dol)
    for n, a, b in res.baked:
        print(f'baked        {a:08X} {len(b):4} bytes  {n}')
    for n, a, c, ws, g in res.caves():
        when = (f'; inside an if-block: switch {hook_key(a, ws):08X}' if g == 'hook' else
                f'; game option {g}' if g is not None else '')
        print(f'inserted     {a:08X} {len(ws):4} words  {n}  (recompiled into its function; cave {c:08X}{when})')
    for n, a, w, o in res.switched:
        print(f'switched     {a:08X} {w:08X}  {n}  (game option {o}: compiled both ways)')
    for n, ls, r in res.runtime:
        print(f'runtime      {ls[0][0]:08X} {ls[0][1]:08X}  {n}: {r}')
    for n, r in res.unsupported:
        print(f'unsupported  {n}: {r}')
    if out_path:
        with open(out_path, 'wb') as fp:
            fp.write(apply(dol.raw, dol, res.baked))
        print(f'wrote {out_path}')
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
