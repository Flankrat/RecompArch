// SPDX-License-Identifier: GPL-3.0-or-later
// RecompArch. test_system.cpp: tests of unit DCB3, written from NOTE.md, ANSWERS.md and TESTS-IDEAS.md (T1 to T17).
// R and a number is a row of the second round of answers.
// Build, in the unit's folder: clang++ -std=c++20 -g -fsanitize=address,undefined -I. out/system.cpp out/tests/test_system.cpp -o test_system
#include "pretend_machine.h"

#include <algorithm>

namespace
{
constexpr uint32_t kMinus1 = 0xFFFFFFFF, kBuffer = 0x8C100000;
using Bytes = std::vector<uint8_t>;

struct Console : PretendMachine
{
    DcBiosSystem* unit = DcBiosSystem_New();
    ~Console() { DcBiosSystem_Free(unit); }

    DcBiosRegs marked()
    {
        DcBiosRegs r{};
        for (uint32_t i = 0; i < 16; ++i) r.r[i] = 0x11110000 + i;
        r.pr = r.pc = 0x8C012344;
        return r;
    }
    uint32_t go(int call, DcBiosRegs r)                     // every call: only R0 may differ afterwards
    {
        const DcBiosRegs before = r;
        DcBiosSystem_Call(unit, &host, call, &r);
        CHECK(std::equal(r.r + 1, r.r + 16, before.r + 1) && r.pr == before.pr && r.pc == before.pc);
        return r.r[0];
    }
    uint32_t info(uint32_t what, uint32_t a = 0, uint32_t b = 0) { auto r = marked(); r.r[7] = what; r.r[4] = a; r.r[5] = b; return go(DC_CALL_INFO, r); }
    uint32_t settings(uint32_t what, uint32_t a = 0, uint32_t b = 0, uint32_t c = 0)
    {
        auto r = marked(); r.r[7] = what; r.r[4] = a; r.r[5] = b; r.r[6] = c;
        return go(DC_CALL_SETTINGS, r);
    }
    uint32_t font(uint32_t what) { auto r = marked(); r.r[1] = what; r.r[7] = 1; return go(DC_CALL_FONT, r); }
    void leave(uint32_t how) { auto r = marked(); r.r[4] = how; go(DC_CALL_LEAVE, r); }
};

void settingsMemory()
{
    Console c;
    const uint32_t sizes[5] = { 8192, 8192, 16384, 32768, 65536 };                       // T1
    std::vector<int> covered(128 << 10);
    uint32_t start[5];
    for (uint32_t i = 0; i < 5; ++i)
    {
        CHECK_EQ(c.settings(0, i, kBuffer), 0u);
        start[i] = c.word(kBuffer);
        CHECK_EQ(c.word(kBuffer + 4), sizes[i]);
        for (uint32_t b = 0; b < sizes[i]; ++b) ++covered[start[i] + b];
    }
    CHECK(std::all_of(covered.begin(), covered.end(), [](int n) { return n == 1; }));
    c.setWords(kBuffer, { 7, 8 });                          // T2
    CHECK_EQ(c.settings(0, 5, kBuffer), kMinus1);
    CHECK_EQ(c.settings(0, kMinus1, kBuffer), kMinus1);
    CHECK(c.word(kBuffer) == 7 && c.word(kBuffer + 4) == 8);
    CHECK_EQ(c.settings(0, 1, 0), kMinus1);
    CHECK_EQ(c.settings(0, 1, 0x8CFFFFFC), kMinus1);

    const uint32_t games = start[3];
    c.memory[0x200000] = 0x0F;                              // T3
    CHECK_EQ(c.settings(2, games, 0x8C200000, 1), 1u);
    CHECK_EQ(c.settings(1, games, kBuffer, 1), 1u);
    CHECK_EQ(int(c.memory[0x100000]), 0x0F);
    CHECK_EQ(c.settingsChanged, 1);
    CHECK_EQ(c.settings(2, games, 0x8C200000, 1), 1u);      // the same again changes nothing
    CHECK_EQ(c.settingsChanged, 1);
    c.memory[0x200000] = 0xF0;
    CHECK_EQ(c.settings(2, games, 0x8C200000, 1), 1u);
    CHECK_EQ(int(c.flash[games]), 0);
    CHECK_EQ(c.settingsChanged, 2);

    for (uint32_t i = 0; i < 100; ++i) c.memory[0x200000 + i] = uint8_t(i * 3);           // T4, by the physical address
    CHECK_EQ(c.settings(2, games + 64, 0x0C200000, 100), 100u);
    CHECK_EQ(c.settings(1, games + 64, 0xAC100000, 100), 100u);
    CHECK(std::equal(&c.memory[0x200000], &c.memory[0x200000] + 100, &c.memory[0x100000]));

    for (size_t i = 0; i < c.flash.size(); ++i) c.flash[i] = uint8_t(i * 5);               // T5
    Bytes wanted = c.flash;
    std::fill_n(wanted.begin() + games, 32768, uint8_t(0xFF));
    CHECK_EQ(c.settings(3, games), 0u);
    CHECK(c.flash == wanted);
    const int told = c.settingsChanged;
    CHECK_EQ(c.settings(3, games + 64), kMinus1);           // T6
    CHECK_EQ(c.settings(3, 0xFFFFFFFF), kMinus1);
    CHECK_EQ(c.settings(3, start[0]), kMinus1);             // factory settings
    CHECK_EQ(c.settings(2, start[0] + 8191, 0x8C200000, 1), kMinus1);
    CHECK_EQ(c.settings(2, start[0] - 1, 0x8C200000, 2), kMinus1);

    const Bytes ram = c.memory;
    CHECK_EQ(c.settings(1, 131071, kBuffer, 2), kMinus1);   // T7
    CHECK_EQ(c.settings(1, 0xFFFFFFF0, kBuffer, 0x20), kMinus1);
    CHECK_EQ(c.settings(1, 0, kBuffer, kMinus1), kMinus1);
    CHECK_EQ(c.settings(1, 0, 0x8CFFFFFF, 2), kMinus1);
    CHECK_EQ(c.settings(1, 0, 0xFFFFFFFE, 16), kMinus1);
    CHECK_EQ(c.settings(2, games, 0x8BFFFFFF, 2), kMinus1); // T8
    CHECK_EQ(c.settings(2, games, 0, 100), kMinus1);
    CHECK_EQ(c.settings(1, 5, kBuffer, 0), 0u);             // T9
    CHECK_EQ(c.settings(2, 5, kBuffer, 0), 0u);
    CHECK_EQ(c.settings(9), kMinus1);
    CHECK(c.memory == ram && c.flash == wanted);
    CHECK_EQ(c.settingsChanged, told);
    CHECK_EQ(c.settings(1, 0, kBuffer, 131072), 131072u);
}

void addressesOutside()                                     // R4
{
    const uint32_t games = 0x10000, factory = 0x1A000;
    struct Case { uint32_t what, offset, address, bytes; };
    for (const Case& first : { Case{ 0, 1, 0x7C001000, 0 }, { 1, games, 0xA0100020, 16 }, { 2, games, 0x7C001000, 16 }, { 1, games, 0x8CFFFFFF, 2 }, { 2, games, 0, 1 } })
    {
        Console c;
        const Bytes ram = c.memory, flash = c.flash;
        CHECK_EQ(c.settings(1, games, 0x7C001000, 0), 0u);  // these fail or succeed for other reasons
        CHECK_EQ(c.settings(1, 131071, 0x7C001000, 2), kMinus1);
        CHECK_EQ(c.settings(2, factory, 0x7C001000, 2), kMinus1);
        CHECK_EQ(c.settings(0, 5, 0x7C001000), kMinus1);
        CHECK_EQ(c.settings(3, games + 64), kMinus1);
        CHECK_EQ(c.lines.size(), size_t(0));
        CHECK_EQ(c.settings(first.what, first.offset, first.address, first.bytes), kMinus1);
        CHECK_EQ(c.lines.size(), size_t(1));
        CHECK_EQ(c.settings(1, games, 0x7C002000, 8), kMinus1);
        CHECK_EQ(c.settings(2, games, 0x7C002000, 8), kMinus1);
        CHECK_EQ(c.settings(0, 2, 0x7C002000), kMinus1);
        CHECK_EQ(c.lines.size(), size_t(1));                // once
        CHECK(c.memory == ram && c.flash == flash);
        CHECK_EQ(c.settings(9), kMinus1);                   // and it doesn't take the place of another line
        CHECK_EQ(c.lines.size(), size_t(2));
    }
    Console c;                                              // the three spellings of main memory are no strangers
    for (const uint32_t address : { 0x0C100000u, 0x8C100000u, 0xAC100000u }) CHECK_EQ(c.settings(1, games, address, 8), 8u);
    CHECK_EQ(c.lines.size(), size_t(0));
}

void information()
{
    Console c;
    CHECK_EQ(c.info(3), 0x8C000070u);                       // before call 0: the address is good
    CHECK(std::memcmp(&c.memory[0x70], &c.host.system_info[8], 8) == 0);
    for (int i = 0; i < 2; ++i)                             // T10
    {
        CHECK_EQ(c.info(0), 0u);
        CHECK_EQ(c.info(3), 0x8C000070u);
        CHECK(std::memcmp(&c.memory[0x70], &c.host.system_info[8], 8) == 0);
    }
    Bytes wanted(PretendMachine::kRam);                     // T11
    std::memcpy(&wanted[0x68], c.host.system_info, 24);
    CHECK(c.memory == wanted);
    CHECK_EQ(c.info(2, 5, kBuffer), kMinus1);               // T12
    CHECK_EQ(c.info(2, 10, kBuffer), kMinus1);
    CHECK_EQ(c.info(1), kMinus1);
    CHECK_EQ(c.info(1), kMinus1);
    CHECK(c.memory == wanted);
    CHECK_EQ(c.lines.size(), size_t(2));
    for (uint32_t i = 0; i < 1000; ++i) CHECK_EQ(c.info(1000 + i), kMinus1);
    CHECK_EQ(c.lines.size(), size_t(3));
}

void fontAndLeaving()
{
    Console c;
    CHECK_EQ(c.font(1), 0u);                                // T13 to T16
    CHECK_EQ(c.font(0), c.host.font_address);
    CHECK_EQ(c.font(1), kMinus1);
    c.font(2);
    CHECK_EQ(c.font(0), c.host.font_address);
    c.font(2);
    CHECK_EQ(c.font(1), 0u);
    CHECK_EQ(c.font(3), kMinus1);
    for (uint32_t how : { kMinus1, 1u, 3u, 77u }) c.leave(how);                             // T17
    CHECK(c.left == (std::vector<int>{ DC_LEAVE_RESTART, DC_LEAVE_MENU, DC_LEAVE_MUSIC_MENU, DC_LEAVE_OTHER }));
    CHECK_EQ(c.go(9, c.marked()), kMinus1);
}

void randomCalls()
{
    Console c;
    std::mt19937 dice(3);
    const uint32_t corners[] = { 0, 1, 2, 3, 4, 5, 0x8C000000, 0x8CFFFFFF, 0x8CFFFFF0, 0x8D000000, 0x0C000000, 0xACFFFFFE, 0x10000, 0x1A000, 0x1FFFF,
                                 0x20000, 0x7FFFFFFF, 0x80000000, 0xFFFFFFFF, 0xFFFFFFFE, 0x1000000, 0x1000001, kBuffer };
    const Bytes factory(c.flash.begin() + 0x1A000, c.flash.begin() + 0x1C000);
    for (int i = 0; i < 100000; ++i)
    {
        DcBiosRegs r{};
        for (uint32_t& x : r.r) x = dice() % 4 ? corners[dice() % std::size(corners)] : dice();
        if (dice() % 2) { r.r[7] = dice() % 5; r.r[6] = dice() % 5000; }
        c.go(int(dice() % 6) - 1, r);
    }
    CHECK(std::equal(factory.begin(), factory.end(), c.flash.begin() + 0x1A000));
    CHECK(c.lines.size() < 300);
}
} // namespace

int main()
{
    settingsMemory();
    addressesOutside();
    information();
    fontAndLeaving();
    randomCalls();
    return report("dcb3");
}
