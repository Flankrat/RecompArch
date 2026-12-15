"""The code a disc runs between its programs (its apploader), compiled ahead of time from the disc.

  RECOMP_GAME=<game> python tools/disc_loader.py --list --image-dir <folder> [--work <build folder>]
  python tools/disc_loader.py --show <apploader.img>
  python tools/disc_loader.py -h

A game with several programs on its disc (Call of Duty 2: Big Red One's levels, Metroid Prime
Trilogy's three games; tools/regions.py Executable) starts the next one the way the console boots
a disc (the SDK's OSExec / __OSBootDol): it reads the disc's apploader (sys/apploader.img, at
0x2440 on the disc) to 0x81200000 and runs it, and the apploader loads the program. Newer
apploaders (SDK 2004 and later) carry a second part, the "trailer": a whole DOL after the
apploader's body, which runs at its own addresses (Call of Duty 2 at 81300000, Metroid Prime
Trilogy at 81330000) and does the loading. None of it is main.dol's or a program's code, so the
program used to run it in the interpreter, compiling it into pieces while it ran (runtime/cpu/
hot_code.cpp HotCode_FindLoaded, tools/hot_entry.py --image): Call of Duty 2's first level load
interpreted 48 million instructions of it (a copy loop in the trailer ran 45 million before its
piece was ready, as the interpreter doesn't leave a call it is in).

The apploader's init/main/close (and its entry) don't return: they end with "lis r5,0x8130;
addi r5,r5,-0x80; mtlr r5; blr", a jump to a stub the entry copied just below the trailer
(812FFF80; Metroid Prime Trilogy 8132FF80) from its own body. The stub flushes the instruction
cache over the apploader (a 32768-round icbi loop), pops the caller's frame and returns to the
caller: half a million interpreted instructions in Call of Duty 2, 1.8 million in Metroid Prime
Trilogy, where the fully native mode stalled on it. find_stub finds it (the jump's target, and
the bytes the code makes the addresses of that end popping that frame) and puts it in the
picture where it runs.

This finds that code from the disc alone: the apploader's header (date, entry, body size,
trailer size), its body at 0x81200000, and the trailer read as a DOL (tools/dol.py
parse_sections), laid out in a picture of memory as they are once loaded (ram_picture), with
the stub. The functions are found from the entries (tools/analyze.py find_functions), and for
each one --list prints the piece tools/build_game_code.py compiles with tools/hot_entry.py
--image, into the library's piece folder, before the game is first played:

  {"key": "disc_L<16 hex>_<8 hex address>", "addr": ..., "image": <the picture's file>,
   "image_base": ..., "release": <the release's ID>}

The 16 hex digits name the picture (two releases with the same apploader share it). The runtime
(hot_code.cpp FindDiscPiece) knows these pieces by their address alone, "disc_*_<address>", and
uses one only while the bytes of the functions it compiled, in memory now, are the ones it was
compiled from (the range and hash each piece records, tools/hot_entry.py loaded_hash): not by
the hash of the 256 bytes at the address as for a piece made while playing, since those can run
past the code into memory the disc doesn't decide (the stub's are followed by whatever was
there, a function near the end of the trailer's text by its data). The program's ID isn't in
the name either: the apploader is the same whichever of the disc's programs runs it. An
apploader that differs, or memory the game changed, just leaves that code to the interpreter or
to a piece made while playing, as before.

--show prints what --list would find in one apploader.img (no game needed).
"""
import argparse
import functools
import hashlib
import json
import os
import struct
import sys

TOOLS = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, TOOLS)
from dol import Section, parse_sections   # noqa: E402

APPLOADER_BASE = 0x81200000   # where the console and the SDK load the apploader's body
HEADER = 0x20                 # date (16 bytes), entry, body size, trailer size, padding
MEM1_END = 0x81800000         # the GameCube's / Wii's 24 MB of MEM1
BLR = 0x4E800020
MTLR_R0 = 0x7C0803A6          # mtlr r0 (mtlr rX: | X << 21)
STUB_INDEX = 99               # (the stub's made-up section number: not one of a DOL's 18)


