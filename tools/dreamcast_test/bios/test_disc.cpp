// SPDX-License-Identifier: GPL-3.0-or-later
// RecompArch. test_disc.cpp: tests of unit DCB2, written from NOTE.md, ANSWERS.md and TESTS-IDEAS.md (T1 to T29).
// R and a number is a row of the second or third round of answers, F and a word one of the fourth, S and a number a rule of the sixth,
// E and a number one of the eighth or ninth; (a) to (i) are the eighth round's tests in interruptSeen() and the ninth round's in interruptSeenByCallTwo().
// Build, in the unit's folder: clang++ -std=c++20 -g -fsanitize=address,undefined -I. out/disc.cpp out/tests/test_disc.cpp -o test_disc
#include "pretend_machine.h"

#include <algorithm>

namespace
{
constexpr uint32_t kMinus1 = 0xFFFFFFFF, kWords = 0x8C080000, kAnswer = 0x8C080100, kBuffer = 0x8C100000;
using Bytes = std::vector<uint8_t>;
using Events = std::vector<std::string>;
struct Dice { std::mt19937 source; uint32_t operator()() { return uint32_t(source()); } };

struct Console : PretendMachine
{
    DcBiosDisc* unit = DcBiosDisc_New();
    ~Console() { DcBiosDisc_Free(unit); }

    void gdrom()
    {
        kind = DC_DISC_GDROM;
        tracks = { { 1, 1, 0, 0, 450, 0 }, { 2, 1, 1, 600, 400, 0 }, { 3, 2, 0, 45000, 5000, 1 }, { 4, 2, 1, 50000, 100, 1 }, { 5, 2, 1, 50100, 100, 1 } };
    }
    DcBiosRegs raw(uint32_t r4, uint32_t r5, uint32_t group, uint32_t what)
    {
        DcBiosRegs r{};
        for (uint32_t i = 0; i < 16; ++i) r.r[i] = 0x22220000 + i;
        r.r[4] = r4; r.r[5] = r5; r.r[6] = group; r.r[7] = what;
        r.pr = r.pc = 0x8C012344;
        const DcBiosRegs before = r;
        DcBiosDisc_Call(unit, &host, &r);
        CHECK(std::equal(r.r + 1, r.r + 16, before.r + 1) && r.pr == before.pr);         // T27
        return r;
    }
    uint32_t misc(uint32_t what, uint32_t a = 0, uint32_t b = 0) { return raw(a, b, kMinus1, what).r[0]; }
    uint32_t disc(uint32_t what, uint32_t a = 0, uint32_t b = 0) { return raw(a, b, 0, what).r[0]; }

