#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Recompiles Super FX (GSU) code to C: one function for each place the chip's program may be entered.

    python tools/gsu/emit_blocks.py <program.bin> <base address, hex> <entry, hex>... > out.inc

Stage B, first slice (cores-design/RETRO16-DESIGN.md, "Stage FX-B"): the instructions that only work on the chip's own
registers and its flow: STOP NOP, the branches, LOOP, ALT1-3 TO WITH FROM (MOVE MOVES), ADD ADC SUB SBC CMP (and their #n
forms), AND BIC OR XOR (and #n), INC DEC, IBT IWT, LSR ROL ASR DIV2 ROR SWAP NOT LOB HIB SEX MERGE. A function ends before
anything else (memory, PLOT, ROM buffer, MULT, CACHE, JMP/LJMP/LINK, a write to R14 or R15), at STOP, at a taken branch or
LOOP (after the instruction behind it, which the chip runs on its way), or after MAX_INSNS instructions; what follows is the
interpreter's (MesenCE's Gsu) or another function's. Output uses runtime/gsu/gsu_blocks.h.

Written from the Super FX's published description; each rule here was checked against MesenCE's Gsu instruction by
instruction (tools/snes_test/machine_test.cpp, GsuLockstep).
"""

import sys

MAX_INSNS = 400
CONDITIONS = {0x05: "1", 0x06: "g->s == g->ov", 0x07: "g->s != g->ov", 0x08: "!g->z", 0x09: "g->z", 0x0A: "!g->s",
              0x0B: "g->s", 0x0C: "!g->c", 0x0D: "g->c", 0x0E: "!g->ov", 0x0F: "g->ov"}
DEFAULT = (0, 0, 0, 0, 0)   # alt1, alt2, with, src, dst: no prefix pending


def zs(v):
    return "g->z = (uint16_t)(%s) == 0; g->s = ((%s) & 0x8000) != 0;" % (v, v)


def body(read, at, p, fetches):
    """One instruction at `at` with the prefixes `p`, the chip reading ahead at `fetches` (C expressions; the first is R15 while
    it runs). Returns (C lines, prefixes after it, bytes it took, text) or None when this slice doesn't do it."""
    alt1, alt2, with_, src, dst = p
    op = read(at)
    r15 = fetches[0]

    def reg(n):
        return "(uint16_t)(%s)" % r15 if n == 15 else "g->r[%d]" % n

    def fetch(k):
        return "(void)gsu_fetch(g, (uint16_t)(%s));" % fetches[k]

    hi, lo = op >> 4, op & 15
    out, after, size = [fetch(0)], DEFAULT, 1
    S = reg(src)

    def write(v):
        if dst >= 14:
            return False
        out.append("g->r[%d] = (uint16_t)(%s);" % (dst, v))
        return True

    if op == 0x01:
        text = "NOP"
    elif hi == 1:
        if with_:
            if lo >= 14:
                return None
            out.append("g->r[%d] = %s;" % (lo, S))
            text = "MOVE R%d,R%d" % (lo, src)
        else:
            after, text = (alt1, alt2, 0, src, lo), "TO R%d" % lo
    elif hi == 2:
        after, text = (alt1, alt2, 1, lo, lo), "WITH R%d" % lo
    elif hi == 0xB:
        if with_:
            out.append("{ const uint16_t v = %s;" % reg(lo))
            if not write("v"):
                return None
            out.append("g->ov = (v & 0x80) != 0; " + zs("v") + " }")
            text = "MOVES R%d,R%d" % (dst, lo)
        else:
            after, text = (alt1, alt2, 0, lo, dst), "FROM R%d" % lo
    elif op in (0x3D, 0x3E, 0x3F):
        after = (alt1 | (op != 0x3E), alt2 | (op != 0x3D), 0, src, dst)
        text = "ALT%d" % (op - 0x3C)
    elif hi in (5, 6, 7, 0xC) and not (hi in (7, 0xC) and lo == 0):
        imm = alt2 and not (hi == 6 and alt1)
        o = str(lo) if imm else reg(lo)
        out.append("{ const uint16_t a = %s, o = %s;" % (S, o))
        if hi == 5:
            out.append("const uint32_t v = (uint32_t)a + o%s;" % (" + g->c" if alt1 else ""))
            out.append("g->c = (v >> 16) & 1; g->ov = (~(a ^ o) & (o ^ v) & 0x8000) != 0; " + zs("v"))
            text = ("ADC" if alt1 else "ADD") + (" #%d" % lo if imm else " R%d" % lo)
        elif hi == 6:
            cmp_, sbc = alt1 and alt2, alt1 and not alt2
            out.append("const int32_t v = (int32_t)a - o%s;" % (" - (g->c ? 0 : 1)" if sbc else ""))
            out.append("g->c = v >= 0; g->ov = ((a ^ o) & (a ^ v) & 0x8000) != 0; " + zs("v"))
            text = ("CMP" if cmp_ else "SBC" if sbc else "SUB") + (" #%d" % lo if imm else " R%d" % lo)
            if cmp_:
                out.append("}")
                return out, after, size, text
        elif hi == 7:
            out.append("const uint16_t v = a & %so;" % ("~" if alt1 else ""))
            out.append(zs("v"))
            text = ("BIC" if alt1 else "AND") + (" #%d" % lo if imm else " R%d" % lo)
        else:
            out.append("const uint16_t v = a %s o;" % ("^" if alt1 else "|"))
            out.append(zs("v"))
            text = ("XOR" if alt1 else "OR") + (" #%d" % lo if imm else " R%d" % lo)
        if not write("v"):
            return None
        out.append("}")
    elif hi in (0xD, 0xE) and lo < 14:
        out.append("g->r[%d]%s; %s" % (lo, "++" if hi == 0xD else "--", zs("g->r[%d]" % lo)))
        text = ("INC R%d" if hi == 0xD else "DEC R%d") % lo
    elif hi == 0xA and not alt1 and not alt2 and lo < 14:
        out.append(fetch(1))
        out.append("g->r[%d] = (uint16_t)(int8_t)0x%02X;" % (lo, read(at + 1)))
        size, text = 2, "IBT R%d,#%02X" % (lo, read(at + 1))
    elif hi == 0xF and not alt1 and not alt2 and lo < 14:
        out += [fetch(1), fetch(2)]
        v = read(at + 1) | read(at + 2) << 8
        out.append("g->r[%d] = 0x%04X;" % (lo, v))
        size, text = 3, "IWT R%d,#%04X" % (lo, v)
    elif op in (0x03, 0x04, 0x4D, 0x4F, 0x70, 0x95, 0x96, 0x97, 0x9E, 0xC0):
        a = "g->r[7]" if op == 0x70 else S
        out.append("{ const uint16_t a = %s;" % a)
        if op == 0x03:
            out.append("const uint16_t v = a >> 1; g->c = a & 1;")
        elif op == 0x04:
            out.append("const uint16_t v = (uint16_t)(a << 1 | g->c); g->c = a >> 15;")
        elif op == 0x4D:
            out.append("const uint16_t v = (uint16_t)(a >> 8 | a << 8);")
        elif op == 0x4F:
            out.append("const uint16_t v = (uint16_t)~a;")
        elif op == 0x70:
            out.append("const uint16_t v = (uint16_t)((a & 0xFF00) | g->r[8] >> 8);")
        elif op == 0x95:
            out.append("const uint16_t v = (uint16_t)(int16_t)(int8_t)a;")
        elif op == 0x96:
            out.append("g->c = a & 1; uint16_t v = (uint16_t)((int16_t)a >> 1);")
            if alt1:
                out.append("v = (uint16_t)(v + ((a + 1) >> 16));")
        elif op == 0x97:
            out.append("const uint16_t v = (uint16_t)(a >> 1 | g->c << 15); g->c = a & 1;")
        else:
            out.append("const uint16_t v = %s;" % ("a & 0xFF" if op == 0x9E else "a >> 8"))
        if not write("v"):
            return None
        if op == 0x70:
            out.append("g->c = (v & 0xE0E0) != 0; g->ov = (v & 0xC0C0) != 0; g->s = (v & 0x8080) != 0; g->z = (v & 0xF0F0) != 0;")
        elif op in (0x9E, 0xC0):
            out.append("g->z = v == 0; g->s = (v & 0x80) != 0;")
        else:
            out.append(zs("v"))
        out.append("}")
        text = {0x03: "LSR", 0x04: "ROL", 0x4D: "SWAP", 0x4F: "NOT", 0x70: "MERGE", 0x95: "SEX", 0x96: "DIV2" if alt1 else "ASR",
                0x97: "ROR", 0x9E: "LOB", 0xC0: "HIB"}[op]
    else:
        return None
    return out, after, size, text


