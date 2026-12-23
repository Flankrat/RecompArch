// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_nes_test: .nes files and cartridges with switched banks (tools/nes, runtime/nes,
// runtime/m6502/m6502_blocks.h).
//
//   1. The program's reader of .nes files says the same as the recompiler's (tools/nes/nes_file.py)
//      about good, odd and damaged files.
//   2. Recompiled code from cartridges with banks of 2 to 32 KB, against the interpreter: same
//      registers, same memory, same bus accesses at the same moments, also where the program
//      switches away the bank it is running in, and where a bank is mapped at two addresses.
// Files and cartridges are made by tools/nes_test/make_tests.py.
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

#define M6502_IMPLEMENT
#include "board.h"
#include "m6502/m6502_blocks.h"
#include "m6502_interp.inc" // made by tools/m6502/gen_interp.py
#include "nes/nes_file.h"

struct TestPiece
{
    uint32_t place;
    const uint8_t* bytes;
    uint32_t size;
};
struct TestStart
{
    uint32_t addr, place;
};
struct TestCartridge
{
    uint32_t mapper;
    const uint8_t* header;
    uint32_t prg_size;
    const TestPiece* pieces;
    size_t piece_count;
    const TestStart* starts;
    size_t start_count;
    const M6502Block* blocks;
    size_t block_count;
};
struct TestFile
{
    uint8_t header[16];
    uint32_t header_size, size, kind, result, said[17];
};
#include "nes_tests.inc" // made by tools/nes_test/make_tests.py

static int g_failed = 0;

static void Fail(const std::string& what)
{
    if (++g_failed <= 20)
        printf("FAILED: %s\n", what.c_str());
}

static uint64_t g_rng = 1;
static uint32_t Rnd()
{
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 7;
    g_rng ^= g_rng << 17;
    return (uint32_t)(g_rng >> 16);
}

// ---- 1. files ----

static void TestFiles()
{
    uint32_t good = 0;
    for (const TestFile& t : files)
    {
        const std::string name = "file " + std::to_string(&t - files);
        std::vector<uint8_t> data(t.header, t.header + t.header_size);
        for (uint32_t k = 0; k < t.size; k++)
            data.push_back(t.kind ? (uint8_t)(k * 31 + (k >> 8)) : 0);
        data.shrink_to_fit(); // so that a memory checker sees a read behind the end
        NesFile f;
        const NesFileResult result = nes_file_read(data.data(), data.size(), &f);
        if ((uint32_t)result != t.result)
        {
            Fail(name + ": result " + std::to_string(result) + " instead of " + std::to_string(t.result));
            continue;
        }
        if ((result == NES_FILE_OK) != !*nes_file_message(result))
            Fail(name + ": the message");
        good += result == NES_FILE_OK;
        const uint32_t said[17] = {f.trainer_size, f.prg_size, f.chr_size, f.version, f.mapper, f.submapper, f.misc_size, f.extra_size, f.prg_ram,
                                   f.prg_save_ram, f.chr_ram, f.chr_save_ram, f.mirroring, f.battery, f.console, f.timing, f.expansion};
        if (memcmp(said, t.said, sizeof said) != 0)
            Fail(name + ": both readers take it, but say different things");
        if (result != NES_FILE_OK)
            continue;
        const uint8_t* at = data.data() + 16;
        const bool right = f.trainer == (f.trainer_size ? at : nullptr) && f.prg == at + f.trainer_size &&
                           f.chr == (f.chr_size ? f.prg + f.prg_size : nullptr);
        if (!right)
            Fail(name + ": a part of it is in the wrong place");
    }
    const uint32_t count = sizeof files / sizeof files[0];
    printf(".nes files: %u, %u of them good\n", count, good);
    if (good < 50 || count - good < 50)
        Fail("too few good or too few damaged files to mean anything");
}

// ---- 2. banks ----

static const uint64_t kNever = ~0ull;

struct Side
{
    M6502 cpu;
    Board board;
};

using Blocks = std::unordered_map<uint64_t, const M6502Block*>;
static uint64_t Key(uint32_t addr, uint32_t place) { return (uint64_t)place << 32 | addr; }

