# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests of tools/cafe_recomp.py and runtime/cpu/ppc_espresso.h: a made-up Wii U game (make_rpx.py) is
linked, recompiled, compiled with the project's C++ compiler and run. Checked are the things the
GameCube/Wii mode doesn't have: three threads adding to one word with lwarx/stwcx., a value handed
from one thread to another behind sync, a waiting loop that lets the scheduler in, calls into the
system and into the game's own library, and data that moves.

  python -m unittest discover -s tools/tests -p test_cafe_recomp.py -v
"""
import json
import os
import re
import struct
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [os.path.dirname(HERE), HERE]
os.environ.setdefault('RECOMP_GAME', 'brawl')
import cafe_recomp                                      # noqa: E402
import code_stamp                                       # noqa: E402
import make_rpx as m                                    # noqa: E402
import recomp                                           # noqa: E402
import rpx                                              # noqa: E402
from cxx_compiler import find_cxx                       # noqa: E402
from ppc_isa import OPCODES                             # noqa: E402

CXX = find_cxx()
ROOT = os.path.dirname(os.path.dirname(HERE))


def assemble(items):
    """Words from a list of words, label names, and (branch function, label) pairs."""
    labels, words = {}, [i for i in items if not isinstance(i, str)]
    at = 0
    for item in items:
        if isinstance(item, str):
            labels[item] = at
        else:
            at += 1
    return [w if isinstance(w, int) else w[0](4 * (labels[w[1]] - k)) for k, w in enumerate(words)], labels


GAME = [
    'start', m.BLR,
    # count_up(word, times): adds 1 to the word, safely against other threads
    'count_up', m.lwarx(5, 0, 3), m.addi(5, 5, 1), m.stwcx_(5, 0, 3), (m.bne, 'count_up'),
    m.addic_(4, 4, -1), (m.bne, 'count_up'), m.BLR,
    # send(flag, box, value) and receive(flag, box): the value first, the flag second
    'send', m.stw(5, 0, 4), m.SYNC, m.li(6, 1), m.stw(6, 0, 3), m.BLR,
    'receive', m.lwz(5, 0, 3), m.cmpwi(5, 0), (m.beq, 'receive'), m.ISYNC, m.lwz(3, 0, 4), m.BLR,
    # send_number(flag, box, n): n into both, the box first
    'send_number', m.stw(5, 0, 4), m.SYNC, m.stw(5, 0, 3), m.BLR,
    # announce(mine, other): says "I am here", then looks whether the other one is
    'announce', m.li(5, 1), m.stw(5, 0, 3), m.SYNC, m.lwz(3, 0, 4), m.BLR,
    # look(flag, box): the box, the flag, isync, the box again: that one is no older than the flag
    'look', m.lwz(7, 0, 4), m.lwz(5, 0, 3), m.ISYNC, m.lwz(6, 0, 4), m.subf(3, 5, 6), m.BLR,
    # wait_fixed(): waits for a word whose address the compiler knows. It counts its turns, so they cost what they are (no
    # ESPRESSO_WAIT): with 500 more for each, the time share the test gives it would not last
    'wait_fixed', m.lis(3, 0x1003), m.lwz(4, 0x300, 3), m.addi(5, 5, 1), m.cmpwi(4, 0), (m.beq, 'wait_fixed'), m.BLR,
    # pick(n): a switch; its table is in the data
    'pick', m.cmplwi(3, 2), (m.bgt, 'other'), 'pick_table', m.lis(4, 0), m.addi(4, 4, 0), m.slwi(3, 3, 2),
    m.lwzx(4, 4, 3), m.mtctr(4), m.BCTR,
    'case0', m.li(3, 10), m.BLR, 'case1', m.li(3, 20), m.BLR, 'case2', m.li(3, 30), m.BLR,
    'other', m.li(3, -1), m.BLR,
    # pick_far(n): the same as other compilers write it: distances from the table, named far before
    'pick_far', 'far_table', m.lis(9, 0), m.addi(9, 9, 0), m.li(4, 0), 'far_loop', m.cmplwi(3, 2), (m.bgt, 'far_other'), m.slwi(8, 3, 2),
    m.lwzx(8, 9, 8), m.add(8, 8, 9), m.mtctr(8), m.BCTR,
    'far0', m.addi(4, 4, 1), m.addi(3, 3, 1), (m.b, 'far_loop'), 'far1', m.addi(4, 4, 10), m.addi(3, 3, 1), (m.b, 'far_loop'),
    'far2', m.addi(4, 4, 100), m.addi(3, 3, 1), (m.b, 'far_loop'), 'far_other', m.mr(3, 4), m.BLR,
    # a waiting loop spread over two functions that jump to each other
    'ping', m.lwz(5, 0, 3), m.cmpwi(5, 0), (m.beq, 'pong'), m.BLR, 'pong', m.addi(6, 6, 1), (m.b, 'ping'),
    # spin(n), spin3(n): loops of one and of three instructions
    'spin', m.mtctr(3), 'spin_loop', (m.bdnz, 'spin_loop'), m.BLR,
    'spin3', m.mtctr(3), 'spin3_loop', m.addi(4, 4, 1), m.addi(4, 4, 1), (m.bdnz, 'spin3_loop'), m.BLR,
    # zero(p): clears the 32 bytes p lies in
    'zero', m.dcbz(0, 3), m.BLR,
    # reserve(word, other): stores to another address, to the reserved one, and once more; r8-r10: CR after each
    'reserve', m.lwarx(5, 0, 3), m.stwcx_(5, 0, 4), m.mfcr(8), m.lwarx(5, 0, 3), m.addi(5, 5, 1), m.stwcx_(5, 0, 3),
    m.mfcr(9), m.lis(6, 0x8000), m.mtspr(1, 6), m.stwcx_(5, 0, 3), m.mfcr(10), m.BLR,
    'last_register', m.mtspr(903, 3), m.li(3, 0), m.mfspr(3, 903), m.BLR,
    # post(flag, box, value): like send, with the lighter barrier
    'post', m.stw(5, 0, 4), m.LWSYNC, m.stw(5, 0, 3), m.BLR,
    # reserve_other(word, other): a store to another address ends the hold on the word too; r8: CR after the store to the word
    'reserve_other', m.lwarx(5, 0, 3), m.addi(5, 5, 1), m.stwcx_(5, 0, 4), m.stwcx_(5, 0, 3), m.mfcr(8), m.BLR,
    # take(): the address of a function nothing else names
    'take', m.lis(3, 0), m.addi(3, 3, 0), m.BLR, 'only', m.li(3, 88), m.BLR,
    # core(): which core this is
    'core', m.mfspr(3, 1007), m.BLR,
    # say(): calls the system's OSReport(text), then adds 1 to what it returned
    'say', m.stwu(1, -16, 1), m.mflr(0), m.stw(0, 20, 1), 'say_text', m.lis(3, 0), m.addi(3, 3, 0), 'say_call', m.bl(),
    m.addi(3, 3, 1), m.lwz(0, 20, 1), m.mtlr(0), m.addi(1, 1, 16), m.BLR,
    # help(): goes on in the game's library (a tail call)
    'help', m.b(0),
    # only a pointer in the data leads here
    'hidden', m.li(3, 77), m.BLR,
    # pairs(p, q): UGQR1 = q; loads two scaled bytes, stores them as floats, a float as a double
    'pairs', m.mtspr(897, 4), m.psq_l(1, 0, 3, 0, 1), m.psq_st(1, 8, 3, 0, 0), m.lfs(2, 8, 3), m.stfd(2, 16, 3),
    m.lfd(3, 16, 3), m.stfs(3, 24, 3), m.mfspr(3, 897), m.BLR,
    # lost(word): the scheduler comes in between lwarx and stwcx. (a loop between them): no store
    'lost', m.lwarx(5, 0, 3), m.li(6, 3), 'lost_loop', m.addic_(6, 6, -1), (m.bne, 'lost_loop'),
    m.addi(5, 5, 1), m.stwcx_(5, 0, 3), m.li(3, 0), (m.bne, 'lost_out'), m.li(3, 1), 'lost_out', m.BLR,
]
WORDS, LABELS = assemble(GAME)


def at(label):
    return 4 * LABELS[label]


def game_file():
    f = m.Rpx()
    text = f.text(WORDS)
    distances = [m.TEXT + at(label) - (m.DATA + 44) for label in ('far0', 'far1', 'far2')]
    cases = f.data(b'\0' * 16 + b'hello from a made-up game\0\0\0' + struct.pack('>4i', *distances, -1))
    table = f.symbol('', m.DATA, cases)
    code = f.symbol('', m.TEXT, text)
    for k, label in enumerate(('case0', 'case1', 'case2', 'hidden')):
        f.relocate(cases, 4 * k, code, m.ADDR32, at(label))
    f.relocate(text, at('pick_table') + 2, table, m.HA)
    f.relocate(text, at('pick_table') + 6, table, m.LO)
    f.relocate(text, at('far_table') + 2, table, m.HA, 44)
    f.relocate(text, at('far_table') + 6, table, m.LO, 44)
    f.relocate(text, at('say_text') + 2, table, m.HA, 16)
    f.relocate(text, at('say_text') + 6, table, m.LO, 16)
    f.relocate(text, at('take') + 2, code, m.HA, at('only'))
    f.relocate(text, at('take') + 6, code, m.LO, at('only'))
    f.relocate(text, at('say_call'), f.imports('coreinit', ['OSReport'])[0], m.REL24)
    f.relocate(text, at('help'), f.imports('helper', ['Help'])[0], m.REL24)
    f.exports({name: (text, m.TEXT + at(name)) for name in
               ('start', 'count_up', 'send', 'receive', 'send_number', 'announce', 'look', 'wait_fixed', 'pick', 'pick_far', 'ping', 'pong', 'spin',
                'spin3', 'zero', 'reserve', 'reserve_other', 'last_register', 'post', 'take', 'core', 'say', 'help', 'pairs', 'lost')})
    return f.build()


def library_file():
    f = m.Rpx(program=False)
    text = f.text([m.lis(3, 0), m.lwz(3, 0, 3), m.BLR])
    data = f.data(struct.pack('>4I', 1, 2, 3, 4))
    f.exports({'Help': (text, m.TEXT)})
    value = f.symbol('', m.DATA + 8, data)
    f.relocate(text, 2, value, m.HA)
    f.relocate(text, 6, value, m.LO)
    return f.build()


def linked_game():
    """The library is placed out of a branch's reach, and is one whose data moves."""
    return rpx.link([rpx.Module(game_file(), 'game.rpx'), rpx.Module(library_file(), 'helper.rpl')],
                    floating=('helper',), place_code={'helper': 0x0A000000})