def prefixes(p, q):
    """C that turns the prefixes p (what the struct holds) into q."""
    if p == q:
        return []
    if q == DEFAULT:
        return ["GSU_DONE();"]
    names = ("alt1", "alt2", "with", "src", "dst")
    return [" ".join("g->%s = %d;" % (n, b) for n, a, b in zip(names, p, q) if a != b)]


def leave(r15, buf):
    return ["g->r[15] = (uint16_t)(%s); g->buf = (uint8_t)(%s); return;" % (r15, buf)]


def function(read, entry, name):
    """C for one function entered at `entry`, and the static branch targets it leaves to."""
    lines, targets = ["static void %s(GsuRegs* g)" % name, "{"], []
    at, p, count = entry, DEFAULT, 0
    while True:
        op = read(at)
        if count == MAX_INSNS:
            lines += leave("0x%X" % (at + 1), "0x%02X" % op)
            break
        count += 1
        lines.append("    /* %04X */ GSU_CHECK(0x%X, 0x%02X);" % (at, at + 1, op))
        if op == 0x00:          # STOP: the next start runs a NOP first
            lines.append("    (void)gsu_fetch(g, 0x%X); g->buf = 1; g->running = 0; GSU_DONE(); g->r[15] = 0x%X; GSU_AFTER(g, 0x%X, 1); return;"
                         % (at + 1, at + 2, at + 2))
            break
        if op in CONDITIONS or op == 0x3C:
            loop = op == 0x3C
            slot_at = at + 1 if loop else at + 2
            target = "g->r[13]" if loop else "0x%X" % (at + 2 + ((read(at + 1) ^ 0x80) - 0x80) & 0xFFFF)
            q = DEFAULT if loop else p
            # IBT/IWT (LMS/SMS/LM/SM with ALT1/2) behind it take more than one byte: when taken, their operand bytes come
            # from the target, so the interpreter runs them; any byte may stand here (data too)
            multi = read(slot_at) >> 4 in (0xA, 0xF)
            slot = None if multi else body(read, slot_at, q, [target])
            if slot is None or slot[2] != 1 or slot[1] != DEFAULT:   # the chip's own way here is the interpreter's
                lines += leave("0x%X" % (at + 1), "0x%02X" % op)
                break
            if loop:
                lines.append("    (void)gsu_fetch(g, 0x%X); g->r[12]--; %s GSU_DONE();" % (at + 1, zs("g->r[12]")))
                lines.append("    if (!g->z) {")
                taken_r15, next_r15 = "g->r[13]", at + 2
            else:
                off = read(at + 1)
                lines.append("    /* %s %+d */ (void)gsu_fetch(g, 0x%X); (void)gsu_fetch(g, 0x%X);" % (
                    {0x05: "BRA", 0x06: "BGE", 0x07: "BLT", 0x08: "BNE", 0x09: "BEQ", 0x0A: "BPL", 0x0B: "BMI", 0x0C: "BCC",
                     0x0D: "BCS", 0x0E: "BVC", 0x0F: "BVS"}[op], (off ^ 0x80) - 0x80, at + 1, at + 2))
                lines.append("    if (%s) {" % CONDITIONS[op])
                taken_r15, next_r15 = target, at + 3
                targets.append(int(target, 16))
            # taken: the byte behind it runs on the way, reading ahead at the target
            lines.append("        GSU_AFTER(g, %s, 0x%02X);" % (taken_r15, read(slot_at)))
            lines.append("        { const uint16_t t = %s; GSU_CHECK(t, 0x%02X);" % (taken_r15, read(slot_at)))
            lines += ["        " + x for x in slot[0]] + ["        " + x for x in prefixes(q, DEFAULT)]
            lines.append("        GSU_AFTER(g, t + 1, gsu_peek(g, t)); g->r[15] = (uint16_t)(t + 1); g->buf = gsu_peek(g, t); return; }")
            lines.append("    }")
            lines.append("    GSU_AFTER(g, 0x%X, 0x%02X);" % (next_r15, read(slot_at)))
            if loop:
                p = DEFAULT
            at = slot_at
            continue
        done = body(read, at, p, ["0x%X" % (at + 1 + k) for k in range(3)])
        if done is None:
            lines.pop()
            lines.append("    /* %04X: not in this slice */" % at)
            lines += leave("0x%X" % (at + 1), "0x%02X" % op)
            break
        code, q, size, text = done
        lines.append("    /* %s */ " % text + " ".join(code + prefixes(p, q)))
        lines.append("    GSU_AFTER(g, 0x%X, 0x%02X);" % (at + size + 1, read(at + size)))
        p, at = q, at + size
    return lines + ["}"], targets


