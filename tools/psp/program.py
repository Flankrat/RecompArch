# SPDX-License-Identifier: GPL-3.0-or-later
"""From a loaded PSP module (prx.py) to the shared recompiler (tools/mips): what may be code, where it
starts, which places move with the module and which stubs lead into the system.

  module = prx.load(data)                 at the address the code is built for (prx.DEFAULT_BASE)
  prog = program.find(module)             flow.Program, for emit.write(prog, bus=..., check='taken')

At run time the console loads the module wherever it wants and says how far that is from the build
address (mips_code_add_at). check='taken' looks at the clock where PPSSPP does: after a jump that was
taken, not behind a branch that wasn't.
"""
from mips import allegrex, flow


def fields(module):
    """The places the loader changes, as flow.Piece wants them: {address: (kind, full address)}."""
    out = {}
    for address, reloc in module.relocs.items():
        # (a place that isn't a whole word of the module can't be an instruction; the loader still changes it)
        if address & 3 or not module.contains(address, 4) or reloc.segment not in module.segments:
            continue
        out[address] = (reloc.kind, module.segments[reloc.segment].address + reloc.addend & 0xFFFFFFFF)
    return out


def filled(module):
    """The module's bytes up to the last one that isn't zero, and two words more (a last jump's slot). What
    follows is memory for its variables: megabytes of it, and zero words read as instructions that do nothing."""
    size = (len(module.image.rstrip(b'\0')) + 3 & ~3) + 8
    if module.relocatable:
        size = max([size, *((a - module.start + 7) & ~3 for a in module.relocs)])
    return bytes(module.image[:size])


def find(module, entries=()):
    """The module's code. entries: more addresses known to be code (noted while playing)."""
    starts = {module.entry} if module.entry is not None else set()
    starts |= {e.address for e in module.exports if not e.is_variable}
    starts |= set(entries)
    piece = flow.Piece(module.start, filled(module), module.name or 'main', fields(module) if module.relocatable else None)
    return flow.Program(allegrex.ALLEGREX, [piece], sorted(starts),
                        imports={i.stub: (i.library, i.number) for i in module.imports}).find()