static uint64_t g_native = 0, g_native_cycles = 0, g_cycles = 0, g_switched = 0, g_not_whole = 0;

static void RunTurn(Side& s, const Blocks* blocks)
{
    M6502* c = &s.cpu;
    if (!blocks)
        return m6502_run(c);
    while (c->cycles < c->limit)
    {
        const M6502Block* b = nullptr;
        const uint32_t place = board_where(&s.board, c->pc);
        if (!c->interrupt && !c->jammed && place != 0xFFFFFFFFu)
        {
            const auto it = blocks->find(Key(c->pc, place));
            b = it == blocks->end() ? nullptr : it->second;
            if (b && !m6502_block_fits(b, board_where, &s.board))
                b = nullptr, g_not_whole++;
        }
        const uint64_t before = c->cycles;
        if (b)
        {
            s.board.first = b->first, s.board.last = b->first + b->size - 1;
            c->code_changed = 0;
            b->run(c);
            s.board.first = 1, s.board.last = 0; // nothing runs
            g_native++, g_native_cycles += c->cycles - before;
            if (c->code_changed)
                g_switched++;
            c->code_changed = 0;
        }
        else
            m6502_step(c);
        g_cycles += c->cycles - before;
    }
}

// Chooses banks at random until the start is there; false: the board can't show it
static bool Show(Board& b, const TestStart& start)
{
    for (int tries = 0; tries < 2000; tries++)
    {
        for (uint8_t& r : b.reg)
            r = (uint8_t)Rnd();
        board_map(&b);
        if (board_where(&b, start.addr) == start.place)
            return true;
    }
    return false;
}

// A board with a border at 1 KB, like NES 2.0 mapper 347: the program up to CBFF, RAM from CC00 on
static uint32_t WhereRamFollows(void*, uint32_t a) { return a >= 0xC000 && a < 0xCC00 ? a - 0xC000 : 0xFFFFFFFFu; }

static void TestFits()
{
    const struct
    {
        uint32_t first, size;
        int fits;
    } cases[] = {{0xCBF0, 0x10, 1}, {0xCBF0, 0x11, 0}, {0xCBF0, 0x40, 0}, {0xC000, 0xC00, 1}, {0xC000, 0xC01, 0}, {0xCC00, 1, 0}};
    for (const auto& t : cases)
    {
        const M6502Block b = {t.first, t.first - 0xC000, nullptr, t.first, t.size, 0};
        if (m6502_block_fits(&b, WhereRamFollows, nullptr) != t.fits)
            Fail("m6502_block_fits: " + std::to_string(t.size) + " bytes from " + std::to_string(t.first) + " on");
    }
}