class Loader:
    """An apploader.img: its body and its trailer's sections where they run, and the entries."""

    def __init__(self, data):
        if len(data) < HEADER:
            raise ValueError('too short for an apploader')
        self.date = data[:16].split(b'\0')[0].decode('ascii', 'replace')
        self.entry, size, trailer = struct.unpack_from('>3I', data, 16)
        body = data[HEADER:HEADER + size]
        if len(body) != size or not size or not APPLOADER_BASE <= self.entry < APPLOADER_BASE + size:
            raise ValueError('not an apploader (its entry is outside its body)')
        # (the body is code and data mixed, all of it in one piece: seen as text, as the runtime
        # sees a window of loaded memory)
        self.sections = [Section('text', 0, HEADER, APPLOADER_BASE, body)]
        self.entries = [self.entry]
        self.bss = None
        # the trailer: a DOL right after the body (no alignment), whose sections all lie in MEM1
        # above the body; an apploader without one (size 0, older SDKs) is just the body
        t = data[HEADER + size:HEADER + size + trailer]
        secs = parse_sections(t) if trailer and len(t) == trailer else None
        if secs and all(APPLOADER_BASE + size <= a and a + n <= MEM1_END for _, _, _, a, n in secs):
            for kind, i, off, a, n in secs:
                self.sections.append(Section(kind, i, HEADER + size + off, a, t[off:off + n]))
            bss, bss_size, entry = struct.unpack_from('>3I', t, 0xD8)
            if any(s.kind == 'text' and s.addr <= entry < s.end for s in self.sections[1:]):
                self.entries.append(entry)
            if bss_size and APPLOADER_BASE + size <= bss and bss + bss_size <= MEM1_END:
                self.bss = (bss, bss_size)
        self.text = [s for s in self.sections if s.kind == 'text']
        self.data = [s for s in self.sections if s.kind == 'data']
        # the stub the apploader's functions jump to, where the entry copies it (find_stub): one
        # more text section, and an entry
        self.stub = self.find_stub()
        if self.stub:
            dest, src, end = self.stub
            s = Section('text', STUB_INDEX, HEADER + src - APPLOADER_BASE, dest, body[src - APPLOADER_BASE:end - APPLOADER_BASE])
            self.sections.append(s)
            self.text.append(s)
            self.entries.append(dest)

    @property
    def has_trailer(self):
        return any(s.index != STUB_INDEX for s in self.sections[1:])

    # (what tools/analyze.py needs of a program: a Dol-like view)
    def section_at(self, addr):
        for s in self.sections:
            if s.addr <= addr < s.end:
                return s
        return None

    def is_text(self, addr):
        s = self.section_at(addr)
        return s is not None and s.kind == 'text'

    def read32(self, addr):
        s = self.section_at(addr)
        if s is None or addr + 4 > s.end:
            return None
        return struct.unpack_from('>I', s.data, addr - s.addr)[0]

    def words(self, sec):
        n = sec.size // 4
        return struct.unpack(f'>{n}I', sec.data[:n * 4])

    def ram_picture(self):
        """(base, bytes): memory from the body's start to the end of the trailer's sections and
        .bss as they are once loaded (gaps and .bss zero)."""
        end = max([s.end for s in self.sections] + ([self.bss[0] + self.bss[1]] if self.bss else []))
        pic = bytearray(end - APPLOADER_BASE)
        for s in self.sections:
            pic[s.addr - APPLOADER_BASE:s.end - APPLOADER_BASE] = s.data
        return APPLOADER_BASE, bytes(pic)

    def constants(self, secs):
        """Every value the code of secs builds with lis/addi (or lis/ori) in a register."""
        out = set()
        for sec in secs:
            words = self.words(sec)
            hi = {}   # register -> (the lis value, the word index it was set at)
            for i, w in enumerate(words):
                op, rd, ra = w >> 26, (w >> 21) & 31, (w >> 16) & 31
                if op == 15 and ra == 0:   # lis rd, hi
                    hi[rd] = ((w & 0xFFFF) << 16, i)
                    continue
                if op == 24:   # ori rA, rS, lo: the source is the first field, the result the second
                    rd, ra = ra, rd
                if op in (14, 24) and ra in hi and i - hi[ra][1] <= 16:   # addi rd, ra, lo / ori rd, ra, lo
                    lo = w & 0xFFFF
                    if op == 14 and lo & 0x8000:
                        lo -= 0x10000
                    out.add((hi[ra][0] + lo) & 0xFFFFFFFF)
                # rd written (anything but a store, a compare or a branch): its lis value is gone
                # (dropping one too many only loses a value the analysis may still find)
                if op not in (10, 11, 16, 18, 19, 36, 37, 38, 39, 44, 45, 47, 52, 53, 54, 55):
                    hi.pop(rd, None)
        return out

    def code_constants(self):
        """Code addresses the code builds with lis/addi (or lis/ori) that start a function: the
        word before is the end of one (blr, rfi, a plain b, a nop or 0 of padding). The
        apploader's entry hands its init/main/close to the caller that way (Metroid Prime
        Trilogy: 81200234/54/74); the analysis follows only calls and pointers in data."""
        from analyze import TERMINATORS
        out = set()
        for v in self.constants(self.text):
            prev = self.read32(v - 4)
            if (not v & 3 and self.is_text(v) and prev is not None and
                    (prev in TERMINATORS or prev in (0, 0x60000000) or (prev >> 26 == 18 and not prev & 1))):
                out.add(v)
        return out

    def body_pointers(self):
        """Words of the body that point into the body's code where a function could start (the
        word before is the end of one: blr, rfi, a plain b). The body is code and data mixed
        and seen as text, so the analysis looks for no pointers in it; but its main jumps
        through a table there to its cases (Call of Duty 2: 812018C4 holds 81200ADC, a case
        after "b 81201120"), which its piece reaches through the lookup (a bctr it doesn't see
        as a table), as a run would. A word of code that happens to look like one only adds a
        piece that is never used."""
        from analyze import TERMINATORS
        body = self.sections[0]
        out = set()
        for v in self.words(body):
            if body.addr <= v < body.end and not v & 3:
                prev = self.read32(v - 4)
                if prev is not None and (prev in TERMINATORS or (prev >> 26 == 18 and not prev & 1)):
                    out.add(v)
        return out

    def find_stub(self):
        """(where it runs, its first byte in the body, its end) of the stub the apploader's
        functions jump to, or None. The jump: "lis rX,hi; addi rX,rX,lo; mtlr rX; blr" in the
        body, to one place outside the apploader's sections (Call of Duty 2: 812FFF80, just below
        the trailer). The stub: bytes of the body the code makes the start and end addresses of
        (the entry copies them there: Call of Duty 2 81200208-81200254, Metroid Prime Trilogy
        812001E4-81200230), after a blr, that fit below the next section, and end popping the
        jumping function's frame and returning ("lwz r0,N(r1); mtlr r0; addi r1,r1,M; blr", with
        no other blr). Only when exactly one place and one such range are found: a wrong guess
        would only give a piece whose bytes never match, but none is better."""
        body = self.sections[0]
        words = self.words(body)
        dests = set()
        for i in range(len(words) - 3):
            a, b, c, d = words[i:i + 4]
            r = (a >> 21) & 31
            if (a >> 26 == 15 and (a >> 16) & 31 == 0 and b >> 26 == 14 and (b >> 21) & 31 == r and
                    (b >> 16) & 31 == r and c == MTLR_R0 | (r << 21) and d == BLR):
                lo = b & 0xFFFF
                v = (((a & 0xFFFF) << 16) + (lo - 0x10000 if lo & 0x8000 else lo)) & 0xFFFFFFFF
                if APPLOADER_BASE <= v < MEM1_END and self.section_at(v) is None:
                    dests.add(v)
        if len(dests) != 1:
            return None
        dest = dests.pop()
        room = min([s.addr for s in self.sections if s.addr > dest] + [MEM1_END]) - dest
        made = sorted(v for v in self.constants([body]) if body.addr < v <= body.end and not v & 3)
        found = []
        for src in made:
            if self.read32(src - 4) != BLR:
                continue
            for end in made:
                if not src + 16 <= end <= src + room:
                    continue
                tail = [self.read32(end - 16 + 4 * k) for k in range(4)]
                if (tail[0] >> 16 == 0x8001 and tail[1] == MTLR_R0 and tail[2] >> 16 == 0x3821 and tail[3] == BLR and
                        BLR not in [self.read32(x) for x in range(src, end - 4, 4)]):
                    found.append((dest, src, end))
        return found[0] if len(found) == 1 else None

    def functions(self):
        """The starts of the functions reached from the entries (tools/analyze.py: calls,
        pointers in the trailer's data, split points), from the code addresses the code makes
        (code_constants) and from the body's pointers to its own code (body_pointers), sorted."""
        from analyze import find_functions
        _, funcs = find_functions(self, set(self.entries) | self.code_constants() | self.body_pointers())
        return sorted(f.start for f in funcs if self.is_text(f.start))