    uint32_t request(uint32_t number, std::initializer_list<uint32_t> p = {})
    {
        setWords(kWords, p);
        return disc(0, number, p.size() ? kWords : 0);
    }
    uint32_t ask(uint32_t id) { setWords(kAnswer, { 9, 9, 9, 9 }); return disc(1, id, kAnswer); }
    uint32_t fault() { return word(kAnswer); }
    uint32_t moved() { return word(kAnswer + 8); }
    void work() { disc(2); }
    uint32_t atOnce(uint32_t number, std::initializer_list<uint32_t> p = {})             // for requests that take no time
    {
        const uint32_t id = request(number, p);
        CHECK(int32_t(id) >= 1);
        CHECK_EQ(ask(id), 1u);
        work();
        const uint32_t answer = ask(id);
        const uint32_t f = fault(), b = moved();
        CHECK_EQ(ask(id), 0u);
        setWords(kAnswer, { f, 0, b, 0 });
        return answer;
    }
    uint32_t readNow(std::initializer_list<uint32_t> p, uint32_t number = 16)
    {
        const uint32_t id = request(number, p);
        work();
        clock += 1u << 30;
        work();
        return ask(id);
    }
    uint32_t drive() { CHECK_EQ(disc(4, kAnswer), 0u); return word(kAnswer); }
    uint32_t piece(uint32_t id, uint32_t to, uint32_t bytes, uint32_t what = 6) { setWords(kWords, { to, bytes }); return disc(what, id, kWords); }
    bool holds(uint32_t address, uint32_t sector, uint32_t bytes, uint32_t from = 0, uint32_t size = 2048)
    {
        const uint8_t* p = at(address, bytes);
        for (uint32_t i = 0; i < bytes; ++i) if (p[i] != pattern(sector + (from + i) / size, (from + i) % size)) return false;
        return true;
    }
    bool untouched(uint32_t address, uint32_t bytes) { const uint8_t* p = at(address, bytes); return std::all_of(p, p + bytes, [](uint8_t b) { return b == 0; }); }
};

int lines43(const Console& c)                               // lines of E43 (ninth round) in the log
{
    return int(std::count_if(c.lines.begin(), c.lines.end(), [](const std::string& l) { return l.find("not yet seen by a call 2") != std::string::npos; }));
}

void reads()
{
    Console c;
    c.gdrom();
    c.disc(3);
    uint32_t id = c.request(16, { 45150, 3, kBuffer, 0 });  // T1, T2, T3, T4
    CHECK(int32_t(id) >= 1);
    c.clock += 1000000;
    CHECK_EQ(c.ask(id), 1u);
    CHECK(c.untouched(kBuffer, 6144) && c.asked.empty());
    c.work();
    CHECK(c.asked == (std::vector<std::pair<uint32_t, uint32_t>>{ { 45000, 3 } }));
    c.clock += 2999;
    c.work();
    CHECK_EQ(c.ask(id), 1u);
    CHECK_EQ(c.fault(), 0u);
    CHECK_EQ(c.request(16, { 45150, 1, kBuffer, 0 }), 0u);  // T6
    CHECK_EQ(c.drive(), 0u);
    c.clock += 1;
    CHECK_EQ(c.ask(id), 1u);                                // only call 2 changes it
    c.work();
    CHECK_EQ(c.ask(id), 2u);
    CHECK_EQ(c.moved(), 6144u);
    CHECK_EQ(c.ask(id), 0u);
    CHECK_EQ(c.asked.size(), size_t(1));
    CHECK(c.holds(kBuffer, 45000, 6144) && c.untouched(kBuffer + 6144, 4096) && c.untouched(kBuffer - 4096, 4096));
    CHECK(c.events.empty());
    CHECK_EQ(c.ask(12345), 0u);                             // T5
    CHECK_EQ(c.ask(0), 0u);
    CHECK_EQ(c.ask(kMinus1), 0u);

    CHECK_EQ(c.readNow({ 45160, 2, 0x0C200000, 0 }, 17), 2u);                             // T19
    CHECK(c.events == Events{ "dma" });
    CHECK_EQ(c.readNow({ 45160, 2, 0x8C300000, 0 }), 2u);
    CHECK(std::equal(&c.memory[0x200000], &c.memory[0x201000], &c.memory[0x300000]) && c.holds(0x8C200000, 45010, 4096));
    CHECK_EQ(c.events.size(), size_t(1));

    c.badSector = 45003;                                    // T7
    CHECK_EQ(c.readNow({ 45150, 5, kBuffer, 0 }, 17), kMinus1);
    CHECK_EQ(c.events.size(), size_t(1));
    c.badSector = -1;

    const Bytes before = c.memory;                          // T18
    for (std::initializer_list<uint32_t> p : { std::initializer_list<uint32_t>{ 45150, 1, 0x8D000000, 0 }, { 45150, 2, 0x8CFFF800, 0 }, { 45150, 1, 0, 0 },
             { 45150, 1, 0xFFFFFF00, 0 }, { 45150, 0x200000, kBuffer, 0 }, { 45150, 0x80000001, kBuffer, 0 }, { 45150, 0xFFFFFFFF, kBuffer, 0 },
             { 45150, 0, kBuffer, 0 }, { 149, 1, kBuffer, 0 }, { 0xFFFFFFFF, 1000, kBuffer, 0 }, { 45150, 0, kBuffer, 1 }, { 600, 1, kBuffer, 0 } })
        CHECK_EQ(c.readNow(p), kMinus1);
    std::copy(&before[0x80000], &before[0x80200], &c.memory[0x80000]);
    CHECK(c.memory == before);
    for (uint32_t address : { 0u, 0x8CFFFFF8u, 0x12345678u })
        for (uint32_t number : { 16u, 17u, 19u, 20u, 21u, 28u, 34u, 37u })
        {
            id = c.disc(0, number, address);
            CHECK(int32_t(id) >= 1);
            c.work();
            CHECK_EQ(c.ask(id), kMinus1);
        }
    CHECK_EQ(c.disc(1, c.request(29), 0), 1u);              // no place for the words
    c.work();

    id = c.request(16, { 45150, 1, 0x8C400000, 0 });        // T13, T14
    c.work();
    CHECK(c.disc(8, id + 1) != 0 && c.disc(8, 0) != 0);
    CHECK_EQ(c.disc(8, id), 0u);
    c.clock += 1u << 20;
    c.work();
    CHECK_EQ(c.ask(id), 0u);
    CHECK(c.untouched(0x8C400000, 2048));
    CHECK(c.disc(8, id) != 0);

    id = c.request(16, { 45150, 1, 0x8C400000, 0 });        // T15
    c.work();
    c.disc(9);
    c.disc(3);
    const uint32_t next = c.request(16, { 45151, 1, 0x8C500000, 0 });
    CHECK(next != id);
    c.work();
    c.clock += 5000;
    c.work();
    CHECK_EQ(c.ask(next), 2u);
    CHECK_EQ(c.ask(id), 0u);
    CHECK(c.untouched(0x8C400000, 2048) && c.holds(0x8C500000, 45001, 2048));

    const uint32_t nobodyAsks = c.request(29);              // an outcome nobody asks for blocks nothing
    c.work();
    CHECK_EQ(c.atOnce(29), 2u);
    CHECK_EQ(c.ask(nobodyAsks), 2u);
}

void fourthWord()                                           // R1
{
    Console c, plain;
    for (Console* x : { &c, &plain })
    {
        x->gdrom();
        const uint32_t last = x == &c ? 1 : 0;
        CHECK_EQ(x->readNow({ 45150, 3, kBuffer, last }), 2u);
        CHECK_EQ(x->moved(), 6144u);
        CHECK_EQ(x->readNow({ 45160, 1, 0x0C200000, last * 0xFFFFFFFF }, 17), 2u);
        CHECK_EQ(x->moved(), 2048u);
        CHECK(x->events == Events{ "dma" });
        CHECK(x->holds(kBuffer, 45000, 6144) && x->holds(0x8C200000, 45010, 2048));
    }
    CHECK(c.asked == plain.asked && c.reads == plain.reads);
    CHECK_EQ(c.lines.size(), size_t(1));
    CHECK_EQ(plain.lines.size(), size_t(0));
}

void endlessAsking()                                        // R6, R11
{
    const auto ask = [](Console& c, uint32_t id, int times, uint32_t what)
    {
        uint32_t moving = 0;
        for (int i = 0; i < times; ++i) moving += c.disc(what, id, kAnswer);
        return moving == uint32_t(times);
    };
    for (const uint32_t what : { 7u, 13u })
        for (const bool started : { false, true })          // the piece only asked for, or already moving
        {
            Console c;
            c.gdrom();
            const uint32_t id = c.request(what == 7 ? 28 : 37, { 45150, 4 });
            c.work();
            for (int i = 0; i < 100001; ++i) c.disc(what, id, kAnswer);                    // nothing is due: no matter
            CHECK_EQ(c.piece(id, kBuffer, 2048, what - 1), 0u);
            if (started) c.work();
            CHECK(ask(c, id, 100000, what));
            CHECK_EQ(c.lines.size(), size_t(0));
            c.work();                                       // a call 2 in time
            CHECK(ask(c, id, 100000, what));
            CHECK_EQ(c.lines.size(), size_t(0));
            c.work();
            CHECK(ask(c, id, 50000, what));
            CHECK_EQ(c.misc(1, 3, 0x8C020000), 0u);         // other calls neither count nor begin the count again (R11)
            for (int i = 0; i < 1000; ++i)
            {
                CHECK_EQ(c.ask(id), 3u);
                c.drive();
                c.setWords(kWords, { 1, 0, 0, 0 });
                CHECK_EQ(c.disc(10, kWords), 0u);
                c.disc(what == 7 ? 11 : 5, 0, 0);
                CHECK_EQ(c.request(29), 0u);
                CHECK_EQ(c.piece(id, kBuffer, 32, what - 1), kMinus1);                    // a second piece, refused
                CHECK_EQ(c.disc(8, id + 1), kMinus1);       // breaks nothing off
                CHECK_EQ(c.raw(id, kAnswer, 3, what).pc, 0x8C020000u);                    // a 7 or 13 of another group
                CHECK_EQ(c.misc(0), 0u);
            }
            CHECK(ask(c, id, 49999, what));
            CHECK(ask(c, id, 1, 20 - what));                // 7 and 13 count together
            CHECK_EQ(c.lines.size(), size_t(0));
            CHECK(ask(c, id, 1, what));                     // the 100,001st
            CHECK_EQ(c.lines.size(), size_t(1));
            c.work();
            CHECK(ask(c, id, 100002, what));                // once is enough
            CHECK_EQ(c.lines.size(), size_t(1));
            c.clock += 10000;                               // and nothing else has changed
            c.work();
            CHECK_EQ(c.disc(what, id, kAnswer), 0u);
            CHECK(c.holds(kBuffer, 45000, 2048));
        }

    Console c;                                              // the program R6 speaks of: not one call 2 after asking for the piece
    c.gdrom();
    const uint32_t id = c.request(28, { 45150, 4 });
    c.work();
    CHECK_EQ(c.piece(id, kBuffer, 2048), 0u);
    CHECK(ask(c, id, 100000, 7));
    CHECK_EQ(c.lines.size(), size_t(0));
    CHECK(ask(c, id, 1, 7));
    CHECK_EQ(c.lines.size(), size_t(1));
    CHECK(c.untouched(kBuffer, 2048));

    for (const uint32_t end : { 3u, 8u, 9u })               // a new piece begins with 0, however the one before it ended
    {
        Console d;
        d.gdrom();
        for (int round = 0; round < 3; ++round)
        {
            const uint32_t s = d.request(28, { 45150, 4 });
            d.work();
            CHECK_EQ(d.piece(s, kBuffer, 2048), 0u);
            CHECK(ask(d, s, 100000, 7));
            d.disc(end, s);
            for (int i = 0; i < 10; ++i) CHECK_EQ(d.disc(7, s, kAnswer), 0u);
        }
        CHECK_EQ(d.lines.size(), size_t(0));
    }
}

void openingWaitsForNothing()                               // F-open
{
    for (const uint32_t number : { 28u, 37u })
    {
        Console c;
        c.gdrom();
        c.cyclesPerSector = 1000000;
        const uint32_t id = c.request(number, { 45150, 4 });
        c.clock += 1u << 30;
        CHECK_EQ(c.ask(id), 1u);
        c.work();
        CHECK_EQ(c.ask(id), 3u);
        CHECK(c.asked.empty() && c.reads.empty());
        CHECK_EQ(c.piece(id, kBuffer, 2048, number == 28 ? 6 : 12), 0u);                  // the first piece pays for the way there
        c.work();
        CHECK(c.asked == (std::vector<std::pair<uint32_t, uint32_t>>{ { 45000, 1 } }) && c.reads.empty());
        c.clock += 999999;
        c.work();
        CHECK_EQ(c.disc(7, id, kAnswer), 1u);
        c.clock += 1;
        c.work();
        CHECK(c.disc(7, id, kAnswer) == 0 && c.holds(kBuffer, 45000, 2048));
    }
}

void crookedPieces()                                        // F-piece
{
    struct Case { uint32_t number, shift; std::vector<uint32_t> lengths; size_t lines; };
    const Case cases[] = {
        { 28, 0, { 32, 4064, 64, 4032 }, 0 }, { 28, 2, { 32, 4064, 4096 }, 1 }, { 28, 0, { 34, 2, 4000, 4156 }, 1 }, { 28, 0, { 8190, 2 }, 1 },
        { 28, 1, { 33, 1, 2047, 6111 }, 1 },
        { 37, 0, { 2, 34, 4060, 4096 }, 0 }, { 37, 6, { 2, 8190 }, 0 }, { 37, 1, { 2048, 6144 }, 1 }, { 37, 0, { 1, 2048, 5, 6138 }, 1 }, { 37, 3, { 8191, 1 }, 1 },
    };
    for (const Case& t : cases)
    {
        Console c;
        c.gdrom();
        const uint32_t call = t.number == 28 ? 6 : 12, id = c.request(t.number, { 45150, 4 });
        c.work();
        for (const uint32_t to : { kBuffer, kBuffer + t.shift })                          // refused, whatever the address, and nothing to log
        {
            CHECK_EQ(c.piece(id, to, 0, call), kMinus1);
            CHECK_EQ(c.piece(id, to, 8193, call), kMinus1);
            CHECK_EQ(c.piece(id, 0x8CFFFFFF, 2, call), kMinus1);
            CHECK_EQ(c.disc(7, id, kAnswer), 0u);
        }
        CHECK_EQ(c.lines.size(), size_t(0));
        uint32_t at = 0;
        for (const uint32_t bytes : t.lengths)
        {
            CHECK_EQ(c.piece(id, kBuffer + t.shift + at, bytes, call), 0u);
            CHECK_EQ(c.disc(7, id, kAnswer), 1u);
            CHECK_EQ(c.word(kAnswer), bytes);
            c.work();
            c.clock += 100000;
            if (c.disc(7, id, kAnswer) == 1) c.work();      // a piece out of the kept sector has ended already
            at += bytes;
            CHECK(c.holds(kBuffer + t.shift, 45000, at) && c.untouched(kBuffer + t.shift + at, 64));
            CHECK_EQ(c.lines.size() - size_t(lines43(c)), t.lines);        // the first piece of a crooked row is crooked already
                                                            // (ninth round: E43's line, from the 7, 6, 7 between ends, is not counted here)
        }
        CHECK_EQ(c.ask(id), 3u);
        c.work();                                           // done one call 2 later (S18)
        CHECK_EQ(c.ask(id), 2u);
        CHECK_EQ(c.moved(), 8192u);
        CHECK(c.untouched(kBuffer - 64, 64 + t.shift));
        CHECK_EQ(c.events.size(), t.number == 28 ? t.lengths.size() : size_t(0));
    }
}

void withoutDisc()
{
    Console c;
    CHECK_EQ(c.atOnce(24), kMinus1);                        // T8
    CHECK_EQ(c.fault(), 2u);
    CHECK_EQ(c.atOnce(16, { 150, 1, kBuffer, 0 }), kMinus1);
    CHECK_EQ(c.fault(), 2u);
    CHECK_EQ(c.atOnce(29), 2u);
    CHECK_EQ(c.drive(), 7u);                                // T9
    CHECK_EQ(c.word(kAnswer + 4), 0u);
    CHECK_EQ(c.disc(4, 0), kMinus1);
    c.gdrom();
    const std::pair<int, uint32_t> kinds[] = { { DC_DISC_SOUND, 0 }, { DC_DISC_CD, 0x10 }, { DC_DISC_CD_XA, 0x20 }, { DC_DISC_GDROM, 0x80 } };
    for (const auto& [kind, type] : kinds)
    {
        c.kind = kind;
        CHECK_EQ(c.atOnce(24), 2u);
        CHECK_EQ(c.drive(), 2u);
        CHECK_EQ(c.word(kAnswer + 4), type);
    }
}

void tables()
{
    Console c;
    c.kind = DC_DISC_CD;
    c.tracks = { { 1, 1, 0, 0, 600, 0 }, { 2, 1, 1, 600, 400, 0 } };                      // T10
    CHECK_EQ(c.atOnce(19, { 0, kBuffer }), 2u);
    CHECK_EQ(c.word(kBuffer), 0x41000096u);
    CHECK_EQ(c.word(kBuffer + 4) & 0xFFFFFF, 750u);
    CHECK(c.word(kBuffer + 4) >> 28 != 4 && c.word(kBuffer + 8) >> 28 != 4);
    CHECK_EQ(c.word(kBuffer + 99 * 4) & 0xFFFFFF, 1u << 16);
    CHECK_EQ(c.word(kBuffer + 100 * 4) & 0xFFFFFF, 2u << 16);
    CHECK_EQ(c.word(kBuffer + 101 * 4) & 0xFFFFFF, 1150u);
    CHECK(c.untouched(kBuffer + 408, 100));
    CHECK_EQ(c.atOnce(19, { 1, kBuffer }), kMinus1);
    CHECK_EQ(c.atOnce(19, { 2, kBuffer }), kMinus1);
    CHECK_EQ(c.atOnce(19, { 0, 0x8CFFFF00 }), kMinus1);

    c.tracks = { { 1, 1, 1, 0, 600, 0 }, { 2, 2, 0, 12000, 400, 0 }, { 0, 1, 0, 5, 5, 0 }, { 100, 1, 0, 5, 5, 0 } };       // T12; two that can't be
    CHECK_EQ(c.atOnce(19, { 0, kBuffer }), 2u);
    CHECK_EQ(c.word(kBuffer) & 0xFFFFFF, 150u);
    CHECK_EQ(c.word(kBuffer + 4), 0x41000000u + 12150);
    CHECK_EQ(c.word(kBuffer + 101 * 4), 12550u);

    c.gdrom();                                              // T11
    CHECK_EQ(c.atOnce(19, { 1, kBuffer }), 2u);
    CHECK_EQ(c.word(kBuffer + 8), 0x4100B05Eu);
    CHECK_EQ(c.word(kBuffer), 0u);
    CHECK_EQ(c.word(kBuffer + 99 * 4) >> 16 & 0xFF, 3u);
    CHECK_EQ(c.word(kBuffer + 100 * 4) >> 16 & 0xFF, 5u);
    CHECK_EQ(c.atOnce(19, { 0, kBuffer }), 2u);
    CHECK_EQ(c.word(kBuffer + 8), 0u);
    CHECK_EQ(c.word(kBuffer + 100 * 4) >> 16 & 0xFF, 2u);
    CHECK_EQ(c.word(kBuffer + 101 * 4), 1150u);
}

void formats()
{
    Console c;
    c.gdrom();
    const auto set = [&](uint32_t part, uint32_t kind, uint32_t bytes, uint32_t what = 0) { c.setWords(kWords, { what, part, kind, bytes }); return c.disc(10, kWords); };
    const auto is = [&](uint32_t part, uint32_t kind, uint32_t bytes)
    {
        return set(1, 1, 1, 1) == 0 && c.word(kWords + 4) == part && c.word(kWords + 8) == kind && c.word(kWords + 12) == bytes;
    };
    CHECK(is(0x2000, 0, 2048));
    CHECK_EQ(set(0x2000, 1024, 2048), 0u);                  // T16
    CHECK(is(0x2000, 1024, 2048));
    CHECK_EQ(set(0x2000, 1024, 100), kMinus1);              // T17
    CHECK_EQ(set(0x2000, 7, 2048), kMinus1);
    CHECK_EQ(set(0x1000, 0, 2048), kMinus1);
    CHECK_EQ(set(0x1000, 0, 2352), kMinus1);
    CHECK_EQ(set(0x2000, 0, 2048, 2), kMinus1);
    CHECK_EQ(c.disc(10, 0), kMinus1);
    CHECK(is(0x2000, 1024, 2048));
    c.whole = true;
    CHECK_EQ(set(0x1000, 0, 2352), 0u);
    CHECK_EQ(c.readNow({ 750, 2, kBuffer, 0 }), 2u);        // whole sectors, of a sound track
    CHECK_EQ(c.moved(), 4704u);
    CHECK(c.holds(kBuffer, 600, 4704, 0, 2352) && c.untouched(kBuffer + 4704, 100));
    c.kind = DC_DISC_CD_XA;
    CHECK_EQ(c.atOnce(24), 2u);
    CHECK(is(0x2000, 2048, 2048));
}

void streams()
{
    Console c;
    c.gdrom();
    c.disc(5, 0x8C010100, 77);                              // T20
    const uint32_t id = c.request(28, { 45150, 2 });
    CHECK_EQ(c.piece(id, 0x0C100000, 32), kMinus1);         // not open yet
    c.work();
    CHECK_EQ(c.ask(id), 3u);
    uint32_t done = 0;
    const std::pair<uint32_t, uint32_t> wanted[] = { { 45000, 1 }, { 45001, 1 }, { 0, 0 } };
    for (uint32_t bytes : { 32u, 2048u, 2016u })
    {
        CHECK_EQ(c.piece(id, 0x0C100000 + done, bytes), 0u);
        CHECK_EQ(c.piece(id, 0x0C200000, 32), kMinus1);     // one is on its way
        const size_t askedBefore = c.asked.size();
        c.work();
        const auto& [sector, count] = wanted[done == 0 ? 0 : done == 32 ? 1 : 2];
        CHECK_EQ(c.asked.size(), askedBefore + (count ? 1 : 0));
        if (count)
        {
            CHECK(c.asked.back() == std::make_pair(sector, count));
            CHECK_EQ(c.disc(7, id, kAnswer), 1u);
            CHECK_EQ(c.word(kAnswer), bytes);
            CHECK_EQ(c.drive(), 0u);
            c.clock += 999;
            c.work();
            CHECK_EQ(c.disc(7, id, kAnswer), 1u);
            CHECK(c.untouched(kBuffer + done, bytes));
            c.clock += 1;
            c.work();
        }
        done += bytes;
        CHECK_EQ(c.disc(7, id, kAnswer), 0u);
        CHECK_EQ(c.word(kAnswer), 4096 - done);             // of the whole stream (S16)
        CHECK_EQ(c.events.size(), size_t(done == 32 ? 2 : done == 2080 ? 4 : 6));
        CHECK_EQ(c.ask(id), 3u);                            // after the last piece too (S18)
        CHECK_EQ(c.moved(), done);
    }
    CHECK(c.events[4] == "dma" && c.events[5] == "call 8C010100 4D");
    CHECK_EQ(c.piece(id, 0x0C100000, 32), kMinus1);         // T22
    c.work();
    CHECK_EQ(c.ask(id), 2u);
    CHECK_EQ(c.moved(), 4096u);
    CHECK_EQ(c.ask(id), 0u);
    CHECK(c.holds(kBuffer, 45000, 4096) && c.untouched(kBuffer + 4096, 100));

    c.events.clear();                                       // T21, by the processor
    c.disc(11, 0x8C010200, 5);
    const uint32_t tail = c.request(37, { 50198 + 150, 0x1FF });
    c.work();
    CHECK_EQ(c.piece(tail, kBuffer, 2, 6), kMinus1);        // the DMA call for a stream of the other kind
    CHECK_EQ(c.piece(tail, kBuffer, 0, 12), kMinus1);
    CHECK_EQ(c.piece(tail, kBuffer, 4098, 12), kMinus1);
    CHECK_EQ(c.piece(tail, 0x8CFFFFFE, 4, 12), kMinus1);
    CHECK_EQ(c.disc(12, tail, 0), kMinus1);
    for (uint32_t bytes : { 4094u, 2u })
    {
        CHECK_EQ(c.piece(tail, 0x8C300000 + (bytes == 2 ? 4094 : 0), bytes, 12), 0u);
        c.work();
        c.clock += 10000;
        c.work();
        CHECK_EQ(c.disc(13, tail, kAnswer), 0u);
    }
    CHECK(c.holds(0x8C300000, 50198, 4096));
    CHECK(c.events == Events{ "call 8C010200 5" });         // not after the last piece
    c.work();                                               // S18
    CHECK_EQ(c.ask(tail), 2u);

    CHECK_EQ(c.atOnce(28, { 45150, 0 }), kMinus1);
    CHECK_EQ(c.atOnce(28, { 100, 1 }), kMinus1);
    CHECK_EQ(c.atOnce(28, { 50350, 0x1FF }), kMinus1);
    CHECK_EQ(c.atOnce(28, { 45150, 0xFFFFFFFF }), kMinus1);

    const uint32_t broken = c.request(28, { 45150, 4 });    // broken off with a piece on its way
    c.work();
    CHECK_EQ(c.piece(broken, 0x0C600000, 64), 0u);
    c.work();
    CHECK_EQ(c.disc(8, broken), 0u);
    c.clock += 100000;
    c.work();
    CHECK_EQ(c.ask(broken), 0u);
    CHECK(c.untouched(0x8C600000, 64) && c.events.size() == 1);

    const uint32_t bad = c.request(28, { 45150, 4 });       // a sector that can't be read
    c.work();
    c.badSector = 45001;
    CHECK_EQ(c.piece(bad, 0x0C600000, 4096), 0u);
    c.work();
    c.clock += 100000;
    c.work();
    CHECK_EQ(c.ask(bad), kMinus1);
    CHECK_EQ(c.disc(7, bad, kAnswer), 0u);
    c.badSector = -1;

    Dice dice{ std::mt19937(5) };                                   // pieces of any size give the same bytes, 2048 and 2352 a sector
    c.whole = true;
    for (uint32_t size : { 2048u, 2352u })
    {
        c.setWords(kWords, { 0, size == 2048 ? 0x2000u : 0x1000u, 0, size });
        CHECK_EQ(c.disc(10, kWords), 0u);
        const uint32_t s = c.request(37, { 45150, 40 });
        c.work();
        uint32_t at = 0;
        while (at < 40 * size)
        {
            const uint32_t bytes = std::min(40 * size - at, (dice() % 4 ? dice() % 9000 : dice() % 40) / 2 * 2 + 2);
            CHECK_EQ(c.piece(s, 0x8C700000 + at, bytes, 12), 0u);
            c.work();
            c.clock += 100000;
            c.work();
            at += bytes;
        }
        c.work();                                           // S18
        CHECK_EQ(c.ask(s), 2u);
        CHECK(c.holds(0x8C700000, 45000, 40 * size, 0, size) && c.untouched(0x8C700000 + 40 * size, 64));
        std::fill_n(c.at(0x8C700000, 40 * size), 40 * size, uint8_t(0));
    }
}

// ==== the sixth round: K's order of calls, played from the two tables of the answer

constexpr uint32_t kF = 0x8C010100, kV = 0x55, kG = 0x8C010300, kW = 0x66;
const std::string kRunF = "call 8C010100 55", kRunG = "call 8C010300 66";
constexpr uint32_t kPieceBytes = 4096;

uint32_t runs(const Console& c, const std::string& what) { return uint32_t(std::count(c.events.begin(), c.events.end(), what)); }
uint32_t openStream(Console& c, uint32_t number, uint32_t sectors)
{
    const uint32_t id = c.request(number, { 45150, sectors });
    CHECK(int32_t(id) >= 1);
    c.work();
    CHECK_EQ(c.ask(id), 3u);
    return id;
}
uint32_t left(Console& c, uint32_t id, uint32_t what)       // 7 or 13: R0 has to be 0; gives the word
{
    c.setWords(kAnswer, { 0x77777777 });
    CHECK_EQ(c.disc(what, id, kAnswer), 0u);
    return c.word(kAnswer);
}
// Asks for the next piece and goes on up to the moment before the call 2 that ends it
void almost(Console& c, uint32_t id, uint32_t index, uint32_t call)
{
    const size_t before = c.events.size();
    CHECK_EQ(c.piece(id, 0x0C100000 + index * kPieceBytes, kPieceBytes, call), 0u);
    c.work();
    CHECK_EQ(c.ask(id), 3u);                                // a round in which it isn't due yet
    CHECK_EQ(c.disc(call + 1, id, kAnswer), 1u);
    CHECK_EQ(c.word(kAnswer), kPieceBytes);                 // S17: as before
    CHECK_EQ(c.events.size(), before);
    c.clock += 1u << 20;
}

void piecesByTheProcessor()                                 // the first table; S16, S18 to S22
{
    for (uint32_t pieces = 1; pieces <= 3; ++pieces)
    {
        Console c;
        c.gdrom();
        const uint32_t id = openStream(c, 37, pieces * 2);
        CHECK_EQ(c.disc(11, kF, kV), 0u);
        CHECK_EQ(left(c, id, 13), pieces * kPieceBytes);
        CHECK(c.events.empty());
        for (uint32_t i = 0; i < pieces; ++i)
        {
            const bool last = i + 1 == pieces;
            const uint32_t rest = (pieces - 1 - i) * kPieceBytes;
            almost(c, id, i, 12);
            c.events.clear();
            c.work();
            CHECK(c.events == (last ? Events{} : Events{ kRunF }));
            const uint32_t state = c.ask(id), word = left(c, id, 13);
            CHECK_EQ(state, 3u);
            CHECK_EQ(word, rest);
            const uint32_t byLibrary = state != 0 && state != 2 && word == 0 ? 1 : 0;     // K's own check (S21)
            CHECK_EQ(byLibrary, last ? 1u : 0u);
            CHECK_EQ(runs(c, kRunF) + byLibrary, 1u);
        }
        c.events.clear();
        CHECK_EQ(c.request(29), 0u);                        // the stream still has the drive
        c.work();                                           // K closes the stream
        CHECK_EQ(c.ask(id), 2u);
        CHECK_EQ(c.moved(), pieces * kPieceBytes);
        CHECK_EQ(c.disc(11, 0, 0), 0u);
        CHECK_EQ(c.ask(id), 0u);
        CHECK_EQ(left(c, id, 13), 0u);                      // S19
        CHECK(c.events.empty());
        CHECK(c.holds(kBuffer, 45000, pieces * kPieceBytes));
    }

    Console c;                                              // S22: call 11 runs nothing, and what counts is the function at the piece's end
    c.gdrom();
    c.disc(11, kF, kV);
    const uint32_t id = openStream(c, 37, 8);
    almost(c, id, 0, 12);
    c.disc(11, kG, kW);
    c.work();
    CHECK(c.events == Events{ kRunG });
    c.disc(11, kF, kV);
    c.disc(5, kF, kV);                                      // no DMA piece has ended: only kept, and not for the processor's pieces
    CHECK(c.events == Events{ kRunG });
    almost(c, id, 1, 12);
    c.disc(11, 0, kV);
    c.work();
    CHECK(c.events == Events{ kRunG });
    almost(c, id, 2, 12);
    c.disc(11, kF, kV);
    c.work();
    CHECK(c.events == (Events{ kRunG, kRunF }));
}

void piecesByDma()                                          // the second table; S16, S18, S19, S23 to S25
{
    enum How { Library, LibraryAsks7, Once, OnceBeforeOpening, OnceAndHandler };
    for (const How how : { Library, LibraryAsks7, Once, OnceBeforeOpening, OnceAndHandler })
        for (uint32_t pieces = 1; pieces <= 3; ++pieces)
        {
            Console c;
            c.gdrom();
            const bool handler = how == Library || how == LibraryAsks7 || how == OnceAndHandler, kept = how >= Once;
            if (how == OnceBeforeOpening) c.disc(5, kF, kV);                               // stays over the opening (S29)
            const uint32_t id = openStream(c, 28, pieces * 2);
            if (how == Once || how == OnceAndHandler) c.disc(5, kF, kV);
            CHECK(c.events.empty());
            for (uint32_t i = 0; i < pieces; ++i)
            {
                const bool last = i + 1 == pieces;
                const uint32_t rest = (pieces - 1 - i) * kPieceBytes;
                almost(c, id, i, 6);
                c.events.clear();
                c.work();                                   // the picture handler
                CHECK(c.events == (kept ? Events{ "dma", kRunF } : Events{ "dma" }));
                CHECK_EQ(c.ask(id), 3u);
                if (how == LibraryAsks7) CHECK_EQ(left(c, id, 7), rest);
                c.work();                                   // the interrupt
                CHECK_EQ(c.ask(id), last ? 2u : 3u);
                CHECK_EQ(runs(c, kRunF), kept ? 1u : 0u);
                if (last) CHECK_EQ(c.moved(), pieces * kPieceBytes);
                if (handler) CHECK_EQ(c.disc(5, kF, kV), 0u);
                CHECK(c.events == (Events{ "dma", kRunF }));
                if (how != LibraryAsks7)                    // the waiting program
                {
                    c.work();
                    CHECK_EQ(c.ask(id), last ? 0u : 3u);
                }
                CHECK_EQ(left(c, id, 7), rest);
                CHECK(c.events == (Events{ "dma", kRunF }));                              // one run for each piece, and nothing late
            }
            CHECK(c.holds(kBuffer, 45000, pieces * kPieceBytes));
        }
}

// A read by 17 as K makes it, with irq's call 5 after it. Gives the answer of call 1 in irq
uint32_t readWithInterrupt(Console& c, uint32_t function, uint32_t value)
{
    const uint32_t id = c.request(17, { 45250, 2, 0x0C400000, 0 });
    CHECK(int32_t(id) >= 1);
    c.work();
    c.clock += 1u << 20;
    c.work();
    c.work();
    const uint32_t answer = c.ask(id);
    c.disc(5, function, value);
    return answer;
}
void pieceWithInterrupt(Console& c, uint32_t id, uint32_t index, uint32_t function, uint32_t value)
{
    almost(c, id, index, 6);
    c.work();
    c.ask(id);
    c.work();
    c.ask(id);
    c.disc(5, function, value);
}

void twoStreamsAndARead()                                   // S24, S28 and the last line of the answer's second table
{
    for (const uint32_t between : { 0u, 1u, 3u })
        for (const bool handler : { true, false })
        {
            Console c;
            c.gdrom();
            uint32_t id = openStream(c, 28, 4);
            pieceWithInterrupt(c, id, 0, kF, kV);
            pieceWithInterrupt(c, id, 1, kF, kV);
            CHECK(c.events == (Events{ "dma", kRunF, "dma", kRunF }));
            CHECK_EQ(c.ask(id), 0u);
            c.events.clear();
            for (uint32_t i = 0; i < between; ++i) CHECK_EQ(readWithInterrupt(c, kF, kV), 2u);
            CHECK(c.events == Events(between, "dma"));
            CHECK(between == 0 || c.holds(0x8C400000, 45100, 4096));
            c.events.clear();
            id = openStream(c, 28, 4);
            if (handler)
            {
                pieceWithInterrupt(c, id, 0, kG, kW);
                pieceWithInterrupt(c, id, 1, kG, kW);
                CHECK(c.events == (Events{ "dma", kRunG, "dma", kRunG }));
            }
            else                                            // nobody gives a function: none runs, and none of the old ones
            {
                almost(c, id, 0, 6);
                c.work();
                almost(c, id, 1, 6);
                c.work();
                c.work();
                CHECK_EQ(c.ask(id), 2u);
                CHECK(c.events == (Events{ "dma", "dma" }));
            }
        }
}

void callFive()                                             // S24 to S29, one by one
{
    const auto ended = [](Console& c)                       // a stream whose first piece of four has ended and waits
    {
        c.gdrom();
        const uint32_t id = openStream(c, 28, 8);
        almost(c, id, 0, 6);
        c.work();
        CHECK(c.events == Events{ "dma" });
        c.events.clear();
        return id;
    };
    const auto nextEnd = [](Console& c, uint32_t id, uint32_t index) { almost(c, id, index, 6); c.events.clear(); c.work(); return c.events; };
    {
        Console c;                                          // S24, S25: the first call 5 is for the end, the second for later pieces
        const uint32_t id = ended(c);
        for (int i = 0; i < 5; ++i) { c.work(); c.ask(id); left(c, id, 7); c.drive(); c.disc(11, kG, kW); }        // it waits as long as it takes
        CHECK(c.events.empty());
        c.disc(5, kF, kV);
        CHECK(c.events == Events{ kRunF });
        CHECK(nextEnd(c, id, 1) == Events{ "dma" });        // not kept
        c.disc(5, kG, kW);
        CHECK(c.events == (Events{ "dma", kRunG }));
        c.disc(5, kF, kV);
        CHECK(c.events == (Events{ "dma", kRunG }));
        CHECK(nextEnd(c, id, 2) == (Events{ "dma", kRunF }));
        c.disc(5, kG, kW);                                  // that end doesn't wait: kept in the other one's place
        CHECK(c.events == (Events{ "dma", kRunF }));
        CHECK(nextEnd(c, id, 3) == (Events{ "dma", kRunG }));                              // the last piece too
    }
    {
        Console c;                                          // S26
        const uint32_t id = ended(c);
        c.disc(5, 0, kV);
        c.disc(5, kF, kV);
        CHECK(c.events.empty());
        CHECK(nextEnd(c, id, 1) == (Events{ "dma", kRunF }));
        c.disc(5, 0, kV);
        CHECK(nextEnd(c, id, 2) == Events{ "dma" });
        c.disc(5, 0, 0);
        CHECK(nextEnd(c, id, 3) == Events{ "dma" });
    }
    for (const uint32_t what : { 6u, 3u, 8u, 9u })          // S27: the end no longer waits
    {
        Console c;
        const uint32_t id = ended(c);
        if (what == 6) CHECK_EQ(c.piece(id, 0x0C100000, 32), 0u);
        else c.disc(what, id);
        c.disc(5, kF, kV);
        CHECK(c.events.empty());
        c.work();
        c.clock += 1u << 20;
        c.work();
        CHECK(c.events == (what == 6 ? Events{ "dma", kRunF } : Events{}));               // kept all the same
        CHECK_EQ(c.ask(id), what == 6 ? 3u : 0u);
    }
    {
        Console c;                                          // S27: what is refused leaves it waiting
        const uint32_t id = ended(c);
        CHECK_EQ(c.piece(id, 0x0C100000, 0), kMinus1);
        CHECK_EQ(c.piece(id, 0x0C100000, 1u << 20), kMinus1);
        CHECK_EQ(c.piece(id, 0x0C100000, 32, 12), kMinus1);
        CHECK_EQ(c.request(29), 0u);
        CHECK_EQ(c.request(40), kMinus1);
        c.disc(5, kF, kV);
        CHECK(c.events == Events{ kRunF });
    }
    for (const bool done : { false, true })                 // S27, answer to 18: so does a refused call 8, whoever's id it has
    {
        Console c;
        c.gdrom();
        const uint32_t id = openStream(c, 28, done ? 2 : 8);
        CHECK(nextEnd(c, id, 0) == Events{ "dma" });
        if (done) { c.work(); CHECK_EQ(c.ask(id), 2u); CHECK_EQ(c.disc(8, id), kMinus1); }
        for (uint32_t other : { id + 1, id - 1, 0u, kMinus1 }) CHECK_EQ(c.disc(8, other), kMinus1);
        CHECK(c.events == Events{ "dma" });
        c.disc(5, kF, kV);
        CHECK(c.events == (Events{ "dma", kRunF }));
        CHECK_EQ(c.lines.size(), size_t(0));
    }
    {
        Console c;                                          // the end of a read isn't ended by it either; S36: that call 5 is logged once
        c.gdrom();
        const auto read = [&]
        {
            CHECK_EQ(c.readNow({ 45250, 2, 0x0C400000, 0 }, 17), 2u);
            CHECK_EQ(c.disc(8, 1), kMinus1);
        };
        read();
        c.disc(5, 0, kV);                                   // nothing is lost
        CHECK_EQ(c.lines.size(), size_t(0));
        read();
        c.disc(5, kF, kV);
        CHECK_EQ(c.lines.size(), size_t(1));
        CHECK(!c.lines.empty() && c.lines[0].find("8C010100") != std::string::npos);
        read();
        c.disc(5, kG, kW);
        CHECK_EQ(c.lines.size(), size_t(1));
        const uint32_t id = openStream(c, 28, 4);           // the order of question 16
        CHECK(nextEnd(c, id, 0) == Events{ "dma" });
        CHECK(nextEnd(c, id, 1) == Events{ "dma" });
    }
    {
        Console c;                                          // the orders in which nothing gets lost log nothing
        c.gdrom();
        c.disc(5, kF, kV);
        CHECK_EQ(c.readNow({ 45250, 2, 0x0C400000, 0 }, 17), 2u);
        uint32_t id = openStream(c, 28, 4);
        CHECK(nextEnd(c, id, 0) == (Events{ "dma", kRunF }));
        c.disc(8, id);
        CHECK_EQ(c.readNow({ 45250, 2, 0x0C400000, 0 }, 17), 2u);
        id = openStream(c, 28, 4);
        c.disc(5, kG, kW);
        CHECK(nextEnd(c, id, 0) == (Events{ "dma", kRunG }));
        CHECK(nextEnd(c, id, 1) == (Events{ "dma", kRunG }));
        CHECK_EQ(c.lines.size(), size_t(0));
    }
    for (const bool another : { false, true })              // S27: a request that is taken, after the stream is done
    {
        Console c;
        c.gdrom();
        const uint32_t id = openStream(c, 28, 2);
        CHECK(nextEnd(c, id, 0) == Events{ "dma" });
        c.work();
        CHECK_EQ(c.ask(id), 2u);
        if (another) CHECK_EQ(c.atOnce(29), 2u);
        c.disc(5, kF, kV);
        CHECK(c.events == (another ? Events{ "dma" } : Events{ "dma", kRunF }));
    }
    {
        Console c;                                          // S28: a read runs nothing, whether a function is kept or not
        c.gdrom();
        c.disc(5, kF, kV);
        CHECK_EQ(readWithInterrupt(c, kG, kW), 2u);
        CHECK(c.events == Events{ "dma" });
        const uint32_t id = openStream(c, 28, 8);
        CHECK(nextEnd(c, id, 0) == Events{ "dma" });        // neither is left
        c.disc(8, id);
        c.badSector = 45100;                                // a read that fails has no end that could wait
        CHECK_EQ(readWithInterrupt(c, kF, kV), kMinus1);
        const uint32_t again = openStream(c, 28, 8);
        CHECK(nextEnd(c, again, 0) == (Events{ "dma", kRunF }));
        c.disc(8, again);
        CHECK_EQ(c.readNow({ 45150, 1, kBuffer, 0 }), 2u);  // nor has a read by the processor
        c.disc(5, kG, kW);
        const uint32_t third = openStream(c, 28, 8);
        CHECK(nextEnd(c, third, 0) == (Events{ "dma", kRunG }));
    }
    for (const bool broken : { true, false })               // S29: pieces broken off or failed
        for (const bool kept : { true, false })
        {
            Console c;
            c.gdrom();
            if (kept) c.disc(5, kF, kV);
            const uint32_t id = openStream(c, 28, 8);
            almost(c, id, 0, 6);
            if (broken) CHECK_EQ(c.disc(8, id), 0u);
            else c.badSector = 45001;
            c.work();
            CHECK_EQ(c.ask(id), broken ? 0u : kMinus1);
            CHECK(c.events.empty());
            c.badSector = -1;
            if (!kept) c.disc(5, kF, kV);
            CHECK(c.events.empty());
            const uint32_t next = openStream(c, 28, 2);
            CHECK(nextEnd(c, next, 0) == (Events{ "dma", kRunF }));
        }
    for (const uint32_t number : { 28u, 37u })              // S18: between the last piece and the call 2 after it
    {
        Console c;
        c.gdrom();
        const uint32_t id = openStream(c, number, 2);
        almost(c, id, 0, number == 28 ? 6 : 12);
        c.work();
        for (int i = 0; i < 100; ++i) { c.clock += 100000; CHECK_EQ(c.ask(id), 3u); CHECK_EQ(left(c, id, 7), 0u); }
        CHECK_EQ(c.piece(id, 0x0C100000, 32, number == 28 ? 6 : 12), kMinus1);
        CHECK_EQ(c.disc(8, id), 0u);                        // broken off just then
        c.work();
        CHECK_EQ(c.ask(id), 0u);
        CHECK_EQ(c.atOnce(29), 2u);
    }
}

void sound()
{
    Console c;
    c.gdrom();
    CHECK_EQ(c.atOnce(20, { 2, 2, 0 }), 2u);                // T23
    CHECK(c.playFirst == 600 && c.playEnd == 1000 && c.playRepeats == 0);
    CHECK_EQ(c.drive(), 3u);
    CHECK_EQ(c.atOnce(34, { 1, 14, kBuffer }), 2u);
    CHECK_EQ(int(c.memory[0x100001]), 0x11);
    CHECK_EQ(c.atOnce(22), 2u);
    CHECK_EQ(c.drive(), 1u);
    CHECK_EQ(c.atOnce(34, { 0, 2, kBuffer }), 2u);
    CHECK_EQ(int(c.memory[0x100001]), 0x12);
    CHECK(c.memory[0x100000] == 0 && c.untouched(kBuffer + 2, 200));
    CHECK_EQ(c.atOnce(23), 2u);
    CHECK_EQ(c.drive(), 3u);
    c.sound = DC_SOUND_ENDED;
    CHECK_EQ(c.drive(), 2u);
    CHECK_EQ(c.atOnce(34, { 1, 14, kBuffer }), 2u);
    CHECK_EQ(int(c.memory[0x100001]), 0x13);
    CHECK_EQ(c.atOnce(23), 2u);
    CHECK_EQ(c.sound, int(DC_SOUND_ENDED));
    CHECK_EQ(c.atOnce(20, { 4, 5, 15 }), 2u);
    CHECK(c.playFirst == 50000 && c.playEnd == 50200 && c.playRepeats == DC_REPEAT_FOR_EVER);
    CHECK_EQ(c.atOnce(33), 2u);
    CHECK_EQ(c.sound, int(DC_SOUND_NONE));
    CHECK_EQ(c.atOnce(34, { 1, 14, kBuffer }), 2u);
    CHECK_EQ(int(c.memory[0x100001]), 0x15);
    CHECK_EQ(c.atOnce(21, { 750, 759, 3 }), 2u);
    CHECK(c.playFirst == 600 && c.playEnd == 610 && c.playRepeats == 3);
    CHECK_EQ(c.atOnce(21, { 750, 1150, 0 }), 2u);           // the last one is no sound sector any more
    CHECK_EQ(c.playEnd, 1000u);
    c.sound = DC_SOUND_NONE;
    for (std::initializer_list<uint32_t> p : { std::initializer_list<uint32_t>{ 1, 2, 0 }, { 5, 4, 0 }, { 0, 2, 0 }, { 2, 2, 16 }, { 9, 9, 0 } })
        CHECK_EQ(c.atOnce(20, p), kMinus1);
    for (std::initializer_list<uint32_t> p : { std::initializer_list<uint32_t>{ 150, 160, 0 }, { 760, 750, 0 }, { 0, 750, 0 }, { 750, 760, 99 } })
        CHECK_EQ(c.atOnce(21, p), kMinus1);
    for (std::initializer_list<uint32_t> p : { std::initializer_list<uint32_t>{ 4, 14, kBuffer }, { 1, 1, kBuffer }, { 1, 0xFFFFFFFF, kBuffer }, { 1, 14, 0 }, { 1, 14, 0x8CFFFFF8 } })
        CHECK_EQ(c.atOnce(34, p), kMinus1);
    CHECK_EQ(c.sound, int(DC_SOUND_NONE));
}

void musicUpToData()                                        // F-play. `end` 0: refused
{
    struct Case { uint32_t number, from, to, first, end; };
    const Case cases[] = {
        { 20, 2, 2, 500, 1000 }, { 20, 2, 3, 500, 1500 }, { 20, 2, 4, 500, 1500 }, { 20, 2, 5, 500, 1500 }, { 20, 3, 7, 1000, 1500 }, { 20, 2, 99, 500, 1500 },
        { 20, 2, 0xFFFFFFFF, 500, 1500 }, { 20, 5, 5, 2000, 2300 }, { 20, 5, 6, 2000, 2300 }, { 20, 5, 7, 2000, 2600 }, { 20, 5, 8, 2000, 2600 }, { 20, 7, 100, 2300, 2600 },
        { 20, 1, 3, 0, 0 }, { 20, 4, 5, 0, 0 }, { 20, 4, 4, 0, 0 }, { 20, 6, 7, 0, 0 }, { 20, 8, 9, 0, 0 }, { 20, 3, 2, 0, 0 }, { 20, 0, 3, 0, 0 }, { 20, 100, 100, 0, 0 },
        { 21, 650, 1149, 500, 1000 }, { 21, 700, 1648, 550, 1499 }, { 21, 700, 1649, 550, 1500 }, { 21, 700, 1650, 550, 1500 }, { 21, 700, 2300, 550, 1500 },
        { 21, 1649, 1649, 1499, 1500 }, { 21, 1649, 0xFFFFFFFF, 1499, 1500 }, { 21, 2150, 2749, 2000, 2600 }, { 21, 2150, 2750, 2000, 2600 }, { 21, 2150, 0xFFFFFFFF, 2000, 2600 },
        { 21, 649, 1149, 0, 0 }, { 21, 1650, 2300, 0, 0 }, { 21, 2750, 2800, 0, 0 }, { 21, 700, 699, 0, 0 }, { 21, 149, 700, 0, 0 }, { 21, 0xFFFFFFFF, 0xFFFFFFFF, 0, 0 },
    };
    Console c;
    c.kind = DC_DISC_CD;
    c.tracks = { { 7, 1, 1, 2300, 300, 0 }, { 4, 1, 0, 1500, 500, 0 }, { 1, 1, 0, 0, 500, 0 }, { 3, 1, 1, 1000, 500, 0 }, { 5, 1, 1, 2000, 300, 0 }, { 2, 1, 1, 500, 500, 0 } };
    for (const Case& t : cases)
    {
        c.playFirst = 11; c.playEnd = 22; c.playRepeats = 33; c.sound = DC_SOUND_PLAYING;
        const uint32_t answer = c.atOnce(t.number, { t.from, t.to, 3 });
        const bool good = t.end ? answer == 2 && c.playFirst == t.first && c.playEnd == t.end && c.playRepeats == 3
                                : answer == kMinus1 && c.playFirst == 11 && c.playEnd == 22 && c.playRepeats == 33;        // what was playing goes on
        CHECK(good && c.sound == DC_SOUND_PLAYING);
        if (!good) std::printf("  request %u, %u to %u: plays %u to %u\n", unsigned(t.number), unsigned(t.from), unsigned(t.to), unsigned(c.playFirst), unsigned(c.playEnd));
    }
    c.gdrom();                                              // sectors of no track between the music and the data: they aren't played
    for (const Case& t : { Case{ 20, 2, 4, 0, 0 }, Case{ 21, 750, 45200, 0, 0 }, Case{ 21, 750, 0xFFFFFFFF, 0, 0 } })
    {
        c.playFirst = c.playEnd = 0;
        CHECK_EQ(c.atOnce(t.number, { t.from, t.to, 15 }), 2u);
        CHECK(c.playFirst == 600 && c.playEnd == 1000 && c.playRepeats == DC_REPEAT_FOR_EVER);
    }
    CHECK_EQ(c.atOnce(21, { 620, 800, 0 }), kMinus1);       // begun in such a place
    CHECK_EQ(c.atOnce(20, { 4, 99, 0 }), 2u);
    CHECK(c.playFirst == 50000 && c.playEnd == 50200);
}

void handlersNeverSet()                                     // F-remove
{
    Console c;
    CHECK_EQ(c.misc(1, 5, 0x8C020000), 0u);
    for (uint32_t group = 1; group < 8; ++group) if (group != 5) CHECK_EQ(c.misc(1, group, 0), 0u);
    for (uint32_t group : { 0u, 8u, kMinus1 }) CHECK_EQ(c.misc(1, group, 0), kMinus1);   // the number is looked at first
    CHECK_EQ(c.raw(1, 2, 5, 4).pc, 0x8C020000u);            // another group's handler stays
    CHECK_EQ(c.raw(1, 2, 4, 4).r[0], kMinus1);
    CHECK_EQ(c.misc(1, 4, 0x8C030000), 0u);
    CHECK_EQ(c.raw(1, 2, 4, 4).pc, 0x8C030000u);
}

void handlersAndTheRest()
{
    Console c;
    c.gdrom();
    CHECK_EQ(c.misc(1, 3, 0x8C020000), 0u);                 // T24, T25
    CHECK_EQ(c.misc(1, 3, 0x8C030000), kMinus1);
    DcBiosRegs r = c.raw(11, 12, 3, 13);
    CHECK_EQ(r.pc, 0x8C020000u);
    CHECK_EQ(r.r[0], 0x22220000u);
    CHECK_EQ(c.misc(0), 0u);                                // T26; handlers stay
    CHECK_EQ(c.restored, 1);
    CHECK_EQ(c.raw(1, 2, 3, 4).pc, 0x8C020000u);
    CHECK_EQ(c.misc(1, 3, 0), 0u);
    CHECK_EQ(c.misc(1, 3, 0), 0u);
    r = c.raw(1, 2, 3, 4);
    CHECK(r.pc == 0x8C012344 && r.r[0] == kMinus1);
    CHECK_EQ(c.misc(1, 3, 0x8C030000), 0u);
    for (uint32_t group : { 0u, 8u, kMinus1 }) CHECK_EQ(c.misc(1, group, 0x8C020000), kMinus1);
    CHECK_EQ(c.misc(5), kMinus1);
    for (uint32_t group : { 8u, 0x80000000u }) CHECK_EQ(c.raw(0, 0, group, 0).r[0], kMinus1);
    CHECK_EQ(c.disc(16), kMinus1);

    c.lines.clear();                                        // T28, each number once in the log
    for (int i = 0; i < 2; ++i)
        for (uint32_t number : { 2u, 4u, 18u, 25u, 26u, 27u, 30u, 31u, 32u, 35u, 36u, 38u, 39u, 40u, 46u }) CHECK_EQ(c.request(number, { 0, 0, 0, 0 }), kMinus1);
    CHECK_EQ(c.lines.size(), size_t(15));
}

// ==== the eighth round: the DMA end is seen (E37 to E39)

// A read by 17 handed in and worked on up to the call 2 that ends it; that call has just returned
uint32_t readEnded(Console& c, uint32_t sector = 45250)
{
    const uint32_t id = c.request(17, { sector, 2, 0x0C400000, 0 });
    CHECK(int32_t(id) >= 1);
    c.work();
    c.clock += 1u << 20;
    const int seen = c.dmaSeen;
    c.work();
    CHECK(c.bit14);                                         // raised
    CHECK_EQ(c.dmaSeen, seen);                              // (c) and not cleared by the call that raised it
    return id;
}

void interruptSeen()
{
    {   // (a) and (i): a new unit has no mark; after a read by 17 the next call 2 clears bit 14, once
        Console c;
        c.gdrom();
        for (int i = 0; i < 3; ++i) { c.work(); CHECK_EQ(c.disc(1, 5, kAnswer), 0u); c.disc(7, 5, kAnswer); }
        CHECK_EQ(c.dmaSeen, 0);                             // (i)
        const uint32_t id = readEnded(c);
        c.work();
        CHECK(!c.bit14);
        CHECK_EQ(c.dmaSeen, 1);
        c.work();
        CHECK_EQ(c.ask(id), 2u);
        c.disc(7, id, kAnswer);
        CHECK_EQ(c.dmaSeen, 1);                             // dropped: nothing more to clear
        CHECK(c.holds(0x8C400000, 45100, 4096));
    }
    {   // (b) K's order: its handler clears bit 14 itself first, then call 2. Still one, and no harm
        Console c;
        c.gdrom();
        const uint32_t id = readEnded(c);
        c.bit14 = false;
        c.work();
        CHECK(!c.bit14);
        CHECK_EQ(c.dmaSeen, 1);
        CHECK_EQ(c.ask(id), 2u);
        CHECK_EQ(c.dmaSeen, 1);
    }
    {   // (c) also for a piece of a DMA stream: the call 2 that ends it doesn't clear, the next one does.
        // Changed in the ninth round (E41): the call 1 between them no longer clears; the next call 2 does
        Console c;
        c.gdrom();
        const uint32_t id = openStream(c, 28, 4);
        almost(c, id, 0, 6);
        c.work();
        CHECK(c.bit14);
        CHECK_EQ(c.dmaSeen, 0);
        CHECK_EQ(c.ask(id), 3u);
        CHECK(c.bit14);
        CHECK_EQ(c.dmaSeen, 0);
        c.work();
        CHECK(!c.bit14);
        CHECK_EQ(c.dmaSeen, 1);
    }
    {   // (d) ends of two calls with no 1, 2 or 7 between them can't happen (every end is raised inside a call 2, which looks first),
        // so: two ends in calls 2 one after the other; each clears the earlier one before raising its own, never two at once
        Console c;
        c.gdrom();
        const uint32_t id = openStream(c, 28, 4);
        CHECK_EQ(c.piece(id, 0x0C100000, 1024), 0u);
        c.work();                                           // starts piece 1
        c.clock += 1u << 20;
        c.work();                                           // ends piece 1, inside a sector that is kept
        CHECK_EQ(c.piece(id, 0x0C100400, 1024), 0u);        // a 6: doesn't clear
        CHECK_EQ(c.dmaSeen, 0);
        CHECK(c.bit14);
        c.work();                                           // clears piece 1's end, starts piece 2; the kept sector makes it due at once
        CHECK_EQ(c.dmaSeen, 1);
        CHECK_EQ(runs(c, "dma"), 2u);                       // and ends piece 2 in the same call
        CHECK(c.bit14);
        c.disc(7, id, kAnswer);
        c.disc(7, id, kAnswer);
        c.work();
        CHECK_EQ(c.dmaSeen, 2);                             // one for each end, the second only once
        CHECK(!c.bit14);
    }
    {   // (e) calls other than 1, 2 and 7 leave it: 0, 3 to 6, 8 to 15, the miscellaneous group, a handler's group, an unknown group
        Console c;
        c.gdrom();
        readEnded(c);
        c.request(29);
        c.disc(3);
        c.disc(4, kAnswer);
        c.disc(5, kF, kV);
        c.piece(5, 0x0C100000, 32);
        c.disc(8, 5);
        c.disc(9);
        c.setWords(kWords, { 1, 0, 0, 0 });
        c.disc(10, kWords);
        c.disc(11, 0, 0);
        c.piece(5, 0x0C100000, 32, 12);
        c.disc(13, 5, kAnswer);
        c.disc(14);
        c.disc(15);
        c.disc(16);
        c.misc(1, 3, 0x8C020000);
        c.raw(0, 0, 3, 2);                                  // goes to the handler of group 3
        c.raw(0, 0, 9, 1);
        c.misc(0);
        CHECK(c.bit14);
        CHECK_EQ(c.dmaSeen, 0);
        c.work();                                           // a call 3 or 9 between didn't drop it either
        CHECK_EQ(c.dmaSeen, 1);
    }
    for (const uint32_t call : { 7u, 1u })                  // (f) rewritten in the ninth round (E41): calls 7 and 1 no longer clear, also with
        for (const uint32_t id : { 0u, 77u })               // an id that means nothing; the next call 2 does, once
        {
            Console c;
            c.gdrom();
            const uint32_t read = readEnded(c);
            c.setWords(kAnswer, { 9, 9, 9, 9 });
            CHECK_EQ(c.disc(call, id, kAnswer), 0u);
            CHECK(c.bit14);
            CHECK_EQ(c.dmaSeen, 0);
            c.work();
            CHECK(!c.bit14);
            CHECK_EQ(c.dmaSeen, 1);
            CHECK_EQ(c.ask(read), 2u);
            CHECK_EQ(c.dmaSeen, 1);
        }
    {   // (g) a host without disc_dma_seen: nothing breaks, the answers are the same, bit 14 stays for the program
        Console c;
        c.gdrom();
        c.host.disc_dma_seen = nullptr;
        const uint32_t id = readEnded(c);
        c.work();
        c.disc(7, id, kAnswer);
        CHECK_EQ(c.ask(id), 2u);
        CHECK(c.bit14);
        CHECK_EQ(c.dmaSeen, 0);
        CHECK(c.holds(0x8C400000, 45100, 4096));
    }
}

// ==== the ninth round: only call 2 sees the DMA end (E40 to E43); (a) to (i) as the ninth round's task lists them

void interruptSeenByCallTwo()
{
    for (uint32_t pieces = 1; pieces <= 3; ++pieces)        // (a) K's order by DMA: picture handler 2 then 1, irq 2, 1, 5, then the waiting program 2, 1
    {
        Console c;
        c.gdrom();
        const uint32_t id = openStream(c, 28, pieces * 2);
        for (uint32_t i = 0; i < pieces; ++i)
        {
            const bool last = i + 1 == pieces;
            almost(c, id, i, 6);
            c.work();                                       // the picture handler's call 2 ends the piece
            CHECK(c.bit14);
            CHECK_EQ(c.dmaSeen, int(i));
            CHECK_EQ(c.ask(id), 3u);                        // straight after it, its call 1: nothing cleared, no line
            CHECK(c.bit14);
            CHECK_EQ(c.dmaSeen, int(i));
            c.work();                                       // irq's call 2: clears, once
            CHECK(!c.bit14);
            CHECK_EQ(c.dmaSeen, int(i + 1));
            CHECK_EQ(c.ask(id), last ? 2u : 3u);
            CHECK_EQ(c.disc(5, kF, kV), 0u);
            CHECK_EQ(runs(c, kRunF), i + 1);                // the sixth round's table: one run for each piece
            c.work();                                       // the waiting program
            CHECK_EQ(c.ask(id), last ? 0u : 3u);
            CHECK_EQ(c.dmaSeen, int(i + 1));
        }
        Events expected;
        for (uint32_t i = 0; i < pieces; ++i) { expected.push_back("dma"); expected.push_back(kRunF); }
        CHECK(c.events == expected);
        CHECK_EQ(lines43(c), 0);                            // a K program writes no line
        CHECK(c.holds(kBuffer, 45000, pieces * kPieceBytes));
    }
    {   // (b) a call 7 after the end, as the call 1 in (a): no clearing, the mark stays; the next call 2 clears
        Console c;
        c.gdrom();
        const uint32_t id = openStream(c, 28, 4);
        almost(c, id, 0, 6);
        c.work();
        CHECK_EQ(left(c, id, 7), kPieceBytes);
        CHECK(c.bit14);
        CHECK_EQ(c.dmaSeen, 0);
        CHECK_EQ(lines43(c), 0);
        c.work();
        CHECK(!c.bit14);
        CHECK_EQ(c.dmaSeen, 1);
        CHECK_EQ(left(c, id, 7), kPieceBytes);
        c.work();
        CHECK_EQ(c.dmaSeen, 1);
    }
    {   // (c) the game's order: a read by 17 ends in a call 2, the next call 2 clears
        Console c;
        c.gdrom();
        const uint32_t id = readEnded(c);
        c.work();
        CHECK(!c.bit14);
        CHECK_EQ(c.dmaSeen, 1);
        CHECK_EQ(c.ask(id), 2u);
        c.work();
        CHECK_EQ(c.dmaSeen, 1);
        CHECK_EQ(lines43(c), 0);
    }
    {   // (d) a call 2 that clears an old end and raises a new one: the new mark stands until the following call 2
        Console c;
        c.gdrom();
        const uint32_t id = openStream(c, 28, 4);
        CHECK_EQ(c.piece(id, 0x0C100000, 1024), 0u);
        c.work();
        c.clock += 1u << 20;
        c.work();                                           // ends piece 1, inside a sector that is kept
        CHECK_EQ(c.piece(id, 0x0C100400, 1024), 0u);
        c.work();                                           // clears piece 1's end first, then piece 2 is due at once and ends
        CHECK_EQ(c.dmaSeen, 1);
        CHECK_EQ(runs(c, "dma"), 2u);
        CHECK(c.bit14);
        CHECK_EQ(c.ask(id), 3u);
        CHECK_EQ(left(c, id, 7), 8192u - 2048u);
        CHECK(c.bit14);
        CHECK_EQ(c.dmaSeen, 1);
        CHECK_EQ(lines43(c), 1);                            // that was a second call 1/7 on the new mark
        c.work();
        CHECK(!c.bit14);
        CHECK_EQ(c.dmaSeen, 2);
        c.work();
        CHECK_EQ(c.dmaSeen, 2);
    }
    {   // (e) E43: one call 1 on a standing mark writes nothing, also again at a later end (the clearing call 2 resets the count); call 13 doesn't count
        Console c;
        c.gdrom();
        uint32_t id = readEnded(c);
        CHECK_EQ(c.ask(id), 2u);
        c.work();
        id = readEnded(c);
        CHECK_EQ(c.ask(id), 2u);
        c.disc(13, id, kAnswer);
        c.disc(13, id, kAnswer);
        c.work();
        CHECK_EQ(lines43(c), 0);
        CHECK_EQ(c.dmaSeen, 2);
    }
    {   // (e) two calls 1 and a call 7: one line, at the second; none after the clearing, also not at a later end; a new unit may write it again
        Console c;
        c.gdrom();
        uint32_t id = readEnded(c);
        const DcBiosRegs regs = c.raw(id, kAnswer, 0, 1);
        CHECK_EQ(regs.r[0], 2u);                            // answers unchanged: done, once
        CHECK_EQ(lines43(c), 0);
        CHECK_EQ(c.ask(id), 0u);
        CHECK_EQ(lines43(c), 1);
        c.disc(7, id, kAnswer);
        CHECK_EQ(lines43(c), 1);
        CHECK(c.bit14);
        CHECK_EQ(c.dmaSeen, 0);
        c.work();
        CHECK_EQ(c.dmaSeen, 1);
        c.ask(id);
        c.disc(7, id, kAnswer);                             // no mark: nothing counts
        id = readEnded(c);
        for (int i = 0; i < 5; ++i) { c.ask(id); c.disc(7, id, kAnswer); }
        CHECK_EQ(lines43(c), 1);
        CHECK_EQ(c.dmaSeen, 1);
        DcBiosDisc_Free(c.unit);                            // (i) a new unit while the old mark stood: it starts without the mark
        c.unit = DcBiosDisc_New();
        for (int i = 0; i < 3; ++i) { c.work(); c.disc(1, 5, kAnswer); c.disc(7, 5, kAnswer); }
        CHECK_EQ(c.dmaSeen, 1);
        CHECK_EQ(lines43(c), 1);
        id = readEnded(c);
        c.ask(id);
        c.ask(id);
        CHECK_EQ(lines43(c), 2);                            // the new unit writes its own line
        c.work();
        CHECK_EQ(c.dmaSeen, 2);
    }
    for (uint32_t what = 0; what <= 16; ++what)             // (f) no call but 2 clears or drops the mark, many times over
    {
        if (what == 2) continue;
        Console c;
        c.gdrom();
        readEnded(c);
        for (int i = 0; i < 4; ++i)
        {
            c.setWords(kWords, { 1, 0, 0, 0 });
            c.disc(what, 5, kWords);
            c.disc(what, 0, kAnswer);
        }
        c.raw(0, 0, kMinus1, 0);
        c.raw(0, 0, 9, 2);
        CHECK(c.bit14);
        CHECK_EQ(c.dmaSeen, 0);
        CHECK_EQ(lines43(c), what == 1 || what == 7 ? 1 : 0);
        c.work();                                           // the mark was still there
        CHECK(!c.bit14);
        CHECK_EQ(c.dmaSeen, 1);
    }
    {   // (g) a host without disc_dma_seen: the call 2 drops the mark all the same, so a later call 2 calls nothing and calls 1/7 count nothing
        Console c;
        c.gdrom();
        const auto seen = c.host.disc_dma_seen;
        c.host.disc_dma_seen = nullptr;
        const uint32_t id = readEnded(c);
        CHECK_EQ(c.ask(id), 2u);
        c.work();                                           // drops the mark; bit 14 stays for the program
        CHECK(c.bit14);
        CHECK_EQ(c.ask(id), 0u);
        c.ask(id);
        c.disc(7, id, kAnswer);
        CHECK_EQ(lines43(c), 0);
        c.host.disc_dma_seen = seen;
        c.bit14 = false;                                    // the program's own handler
        c.work();
        CHECK_EQ(c.dmaSeen, 0);
        CHECK(c.holds(0x8C400000, 45100, 4096));
    }
    for (uint32_t pieces = 1; pieces <= 3; ++pieces)        // (h) K's processor order: never an end, never a clearing, runs 0; 1, 0; 1, 1, 0
    {
        Console c;
        c.gdrom();
        const uint32_t id = openStream(c, 37, pieces * 2);
        c.disc(11, kF, kV);
        for (uint32_t i = 0; i < pieces; ++i)
        {
            almost(c, id, i, 12);
            c.work();
            CHECK_EQ(c.ask(id), 3u);
            CHECK_EQ(left(c, id, 13), (pieces - 1 - i) * kPieceBytes);
            CHECK_EQ(runs(c, kRunF), i + 1 == pieces ? i : i + 1);
        }
        CHECK(!c.bit14);
        CHECK_EQ(c.dmaSeen, 0);
        CHECK_EQ(lines43(c), 0);
    }
    {   // (i) a new unit has no mark
        Console c;
        c.gdrom();
        for (int i = 0; i < 3; ++i) { c.disc(1, 5, kAnswer); c.disc(7, 5, kAnswer); c.work(); }
        CHECK_EQ(c.dmaSeen, 0);
        CHECK_EQ(lines43(c), 0);
    }
}

// (h) E39: the program's functions run as before. K's table and a function set once, both with and without disc_dma_seen
void functionsUnchanged()
{
    for (const bool seen : { true, false })
        for (const bool handler : { true, false })
            for (uint32_t pieces = 1; pieces <= 3; ++pieces)
            {
                Console c;
                c.gdrom();
                if (!seen) c.host.disc_dma_seen = nullptr;
                const uint32_t id = openStream(c, 28, pieces * 2);
                if (!handler) c.disc(5, kF, kV);            // set once beforehand (S25)
                for (uint32_t i = 0; i < pieces; ++i)
                {
                    almost(c, id, i, 6);
                    c.work();                               // the picture handler: ends the piece
                    CHECK(c.bit14);
                    CHECK_EQ(c.ask(id), 3u);
                    c.work();                               // irq
                    CHECK_EQ(c.ask(id), i + 1 == pieces ? 2u : 3u);
                    if (handler) c.disc(5, kF, kV);
                    CHECK_EQ(runs(c, kRunF), i + 1);        // one run for each piece, as in the sixth round
                    CHECK_EQ(runs(c, "dma"), i + 1);
                    CHECK_EQ(c.dmaSeen, seen ? int(i + 1) : 0);
                    CHECK_EQ(c.bit14, !seen);
                }
                Events expected;
                for (uint32_t i = 0; i < pieces; ++i) { expected.push_back("dma"); expected.push_back(kRunF); }
                CHECK(c.events == expected);
                CHECK(c.holds(kBuffer, 45000, pieces * kPieceBytes));
            }
}

// T29 and hostile values: two consoles get the same calls and must stay alike; nothing is written outside main memory
void randomCalls()
{
    const uint32_t corners[] = { 0, 1, 2, 3, 6, 7, 32, 64, 149, 150, 750, 45150, 50349, 0x1FF, 2048, 4096, 0x8C100000, 0x0C100000, 0xAC200000, 0x8CFFFFE0, 0x8CFFFFFF,
                                 0x8D000000, 0x7FFFFFFF, 0x80000000, 0xFFFFFFFF, 0xFFFFFF00, kWords, 0x1000000, 0x200000 };
    const uint32_t numbers[] = { 16, 17, 19, 20, 21, 22, 23, 24, 28, 28, 28, 29, 33, 34, 37, 37 };
    Console a, b;
    b.host.disc_dma_seen = nullptr;                         // E37, E39: a host without it hears and sees exactly the same
    std::vector<uint32_t> heard[2];
    for (Console* c : { &a, &b })
    {
        bool unseen = false;                                // E41 as a model: what `a` should do with each call
        int askedUnseen = 0, linesWanted = 0;               // E43 as a model: calls 1/7 on a standing mark, lines of E43 so far
        Dice dice{ std::mt19937(29) };
        const auto any = [&] { return dice() % 8 ? corners[dice() % std::size(corners)] : dice(); };
        c->gdrom();
        c->whole = true;
        uint32_t id = 0;
        for (int i = 0; i < 200000; ++i)
        {
            c->clock += dice() % 30000;
            if (dice() % 50 == 0) c->readsFail = !c->readsFail;
            uint32_t what = dice() % 17, r4 = any(), r5 = any(), group = dice() % 20 ? 0 : any();
            if (dice() % 10)                                // calls that make sense, so that jobs get somewhere
            {
                const int kind = int(dice() % 5);
                const bool enough = dice() % 60 == 0;       // now and then a job is broken off
                if (kind == 0) c->setWords(kWords, { dice() % 2 ? 45150 + dice() % 5000 : any(), dice() % 2 ? dice() % 5 : any(), dice() % 2 ? kBuffer : any(), dice() % 9 ? 0 : any() });
                if (kind == 1) c->setWords(kWords, { kBuffer + dice() % 256 * 32, dice() % 200 * 32 });
                group = 0;
                what = kind == 0 ? 0 : kind == 1 ? (dice() % 2 ? 6 : 12) : kind == 2 ? 1 : enough ? 8 : 2;
                r4 = kind == 0 ? numbers[dice() % std::size(numbers)] : id;
                r5 = kind == 2 ? kAnswer : kWords;
            }
            const size_t eventsBefore = c->events.size();
            const int seenBefore = c->dmaSeen;
            const DcBiosRegs r = c->raw(r4, r5, group, what);
            const bool clears = group == 0 && what == 2 && unseen;        // only call 2 of the disc group clears, and only an end of an earlier call
            if (group == 0 && (what == 1 || what == 7) && unseen && ++askedUnseen == 2 && linesWanted == 0) linesWanted = 1;
            if (clears) askedUnseen = 0;
            const bool ended = std::count(c->events.begin() + std::ptrdiff_t(eventsBefore), c->events.end(), std::string("dma")) > 0;
            unseen = (unseen && !clears) || ended;          // the same for `b`, which only has no disc_dma_seen
            CHECK_EQ(lines43(*c), linesWanted);
            if (c == &a)
            {
                CHECK_EQ(c->dmaSeen - seenBefore, clears ? 1 : 0);
                CHECK_EQ(c->bit14, unseen);                 // nobody else clears bit 14 here
            }
            if (group == 0 && what == 0 && int32_t(r.r[0]) > 0) id = r.r[0];
            heard[c == &a ? 0 : 1].push_back(r.r[0]);
        }
    }
    CHECK(heard[0] == heard[1] && a.memory == b.memory && a.events == b.events && a.lines == b.lines);
    CHECK(a.events.size() > 1000 && a.reads.size() > 1000 && a.lines.size() < 300);
    CHECK(a.dmaSeen > 100 && b.dmaSeen == 0);               // the model above was really put to work
    CHECK_EQ(lines43(a), 1);                                // and so was E43's
}
} // namespace

int main()
{
    reads();
    fourthWord();
    endlessAsking();
    openingWaitsForNothing();
    crookedPieces();
    musicUpToData();
    handlersNeverSet();
    withoutDisc();
    tables();
    formats();
    streams();
    piecesByTheProcessor();
    piecesByDma();
    twoStreamsAndARead();
    callFive();
    sound();
    handlersAndTheRest();
    interruptSeen();
    interruptSeenByCallTwo();
    functionsUnchanged();
    randomCalls();
    return report("dcb2");
}