HARNESS = r'''
#include "cafe_code.h"
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <vector>
#ifdef _WIN32
extern "C" __declspec(dllimport) void* __stdcall VirtualAlloc(void*, size_t, unsigned long, unsigned long);
static uint8_t* Reserve() { return (uint8_t*)VirtualAlloc(nullptr, 1ull << 32, 0x2000, 1); }
static void Commit(uint8_t* p, size_t n) { if (!VirtualAlloc(p, n, 0x1000, 4)) exit(3); }
#else
#include <sys/mman.h>
static uint8_t* Reserve() { return (uint8_t*)mmap(nullptr, 1ull << 32, PROT_READ | PROT_WRITE,
                                                  MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0); }
static void Commit(uint8_t*, size_t) {}
#endif
extern "C" PPCGuestVars g_ppcGuest;
PPCGuestVars g_ppcGuest;
static uint8_t* base;
static std::atomic<int> schedulerCalls;
static std::atomic<uint32_t> setWhenAsked;   // a word the "scheduler" sets to 1 (another thread's work)
static bool otherCoreWrites = false;         // ... or another core does, and no switch happens here

static PPCFunc Find(uint32_t address)
{
    for (uint32_t i = 0; i < g_cafeFunctionCount; i++)
        if (g_cafeFunctions[i].guest == address) return g_cafeFunctions[i].host;
    for (uint32_t i = 0; i < g_cafeImportCount; i++)
        if (g_cafeImportNames[i].address == address) return g_cafeImports[i];
    printf("no function at %08x\n", address);
    exit(4);
}
extern "C" PPCFunc ppc_lookup(uint32_t address) { return Find(address); }
extern "C" void ppc_call_indirect(PPCContext& ctx, uint8_t* b, uint32_t address) { Find(address)(ctx, b); }
extern "C" void ppc_check_irq(PPCContext& ctx, uint8_t* b)
{
    schedulerCalls++;
    if (setWhenAsked) st32n(b, setWhenAsked, 1);
    if (!otherCoreWrites) ctx.reserve = 0;   // (as after a thread switch)
    espresso(ctx).cycles_left = 1000;
}
extern "C" uint32_t mmio_read8(uint32_t) { exit(5); }
extern "C" uint32_t mmio_read16(uint32_t) { exit(5); }
extern "C" uint32_t mmio_read32(uint32_t) { exit(5); }
extern "C" void mmio_write8(uint32_t, uint32_t) { exit(5); }
extern "C" void mmio_write16(uint32_t, uint32_t) { exit(5); }
extern "C" void mmio_write32(uint32_t, uint32_t) { exit(5); }
extern "C" void gx_pipe_flush() { exit(5); }
extern "C" void ppc_lr_jump(PPCContext&, uint8_t*, uint32_t) { exit(6); }   // (no call here comes back elsewhere)

// The runtime's OSReport: prints, and returns the text's length
static void Report(PPCContext& ctx, uint8_t* b)
{
    const char* text = (const char*)b + ctx.r[3];
    printf("OSReport: %s\n", text);
    ctx.r[3] = (uint32_t)strlen(text);
}
static EspressoContext Fresh(uint32_t core)
{
    EspressoContext c{};
    c.core = core;
    c.cycles_left = 1000;
    c.ppc.r[1] = 0x10020000u + 0x1000u * (core + 1) - 64;
    c.ppc.lr = 0xDEAD0000;
    return c;
}
static uint32_t Call(uint32_t core, uint32_t address, uint32_t a = 0, uint32_t b = 0, uint32_t c = 0)
{
    EspressoContext e = Fresh(core);
    e.ppc.r[3] = a; e.ppc.r[4] = b; e.ppc.r[5] = c;
    Find(address)(e.ppc, base);
    return e.ppc.r[3];
}

int main(int, char** argv)
{
    base = Reserve();
    Commit(base + 0x00E00000, 0x10000);
    Commit(base + 0x02000000, 0x10000);
    Commit(base + 0x0A000000, 0x10000);
    Commit(base + 0x10000000, 0x40000);
    FILE* f = fopen(argv[1], "rb");
    for (uint32_t head[2]; fread(head, 4, 2, f) == 2;)
        if (fread(base + head[0], 1, head[1], f) != head[1]) return 2;
    fclose(f);
    for (uint32_t i = 0; i < g_cafeImportCount; i++)
        if (!strcmp(g_cafeImportNames[i].name, "OSReport")) g_cafeImports[i] = Report;

    const uint32_t word = 0x10030000, flag = 0x10030100, box = 0x10030200;
    {
        std::vector<std::thread> cores;
        std::atomic<int> ready{0};
        for (uint32_t core = 0; core < 3; core++)
            cores.emplace_back([&, core] {
                for (ready++; ready.load() < 3;) std::this_thread::yield();   // (all at once)
                Call(core, COUNT_UP, word, 200000);
            });
        for (std::thread& t : cores) t.join();
        printf("counted %u\n", ld32n(base, word));
    }
    {
        // many rounds: a wrong order between the value and the flag would show an old value
        int wrong = 0;
        for (uint32_t round = 1; round <= 2000; round++)
        {
            st32n(base, flag, 0);
            uint32_t got = 0;
            std::thread receiver([&] { got = Call(1, RECEIVE, flag, box); });
            Call(0, SEND, flag, box, round);
            receiver.join();
            wrong += got != round;
        }
        printf("handed over, %d wrong\n", wrong);
    }
    {
        // two cores announce themselves and look for each other: at least one has to see the other.
        // Without sync both can miss: a PC's processor too lets a load pass an earlier store.
        std::atomic<int> arrived{0};
        uint32_t seen[2];
        int bothMissed = 0;
        const auto meet = [&](int count) {
            arrived++;
            for (int spins = 0; arrived.load() < count; spins++) if (spins > 2000) std::this_thread::yield();
        };
        const auto player = [&](uint32_t me) {
            for (int round = 0; round < 20000; round++)
            {
                st32n(base, me ? box : flag, 0);
                meet(4 * round + 2);
                seen[me] = Call(me, ANNOUNCE, me ? box : flag, me ? flag : box);
                meet(4 * round + 4);
                if (me == 0) bothMissed += !seen[0] && !seen[1];
            }
        };
        std::thread second(player, 1);
        player(0);
        second.join();
        printf("announced, %d times nobody saw the other\n", bothMissed);
    }
    {
        // one thread alone, waiting for a word only the scheduler's next thread would set
        schedulerCalls = 0;
        st32n(base, flag, 0);
        st32n(base, box, 5);
        setWhenAsked = flag;
        const uint32_t got = Call(0, RECEIVE, flag, box);
        setWhenAsked = 0;
        printf("waited, got %u, scheduler asked %d time\n", got, (int)schedulerCalls);
    }
    {
        // another core writes the box, then the flag, all the time: whoever saw flag n sees box n or
        // later. Without isync the compiler gives back the box it read before the flag.
        std::atomic<bool> done{false};
        st32n(base, flag, 0);
        st32n(base, box, 0);
        std::thread writer([&] { for (uint32_t n = 1; !done; n++) Call(0, SEND_NUMBER, flag, box, n); });
        int old = 0;
        for (int i = 0; i < 3000000; i++) old += (int)Call(1, LOOK, flag, box) < 0;
        done = true;
        writer.join();
        printf("looked again, %d times something old\n", old);
    }
    {
        // the flag comes from another core and the time share lasts: the loop itself has to see it
        // (left to itself the compiler reads such a word again only after the scheduler was here)
        schedulerCalls = 0;
        st32n(base, 0x10030300, 0);
        std::atomic<bool> started{false};
        std::thread setter([&] {
            while (!started) std::this_thread::yield();
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            st32n(base, 0x10030300, 1);
        });
        EspressoContext e = Fresh(1);
        e.cycles_left = 0x7FFFFFFF;
        started = true;
        Find(WAIT_FIXED)(e.ppc, base);
        setter.join();
        printf("saw the flag, scheduler asked %d times\n", (int)schedulerCalls);
    }
    {
        // the same wait, the loop spread over two functions
        schedulerCalls = 0;
        st32n(base, flag, 0);
        setWhenAsked = flag;
        Call(0, PING, flag);
        setWhenAsked = 0;
        printf("waited in two functions, scheduler asked %d time\n", (int)schedulerCalls);
        schedulerCalls = 0;
        Call(0, SPIN, 10000);
        const int one = schedulerCalls;
        schedulerCalls = 0;
        Call(0, SPIN3, 10000);
        printf("spun, scheduler asked %d and %d times\n", one, (int)schedulerCalls);
        // (two functions that jump to each other must not use up the stack, whatever the compiler does)
        st32n(base, flag, 0);
        EspressoContext e = Fresh(0);
        e.ppc.r[3] = flag;
        e.cycles_left = 30000000;
        setWhenAsked = flag;
        Find(PING)(e.ppc, base);
        setWhenAsked = 0;
        printf("turned %s\n", e.ppc.r[6] > 10000000 ? "often" : "too rarely");
    }
    memset(base + box, 0xFF, 128);
    Call(0, ZERO, box + 40);
    printf("cleared %d %d %d %d\n", ld8n(base, box + 31), ld8n(base, box + 32), ld8n(base, box + 63), ld8n(base, box + 64));
    {
        EspressoContext e = Fresh(0);
        st32n(base, word, 5);
        st32n(base, box, 5);
        e.ppc.r[3] = word; e.ppc.r[4] = box;
        Find(RESERVE)(e.ppc, base);
        printf("CR %x %x %x, words %u %u\n", e.ppc.r[8] >> 28, e.ppc.r[9] >> 28, e.ppc.r[10] >> 28, ld32n(base, word), ld32n(base, box));
        e = Fresh(0);
        e.ppc.r[3] = word; e.ppc.r[4] = box;
        Find(RESERVE_OTHER)(e.ppc, base);
        printf("CR %x, words %u %u\n", e.ppc.r[8] >> 28, ld32n(base, word), ld32n(base, box));
    }
    printf("UGQR7 %x\n", Call(0, LAST_REGISTER, 0x70007));
    printf("only %u\n", Call(0, Call(0, TAKE)));
    printf("pick_far %u %u %u\n", Call(0, PICK_FAR, 0), Call(0, PICK_FAR, 1), Call(0, PICK_FAR, 2));
    printf("pick %u %u %u %d\n", Call(0, PICK, 0), Call(0, PICK, 1), Call(0, PICK, 2), (int)Call(0, PICK, 3));
    printf("core %u %u %u\n", Call(0, CORE), Call(1, CORE), Call(2, CORE));
    printf("say %u\n", Call(0, SAY));
    printf("hidden %u\n", Call(0, ld32n(base, 0x1000000C)));
    printf("help %u\n", Call(0, HELP));
    // the library's data moves: the loader writes the new address into its instructions
    st32n(base, 0x10038000, 44);
    st16n(base, 0x0A000002, 0x1004); st16n(base, 0x0A000006, 0x8000);   // 0x10040000 - 0x8000
    printf("help %u after its data moved\n", Call(0, HELP));
    st8n(base, box, 200); st8n(base, box + 1, 3);
    const uint32_t gqr = Call(0, PAIRS, box, 0x01040000);   // load: unsigned bytes, halved
    printf("pairs %g %g %g, UGQR1 %08x\n", espresso_ldf32(base, box + 8), espresso_ldf32(base, box + 12),
           espresso_ldf32(base, box + 24), gqr);
    {
        EspressoContext e = Fresh(0);
        st32n(base, word, 8);
        e.ppc.r[3] = word;
        Find(LOST)(e.ppc, base);
        const uint32_t undisturbed = e.ppc.r[3];
        e = Fresh(0);
        e.ppc.r[3] = word;
        e.cycles_left = 1;                    // the scheduler comes in inside the loop
        Find(LOST)(e.ppc, base);
        printf("stored %u, after a thread switch %u, word %u\n", undisturbed, e.ppc.r[3], ld32n(base, word));
        // the reservation still stands, but another core has changed the word in between
        e = Fresh(0);
        e.ppc.r[3] = word;
        e.cycles_left = 1;
        setWhenAsked = word;
        otherCoreWrites = true;
        Find(LOST)(e.ppc, base);
        printf("after another core's write %u, word %u\n", e.ppc.r[3], ld32n(base, word));
    }
}
'''