def emit(read, entries, bank=0, prefix="gsu"):
    """C text: the functions and a table `<prefix>_blocks` (GsuBlock), sorted by address. Branch targets found on the way
    get functions too. IWT R13,#n (LOOP's target) is followed as well, the way code sets up its loops."""
    todo, done, text, rows = list(entries), set(), [], []
    while todo:
        e = todo.pop(0)
        if e in done:
            continue
        done.add(e)
        name = "%s_%02X%04X" % (prefix, bank, e)
        lines, targets = function(read, e, name)
        for line in lines:          # loops: IWT R13,#n
            if "IWT R13,#" in line:
                todo.append(int(line.split("IWT R13,#")[1][:4], 16))
        todo += targets
        text += lines
        rows.append((bank << 16 | e, name))
    rows.sort()
    text.append("static const GsuBlock %s_blocks[] = {" % prefix)
    text += ["    {0x%06Xu, %s}," % r for r in rows]
    text.append("};")
    return "\n".join(text) + "\n"


def main():
    if len(sys.argv) < 4 or sys.argv[1] in ("-h", "--help"):
        sys.exit(__doc__)
    data = open(sys.argv[1], "rb").read()
    base = int(sys.argv[2], 16)

    def read(a):
        return data[(a - base) & 0xFFFF] if 0 <= (a - base) & 0xFFFF < len(data) else 0x01

    sys.stdout.write(emit(read, [int(x, 16) for x in sys.argv[3:]]))


if __name__ == "__main__":
    main()
