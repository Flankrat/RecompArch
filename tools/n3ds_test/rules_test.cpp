// SPDX-License-Identifier: GPL-3.0-or-later
// What the 3DS family decides without the console (runtime/n3ds/system/family_rules.h), the part of a game's library that is
// the same for every game (runtime/n3ds/library/glue.cpp), and the files the hub takes for 3DS programs (n3ds_console.h)
#include <chrono>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>

#include "n3ds/cpu/n3ds_code.h"
#include "n3ds/n3ds_console.h"
#include "n3ds/system/family_rules.h"
#include "n3ds_test.h"

// (the stack probe is for a library without a C library; this program's has one)
#pragma push_macro("__x86_64__")
#undef __x86_64__
#include "cpu/game_dll_stack_probe.h"
#pragma pop_macro("__x86_64__")
// glue.cpp as a game's library has it, but for the names that this program's C library has too
extern const ArmModule n3ds_main = { "made up", nullptr, 0, 0, -1 };
extern const char g_n3dsSource[] = "which program";
#define memcpy GlueCopy
#define memmove GlueMove
#define memset GlueFill
#define _fltused GlueFloat
#include "n3ds/library/glue.cpp"
#undef memcpy
#undef memmove
#undef memset
#undef _fltused

using namespace n3ds;