EXPECTED = '''counted 600000
handed over, 0 wrong
announced, 0 times nobody saw the other
waited, got 5, scheduler asked 1 time
looked again, 0 times something old
saw the flag, scheduler asked 0 times
waited in two functions, scheduler asked 1 time
spun, scheduler asked 9 and 29 times
turned often
cleared 255 0 0 255
CR 0 2 1, words 6 5
CR 0, words 6 5
UGQR7 70007
only 88
pick_far 111 110 100
pick 10 20 30 -1
core 0 1 2
OSReport: hello from a made-up game
say 26
hidden 77
help 3
help 44 after its data moved
pairs 100 1.5 100, UGQR1 01040000
stored 1, after a thread switch 0, word 9
after another core's write 0, word 1
'''


def build_and_run(options=('-O2',)):
    linked = linked_game()
    program = cafe_recomp.CafeProgram(linked)
    exports = linked.by_name['game'].functions
    with tempfile.TemporaryDirectory() as folder:
        for name, text in {**cafe_recomp.generate(program), 'main.cpp': HARNESS}.items():
            with open(os.path.join(folder, name), 'w', encoding='utf-8') as out:
                out.write(text)
        with open(os.path.join(folder, 'memory.bin'), 'wb') as out:
            for address, data, _ in linked.segments():
                out.write(struct.pack('<2I', address, len(data)) + data)
        exe = os.path.join(folder, 't.exe')
        sources = [os.path.join(folder, n) for n in sorted(os.listdir(folder)) if n.endswith('.cpp')]
        threads = [] if os.name == 'nt' else ['-pthread']
        subprocess.run([*CXX, '-std=c++20', *options, *threads, '-I', os.path.join(ROOT, 'runtime', 'cpu'), '-I', folder,
                        *(f'-D{name.upper()}=0x{address:X}u' for name, address in exports.items()), '-o', exe, *sources],
                       check=True)
        done = subprocess.run([exe, os.path.join(folder, 'memory.bin')], capture_output=True, text=True, timeout=120)
        return done.returncode, done.stdout


