#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Checks what tools/gameboy/sm83.py says each instruction does against SingleStepTests/sm83, a
source independent of SameBoy: 1,000 random cases per opcode, each with the registers and memory
before and after and what the processor did in every machine cycle.

The tests aren't part of this repository (MIT licence, about 190 MB):
  https://github.com/SingleStepTests/sm83
Usage: python tools/gb_test/sst_check.py <sm83 clone> --work <folder> [--clang clang]
HALT, STOP and the opcodes that don't exist aren't translated, so they aren't checked here.
"""
import argparse
import json
import os
import struct
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'gameboy'))
import sm83  # noqa: E402

RUNNER = r'''
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef struct { uint16_t addr; uint8_t v, kind; } Cycle;   /* kind 0 nothing, 1 read, 2 write */
static uint8_t mem[65536];
static Cycle log_[64];
static int n_, ei_;
static void add(uint16_t a, uint8_t v, uint8_t k) { if (n_ < 64) log_[n_++] = (Cycle){ a, v, k }; }
static int next(GbrCtx* c, uint16_t pc, uint8_t op) { return 0; }
static void imm(GbrCtx* c, uint16_t pc, uint8_t v) { add(pc, v, 1); }
static uint8_t rd(GbrCtx* c, uint16_t a) { add(a, mem[a], 1); return mem[a]; }
static void wr(GbrCtx* c, uint16_t a, uint8_t v) { mem[a] = v; add(a, v, 2); }
static void idle(GbrCtx* c) { add(0, 0, 0); }
static void oam(GbrCtx* c, uint16_t a) { add(0, 0, 0); }
static void ei(GbrCtx* c) { ei_ = 1; }
static const GbrHost host = { next, imm, rd, wr, idle, oam, ei };
static uint16_t u16(FILE* f) { int a = fgetc(f); return (uint16_t)(a | fgetc(f) << 8); }
int main(int argc, char** argv)
{
    FILE* f = fopen(argv[1], "rb");
    long tests = 0, bad = 0, cycles = 0;
    while (fgetc(f) != EOF)
    {
        uint16_t r[6], want[6];
        uint8_t ime = (uint8_t)fgetc(f), wantIme, wantEi;
        for (int i = 0; i < 6; i++) r[i] = u16(f);
        int n = u16(f);
        while (n--) { uint16_t a = u16(f); mem[a] = (uint8_t)fgetc(f); }
        n_ = 0; ei_ = 0;
        GbrCtx c = { r, &ime, &host, 0 };
        const uint8_t op = rd(&c, r[5]);
        r[5]++;
        ops[op](&c);
        wantIme = (uint8_t)fgetc(f); wantEi = (uint8_t)fgetc(f);
        for (int i = 0; i < 6; i++) want[i] = u16(f);
        int ok = !memcmp(r, want, sizeof r) && ime == wantIme && ei_ == wantEi;
        n = u16(f);
        while (n--) { uint16_t a = u16(f); if (mem[a] != (uint8_t)fgetc(f)) ok = 0; }
        n = u16(f);
        if (n != n_) ok = 0;
        for (int i = 0; i < n; i++)
        {
            uint16_t a = u16(f); uint8_t v = (uint8_t)fgetc(f), k = (uint8_t)fgetc(f);
            if (i < n_ && (log_[i].kind != k || (k && (log_[i].addr != a || log_[i].v != v)))) ok = 0;
        }
        tests++; cycles += n; bad += !ok;
        if (!ok && bad <= 20) printf("opcode %02x: wrong (case %ld)\n", op, tests);
    }
    printf("%ld cases, %ld machine cycles, %ld wrong\n", tests, cycles, bad);
    return bad != 0;
}
'''


def regs(s):
    return struct.pack('<6H', s['a'] << 8 | s['f'], s['b'] << 8 | s['c'], s['d'] << 8 | s['e'], s['h'] << 8 | s['l'],
                       s['sp'], s['pc'])


def ram(s):
    return struct.pack('<H', len(s['ram'])) + b''.join(struct.pack('<HB', a, v) for a, v in s['ram'])


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('tests')
    ap.add_argument('--work', required=True)
    ap.add_argument('--clang', default='clang')
    a = ap.parse_args()
    os.makedirs(a.work, exist_ok=True)
    src = ['#include "gbr_abi.h"']
    table = []
    for op in range(256):
        body = sm83.emit(bytes([op]), sm83.Dynamic())
        table.append(f'op{op:02x}' if body else '0')
        if body:
            src.append(f'static void op{op:02x}(GbrCtx* c) {{ uint16_t* const r = c->r; const GbrHost* const h = c->h; {body} }}')
    src.append(f'static void (*const ops[256])(GbrCtx*) = {{ {", ".join(table)} }};')
    c_file, exe = os.path.join(a.work, 'sst.c'), os.path.join(a.work, 'sst.exe')
    with open(c_file, 'w') as f:
        f.write('\n'.join(src) + RUNNER)
    subprocess.check_call([a.clang, '-O2', '-w', '-I', os.path.join(HERE, '..', '..', 'runtime', 'gameboy'), c_file, '-o', exe])
    data = os.path.join(a.work, 'sst.bin')
    files = 0
    with open(data, 'wb') as out:
        for op in range(512):
            code = op & 0xFF
            if op < 256 and (code in sm83.HANDED_OVER or code == 0xCB):
                continue
            name = f'{code:02x}.json' if op < 256 else f'cb {code:02x}.json'
            with open(os.path.join(a.tests, 'v1', name)) as f:
                cases = json.load(f)
            files += 1
            for t in cases:
                i, e = t['initial'], t['final']
                out.write(b'T' + bytes([i['ime']]) + regs(i) + ram(i) + bytes([e['ime'], e.get('ei', 0)]) + regs(e) + ram(e))
                out.write(struct.pack('<H', len(t['cycles'])))
                for addr, v, what in t['cycles']:
                    out.write(struct.pack('<HBB', addr or 0, v or 0, 1 if 'r' in what else 2 if 'w' in what else 0))
    print(f'{files} opcodes')
    sys.exit(subprocess.call([exe, data]))


if __name__ == '__main__':
    main()