namespace
{
void Pictures()
{
    // dot (dx, dy) of the lower screen as a pointer on the whole picture, and back
    for (const auto& [dx, dy] : { std::pair{ 0.5f, 0.5f }, { 319.5f, 0.5f }, { 0.5f, 239.5f }, { 80.0f, 60.0f }, { 319.5f, 239.5f } })
    {
        const float x = (40 + dx) / 400 * 2 - 1, y = 1 - (240 + dy) / 480 * 2;
        float across = -1, down = -1;
        N3dsCheck(OnBottomScreen(x, y, across, down), "a dot of the lower screen isn't on it");
        N3dsCheck(std::abs(across * 320 - dx) < 0.01f && std::abs(down * 240 - dy) < 0.01f, "a dot of the lower screen is somewhere else");
    }
    float a, d;
    N3dsCheck(!OnBottomScreen(0, 0.5f, a, d) && !OnBottomScreen(-0.95f, -0.5f, a, d) && !OnBottomScreen(0.95f, -0.5f, a, d), "a place beside the lower screen is on it");
}

void Ends()
{
    using namespace std::chrono_literals;
    StopRule rule;
    const StopRule::Clock::time_point t{ 100s };
    int asked = 0;
    StopRule::Clock::duration waited{};
    bool may = false;
    const auto mayStop = [&](StopRule::Clock::duration w) { return asked++, waited = w, may; };
    N3dsCheck(!rule.Now(false, false, t, mayStop) && !asked, "it stops by itself");
    N3dsCheck(!rule.Now(true, false, t + 1s, mayStop) && asked == 1 && waited == 0s, "Stop doesn't wait for the save");
    N3dsCheck(!rule.Now(true, false, t + 1500ms, mayStop) && waited == 500ms, "the wait isn't counted from the first time");
    N3dsCheck(rule.Now(true, true, t + 1500ms, mayStop) && asked == 2, "the process's end waits for a save");
    may = true;
    N3dsCheck(rule.Now(true, false, t + 1600ms, mayStop) && waited == 600ms, "Stop doesn't end when the save is through");
}

void Stuck()
{
    using namespace std::chrono_literals;
    StuckRule rule;
    const StuckRule::Clock::time_point t{ 100s };
    N3dsCheck(!rule.Now(t + 1000s), "it ends by itself");
    rule.Asked(t), rule.Asked(t + 2s);          // (the hub may ask again: the first time counts)
    N3dsCheck(!rule.Now(t + 2200ms) && rule.Now(t + 3s), "a program that is stuck is ended too early or too late");
}

void Libraries()
{
    Program program;
    program.text.bytes = { 1, 2, 3, 4 }, program.readOnly.bytes = { 5 }, program.data.bytes = { 6, 7 };
    const uint8_t all[] = { 1, 2, 3, 4, 5, 6, 7 };
    std::string hash;
    for (const uint8_t b : Sha256::Of(all, sizeof all)) hash += std::format("{:02x}", b);
    N3dsLibrary library{ kN3dsLibraryAbi, &n3ds_main, N3ds_LayoutHere(), hash.c_str() };
    N3dsEqualText(WhyNot(&library, program), "", "a library that fits");
    program.data.bytes[1] = 8;
    N3dsCheck(WhyNot(&library, program).find("another program") != std::string::npos, "the library of another program is used");
    program.data.bytes[1] = 7;
    N3dsLibrary other = library;
    other.abi++;
    N3dsCheck(WhyNot(&other, program).find("another version") != std::string::npos, "a library of another version is used");
    other = library, other.layout.slotsAt += 8;
    N3dsCheck(WhyNot(&other, program).find("another version") != std::string::npos, "a library with other lists is used");
    other = library, other.layout.find = [](const ArmCode* code, uint32_t) { return code->Find(0x100000); };
    N3dsCheck(WhyNot(&other, program).find("another version") != std::string::npos, "a library that finds the wrong function is used");
    N3dsCheck(!WhyNot(nullptr, program).empty(), "no library is one");
}

void Cards()
{
    const uint8_t luid[8] = { 0x01, 0xAB, 0, 0, 0, 0, 0, 0xF0 };
    N3dsEqualText(LuidText(luid), "01ab0000000000f0", "a card's number as the hub writes it");
    using List = std::vector<uint32_t>;
    N3dsCheck(CardOrder({ "a", "b", "c" }, "b") == List{ 1, 0, 2 }, "the hub's card isn't tried first");
    N3dsCheck(CardOrder({ "a", "", "c" }, nullptr) == List{ 0, 1, 2 } && CardOrder({ "", "" }, "") == List{ 0, 1 } && CardOrder({ "a", "b" }, "z") == List{ 0, 1 }, "the order without the hub's card");
    N3dsCheck(CardOrder({}, "a").empty(), "a card where there is none");
}

struct Asked
{
    uint32_t address, bytes, value;
} s_asked;
void Glue()
{
    const N3dsHost host = { [](ArmCtx*, uint32_t address, uint32_t bytes) { s_asked = { address, bytes, 0 }; return address ^ bytes; },
                            [](ArmCtx*, uint32_t address, uint32_t bytes, uint32_t value) { s_asked = { address, bytes, value }; },
                            nullptr, nullptr, nullptr };
    N3dsCheck(!recomp_n3ds_game(kN3dsLibraryAbi + 1, &host) && !recomp_n3ds_game(kN3dsLibraryAbi, nullptr), "a library for another version opens");
    const N3dsLibrary* library = recomp_n3ds_game(kN3dsLibraryAbi, &host);
    if (!library) return N3dsCheck(false, "the library doesn't open");
    N3dsCheck(library->abi == kN3dsLibraryAbi && library->program == &n3ds_main && library->source == g_n3dsSource && N3ds_SameLayout(library->layout, N3ds_LayoutHere()), "what the library says of itself");
    for (const uint32_t bytes : { 1u, 2u, 4u })
    {
        N3dsEqual(code::LoadSlow(nullptr, 0x1230, bytes), 0x1230 ^ bytes, "a load through the host");
        N3dsEqual(s_asked.bytes, bytes, "its size");
        code::StoreSlow(nullptr, 0x4560, bytes, 0x99);
        N3dsCheck(s_asked.address == 0x4560 && s_asked.bytes == bytes && s_asked.value == 0x99, "a store through the host");
    }
    // the library's own memmove, both ways and beside each other, against the C library's
    for (const int from : { 0, 3, 8, 20 })
        for (const int to : { 0, 3, 8, 20 })
            for (const size_t n : { 0, 1, 7, 16 })
            {
                uint8_t mine[40], right[40];
                for (int i = 0; i < 40; i++) mine[i] = right[i] = (uint8_t)(i * 7 + 1);
                GlueMove(mine + to, mine + from, n);
                std::memmove(right + to, right + from, n);
                N3dsCheck(!std::memcmp(mine, right, sizeof mine), "memmove from " + std::to_string(from) + " to " + std::to_string(to));
            }
    uint8_t filled[8] = {}, copied[8] = {};
    GlueFill(filled + 1, 0x1AB, 6);
    GlueCopy(copied, filled, 8);
    const uint8_t want[8] = { 0, 0xAB, 0xAB, 0xAB, 0xAB, 0xAB, 0xAB, 0 };
    N3dsCheck(!std::memcmp(copied, want, 8), "memset or memcpy");
}

void Files()
{
    std::vector<uint8_t> file(0x200);
    N3dsCheck(!N3dsStart(file.data(), file.size()), "a file of nothing is a 3DS program");
    for (const char* mark : { "NCCH", "NCSD" })
    {
        std::copy(mark, mark + 4, file.begin() + 0x100);
        N3dsCheck(N3dsStart(file.data(), file.size()) && !N3dsStart(file.data(), 0x103), std::string(mark) + " isn't known");
    }
    const uint8_t homebrew[0x20] = { '3', 'D', 'S', 'X' };
    N3dsCheck(N3dsStart(homebrew, sizeof homebrew) && !N3dsStart(homebrew, 0x1F), "3DSX isn't known");
}
}   // namespace

void RulesSuite()
{
    Pictures();
    Ends();
    Stuck();
    Libraries();
    Cards();
    Glue();
    Files();
}