@unittest.skipUnless(CXX, 'no C++ compiler on PATH')
class RunningTest(unittest.TestCase):
    def test_the_game_runs(self):
        for options in (('-O2',), ('-O0',)):
            with self.subTest(options=options):
                self.assertEqual(build_and_run(options), (0, EXPECTED))


@unittest.skipUnless(CXX, 'no C++ compiler on PATH')
class Arm64Test(unittest.TestCase):
    """An ARM processor moves loads and stores past each other far more freely than a PC's, so a missing
    barrier shows there first; a PC emulating one keeps its own stricter order and shows nothing.
    So the instructions themselves are checked."""
    def test_the_barriers_are_in_the_code(self):
        program = cafe_recomp.CafeProgram(linked_game())
        with tempfile.TemporaryDirectory() as folder:
            for name, text in cafe_recomp.generate(program).items():
                with open(os.path.join(folder, name), 'w', encoding='utf-8') as out:
                    out.write(text)
            target = [*CXX, '--target=aarch64-linux-gnu', '-ffreestanding', '-nostdlibinc', '-std=c++20', '-O2', '-S', '-o', '-',
                      '-DPPC_GAME_DLL']
            probe = subprocess.run([*target, '-x', 'c++', os.devnull], capture_output=True, text=True)
            if probe.returncode:
                self.skipTest('this compiler does not write ARM64 code')
            code = subprocess.run([*target, '-I', os.path.join(ROOT, 'runtime', 'cpu'), '-I', folder,
                                   os.path.join(folder, 'cafe_code_000.cpp')], capture_output=True, text=True, check=True).stdout
        for label, wanted in (('send', ['str', 'dmb ish', 'str']), ('post', ['str', 'dmb ish', 'str']), ('announce', ['str', 'dmb ish', 'ldr']),
                              ('look', ['ldr', 'ldr', 'dmb ishld', 'ldr'])):
            body = re.search(rf'^\w*fn_{m.TEXT + at(label):08X}\w*:(.*?)^\s*ret$', code, re.S | re.M).group(1)
            # accesses to the game's memory: base (x1) plus an address
            found = [' '.join(line.split()) for line in body.splitlines()
                     if re.match(r'\s*(dmb|(ldr|str)\s+w\d+, \[x1, )', line)]
            self.assertEqual([f if f.startswith('dmb') else f[:3] for f in found], wanted, label)


class AnalysisTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.program = cafe_recomp.CafeProgram(linked_game())

    def test_functions_are_found_without_a_recipe(self):
        game, helper = self.program.functions
        starts = {f['start'] - m.TEXT for f in game}
        for name in ('start', 'count_up', 'send', 'receive', 'send_number', 'announce', 'look', 'wait_fixed', 'pick', 'pick_far', 'ping', 'pong',
                     'spin', 'spin3', 'take', 'only', 'core', 'say', 'help', 'hidden', 'pairs', 'lost'):
            self.assertIn(at(name), starts, name)
        self.assertNotIn(at('case1'), starts)          # a switch's case is no function
        self.assertEqual([f['start'] for f in helper], [0x0A000000])
        self.assertEqual({f['start'] - m.TEXT: f.get('name') for f in game}[at('say')], 'say')

    def test_a_function_only_an_instruction_pair_names(self):
        """Nothing else says that a function starts there: the code before it runs on into it."""
        f = m.Rpx()
        text = f.text([m.lis(3, 0), m.addi(3, 3, 0), m.BLR, m.li(4, 1), m.li(5, 2), m.BLR])
        code = f.symbol('', m.TEXT, text)
        f.relocate(text, 2, code, m.HA, 16)
        f.relocate(text, 6, code, m.LO, 16)
        f.exports({'take': (text, m.TEXT), 'before': (text, m.TEXT + 12)})
        program = cafe_recomp.CafeProgram(rpx.link([rpx.Module(f.build(), 'g.rpx')]))
        self.assertEqual([x['start'] - m.TEXT for x in program.functions[0]], [0, 12, 16])

    def test_summary(self):
        summary = self.program.summary()
        self.assertEqual(summary['in_functions'], summary['code_words'])
        self.assertEqual((summary['not_instructions'], summary['jumps_through_a_register']), (0, []))

    def test_calls_are_direct(self):
        """A far call goes to the function itself, a system call to its import."""
        code = cafe_recomp.generate(self.program)['cafe_code_000.cpp']
        self.assertIn('ESPRESSO_TAIL(fn_0A000000);', code)
        self.assertIn('imp_0_coreinit_OSReport(ctx, base);', code)
        self.assertNotIn('PPC_CALL_INDIRECT(0x', code)
        # and none of its loads and stores asks whether it means a hardware register
        self.assertNotRegex(code, r'(?<!espresso_)\b(ld|st)(f32|f64|64)\(|mmio')

    def test_damaged_code_is_refused_not_a_crash(self):
        def recompiled(f, **kw):
            linked = rpx.link([rpx.Module(m_file, name) for m_file, name in f], **kw)
            return cafe_recomp.generate(cafe_recomp.CafeProgram(linked))
        f = m.Rpx()                                    # two bytes after the last instruction: no part of it
        f.text([m.li(3, 1), m.BLR], extra=b'\x4E\x80')
        self.assertIn('fn_02000000', recompiled([(f.build(), 'g.rpx')])['cafe_tables.cpp'])
        f = m.Rpx(program=False)                       # a moving address in something without an immediate
        text = f.text([m.mr(3, 4), m.BLR])
        f.relocate(text, 2, f.symbol('', m.DATA, f.data(b'\0' * 8)), m.LO)
        with self.assertRaisesRegex(rpx.RpxError, 'damaged code'):
            recompiled([(game_file(), 'game.rpx'), (f.build(), 'helper.rpl')], floating=('helper',))