static void TestBanks()
{
    static Side a, b; // a: interpreter only; b: recompiled code where there is some
    uint64_t turns = 0, accesses = 0, not_shown = 0;
    for (const TestCartridge& t : cartridges)
    {
        const std::string name = "cartridge " + std::to_string(&t - cartridges) + " (board " + std::to_string(t.mapper) + ")";
        std::vector<uint8_t> data(16 + (size_t)t.prg_size, 0x60);
        memcpy(data.data(), t.header, 16);
        for (size_t k = 0; k < t.piece_count; k++)
            memcpy(data.data() + 16 + t.pieces[k].place, t.pieces[k].bytes, t.pieces[k].size);
        NesFile f;
        if (nes_file_read(data.data(), data.size(), &f) != NES_FILE_OK || f.mapper != t.mapper || f.prg_size != t.prg_size)
        {
            Fail(name + ": its file isn't read");
            continue;
        }
        Blocks blocks;
        for (size_t k = 0; k < t.block_count; k++)
            if (!blocks.emplace(Key(t.blocks[k].addr, t.blocks[k].place), &t.blocks[k]).second)
                Fail(name + ": two functions for one place and address");
        for (size_t s = 0; s < t.start_count; s++)
            for (uint32_t round = 0; round < 8; round++)
            {
                g_rng = ((uint64_t)t.starts[s].place << 20) + round * 977 + 1 + (uint64_t)(&t - cartridges) * 77777;
                memset(&a, 0, sizeof a);
                for (uint8_t& v : a.board.ram)
                    v = (uint8_t)Rnd();
                const uint8_t handler[] = {0xE6, 0x10, 0x40}; // INC $10, RTI
                memcpy(a.board.ram + 0x300, handler, sizeof handler);
                a.board.prg = f.prg, a.board.prg_size = f.prg_size, a.board.mapper = f.mapper;
                a.board.first = 1, a.board.last = 0;
                if (!Show(a.board, t.starts[s]))
                {
                    not_shown++;
                    break;
                }
                a.cpu.a = (uint8_t)Rnd(), a.cpu.x = (uint8_t)Rnd(), a.cpu.y = (uint8_t)Rnd(), a.cpu.s = (uint8_t)Rnd();
                m6502_set_p(&a.cpu, Rnd());
                a.cpu.pc = (uint16_t)t.starts[s].addr;
                b = a;
                a.cpu.user = &a.board, b.cpu.user = &b.board;
                bool same = true;
                int outside = 0; // turns since it left the cartridge
                for (int turn = 0; turn < 24 && same && outside < 3; turn++)
                {
                    const uint32_t len = 1 + Rnd() % (round & 1 ? 300 : 20), what = Rnd() % 8;
                    const uint64_t at = a.cpu.cycles + Rnd() % len;
                    for (Side* side : {&a, &b})
                    {
                        side->board.count = 0;
                        side->board.irq_from = what == 0 ? at : kNever;
                        side->board.irq_to = at + 12;
                        side->board.nmi_at = what == 1 ? at : kNever;
                        side->cpu.limit = side->cpu.cycles + len;
                        RunTurn(*side, side == &b ? &blocks : nullptr);
                    }
                    turns++;
                    accesses += a.board.count;
                    outside = a.cpu.pc >= 0x8000 ? 0 : outside + 1;
                    const M6502 &x = a.cpu, &y = b.cpu;
                    same = x.a == y.a && x.x == y.x && x.y == y.y && x.s == y.s && x.pc == y.pc && m6502_p(&x) == m6502_p(&y) &&
                           x.cycles == y.cycles && x.lines == y.lines && x.interrupt == y.interrupt && x.jammed == y.jammed &&
                           a.board.count == b.board.count && !memcmp(a.board.reg, b.board.reg, sizeof a.board.reg) &&
                           !memcmp(a.board.place, b.board.place, sizeof a.board.place);
                    for (uint32_t i = 0; same && i < a.board.count; i++)
                        same = a.board.log[i].at == b.board.log[i].at && a.board.log[i].what == b.board.log[i].what;
                    if (!same)
                    {
                        char text[128];
                        snprintf(text, sizeof text, ": start %04X round %u turn %d: pc %04X interpreted, %04X recompiled", t.starts[s].addr,
                                 round, turn, a.cpu.pc, b.cpu.pc);
                        Fail(name + text);
                    }
                }
                if (same && memcmp(a.board.ram, b.board.ram, sizeof a.board.ram) != 0)
                    Fail(name + ": memory differs");
            }
    }
    printf("banks, recompiled against interpreted: %llu turns, %llu bus accesses, %llu entries into recompiled code, %llu %% of the time "
           "there; %llu times it switched its own bank away, %llu times a function wasn't mapped whole; %llu starts no board shows\n",
           (unsigned long long)turns, (unsigned long long)accesses, (unsigned long long)g_native,
           (unsigned long long)(g_native_cycles * 100 / (g_cycles ? g_cycles : 1)), (unsigned long long)g_switched,
           (unsigned long long)g_not_whole, (unsigned long long)not_shown);
    if (g_native_cycles * 4 < g_cycles || g_switched < 500)
        Fail("recompiled code hardly ran, or hardly switched its own bank away");
    if (g_not_whole < 500)
        Fail("hardly a function that isn't mapped whole: m6502_block_fits wasn't tried");
}

int main()
{
    TestFiles();
    TestFits();
    TestBanks();
    printf(g_failed ? "%d FAILED\n" : "all NES tests passed\n", g_failed);
    return g_failed ? 1 : 0;
}