def picture_id(pic):
    """The 16 hex digits that name a picture of memory (its file, and its pieces)."""
    return hashlib.sha1(pic).hexdigest()[:16]


def disc_key(pid, addr):
    """The name of a prebuilt piece: the picture it was compiled from and the address. The
    runtime looks for "disc_*_<address>" (runtime/cpu/hot_code.cpp FindDiscPiece); the
    "L<picture>" part is also the piece's module name for tools/hot_entry.py (only its comment)."""
    return f'disc_L{pid}_{addr:08X}'


def jobs_for(apploader_path, image_dir, release):
    """The pieces of one apploader.img: [{key, addr, image, image_base, release}]; the picture
    of memory goes to image_dir (named by its hash, so two releases with the same apploader
    share it)."""
    with open(apploader_path, 'rb') as fp:
        ld = Loader(fp.read())
    base, pic = ld.ram_picture()
    pid = picture_id(pic)
    image = os.path.join(image_dir, f'apploader_{pid}.img')
    if not os.path.exists(image):
        os.makedirs(image_dir, exist_ok=True)
        with open(image + '.tmp', 'wb') as fp:
            fp.write(pic)
        os.replace(image + '.tmp', image)
    return [{'key': disc_key(pid, a), 'addr': a, 'image': image, 'image_base': base, 'release': release}
            for a in ld.functions()]