class CoverageTest(unittest.TestCase):
    def test_every_instruction_has_a_translation(self):
        """All the decoder knows, but fsqrt(s): no processor of this family has those."""
        missing = {name for name, *_ in OPCODES if name not in recomp.INSTRUCTION_TRANSLATORS}
        self.assertEqual(missing, {'fsqrt', 'fsqrts'})

    def test_cache_lines(self):
        """Of the instructions about the data cache only dcbz does something a program can see."""
        def dcb(xo):
            return 31 << 26 | 3 << 16 | 4 << 11 | xo << 1
        body = self.body(dcb(86), dcb(54), dcb(278), dcb(246), m.dcbz(3, 4), m.BLR)
        self.assertEqual(sum('ea' in line for line in body), 1, body)
        self.assertEqual(sum('espresso_dcbz(base, ea);' in line for line in body), 1, body)

    def body(self, *code):
        """The lines written for some instructions."""
        class Unit:
            far_jumps, words = {}, code

            def __init__(self):
                self.dol = self

            def read32(self, address):
                return self.words[address // 4] if address < 4 * len(self.words) else None

            def is_func(self, address):
                return False
        return [e.strip() for e in cafe_recomp.EspressoGen(Unit(), {'start': 0, 'end': 4 * len(code)}).gen().entries]

    def test_barriers(self):
        self.assertEqual(self.body(m.SYNC, m.LWSYNC, m.EIEIO, m.ISYNC, m.BLR)[1:5],
                         ['ESPRESSO_SYNC();', 'ESPRESSO_LWSYNC();', 'ESPRESSO_LWSYNC();', 'ESPRESSO_ISYNC();'])


class WaitingLoopTest(unittest.TestCase):
    """cafe_recomp.only_waits: loops that can do nothing but wait."""
    ISYNC, LOAD, IS_1 = 0x4C00012C, 0x801E0000, 0x2C000001           # isync; lwz r0, 0(r30); cmpwi r0, 1

    @staticmethod
    def back(words, options=12):                                     # beq (12) to the loop's beginning
        return 16 << 26 | options << 21 | 2 << 16 | (-4 * words & 0xFFFC)

    def waits(self, *loop):
        def words(address):
            return loop[address // 4] if 0 <= address < 4 * len(loop) else None
        return cafe_recomp.only_waits(words, 0, 4 * (len(loop) - 1))

    def test_loops_that_wait(self):
        self.assertTrue(self.waits(self.ISYNC, self.LOAD, self.IS_1, self.back(3)))          # The Wonderful 101's
        self.assertTrue(self.waits(self.LOAD, self.IS_1, self.back(2)))
        self.assertTrue(self.waits(self.LOAD, 0x54006FFF, self.back(2)))                      # rlwinm. r0, r0, 13, 31, 31
        self.assertTrue(self.waits(self.LOAD, 0x80600004, self.IS_1, self.back(3)))           # lwz r3, 4(0)
        self.assertTrue(self.waits(self.LOAD, self.IS_1, 0x41820010, 0x4BFFFFF4))             # beq out; b back
        self.assertTrue(self.waits(self.LOAD, 0x7C001800, self.back(2)))                      # cmpw r0, r3: r3 stays

    def test_loops_that_do_something(self):
        for what, loop in {
                'nothing read': (self.IS_1, self.back(1)),
                'a store': (self.LOAD, 0x901E0004, self.IS_1, self.back(3)),
                'a call': (self.LOAD, 0x48001001, self.IS_1, self.back(3)),
                'a pointer that moves on': (0x807E0000, 0x3BDE0004, 0x2C030001, self.back(3)),           # lwz r3, 0(r30); addi r30, r30, 4
                'a load that moves on': (0x847E0004, 0x2C030001, self.back(2)),                           # lwzu
                'a count': (self.LOAD, 0x38A50001, self.IS_1, self.back(3)),                              # addi r5, r5, 1
                'CTR': (self.LOAD, self.IS_1, self.back(2, 16)),                                          # bdnz
                'a list walked': (0x83DE0000, 0x2C1E0000, self.back(2)),                                  # lwz r30, 0(r30)
                'the turn before': (0x2C000001, self.LOAD, self.back(2)),                                 # compares what the last turn read
                'the time': (0x7C6C42E6, self.LOAD, self.IS_1, self.back(3)),                             # mftb r3
                'a way round inside': (self.LOAD, self.IS_1, 0x41820008, self.ISYNC, self.back(4)),
                'too long to look at': (self.LOAD, *[self.ISYNC] * 12, self.IS_1, self.back(14))}.items():
            self.assertFalse(self.waits(*loop), what)

    def test_the_code_says_so(self):
        body = CoverageTest.body(self, self.ISYNC, self.LOAD, self.IS_1, self.back(3), m.BLR)
        self.assertTrue(any('ESPRESSO_WAIT(4);' in line for line in body), body)
        body = CoverageTest.body(self, 0x38A50001, self.LOAD, self.IS_1, self.back(3), m.BLR)
        self.assertTrue(any('ESPRESSO_SPEND(4);' in line for line in body), body)


class GameCubeWiiUntouchedTest(unittest.TestCase):
    def test_the_stamp_does_not_know_the_wii_u(self):
        """A GameCube/Wii build uses none of the Wii U files, so they can change without making
        every player build every game again."""
        self.assertFalse({s for s in code_stamp.generator_scripts() if 'cafe' in s or 'rpx' in s})
        self.assertFalse([f for f in code_stamp.LIB_FILES + code_stamp.GEN_DATA if 'espresso' in f])
        with open(os.path.join(ROOT, 'runtime', 'cpu', 'ppc_context.h'), encoding='utf-8') as header:
            self.assertNotIn('espresso', header.read().lower())


class CommandLineTest(unittest.TestCase):
    def test_folder_in_files_out(self):
        with tempfile.TemporaryDirectory() as folder:
            for name, data in (('game.rpx', game_file()), ('helper.rpl', library_file())):
                with open(os.path.join(folder, name), 'wb') as out:
                    out.write(data)
            output = os.path.join(folder, 'out')
            os.mkdir(output)
            open(os.path.join(output, 'cafe_code_007.cpp'), 'w').close()     # (from an earlier, longer build)
            done = subprocess.run([sys.executable, os.path.join(ROOT, 'tools', 'cafe_recomp.py'), folder, output],
                                  capture_output=True, text=True, check=True)
            self.assertIn('1 system functions', done.stdout)
            self.assertEqual(sorted(os.listdir(output)), ['cafe_code.h', 'cafe_code_000.cpp', 'cafe_image.bin',
                                                          'cafe_tables.cpp', 'functions.json', 'report.json'])
            with open(os.path.join(output, 'report.json'), encoding='utf-8') as report:
                self.assertEqual(json.load(report)['missing'], [])


if __name__ == '__main__':
    unittest.main()