@functools.lru_cache(maxsize=4)
def _picture(path):
    """A picture of memory jobs_for wrote (read once for all the pieces that use it)."""
    with open(path, 'rb') as fp:
        return fp.read()


def called_jobs(job, cpp):
    """The pieces that the piece job's C++ (tools/hot_entry.py: hot_call_<address> goes through
    the lookup) calls in the same picture of memory: [{key, addr, image, image_base, release}].
    A piece's own analysis (from its address alone) can split a function where the disc's
    analysis didn't, so these are what a first run would ask for."""
    import re
    pic = _picture(job['image'])
    base = job['image_base']
    pid = job['key'].split('_')[1][1:]   # (the picture's id: disc_L<id>_<address>)
    out = []
    for a in sorted({int(x, 16) for x in re.findall(r'\bhot_call_([0-9A-F]{8})\b', cpp)}):
        off = a - base
        if a & 3 or off < 0 or off + 4 > len(pic) or not any(pic[off:off + 4]):
            continue   # (outside the picture, or nothing there the disc put)
        out.append({**job, 'key': disc_key(pid, a), 'addr': a})
    return out


def game_jobs(image_dir):
    """The pieces of the game's releases that have other programs on their disc (the ones that
    run the apploader: tools/regions.py Executable), one set per different apploader."""
    from regions import REGIONS, Executable
    parents = {r.parent.game_id for r in REGIONS if isinstance(r, Executable)}
    jobs, seen = [], set()
    for r in REGIONS:
        if isinstance(r, Executable) or r.game_id not in parents or not r.data_dir():
            continue
        path = os.path.join(r.data_dir(), 'sys', 'apploader.img')
        if not os.path.exists(path):
            continue
        try:
            for j in jobs_for(path, image_dir, r.game_id):
                if j['key'] not in seen:
                    seen.add(j['key'])
                    jobs.append(j)
        except ValueError as e:
            print(f'disc_loader: {r.game_id}: {e}', file=sys.stderr)
    return jobs


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--list', action='store_true', help='print the pieces of the game (RECOMP_GAME) as JSON')
    ap.add_argument('--image-dir', help='with --list: where the pictures of memory go')
    ap.add_argument('--work', help="the game's build folder (the hub: games/<Name>/build)")
    ap.add_argument('--show', metavar='APPLOADER', help="what one apploader.img holds")
    a = ap.parse_args()
    if a.show:
        with open(a.show, 'rb') as fp:
            ld = Loader(fp.read())
        print(f'apploader {ld.date}: entry {ld.entry:08X}, body {APPLOADER_BASE:08X}-{ld.sections[0].end:08X}')
        for s in ld.sections[1:]:
            if s.index != STUB_INDEX:
                print(f'  trailer {s.kind}{s.index} {s.addr:08X}-{s.end:08X}')
        if ld.bss:
            print(f'  trailer bss {ld.bss[0]:08X}-{ld.bss[0] + ld.bss[1]:08X}')
        if ld.stub:
            print(f'  stub {ld.stub[0]:08X}-{ld.stub[0] + ld.stub[2] - ld.stub[1]:08X} '
                  f'(copied from {ld.stub[1]:08X}-{ld.stub[2]:08X})')
        funcs = ld.functions()
        print(f'entries {" ".join(f"{e:08X}" for e in ld.entries)}; {len(funcs)} functions '
              f'(picture {picture_id(ld.ram_picture()[1])})')
        return 0
    if not a.list or not a.image_dir:
        ap.error('--list --image-dir <folder>, or --show <apploader.img>')
    if a.work:
        # (as tools/hot_entry.py setup_env: the hub's games folder for the installs)
        import hot_entry
        hot_entry.setup_env(os.environ['RECOMP_GAME'], a.work)
    json.dump(game_jobs(a.image_dir), sys.stdout)
    return 0


if __name__ == '__main__':
    sys.exit(main())
