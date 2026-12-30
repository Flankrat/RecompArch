// SPDX-License-Identifier: GPL-3.0-or-later
//
// Transfers, data units and the ways into the graphics chip (runtime/ps2/hardware.h, vif.h, gif.h) on lists put together here.
// What UNPACK and STMOD give, the state after an interrupt order and the marks are what a real console printed: ps2autotests
// dma/vif/unpack, stmod and intstall, gs/signal (commit 97469ff, ISC, notice in vu_hardware.inc); the rest follows from the rules.
#include "ps2/hardware.h" // (first: it has a name that <unistd.h> makes a macro of)

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <memory>
#include <random>
#include <string>
#include <vector>

void Check(bool ok, const std::string& what);

namespace
{
using namespace hw;
using Words = std::vector<uint32_t>;
enum : uint32_t { TELL = 0x80000000, FLUSHE = 0x10000000, FLUSH = 0x11000000, FLUSHA = 0x13000000, MSCNT = 0x17000000, STROW = 0x30000000, STCOL = 0x31000000 };
constexpr uint32_t Mscal(uint32_t pair) { return 0x14000000 | pair; }
constexpr uint32_t Cycle(uint32_t cl, uint32_t wl) { return 0x01000000 | wl << 8 | cl; }
constexpr uint32_t Spread(uint32_t kind, uint32_t count, uint32_t at) { return (0x60 | kind) << 24 | (count & 255) << 16 | at; }
constexpr uint32_t Mask(uint32_t) { return 0x20000000; }
constexpr uint32_t D_CTRL = 0x1000E000, D_STAT = 0x1000E010, D_SQWC = 0x1000E030, CSR = 0x12001000, SIGLBLID = 0x12001080, GIF_STAT = 0x10003020;
constexpr uint32_t ChannelAt(uint32_t n) { return n < 2 ? 0x10008000 + n * 0x1000 : n == GIF ? 0x1000A000 : n == FROM_SPR ? 0x1000D000 : 0x1000D400; }
constexpr uint32_t VifAt(uint32_t n) { return 0x10003800 + n * 0x400; }

struct Bench
{
    std::vector<uint8_t> ram = std::vector<uint8_t>(32u << 20), scratch = std::vector<uint8_t>(16u << 10), vu_memory = std::vector<uint8_t>(0x10000);
    vu::Machine vu[2];
    Machine h;
    int64_t now = 0;
    Bench()
    {
        vu::Reset(vu[0], 0, &vu_memory[0x4000], &vu_memory[0]);
        vu::Reset(vu[1], 1, &vu_memory[0xC000], &vu_memory[0x8000]);
        vu[0].other = &vu[1];
        hw::Reset(h, ram.data(), scratch.data(), &vu[0], &vu[1]);
        Put(D_CTRL, 1);
    }
    void Put(uint32_t address, uint64_t v, uint32_t size = 4) { Run(h, now), Write(h, address, &v, size); }
    uint64_t Get(uint32_t address, uint32_t size = 4)
    {
        uint64_t v = 0;
        Run(h, now), Read(h, address, &v, size);
        return v;
    }
    void Store(uint32_t at, Words w) { std::memcpy(&ram[at], w.data(), w.size() * 4); }
    // An entry of a list: how many groups of 16 bytes, which kind, an address, and what a data unit gets of it.
    void Tag(uint32_t at, uint32_t kind, uint32_t groups, uint32_t address = 0, bool irq = false, uint32_t w2 = 0, uint32_t w3 = 0)
    {
        Store(at, {groups | kind << 28 | (uint32_t)irq << 31, address, w2, w3});
    }
    void Wait(int64_t cycles = 100000) { now += cycles, Run(h, now); }
    // A stream for a data unit, sent whole.
    void Send(uint32_t n, Words w, uint32_t at = 0x100000)
    {
        while (w.size() % 4)
            w.push_back(0);
        Store(at, w);
        Put(ChannelAt(n) + 0x10, at), Put(ChannelAt(n) + 0x20, w.size() / 4), Put(ChannelAt(n), 0x101);
        Wait();
    }
    void Packet(Words w, uint32_t at = 0x180000)
    {
        Store(at, w);
        Put(ChannelAt(GIF) + 0x10, at), Put(ChannelAt(GIF) + 0x20, w.size() / 4), Put(ChannelAt(GIF), 0x101);
    }
    std::array<uint32_t, 4> Vector(uint32_t unit, uint32_t n)
    {
        std::array<uint32_t, 4> v;
        std::memcpy(v.data(), vu[unit].mem + n * 16, 16);
        return v;
    }
};
std::string Show(const std::array<uint32_t, 4>& v)
{
    char t[40];
    std::snprintf(t, sizeof t, "%08x %08x %08x %08x", v[0], v[1], v[2], v[3]);
    return t;
}
void Same(const std::array<uint32_t, 4>& got, const std::array<uint32_t, 4>& want, const std::string& what)
{
    Check(got == want, what + ": " + Show(got) + ", wanted " + Show(want));
}
// A packet with one register write each: value (two words) and which register.
Words Rows(const std::vector<std::array<uint32_t, 3>>& rows)
{
    Words w = {(uint32_t)rows.size() | 0x8000, 0x10000000, 0xE, 0};
    for (const auto& r : rows)
        w.insert(w.end(), {r[0], r[1], r[2], 0});
    return w;
}
Words Label(uint32_t v) { return Rows({{v, ~0u, 0x62}}); }

void TestUnpack()
{
    constexpr uint32_t F = 0xFFFFFF88, G = 0xFFFFFF99, H = 0xFFFFFFAA, I = 0xFFFFFFBB;
    const struct
    {
        uint32_t kind;
        bool plain;
        Words data;
        std::array<uint32_t, 4> want;
    } recorded[] = {
        {2, false, {0x88}, {F, F, F, F}},
        {2, true, {0x88}, {0x88, 0x88, 0x88, 0x88}},
        {1, false, {0x8888}, {0xFFFF8888, 0xFFFF8888, 0xFFFF8888, 0xFFFF8888}},
        {1, true, {0x8888}, {0x8888, 0x8888, 0x8888, 0x8888}},
        {0, false, {0x88888888}, {0x88888888, 0x88888888, 0x88888888, 0x88888888}},
        {6, false, {0x9988}, {F, G, F, G}},
        {6, true, {0x9988}, {0x88, 0x99, 0x88, 0x99}},
        {5, false, {0x99998888}, {0xFFFF8888, 0xFFFF9999, 0xFFFF8888, 0xFFFF9999}},
        {4, false, {0x88888888, 0x99999999}, {0x88888888, 0x99999999, 0x88888888, 0x99999999}},
        {10, false, {0xAA9988}, {F, G, H, 0}},
        {10, true, {0xAA9988}, {0x88, 0x99, 0xAA, 0}},
        {9, false, {0x99998888, 0xAAAA}, {0xFFFF8888, 0xFFFF9999, 0xFFFFAAAA, 0}},
        {8, false, {0x88888888, 0x99999999, 0xAAAAAAAA}, {0x88888888, 0x99999999, 0xAAAAAAAA, 0}},
        {14, false, {0xBBAA9988}, {F, G, H, I}},
        {13, false, {0x99998888, 0xBBBBAAAA}, {0xFFFF8888, 0xFFFF9999, 0xFFFFAAAA, 0xFFFFBBBB}},
        {12, false, {1, 2, 3, 4}, {1, 2, 3, 4}},
        {15, false, {0xFFFF}, {0xF8, 0xF8, 0xF8, 0x80}},
    };
    for (uint32_t unit = 0; unit < 2; unit++)
        for (const auto& r : recorded)
        {
            Bench b;
            Words w = {Cycle(4, 4), Spread(r.kind, 1, 5 | (r.plain ? 0x4000 : 0))};
            w.insert(w.end(), r.data.begin(), r.data.end());
            b.Send(unit, w);
            Same(b.Vector(unit, 5), r.want, "UNPACK " + std::to_string(r.kind) + (r.plain ? " plain" : ""));
            Check(b.Vector(unit, 4) == std::array<uint32_t, 4>{} && b.Vector(unit, 6) == std::array<uint32_t, 4>{}, "and nothing beside it");
        }
    {   // three at a time: the fourth place gets the next vector's first number
        Bench b;
        b.Send(1, {Cycle(1, 1), Spread(8, 2, 0), 1, 2, 3, 4, 5, 6});
        Same(b.Vector(1, 0), {1, 2, 3, 4}, "V3-32, the first of two");
        Same(b.Vector(1, 1), {4, 5, 6, 0}, "the second");
    }
    // STMOD: numbers 0 to 15, 0x1000 in every row register, with and without a mask that puts the row on the diagonal
    const std::array<uint32_t, 4> first[8] = {{0, 1, 2, 3}, {0x1000, 1, 2, 3}, {0x1000, 0x1001, 0x1002, 0x1003}, {0x1000, 0x1001, 0x1002, 0x1003}, {0x1000, 0x1001, 0x1002, 0x1003},
                                              {0x1000, 0x1001, 0x1002, 0x1003}, {0, 1, 2, 3}, {0x1000, 1, 2, 3}},
                                  last[8] = {{12, 13, 14, 15}, {12, 13, 14, 0x1000}, {0x100C, 0x100D, 0x100E, 0x100F}, {0x100C, 0x100D, 0x100E, 0x1000}, {0x1018, 0x101C, 0x1020, 0x1024},
                                             {0x1018, 0x1017, 0x1016, 0x1015}, {12, 13, 14, 15}, {12, 13, 14, 11}},
                                  row[8] = {{0x1000, 0x1000, 0x1000, 0x1000}, {0x1000, 0x1000, 0x1000, 0x1000}, {0x1000, 0x1000, 0x1000, 0x1000}, {0x1000, 0x1000, 0x1000, 0x1000},
                                            {0x1018, 0x101C, 0x1020, 0x1024}, {0x1018, 0x1017, 0x1016, 0x1015}, {12, 13, 14, 15}, {12, 13, 14, 11}};
    for (uint32_t unit = 0; unit < 2; unit++)
        for (uint32_t k = 0; k < 8; k++)
        {
            Bench b;
            Words w = {Cycle(4, 4), STROW, 0x1000, 0x1000, 0x1000, 0x1000, Mask(0), 0x40100401, 0x05000000 | k / 2, Spread(12 | (k & 1) << 4, 4, 0)};
            for (uint32_t n = 0; n < 16; n++)
                w.push_back(n);
            b.Send(unit, w);
            const std::string what = "STMOD " + std::to_string(k / 2) + ((k & 1) ? " masked" : "");
            Same(b.Vector(unit, 0), first[k], what);
            Same(b.Vector(unit, 3), last[k], what + ", the last");
            std::array<uint32_t, 4> r;
            for (uint32_t n = 0; n < 4; n++)
                r[n] = (uint32_t)b.Get(VifAt(unit) + 0x100 + n * 16);
            Same(r, row[k], what + ", the row registers");
        }
    {   // jumping over places, filling places, and the end of the memory
        Bench b;
        b.Send(1, {Cycle(3, 1), Spread(0, 3, 10), 1, 2, 3});
        Check(b.Vector(1, 10)[0] == 1 && b.Vector(1, 11)[0] == 0 && b.Vector(1, 13)[0] == 2 && b.Vector(1, 16)[0] == 3, "one written, two jumped over");
        b.Send(1, {STCOL, 71, 72, 73, 74, Mask(0), 0xAAAAAA00, Cycle(1, 3), Spread(0x10, 6, 20), 1, 2, 0x04000123});
        Check(b.Vector(1, 20)[0] == 1 && b.Vector(1, 21)[0] == 72 && b.Vector(1, 22)[0] == 73 && b.Vector(1, 23)[0] == 2 && b.Vector(1, 25)[3] == 73, "one sent, two filled in");
        Check(b.Get(VifAt(1) + 0x90) == 0x123, "and only two numbers were taken");
        b.Send(1, {Cycle(1, 1), Spread(0, 2, 0x3FF), 8, 9});
        Check(b.Vector(1, 0x3FF)[0] == 8 && b.Vector(1, 0)[0] == 9, "the end of the memory is followed by its beginning");
        b.Send(1, {0x03000040, 0x02000020, Spread(0, 1, 0x8003), 7});
        Check(b.Vector(1, 0x43)[0] == 7, "FLG adds TOPS");
        b.Send(0, {Spread(0, 1, 0x8003), 7});
        Check(b.Vector(0, 3)[0] == 7, "but not in unit 0");
    }
    for (uint32_t unit = 0; unit < 2; unit++)
    {
        Bench b;
        b.Send(unit, {0, 0, Cycle(4, 4), Spread(2, 0, 0)});
        Check((b.Get(VifAt(unit)) & 3) == 1 && b.Get(VifAt(unit) + 0x60) == (unit ? 256u : 0u), "an UNPACK without its data waits, and NUM says for how much");
        b.Put(VifAt(unit) + 0x10, 1);
        Check((b.Get(VifAt(unit)) & 3) == 0, "a reset forgets it");
    }
}

// Programs for vector unit 1, in pairs of a lower and an upper word.
constexpr uint32_t U_NOP = 0x000002FF, U_END = 0x400002FF, L_NOP = 0x8000033C;
constexpr uint32_t Ori(uint32_t rt, uint32_t rs, uint32_t v) { return 0x10000000 | rt << 16 | rs << 11 | v; } // IADDIU
constexpr uint32_t Kick(uint32_t rs) { return 0x800006FC | rs << 11; }                                           // XGKICK
constexpr uint32_t Xtop(uint32_t rt) { return 0x800006BC | rt << 16; }
constexpr uint32_t Xitop(uint32_t rt) { return 0x800006BD | rt << 16; }
constexpr uint32_t Isw(uint32_t rt, uint32_t rs, uint32_t at) { return 0x0A000000 | 8u << 21 | rt << 16 | rs << 11 | at; } // ISW.x
Words Program(Words lower) // with an end behind it
{
    Words w = {0x4A000000 | (uint32_t)(lower.size() + 2) << 16};
    for (const uint32_t l : lower)
        w.insert(w.end(), {l, U_NOP});
    w.insert(w.end(), {L_NOP, U_END, L_NOP, U_NOP});
    return w;
}
Words Together(std::initializer_list<Words> all)
{
    Words w;
    for (const Words& a : all)
        w.insert(w.end(), a.begin(), a.end());
    return w;
}
void TestOrders()
{
    {   // a program that says which half it was given
        Bench b;
        b.Send(1, Together({Program({Xtop(1), Xitop(2), Isw(1, 0, 0), Isw(2, 0, 1), Ori(3, 3, 1), Isw(3, 0, 2)}), {0x03000010, 0x02000100, 0x04000007, Mscal(0), FLUSHE}}));
        Check(b.Vector(1, 0)[0] == 0x10 && b.Vector(1, 1)[0] == 7, "XTOP and XITOP");
        Check(b.Get(VifAt(1) + 0xC0) == 0x110 && (b.Get(VifAt(1)) & vif::DBF), "the next data goes to the other half");
        b.Send(1, {Mscal(0), FLUSHE});
        Check(b.Vector(1, 0)[0] == 0x110 && b.Get(VifAt(1) + 0xC0) == 0x10 && !(b.Get(VifAt(1)) & vif::DBF), "and back");
        Check(b.Vector(1, 2)[0] == 2, "the program ran twice");
    }
    {   // starting waits for the program before it, and MSCNT goes on behind the last one's end
        Bench b;
        Words slow(200, L_NOP);
        slow.push_back(Ori(1, 0, 5)), slow.push_back(Isw(1, 0, 3));
        Words w = Program(slow), second = Program({Ori(2, 0, 6), Isw(2, 0, 4)});
        second[0] |= (uint32_t)(slow.size() + 2);
        b.Send(1, Together({w, second, {Mscal(0), MSCNT, Spread(0, 1, 9), 1, FLUSHE}}));
        Check(b.Vector(1, 3)[0] == 5 && b.Vector(1, 4)[0] == 6, "both programs ran");
        Check(b.vu[1].cycles >= 200, "one after the other");
        const int64_t before = b.now;
        b.Store(0x100000, {Mscal(0), FLUSHE, 0x07001234, 0});
        b.Put(ChannelAt(1) + 0x10, 0x100000), b.Put(ChannelAt(1) + 0x20, 1), b.Put(ChannelAt(1), 0x101);
        b.Wait(60);
        Check((b.Get(VifAt(1)) & vif::VEW) && b.vu[1].running && b.Get(VifAt(1) + 0x30) != 0x1234, "FLUSHE waits while the program runs");
        b.Wait(300);
        Check(!(b.Get(VifAt(1)) & (vif::VEW | 3)) && b.Get(VifAt(1) + 0x30) == 0x1234, "and goes on when it has ended");
        Check(b.h.vif[1].at > before + 200 && b.h.vif[1].at < before + 230, "at that time, not when somebody looks: " + std::to_string(b.h.vif[1].at - before));
    }
    for (uint32_t unit = 0; unit < 2; unit++)
    {
        const std::pair<uint32_t, uint32_t> cases[] = {{TELL, 0xC02}, {0x0700BEEF | TELL, 0x840}, {0x20000000 | TELL, 0xC02}};
        for (const auto& [order, stat] : cases)
        {
            Bench b;
            Words w = {Mask(0), 0xAAAAAAAA, order};
            if (order == (0x20000000 | TELL))
                w.push_back(~0u);
            w.insert(w.end(), {Mask(0), 0xBBBBBBBB, 0, 0, Mask(0), 0xCCCCCCCC});
            b.Send(unit, w);
            const uint32_t mask = stat == 0x840 ? 0xCCCCCCCC : order == TELL ? 0xAAAAAAAA : ~0u;
            Check(b.Get(VifAt(unit)) == stat && b.Get(VifAt(unit) + 0x70) == mask, "an order that tells the processor: " + std::to_string(b.Get(VifAt(unit))));
            Check(b.h.i_stat >> (I_VIF0 + unit) & 1, "its interrupt");
            b.Put(VifAt(unit) + 0x10, 8);
            b.Wait();
            Check((b.Get(VifAt(unit)) & ~(uint32_t)vif::MRK) == 0 && b.Get(VifAt(unit) + 0x70) == 0xCCCCCCCC, "and on again");
        }
        Bench b;
        b.Send(unit, {0x40000000, Mask(0), 5});
        Check(b.Get(VifAt(unit) + 0x70) == 5 && b.h.vif[unit].left_out == 1, "a word that is no order is passed over");
        b.Put(VifAt(unit) + 0x10, 4); // stop
        b.Send(unit, {Mask(0), 6, 0, 0});
        Check(b.Get(VifAt(unit) + 0x70) == 5 && (b.Get(VifAt(unit)) >> 24) == 1 && !(b.Get(ChannelAt(unit)) & 0x100), "stopped: the store keeps what comes");
        b.Put(VifAt(unit) + 0x10, 8);
        b.Wait();
        Check(b.Get(VifAt(unit) + 0x70) == 6, "until it may go on");
        b.Put(VifAt(unit) + 0x100, 0x77);
        b.Put(VifAt(unit) + 0x10, 1);
        Check(b.Get(VifAt(unit) + 0x100) == 0x77, "a reset leaves the row registers");
    }
}

void TestWays()
{
    const auto label = [](Bench& b) { return (uint32_t)(b.Get(SIGLBLID, 8) >> 32); };
    {   // XGKICK, over the end of the memory
        Bench b;
        const Words list = Label(0x1234);
        for (uint32_t n = 0; n < list.size(); n++)
            std::memcpy(b.vu[1].mem + ((0x3FF0 + n * 4) & 0x3FFF), &list[n], 4);
        b.Send(1, Together({Program({Ori(1, 0, 0x3FF), Kick(1)}), {Mscal(0), FLUSH}}));
        Check(label(b) == 0x1234, "a list of vector unit 1 reaches the chip");
        // One without an end is left out instead of being read for ever.
        std::memset(b.vu[1].mem, 0, 0x4000);
        b.Send(1, {Mscal(0), FLUSH, 0x07000001});
        Check(b.h.gif.lost == 1 && b.Get(VifAt(1) + 0x30) == 1, "a list without an end is dropped");
    }
    {   // DIRECT, whose data doesn't begin at a multiple of 16 bytes
        Bench b;
        Words w = {0, 0x50000002};
        const Words l = Label(77);
        w.insert(w.end(), l.begin(), l.end());
        w.push_back(0x07000009);
        b.Send(1, w);
        Check(label(b) == 77 && b.Get(VifAt(1) + 0x30) == 9, "DIRECT");
    }
    {   // way 3 closed: the packet waits in the store, and FLUSHA for it only once it has begun
        Bench b;
        b.Send(1, {0x06008000});
        Check(b.Get(GIF_STAT) == 2, "MSKPATH3 closes way 3");
        b.Packet(Label(5));
        b.Wait();
        Check(label(b) == 0 && b.Get(GIF_STAT) >> 24 == 2 && !(b.Get(ChannelAt(GIF)) & 0x100), "a packet waits before the closed way");
        b.Send(1, Together({{0x50000002}, Label(6)}));
        Check(label(b) == 6, "way 2 goes past it");
        b.Send(1, {0x06000000});
        Check(label(b) == 5 && b.Get(GIF_STAT) == 0, "and the door opens again");
        b.Put(0x10003010, 1);
        b.Packet(Label(8));
        b.Wait();
        Check(label(b) == 5 && (b.Get(GIF_STAT) & 1), "the same with GIF_MODE");
        b.Put(0x10003010, 0);
        b.Wait();
        Check(label(b) == 8, "and open");
    }
    for (bool turns : {false, true}) // a picture of way 3 that is only half there; then way 2 comes
    {
        Bench b;
        b.Put(0x10003010, turns ? 4 : 0);
        Words image = {4 | 0x8000, 2u << 26, 0, 0}; // four groups of a picture, two of them sent
        image.resize(12);
        b.Packet(image);
        b.Wait();
        Check((b.Get(GIF_STAT) >> 10 & 3) == 3, "way 3 has the chip");
        b.Send(1, Together({{0x50000002}, Label(9), {0x07000001}}));
        Check(label(b) == (turns ? 9u : 0u) && b.Get(VifAt(1) + 0x30) == (turns ? 1u : 0u), "DIRECT inside a picture, taking turns or not");
        b.Put(VifAt(1) + 0x10, 1);
        b.Send(1, Together({{0x51000002}, Label(10), {0x07000002}}));
        Check(label(b) == (turns ? 9u : 0u) && (b.Get(VifAt(1)) & vif::VGW), "DIRECTHL waits either way");
        b.Packet({0, 0, 0, 0, 0, 0, 0, 0});
        b.Wait();
        Check(label(b) == 10 && b.Get(VifAt(1) + 0x30) == 2, "until the picture is through");
    }
    {   // boxes of 2,048 x 2,048 pixels without end: the chip stops, and draws again with the next half picture
        Bench b;
        std::vector<std::array<uint32_t, 3>> rows = {{0, 2047u << 16, 0x40}, {2047u << 16, 0, 0x40}, {6, 0, 0}};
        rows[0] = {2047u << 16, 2047u << 16, 0x40}, rows[1] = {1 << 16, 0, 0x4C};
        for (int n = 0; n < 40; n++)
            rows.push_back({0, 0, 5}), rows.push_back({0x7FF07FF0, 0, 5});
        Check(b.h.chip.limit == FIELD_PIXELS, "how much is allowed"), b.h.chip.limit = 1 << 20; // (less, for the time it takes)
        b.Packet(Rows(rows));
        b.Wait(10000);
        Check(b.h.chip.work > 1 << 20 && b.h.chip.work < (1 << 20) + 10000 && b.h.chip.left_out > 0, "too much for one picture");
        b.Wait(FIELD_CYCLES);
        Check(b.h.chip.work == 0, "the next picture may be drawn");
    }
    {   // SIGNAL, as recorded, and a second one that has to wait for the answer
        Bench b;
        b.Put(CSR, 1), b.Put(SIGLBLID, 0x7654321000000000ull, 8);
        b.Packet(Rows({{0xF0, 0xF0, 0x60}}));
        b.Wait();
        Check((b.Get(CSR) & 1) && b.Get(SIGLBLID, 8) == 0x76543210000000F0ull, "SIGNAL sets the bits it names");
        Check(!(b.h.i_stat & 1), "without an interrupt while it is masked");
        b.Put(CSR, 1), b.Put(SIGLBLID, 0x3333333333333333ull, 8), b.Put(0x12001010, 0x7E00);
        b.Packet(Rows({{0, 0xF0, 0x60}, {4, 4, 0x60}, {1, 1, 0x62}, {0, 0, 0x61}}));
        b.Wait();
        Check(b.Get(SIGLBLID, 8) == 0x3333333333333303ull && (b.h.i_stat & 1), "or clears them, and calls the processor");
        Check(!(b.Get(CSR) & 2) && b.Get(GIF_STAT) >> 24, "the second one holds the chip up");
        b.h.i_stat = 0;
        b.Put(CSR, 1);
        Check((b.Get(CSR) & 1) && (b.h.i_stat & 1) && b.Get(SIGLBLID, 8) == 0x3333333333333307ull, "until the first is answered");
        b.Wait();
        Check((b.Get(CSR) & 3) == 3, "and FINISH comes behind it");
    }
    {   // pixels back to the main processor, through data unit 1
        Bench b;
        Words up = Rows({{0, 0x01000000, 0x50}, {0, 0, 0x51}, {8, 2, 0x52}, {0, 0, 0x53}});
        up.insert(up.end(), {4 | 0x8000, 2u << 26, 0, 0});
        for (uint32_t n = 0; n < 16; n++)
            up.push_back(0x11110000 + n);
        up[5] = 0x00010000; // BITBLTBUF: to 0, one page wide, 32 bits
        b.Packet(up);
        b.Wait();
        b.Packet(Rows({{0x00010000, 0, 0x50}, {0, 0, 0x51}, {8, 2, 0x52}, {1, 0, 0x53}}));
        b.Wait();
        b.Put(0x12001040, 1, 8), b.Put(VifAt(1), vif::FDR);
        Check(b.Get(VifAt(1)) >> 24 == 4, "the store shows what waits");
        b.Put(ChannelAt(1) + 0x10, 0x200000), b.Put(ChannelAt(1) + 0x20, 4), b.Put(ChannelAt(1), 0x100);
        b.Wait();
        uint32_t got[16];
        std::memcpy(got, &b.ram[0x200000], 64);
        bool same = true;
        for (uint32_t n = 0; n < 16; n++)
            same &= got[n] == 0x11110000 + n;
        Check(same && !(b.Get(ChannelAt(1)) & 0x100), "pixels come back as they were sent");
    }
    {   // the film decoder's two transfers while it rests itself: 8 groups go in before any order, and the last 8 come out after it is done
        constexpr uint32_t FILM = 0x10002000, OUT = 0x1000B000, IN = 0x1000B400;
        Bench b;
        b.Put(IN + 0x10, 0x100000), b.Put(IN + 0x20, 8), b.Put(IN, 0x101), b.Wait();
        Check(!(b.Get(IN) & 0x100) && !b.Get(IN + 0x20) && (b.Get(FILM + 0x20) >> 8 & 15) == 8, "a resting film decoder's store is filled");
        b.Put(IN + 0x10, 0x100080), b.Put(IN + 0x20, 16), b.Put(IN, 0x101); // the rest of one square, which becomes 32 groups of 16-bit colours
        b.Put(FILM, 7u << 28 | 1u << 27 | 1), b.Put(OUT + 0x10, 0x200000), b.Put(OUT + 0x20, 24), b.Put(OUT, 0x100), b.Wait();
        Check(!(b.Get(OUT) & 0x100) && !b.h.film.busy, "all but the last 8 groups are fetched, and it rests");
        b.Put(OUT + 0x20, 8), b.Put(OUT, 0x100), b.Wait();
        Check(!(b.Get(OUT) & 0x100) && !b.Get(OUT + 0x20), "and those are fetched from it while it rests");
    }
}

void TestLists()
{
    {   // every kind of entry; each names the number of the piece it brings by its MARK
        Bench b;
        const auto mark = [&](uint32_t at, uint32_t v) { b.Store(at, {0x04000000 | v, 0x07000000 | v, 0, 0}); };
        b.Tag(0x1000, 1, 1), mark(0x1010, 1);                                     // CNT
        b.Tag(0x1020, 3, 1, 0x5000), mark(0x5000, 2);                             // REF
        b.Tag(0x1030, 5, 1, 0x2000), mark(0x1040, 3);                             // CALL
        b.Tag(0x2000, 5, 1, 0x3000), mark(0x2010, 4);                             //   CALL
        b.Tag(0x3000, 6, 1), mark(0x3010, 5);                                     //     RET
        b.Tag(0x2020, 6, 1), mark(0x2030, 6);                                     //   RET
        b.Tag(0x1050, 2, 1, 0x4000), mark(0x1060, 7);                             // NEXT
        b.Tag(0x4000, 4, 1, 0x80000010), std::memcpy(&b.scratch[0x10], "\x08\0\0\x04", 4); // REFS, in the fast memory
        b.Tag(0x4010, 0, 1, 0x5000);                                              // REFE
        b.Put(ChannelAt(1) + 0x30, 0x1000), b.Put(ChannelAt(1), 0x105);
        std::vector<uint32_t> seen;
        for (int n = 0; n < 400; n++)
        {
            b.Wait(1);
            if (const uint32_t v = (uint32_t)b.Get(VifAt(1) + 0x90); v && (seen.empty() || seen.back() != v))
                seen.push_back(v);
        }
        Check(!(b.Get(ChannelAt(1)) & 0x100) && b.Get(ChannelAt(1) + 0x30) == 0x4020 && (b.Get(D_STAT) & 2), "the list ends with REFE");
        // (looked at every cycle, but a step brings several groups: the order counts, not that each is seen)
        Check(!seen.empty() && seen.back() == 2 && std::is_sorted(seen.begin(), seen.end() - 1), "in its order");
        Check((b.Get(ChannelAt(1)) & 0x30) == 0, "both calls came back");
    }
    {   // the entries' own words (TTE), and an entry that ends the transfer with an interrupt (TIE)
        Bench b;
        b.Tag(0x1000, 1, 0, 0, false, Mask(0), 0x11), b.Tag(0x1010, 1, 0, 0, true, 0x04000012, 0), b.Tag(0x1020, 7, 0, 0, false, 0x04000013, 0);
        b.Put(ChannelAt(1) + 0x30, 0x1000), b.Put(ChannelAt(1), 0x145 | 0x80);
        b.Wait();
        Check(b.Get(VifAt(1) + 0x70) == 0x11 && b.Get(VifAt(1) + 0x90) == 0x12 && !(b.Get(ChannelAt(1)) & 0x100), "TTE, and TIE stops at the marked entry");
        b.Put(ChannelAt(1), 0x145);
        b.Wait();
        Check(b.Get(VifAt(1) + 0x90) == 0x13, "the next start goes on behind it");
    }
    {   // lists that never end cost time, not for ever; a stopped one stays where it is
        Bench b;
        b.Tag(0x1000, 2, 0, 0x1000);
        for (uint32_t n : {(uint32_t)VIF1, (uint32_t)GIF, (uint32_t)TO_SPR})
            b.Put(ChannelAt(n) + 0x30, 0x1000), b.Put(ChannelAt(n), 0x105);
        b.Wait(1000);
        Check(b.Get(ChannelAt(VIF1)) & b.Get(ChannelAt(GIF)) & b.Get(ChannelAt(TO_SPR)) & 0x100, "an endless list runs on");
        for (uint32_t n : {(uint32_t)VIF1, (uint32_t)GIF, (uint32_t)TO_SPR})
            b.Put(ChannelAt(n), 0);
        Check(!(b.Get(ChannelAt(VIF1)) & 0x100) && !(b.Get(D_STAT) & 0x3FF), "until it is stopped");
        b.Tag(0x1000, 3, 1, 0x1F000000); // (nothing there)
        b.Put(ChannelAt(GIF) + 0x30, 0xF000000), b.Put(ChannelAt(GIF), 0x105);
        b.Wait();
        Check((b.Get(D_STAT) >> 15 & 1) && !(b.Get(ChannelAt(GIF)) & 0x100), "a list outside memory is a bus error");
    }
    {   // the fast memory: there and back, and with jumps
        Bench b;
        for (uint32_t n = 0; n < 0x100; n++)
            b.ram[0x8000 + n] = (uint8_t)n;
        b.Put(ChannelAt(TO_SPR) + 0x10, 0x80008000), b.Put(ChannelAt(TO_SPR) + 0x20, 4), b.Put(ChannelAt(TO_SPR) + 0x80, 0x3FF4), b.Put(ChannelAt(TO_SPR), 0x100);
        b.Wait();
        Check(b.scratch[0x3FF1] == 1 && b.scratch[1] == 0x11 && b.Get(ChannelAt(TO_SPR) + 0x80) == 0x30 && b.Get(ChannelAt(TO_SPR) + 0x10) == 0x8040, "to the fast memory, round its end");
        b.Put(D_SQWC, 2 << 16 | 3);
        b.Put(ChannelAt(FROM_SPR) + 0x10, 0x9000), b.Put(ChannelAt(FROM_SPR) + 0x20, 3), b.Put(ChannelAt(FROM_SPR) + 0x80, 0), b.Put(ChannelAt(FROM_SPR), 0x108);
        b.Wait();
        Check(b.ram[0x9001] == 0x11 && b.ram[0x9011] == 0x21 && b.ram[0x9021] == 0 && b.ram[0x9051] == 0x31, "two written, three jumped over");
        const uint32_t entry[4] = {1 | 7u << 28, 0xA000, 0, 0};
        std::memcpy(&b.scratch[0x100], entry, 16), b.scratch[0x110] = 0x55;
        b.Put(ChannelAt(FROM_SPR) + 0x80, 0x100), b.Put(ChannelAt(FROM_SPR) + 0x20, 0), b.Put(ChannelAt(FROM_SPR), 0x104);
        b.Wait();
        Check(b.ram[0xA000] == 0x55 && (b.Get(D_STAT) & 0x300) == 0x300, "a list that lies in the fast memory");
        b.Put(ChannelAt(TO_SPR) + 0x10, 0x8000), b.Put(ChannelAt(TO_SPR) + 0x20, 1), b.Put(ChannelAt(TO_SPR) + 0x80, 0), b.Put(ChannelAt(TO_SPR), 0x100);
        b.Wait();
        b.Put(ChannelAt(FROM_SPR) + 0x10, 0x11008000), b.Put(ChannelAt(FROM_SPR) + 0x20, 1), b.Put(ChannelAt(FROM_SPR) + 0x80, 0), b.Put(ChannelAt(FROM_SPR), 0x100);
        b.Wait();
        Check(b.vu[1].code[3] == 3, "from there into a program memory");
    }
    {   // registers that work by ones, and the picture's clock
        Bench b;
        b.Put(D_STAT, 0x3FF);
        Check(b.Get(D_STAT) == 0, "D_STAT's lower half clears");
        b.Put(D_STAT, 0x20000), b.Put(D_STAT, 0x30000);
        Check(b.Get(D_STAT) == 0x10000, "its upper half turns round");
        b.h.d_stat |= 1, b.Put(0x1000F010, 1 << I_VBLANK);
        Check(PendingTransfer(b.h) == 0 && PendingInterrupt(b.h) == -1, "a wanted interrupt waits");
        b.now = FIELD_CYCLES - BLANK_CYCLES - 1;
        Check(!(b.Get(CSR) & 8) && Next(b.h) == b.now + 1, "before the pause");
        b.now++;
        const uint64_t csr = b.Get(CSR);
        Check((csr & 8) && PendingInterrupt(b.h) == I_VBLANK && (csr & 4), "the picture's pause begins");
        b.Put(CSR, 8);
        b.now += FIELD_CYCLES;
        Check((b.Get(CSR) & 8) && ((b.Get(CSR) ^ csr) & 0x2000) && b.h.pictures == 2, "and the other half picture");
    }
}

// --- what planted faults showed to be untested ---
void TestOrdersInParts()
{
    constexpr uint32_t OFFSET = 0x02000000, BASE = 0x03000000, ITOP = 0x04000000, MARK = 0x07000000;
    const auto stat = [](Bench& b, uint32_t n) { return (uint32_t)b.Get(VifAt(n)); };
    for (uint32_t unit = 0; unit < 2; unit++)
    {
        {   // a mask of threes protects what is there
            Bench b;
            b.Send(unit, {Cycle(1, 1), Spread(12, 1, 2), 1, 2, 3, 4, Mask(0), 0xCCCCCCCC, Spread(12 | 0x10, 1, 2), 5, 6, 7, 8});
            Same(b.Vector(unit, 2), {5, 2, 7, 4}, "protected places");
        }
        {   // four numbers for the registers, the first with its order, the others later; a stop in between waits for the order's end
            Bench b;
            b.Send(unit, {0, 0, STROW, 10}), b.Send(unit, {11, 12, 13, 0}), b.Send(unit, {0, 0, STCOL, 20}), b.Send(unit, {21, 22, 23, 0});
            bool right = true;
            for (uint32_t n = 0; n < 4; n++)
                right &= b.Get(VifAt(unit) + 0x100 + n * 16) == 10 + n && b.Get(VifAt(unit) + 0x140 + n * 16) == 20 + n;
            Check(right, "STROW and STCOL in parts");
            b.Send(unit, {0, 0, STROW, 30}), b.Put(VifAt(unit) + 0x10, 4), b.Send(unit, {31, 32, 33, MARK | 5});
            Check(b.Get(VifAt(unit) + 0x130) == 33 && b.Get(VifAt(unit) + 0x30) == 0, "a stop waits for the end of the order, and no longer");
            b.Put(VifAt(unit) + 0x10, 8), b.Wait();
            Check(b.Get(VifAt(unit) + 0x30) == 5 && (stat(b, unit) & vif::MRK), "then MARK");
            b.Put(VifAt(unit) + 0x30, 6);
            Check(b.Get(VifAt(unit) + 0x30) == 6 && !(stat(b, unit) & vif::MRK), "writing MARK takes the sign away");
        }
        {   // ERR: which complaints are wanted
            Bench b;
            b.Send(unit, {0, 0, 0, 0x40000000});
            Check(stat(b, unit) & vif::ER1, "no order: the unit says so");
            b.Put(VifAt(unit) + 0x20, 5);
            b.Send(unit, {TELL, 0, 0, 0x40000000});
            Check(!(stat(b, unit) & (vif::ER1 | vif::INT | vif::VIS)) && !(b.h.i_stat >> (I_VIF0 + unit) & 1), "unless nobody wants to know");
        }
        {   // unit 0's ITOP has eight bits; and it doesn't know the orders for two halves and for the chip
            Bench b;
            b.Send(unit, Together({Program({L_NOP}), {ITOP | 0x123, Mscal(0), FLUSHE}}));
            Check(b.Get(VifAt(unit) + 0xD0) == (unit ? 0x123u : 0x23u), "ITOP");
            b.Send(unit, {OFFSET | 1, BASE | 1, 0x06000000, FLUSH});
            Check(b.h.vif[unit].left_out == (unit ? 0u : 4u), "orders that only unit 1 has");
        }
        {   // two words in a cycle
            Bench b;
            const int64_t before = b.now;
            b.Send(unit, Words(4096, 0));
            Check(b.h.vif[unit].at >= before + 2048 && b.h.vif[unit].at < before + 2100, "the time a unit takes: " + std::to_string(b.h.vif[unit].at - before));
        }
    }
    {
        Bench b;
        b.Send(1, Together({Program({L_NOP}), {BASE | 0x40, OFFSET | 0x20, Mscal(0), FLUSHE}}));
        Check((stat(b, 1) & vif::DBF) && b.Get(VifAt(1) + 0xC0) == 0x60, "the second half is next");
        b.Send(1, {OFFSET | 0x30});
        Check(!(stat(b, 1) & vif::DBF) && b.Get(VifAt(1) + 0xC0) == 0x40, "OFFSET begins with the first half again");
    }
    {   // a new program waits until the old one has ended
        Bench b;
        Words slow(300, L_NOP);
        slow.push_back(Ori(1, 0, 5)), slow.push_back(Isw(1, 0, 3));
        const auto pair = [](uint32_t at, uint32_t lower) { return Words{0x4A010000 | at, lower, U_NOP}; };
        Words w = Program(slow);
        w[0] = 0x4A000000 | (uint32_t)(256 << 16 & 0xFF0000); // (256 pairs at most in one order)
        Words first(w.begin(), w.begin() + 1 + 512), rest(w.begin() + 1 + 512, w.end());
        rest.insert(rest.begin(), 0x4A000000 | (uint32_t)(rest.size() / 2) << 16 | 256);
        b.Send(1, Together({first, rest, {Mscal(0)}, pair(300, Ori(1, 0, 9)), {FLUSHE, Mscal(0)}, pair(300, Ori(1, 0, 7)), {MARK | 3}}));
        Check(b.Vector(1, 3)[0] == 9 && b.vu[1].code[300 * 8] == 7 && b.Get(VifAt(1) + 0x30) == 3, "MPG waits for the program's end");
    }
}
void TestWaysMore()
{
    constexpr uint32_t MARK = 0x07000000, GIF_CTRL = 0x10003000, GIF_MODE = 0x10003010, MSCALF = 0x15000000;
    const auto label = [](Bench& b) { return (uint32_t)(b.Get(SIGLBLID, 8) >> 32); };
    const auto put = [](Bench& b, uint32_t at, const Words& w) { std::memcpy(b.vu[1].mem + at, w.data(), w.size() * 4); };
    {   // the chip's ways are stopped (PSE): a list that is kicked waits, MSCAL doesn't mind, MSCALF does
        Bench b;
        put(b, 0x100, Label(0x77)), b.Put(GIF_CTRL, 8);
        b.Send(1, Together({Program({Ori(1, 0, 0x10), Kick(1)}), {Mscal(0), FLUSHE, Mscal(2), MARK | 1, MSCALF | 2, MARK | 2}}));
        Check(label(b) == 0 && b.Get(VifAt(1) + 0x30) == 1 && (b.Get(VifAt(1)) & vif::VGW) && (b.Get(GIF_STAT) & 8), "MSCALF waits for the program's list");
        b.Put(GIF_CTRL, 0), b.Wait();
        Check(label(b) == 0x77 && b.Get(VifAt(1) + 0x30) == 2, "until it is through");
    }
    {   // the same when the chip waits for an answer to its first SIGNAL
        Bench b;
        put(b, 0x100, Rows({{1, 1, 0x60}, {2, 2, 0x60}, {0x78, ~0u, 0x62}}));
        b.Send(1, Together({Program({Ori(1, 0, 0x10), Kick(1)}), {Mscal(0), FLUSH, MARK | 1}}));
        Check(label(b) == 0 && b.Get(VifAt(1) + 0x30) == 0, "two SIGNALs in a program's list");
        b.Put(CSR, 1), b.Wait();
        Check(label(b) == 0x78 && b.Get(VifAt(1) + 0x30) == 1, "the rest of the list comes after the answer");
    }
    {   // FLUSH doesn't wait for way 3, FLUSHA does
        Bench b;
        Words whole = Label(1);
        b.Packet(Words(whole.begin(), whole.begin() + 4)), b.Wait();
        b.Send(1, {FLUSH, MARK | 1, FLUSHA, MARK | 2});
        Check(b.Get(VifAt(1) + 0x30) == 1, "FLUSHA waits for way 3");
        b.Packet(Words(whole.begin() + 4, whole.end())), b.Wait();
        Check(b.Get(VifAt(1) + 0x30) == 2 && label(b) == 1, "until its packet is through");
        // Ways take turns only inside a picture, not inside a packet of registers
        b.Put(GIF_MODE, 4), b.Packet(Words(whole.begin(), whole.begin() + 4)), b.Wait();
        b.Send(1, Together({{0x50000002}, Label(2)}));
        Check(label(b) == 1, "DIRECT inside a packet of registers waits");
        b.Packet(Words(whole.begin() + 4, whole.end())), b.Wait();
        Check(label(b) == 2, "and comes behind it");
    }
    {   // a count of 0 is the largest one
        Bench b;
        b.Send(1, Together({{0, 0, 0, 0x50000000}, Label(6), {MARK | 5}}));
        Check(label(b) == 6 && b.Get(VifAt(1) + 0x30) == 0 && (b.Get(VifAt(1)) & 3) == 1, "DIRECT 0 goes on for 65,536 groups");
    }
    {   // how long a kicked list is: two registers to a group (three take two), one to a group, and one that can't fit
        const auto kick = [&](Bench& b) { b.Send(1, Together({Program({Ori(1, 0, 0x10), Kick(1)}), {Mscal(0), FLUSH}})); };
        Bench b;
        put(b, 0x100, Together({{1, 1u << 26 | 3u << 28, 0xFFF, 0, 0, 0, 0, 0, 0, 0, 0, 0}, Label(0x55)})), kick(b);
        Check(label(b) == 0x55 && b.h.gif.lost == 0, "a list of registers in pairs");
        put(b, 0x100, {1 | 0x8000, 2u << 28, 0xEE, 0, 1, 0xFFFF, 0x62, 0, 0x20000, 0xFFFF0000, 0x62, 0}), kick(b);
        Check(label(b) == 0x20001 && !b.h.chip.path[0].inside, "a list with two registers to a row");
        put(b, 0x100, {1100 | 0x8000, 2u << 26, 0, 0}), kick(b);
        Check(b.h.gif.lost == 1, "a list longer than the memory");
    }
    {   // what comes first in time comes first: the program kicks after 200 cycles, way 2 sends after 60
        Bench b;
        put(b, 0x100, Label(0x11));
        Words lower = {Ori(1, 0, 0x10)};
        lower.resize(200, L_NOP), lower.push_back(Kick(1));
        b.Send(1, Together({Program(lower), {Mscal(0)}, Words(120, 0), {0x50000002}, Label(0x22)}));
        Check(label(b) == 0x11, "the later list is the last one");
    }
    {   // an interrupt that is wanted only after its cause
        Bench b;
        b.Packet(Rows({{0, 0, 0x61}})), b.Wait();
        Check((b.Get(CSR) & 2) && !(b.h.i_stat & 1), "FINISH, not wanted");
        b.Put(0x12001010, 0x7D00);
        Check(b.h.i_stat & 1, "and wanted now");
    }
    {   // review #147, 1: FINISH from a list that a running program of unit 1 kicks, seen by a caller that follows Next
        // (as compiled code and a sleeping processor do); before, Next didn't name it and it came 100,000 cycles late
        Bench b;
        put(b, 0x100, Rows({{0, 0, 0x61}})), b.Put(0x12001010, 0x7D00); // FINISH, wanted
        Words lower = {Ori(1, 0, 0x10)};
        lower.resize(200, L_NOP), lower.push_back(Kick(1)); // (MPG takes at most 256 pairs)
        Words w = Together({Program(lower), {Mscal(0)}});
        while (w.size() % 4)
            w.push_back(0);
        b.Store(0x100000, w);
        b.Put(ChannelAt(1) + 0x10, 0x100000), b.Put(ChannelAt(1) + 0x20, (uint32_t)w.size() / 4), b.Put(ChannelAt(1), 0x101);
        const int64_t from = b.now;
        while (!(b.h.i_stat & 1) && b.now < from + 200000)
            b.now = std::min(b.now + 100000, Next(b.h)), Run(b.h, b.now);
        Check((b.h.i_stat & 1) && b.now - from < 2000, "FINISH of a kicked list is seen when it comes: after " + std::to_string(b.now - from) + " cycles");
    }
    {   // review #147, 1: HSINT, when it is wanted, is named by Next
        Bench b;
        b.Put(0x12001010, 0x7B00);
        Check(Next(b.h) <= (b.now / LINE_CYCLES + 1) * LINE_CYCLES, "HSINT wanted: Next looks at the next line");
        b.now = Next(b.h), Run(b.h, b.now);
        Check((b.h.i_stat & 1) && (b.Get(CSR) & 4), "and the interrupt is there at its start");
    }
    {   // review #147, 4: a reset of the chip (CSR bit 9) inside way 3's packet leaves the ways alone, as PCSX2 does
        Bench b;
        Words image = {4 | 0x8000, 2u << 26, 0, 0}; // four groups of a picture, two of them sent
        image.resize(12);
        b.Packet(image), b.Wait();
        b.Put(CSR, 0x200);
        b.Packet({0, 0, 0, 0, 0, 0, 0, 0}), b.Wait();
        b.Send(1, {FLUSHA, MARK | 1});
        Check(b.Get(VifAt(1) + 0x30) == 1 && b.Get(GIF_STAT) == 0, "the rest of the picture isn't read as tags, FLUSHA goes on");
    }
    {   // review #147, 4: two SIGNALs in a kicked list, then a reset instead of an answer: the rest of the list is sent
        Bench b;
        put(b, 0x100, Rows({{1, 1, 0x60}, {2, 2, 0x60}, {0x7A, ~0u, 0x62}}));
        b.Send(1, Together({Program({Ori(1, 0, 0x10), Kick(1)}), {Mscal(0), FLUSH, MARK | 1}}));
        Check(label(b) == 0 && b.Get(VifAt(1) + 0x30) == 0, "held up by the second SIGNAL");
        b.Put(CSR, 0x200), b.Wait();
        Check(label(b) == 0x7A && b.Get(VifAt(1) + 0x30) == 1, "after the reset the list goes on and FLUSH ends");
    }
    {   // review #147, 5: IMT switched on while way 1's list waits behind way 3's open picture
        Bench b;
        Words image = {4 | 0x8000, 2u << 26, 0, 0};
        image.resize(12);
        b.Packet(image), b.Wait();
        put(b, 0x100, Label(0x7B));
        b.Send(1, Together({Program({Ori(1, 0, 0x10), Kick(1)}), {Mscal(0)}}));
        Check(label(b) == 0 && !b.h.gif.kicked.empty(), "way 1 waits behind the picture");
        b.Put(GIF_MODE, 4), b.Wait();
        Check(label(b) == 0x7B, "with IMT it goes between the picture's groups at once");
    }
    {   // review #147, 6: QWC written as 0 while channel 9 runs without a list: it ends, no list is read at TADR
        Bench b;
        b.Tag(0x1000, 1, 2), b.Store(0x1010, {0x11111111, 0x22222222, 0x33333333, 0x44444444});
        b.Put(ChannelAt(TO_SPR) + 0x30, 0x1000), b.Put(ChannelAt(TO_SPR) + 0x10, 0x2000), b.Put(ChannelAt(TO_SPR) + 0x20, 8);
        const uint32_t go = 0x100, none = 0; // (written straight, so that nothing moves between the two writes)
        Write(b.h, ChannelAt(TO_SPR), &go, 4), Write(b.h, ChannelAt(TO_SPR) + 0x20, &none, 4), b.Wait();
        Check(!(b.Get(ChannelAt(TO_SPR)) & 0x100) && b.Get(ChannelAt(TO_SPR) + 0x30) == 0x1000 && b.Get(ChannelAt(TO_SPR) + 0x80) == 0,
              "the transfer ends; no entry is read and nothing is copied");
    }
}
void TestListsMore()
{
    const auto marks = [](Bench& b) { return (uint32_t)b.Get(VifAt(1) + 0x90); }; // (ITOPS: what the last piece said)
    const auto start = [](Bench& b, uint32_t n, uint32_t at, uint32_t how) { b.Put(ChannelAt(n) + 0x30, at), b.Put(ChannelAt(n) + 0x20, 0), b.Put(ChannelAt(n), how), b.Wait(); };
    {   // an entry's interrupt ends the list only when TIE asks for it; a RET without a CALL and a third CALL end it, too
        Bench b;
        b.Tag(0x1000, 1, 0, 0, true, 0x04000001), b.Tag(0x1010, 7, 0, 0, false, 0x04000002);
        start(b, VIF1, 0x1000, 0x145), Check(marks(b) == 2, "without TIE the list goes on");
        b.Tag(0x1000, 6, 0, 0, false, 0x04000003), b.Tag(0x1010, 7, 0, 0, false, 0x04000004);
        start(b, VIF1, 0x1000, 0x145), Check(marks(b) == 3 && !(b.Get(ChannelAt(VIF1)) & 0x100), "RET without CALL");
        for (uint32_t n = 0; n < 3; n++)
            b.Tag(0x1000 + n * 16, 5, 0, 0x1010 + n * 16, false, 0x04000005 + n);
        b.Tag(0x1030, 7, 0, 0, false, 0x04000009);
        start(b, VIF1, 0x1000, 0x145), Check(marks(b) == 7 && !(b.Get(ChannelAt(VIF1)) & 0x100), "a third CALL");
    }
    {   // an entry's own words are for the data units only; the fast memory gets the whole entry
        Bench b;
        b.Tag(0x1000, 0, 2, 0x2000, false, 0x1111, 0x2222), b.Store(0x2000, Label(0x33));
        start(b, GIF, 0x1000, 0x145), Check((uint32_t)(b.Get(SIGLBLID, 8) >> 32) == 0x33, "TTE does nothing on way 3");
        b.Put(ChannelAt(TO_SPR) + 0x80, 0x40), start(b, TO_SPR, 0x1000, 0x145);
        Check(!std::memcmp(&b.scratch[0x40], &b.ram[0x1000], 16) && !std::memcmp(&b.scratch[0x50], &b.ram[0x2000], 32), "but on the way to the fast memory");
        b.Put(ChannelAt(TO_SPR) + 0x80, 0x80), start(b, TO_SPR, 0x1000, 0x105);
        Check(!std::memcmp(&b.scratch[0x80], &b.ram[0x2000], 32), "and not without being asked");
        std::memcpy(&b.scratch[0x10], &b.ram[0x1000], 16);
        b.Store(0x2000, Label(0x44)), start(b, GIF, 0x80004010, 0x105), Check((uint32_t)(b.Get(SIGLBLID, 8) >> 32) == 0x44, "an address behind the fast memory's end begins it again");
    }
    {   // the switch for all transfers, and the pause
        Bench b;
        b.Put(D_CTRL, 0), b.Tag(0x1000, 7, 0, 0, false, 0x04000001), start(b, VIF1, 0x1000, 0x145);
        Check(marks(b) == 0 && (b.Get(ChannelAt(VIF1)) & 0x100), "transfers are switched off"), b.Put(D_CTRL, 1), b.Wait(), Check(marks(b) == 1, "and on");
        b.Put(0x1000F590, 0x11201), b.Tag(0x1000, 7, 0, 0, false, 0x04000002), start(b, VIF1, 0x1000, 0x145);
        Check(marks(b) == 1 && b.Get(0x1000F520) == 0x11201, "transfers pause"), b.Put(0x1000F590, 0x1201), b.Wait(), Check(marks(b) == 2, "and go on");
    }
    {   // the vector units' memories, from and to the fast memory; a count of 0 is the largest one
        Bench b;
        for (uint32_t n = 0; n < 64; n++)
            b.scratch[n] = (uint8_t)(n + 1);
        const auto fast = [&](uint32_t n, uint32_t address, uint32_t scratch, uint32_t groups) {
            b.Put(ChannelAt(n) + 0x10, address), b.Put(ChannelAt(n) + 0x20, groups), b.Put(ChannelAt(n) + 0x80, scratch), b.Put(ChannelAt(n), 0x100), b.Wait();
        };
        fast(FROM_SPR, 0x1100C020, 0, 2), fast(FROM_SPR, 0x11004010, 0x10, 1), fast(TO_SPR, 0x1100C030, 0x100, 1);
        Check(!std::memcmp(b.vu[1].mem + 0x20, &b.scratch[0], 32) && !std::memcmp(b.vu[0].mem + 0x10, &b.scratch[0x10], 16), "to the vector units' memories");
        Check(!std::memcmp(&b.scratch[0x100], &b.scratch[0x10], 16), "and back");
        b.vu[1].found_count = 1, fast(FROM_SPR, 0x11008000, 0, 1);
        Check(b.vu[1].found_count == 0 && b.vu[1].code[1] == 2, "a new program is looked up anew");
        fast(TO_SPR, 0, 0, 0), b.Wait();
        Check(b.Get(ChannelAt(TO_SPR) + 0x10) == 0x100000 && !(b.Get(ChannelAt(TO_SPR)) & 0x100), "0 groups are 65,536");
    }
    {   // registers again: ones clear their own bit only, or turn it round; a byte leaves the others
        Bench b;
        b.now = FIELD_CYCLES;
        Check(((uint32_t)b.Get(0x1000F000) & 0xC) == 0xC, "the pause has begun and ended");
        b.Put(0x1000F000, 4), Check(((uint32_t)b.Get(0x1000F000) & 0xC) == 8, "I_STAT: a one clears its bit");
        b.Put(CSR, 8), Check(!(b.Get(CSR) & 8), "CSR: a one clears its bit");
        b.Put(0x1000F010, 4), b.Put(0x1000F010, 8), Check(b.Get(0x1000F010) == 0xC, "I_MASK: ones turn round");
        b.Put(D_SQWC, 0x120034), b.Put(D_SQWC, 0x56, 1), Check(b.Get(D_SQWC) == 0x120056, "a byte of a register");
        // planted faults of rev-ps2vif that nothing noticed: "CSR does not say which chip", "mode 3 kept"
        Check(((uint32_t)b.Get(CSR) >> 16) == 0x551B, "CSR says which chip it is");
        b.Put(ChannelAt(TO_SPR), 0xC), Check((b.Get(ChannelAt(TO_SPR)) & 0xC) == 4, "a transfer's mode 3 is taken as a list (mode 1)");
    }
}

// Random lists of orders: however often somebody looks meanwhile, the result is the same; and nothing in them does harm.
struct Outcome
{
    std::vector<uint8_t> vu_memory, chip;
    std::array<uint32_t, 32> regs;
    int64_t cycles;
    bool operator==(const Outcome&) const = default;
};
Outcome RunRandom(uint32_t seed, int step, bool wild)
{
    std::mt19937 random(seed);
    const auto r = [&random] { return (uint32_t)random(); };
    auto b = std::make_unique<Bench>();
    const auto& word = r;
    if (wild)
        for (uint32_t at = 0x100000; at < 0x140000; at += 4)
            b->Store(at, {(r() & 3) ? word() : (word() & 0x9F00FFFF) | std::array<uint32_t, 8>{0x01000000, 0x60000000, 0x4A000000, 0x50000000, 0x14000000, 0x30000000, 0x11000000, 0x04000000}[r() & 7]});
    else
    {
        uint32_t at = 0x100000;
        const auto add = [&](Words w) { b->Store(at, w), at += (uint32_t)w.size() * 4; };
        const Words list = Label(1);
        add({0x4A000000 | 6 << 16, Ori(1, 0, 0x200), U_NOP, Kick(1), U_NOP, Ori(2, 2, 1), U_NOP, Isw(2, 0, 0x210), U_NOP, L_NOP, U_END, L_NOP, U_NOP});
        add({Cycle(1, 1), Spread(12, 2, 0x200)}), add(list);
        add({0x03000000 | (word() & 0x7F), 0x02000000 | (word() & 0x7F)});
        while (at < 0x100000 + 60000)
            switch (r() % 9)
            {
            case 0: add({Mscal(0)}); break;
            case 1: add({(r() & 1) ? FLUSH : FLUSHE}); break;
            case 2: add({Cycle(1 + r() % 5, 1 + r() % 5)}); break;
            case 3: add({0x05000000 | r() % 4, Mask(0), word()}); break;
            case 4: add({(r() & 1) ? STROW : STCOL, word(), word(), word(), word()}); break;
            case 5: add({0x50000002}), add(Label(word())); break;
            case 6: add({0, 0x04000000 | (word() & 0xFF)}); break;
            default:
            {
                const uint32_t kinds[] = {0, 1, 2, 4, 5, 6, 8, 9, 10, 12, 13, 14, 15}, kind = kinds[r() % 13], count = 1 + r() % 20;
                const uint32_t cycle = Cycle(1 + r() % 4, 1);
                add({cycle, Spread(kind | (r() & 16), count, (word() & 0xC07F))});
                const uint32_t bytes = kind == 15 ? 2 : ((kind >> 2) + 1) * (4 >> (kind & 3));
                for (uint32_t n = 0; n < (bytes * count + 3) / 4; n++)
                    add({word()});
            }
            }
    }
    b->Put(ChannelAt(1) + 0x10, 0x100000), b->Put(ChannelAt(1) + 0x20, 0x4000), b->Put(ChannelAt(1), 0x101);
    if (wild)
    {
        for (uint32_t at = 0x300000; at < 0x300400; at += 16)
            b->Tag(at, r() % 8, r() % 40, 0x300000 + (r() % 0x40) * 16, r() % 8 == 0, word(), word());
        b->Put(ChannelAt(0) + 0x30, 0x300000), b->Put(ChannelAt(0), 0x145);
        b->Put(ChannelAt(GIF) + 0x30, 0x300010), b->Put(ChannelAt(GIF), 0x105);
        b->Put(ChannelAt(TO_SPR) + 0x30, 0x300020), b->Put(ChannelAt(TO_SPR), 0x145);
    }
    for (const int64_t end = b->now + 60000; b->now < end;)
        b->now = std::min(end, b->now + (step ? 1 + (int64_t)((b->now * 7919 + 13) % step) : 60000)), Run(b->h, b->now);
    Outcome o{b->vu_memory, b->h.chip.memory, {}, b->vu[1].cycles};
    for (uint32_t n = 0; n < 24; n++)
        o.regs[n] = (uint32_t)b->Get(VifAt(1) + n * 16);
    o.regs[24] = b->h.chip.label, o.regs[25] = b->h.d_stat, o.regs[26] = b->h.channel[VIF1].madr, o.regs[27] = b->h.stored;
    return o;
}
void TestRandomLists()
{
    for (uint32_t seed = 1; seed <= 12; seed++)
    {
        const bool wild = seed > 8;
        const Outcome whole = RunRandom(seed, 0, wild);
        for (int step : {3, 100, 5000})
            Check(RunRandom(seed, step, wild) == whole, "random list " + std::to_string(seed) + ", looked at every " + std::to_string(step) + " cycles");
    }
}
// Cases for faults planted by the review of #147 that no test noticed (reviews\147-hands.md, end).
void TestPlantedFaults()
{
    constexpr uint32_t MARK = 0x07000000, GIF_CTRL = 0x10003000, D_ENABLE = 0x1000F590, HOLD = 0x10000;
    const auto label = [](Bench& b) { return (uint32_t)(b.Get(SIGLBLID, 8) >> 32); };
    const auto marked = [](Bench& b, uint32_t unit) { return (uint32_t)b.Get(VifAt(unit) + 0x30); };
    const auto start = [](Bench& b, uint32_t n, Words w) { // a stream for a data unit, started without waiting
        while (w.size() % 4)
            w.push_back(0);
        b.Store(0x100000, w);
        b.Put(ChannelAt(n) + 0x10, 0x100000), b.Put(ChannelAt(n) + 0x20, (uint32_t)w.size() / 4), b.Put(ChannelAt(n), 0x101);
    };
    // --- data units ---
    {   // filling (CL 1, WL 3) with 4 written: the last group, cut off, still takes its number from the stream
        Bench b;
        b.Send(1, {Cycle(1, 3), Spread(0, 4, 30), 1, MARK | 0x66});
        Check(b.Vector(1, 33)[0] == (MARK | 0x66) && marked(b, 1) == 0, "the fourth vector is sent, not an order: mark " + std::to_string(marked(b, 1)));
    }
    {   // NUM of an UNPACK counts down while its data comes
        Bench b;
        b.Send(1, {Cycle(4, 4), Spread(12, 4, 0), 1, 2, 3, 4, 5, 6, 7, 8});
        Check((b.Get(VifAt(1)) & 3) == 1 && b.Get(VifAt(1) + 0x60) == 2, "two of four vectors there: NUM " + std::to_string(b.Get(VifAt(1) + 0x60)));
    }
    {   // the store counts a group begun as a whole one; the unit stops behind FLUSHE with one word left
        Bench b;
        Words lower(200, L_NOP);
        start(b, 1, Together({Program(lower), {Mscal(0), FLUSHE, MARK | 1}})); // (408 words: MARK is the last of its group)
        for (int k = 0; k < 100 && b.Get(VifAt(1) + 0x80) != FLUSHE; k++) // until FLUSHE waits for the program
            b.Wait(10);
        b.Put(VifAt(1) + 0x10, 4), b.Wait(1000); // VSS: stop behind this order
        Check(marked(b, 1) == 0 && (b.Get(VifAt(1)) & 3) == 2 && b.Get(VifAt(1)) >> 24 == 1, "stopped with one word: " + std::to_string(b.Get(VifAt(1)) >> 24));
    }
    {   // colours (V4-5) are not added to the row in STMOD 1
        Bench b;
        b.Send(1, {Cycle(4, 4), STROW, 0x1000, 0x1000, 0x1000, 0x1000, 0x05000001, Spread(15, 1, 2), 0xFFFF});
        Same(b.Vector(1, 2), {0xF8, 0xF8, 0xF8, 0x80}, "V4-5 with STMOD 1");
    }
    {   // a reset of VIF1 opens way 3 again after MSKPATH3
        Bench b;
        b.Send(1, {0x06008000});
        b.Put(VifAt(1) + 0x10, 1), b.Wait();
        b.Packet(Label(0x31)), b.Wait();
        Check(!(b.Get(GIF_STAT) & 2) && label(b) == 0x31, "way 3 open after the reset");
    }
    {   // FLG adds TOPS, which BASE alone doesn't change until the next OFFSET
        Bench b;
        b.Send(1, {0x03000040, 0x02000020, 0x03000080, Spread(0, 1, 0x8003), 7});
        Check(b.Vector(1, 0x43)[0] == 7 && b.Vector(1, 0x83)[0] == 0, "to TOPS (0x40), not BASE (0x80)");
    }
    for (uint32_t unit = 0; unit < 2; unit++) // the column registers can be written by the processor, and filling uses them
    {
        Bench b;
        for (uint32_t n = 0; n < 4; n++)
            b.Put(VifAt(unit) + 0x140 + n * 16, 0x50 + n);
        Check(b.Get(VifAt(unit) + 0x150) == 0x51, "a column register written and read");
        b.Send(unit, {Mask(0), 0xAAAAAAAA, Cycle(4, 4), Spread(0x10, 2, 0), 1, 2});
        Same(b.Vector(unit, 1), {0x51, 0x51, 0x51, 0x51}, "the second column in every lane");
    }
    // --- the ways into the chip ---
    {   // the end of way 3's packet is when a DIRECT that waited for it may go on
        Bench b;
        const Words whole = Rows({{0, 0, 0x7F}, {0x41, ~0u, 0x62}});
        b.Packet(Words(whole.begin(), whole.begin() + 8)), b.Wait();
        b.Send(1, Together({{0x50000002}, Label(0x42)}));
        Check(label(b) == 0, "DIRECT waits for way 3's packet");
        const int64_t end = b.now;
        b.Packet(Words(whole.begin() + 8, whole.end())), b.Wait();
        Check(label(b) == 0x42 && b.h.vif[1].at >= end, "and goes on after its end: " + std::to_string(b.h.vif[1].at - end));
    }
    {   // MSKPATH3 or M3R inside way 3's packet: the packet is still sent to its end
        for (bool by_mode : {false, true})
        {
            Bench b;
            const Words whole = Rows({{0, 0, 0x7F}, {0x43, ~0u, 0x62}});
            b.Packet(Words(whole.begin(), whole.begin() + 8)), b.Wait();
            by_mode ? b.Put(0x10003010, 1) : b.Send(1, {0x06008000});
            b.Packet(Words(whole.begin() + 8, whole.end())), b.Wait();
            Check(label(b) == 0x43, std::string("way 3 closed inside its packet by ") + (by_mode ? "M3R" : "MSKPATH3") + ": the rest goes");
        }
    }
    {   // a kicked list of exactly 16 KB, the whole memory of unit 1, is sent
        Bench b;
        Words list = {1023 | 0x8000, 1u << 28, 0xE, 0};
        for (int n = 0; n < 1022; n++)
            list.insert(list.end(), {0, 0, 0x7F, 0});
        list.insert(list.end(), {0x44, ~0u, 0x62, 0});
        std::memcpy(b.vu[1].mem, list.data(), 0x4000);
        b.Send(1, Together({Program({Ori(1, 0, 0), Kick(1)}), {Mscal(0), FLUSH}}));
        Check(label(b) == 0x44 && b.h.gif.lost == 0, "a list of 16 KB");
    }
    {   // a reset of the GIF empties way 3's store as well
        Bench b;
        b.Put(GIF_CTRL, 8), b.Packet(Label(0x45)), b.Wait();
        Check(b.Get(GIF_STAT) >> 24 == 2 && label(b) == 0, "a packet in the store of the stopped GIF");
        b.Put(GIF_CTRL, 1), b.Wait();
        Check(b.Get(GIF_STAT) >> 24 == 0 && label(b) == 0, "gone after the reset");
    }
    {   // a group of DIRECT that comes in pieces of under four words, and way 3 opens a packet between the pieces: the group's
        // words wait (the last one in the store) and go whole and in order once the packet has ended
        Bench b;
        const auto fifo = [&](Words q) { Run(b.h, b.now), Write(b.h, 0x10005000, q.data(), 16), b.Wait(1000); }; // processor to VIF1
        const Words direct = Label(0x46), three = Rows({{0, 0, 0x7F}, {0x45, ~0u, 0x62}});
        fifo({0, 0x50000002, direct[0], direct[1]}); // NOP, DIRECT of two groups, half of the first
        b.Packet(Words(three.begin(), three.begin() + 8)), b.Wait();
        fifo({direct[2], direct[3], direct[4], direct[5]}); // the first group is whole now, but way 3's packet is open
        fifo({direct[6], direct[7], 0, 0});
        Check(label(b) == 0 && b.h.vif[1].inside, "DIRECT's group waits for way 3's packet");
        b.Packet(Words(three.begin() + 8, three.end())), b.Wait();
        Check(label(b) == 0x46 && !b.h.vif[1].inside && !b.h.chip.path[1].inside, "then both its groups go, the first one whole: label " + std::to_string(label(b)));
    }
    {   // lists that wait for the chip have a limit: a program of unit 1 kicks a list of 16 KB 70 times while the ways are stopped
        // (PSE); 1 MB waits, the six kicks above that are dropped and counted, and what waits goes once the ways go again
        Bench b;
        Words list = {1023 | 0x8000, 1u << 28, 0xE, 0};
        for (int n = 0; n < 1022; n++)
            list.insert(list.end(), {0, 0, 0x7F, 0});
        list.insert(list.end(), {0x47, ~0u, 0x62, 0});
        std::memcpy(b.vu[1].mem, list.data(), 0x4000);
        b.Put(GIF_CTRL, 8);
        Words lower = {Ori(1, 0, 0)};
        lower.insert(lower.end(), 70, Kick(1));
        b.Send(1, Together({Program(lower), {Mscal(0), FLUSHE, MARK | 1}}));
        Check(marked(b, 1) == 1 && b.h.gif.lost == 6 && b.h.gif.kicked.size() == (1u << 20),
              "70 kicks, 1 MB waits: " + std::to_string(b.h.gif.kicked.size()) + " bytes, " + std::to_string(b.h.gif.lost) + " dropped");
        b.Put(GIF_CTRL, 0), b.Wait(2000000);
        Check(label(b) == 0x47 && b.h.gif.kicked.empty(), "and goes when the ways go again");
    }
    // --- transfers ---
    {   // a register read inside its 16 bytes gives the bytes at that place
        Bench b;
        b.Put(SIGLBLID, 0x1122334455667788ull, 8);
        Check(b.Get(SIGLBLID + 4) == 0x11223344 && b.Get(SIGLBLID + 1, 1) == 0x77, "SIGLBLID read at 4 and at 1");
        b.Put(ChannelAt(1) + 0x10, 0x00ABCDE0);
        Check(b.Get(ChannelAt(1) + 0x11, 1) == 0xCD, "MADR read at its second byte");
    }
    {   // a running transfer can't be started again, only stopped; and when all transfers were held, it doesn't make up for lost time
        Bench b;
        b.Put(D_ENABLE, 0x1201 | HOLD);
        b.Put(ChannelAt(TO_SPR) + 0x10, 0x10000), b.Put(ChannelAt(TO_SPR) + 0x80, 0), b.Put(ChannelAt(TO_SPR) + 0x20, 0x400);
        b.Put(ChannelAt(TO_SPR), 0x100);
        b.Put(ChannelAt(TO_SPR), 0x104);
        Check(b.Get(ChannelAt(TO_SPR)) == 0x100, "CHCR stays as it was while the transfer runs");
        b.Wait(100000);
        b.Put(D_ENABLE, 0x1201);
        b.now += 100, Run(b.h, b.now);
        Check((b.Get(ChannelAt(TO_SPR)) & 0x100) && b.Get(ChannelAt(TO_SPR) + 0x20) > 0x380, "100 cycles after the hold: " + std::to_string(b.Get(ChannelAt(TO_SPR) + 0x20)) + " groups left");
        b.Wait();
        Check(!(b.Get(ChannelAt(TO_SPR)) & 0x100) && b.Get(ChannelAt(TO_SPR) + 0x20) == 0, "then the whole transfer");
    }
    {   // a list to the fast memory with CNT: the next entry lies behind the data
        Bench b;
        b.Tag(0x1000, 1, 2), b.Store(0x1010, {0x11111111, 1, 2, 3, 4, 5, 6, 7});
        b.Tag(0x1030, 7, 1), b.Store(0x1040, {0x77, 0x78, 0x79, 0x7A});
        b.Put(ChannelAt(TO_SPR) + 0x30, 0x1000), b.Put(ChannelAt(TO_SPR) + 0x80, 0), b.Put(ChannelAt(TO_SPR), 0x104), b.Wait();
        uint32_t third;
        std::memcpy(&third, &b.scratch[0x20], 4);
        Check(!(b.Get(ChannelAt(TO_SPR)) & 0x100) && b.Get(ChannelAt(TO_SPR) + 0x80) == 0x30 && third == 0x77, "CNT, then END behind its data");
    }
    {   // a list started with QWC and an END already in CHCR: only that data goes, no entry is read
        Bench b;
        b.Store(0x3000, {0x99, 0, 0, 0});
        b.Tag(0x1000, 1, 4);
        b.Put(ChannelAt(TO_SPR) + 0x10, 0x3000), b.Put(ChannelAt(TO_SPR) + 0x20, 1), b.Put(ChannelAt(TO_SPR) + 0x30, 0x1000), b.Put(ChannelAt(TO_SPR) + 0x80, 0);
        b.Put(ChannelAt(TO_SPR), 0x70000104), b.Wait();
        Check(!(b.Get(ChannelAt(TO_SPR)) & 0x100) && b.Get(ChannelAt(TO_SPR) + 0x80) == 0x10 && b.Get(ChannelAt(TO_SPR) + 0x30) == 0x1000, "one group, then the end");
    }
    {   // VIF0 waits for unit 0's program (FLUSHE): a caller that follows Next sees the mark soon after the program's end
        Bench b;
        start(b, 0, Together({Program(Words(200, L_NOP)), {Mscal(0), FLUSHE, MARK | 1}}));
        const int64_t from = b.now;
        while (marked(b, 0) != 1 && b.now < from + 200000)
            b.now = std::min(b.now + 100000, Next(b.h)), Run(b.h, b.now);
        Check(marked(b, 0) == 1 && b.now - from < 2000, "VIF0 goes on after the program: after " + std::to_string(b.now - from) + " cycles");
    }
    {   // the processor's stores into way 3's full store wait until there is room: way 2's packet holds the chip until a program of
        // 200 cycles has ended, meanwhile 18 groups are stored straight (256 bytes fit)
        Bench b;
        const Words two = Label(0x51);
        start(b, 1, Together({{0x50000001}, Words(two.begin(), two.begin() + 4), Program(Words(200, L_NOP)), {Mscal(0), FLUSHE, 0x50000001},
                              Words(two.begin() + 4, two.end())}));
        for (int k = 0; k < 100 && b.Get(VifAt(1) + 0x80) != FLUSHE; k++)
            b.Wait(10);
        std::vector<std::array<uint32_t, 3>> rows(16, {0, 0, 0x7F});
        rows.push_back({0x52, ~0u, 0x62});
        const Words three = Rows(rows);
        for (size_t at = 0; at < three.size(); at += 4)
            Run(b.h, b.now), Write(b.h, 0x10006000, &three[at], 16);
        b.Wait();
        Check(b.h.left_out == 0 && label(b) == 0x52, "18 groups stored straight, none lost: " + std::to_string(b.h.left_out));
    }
    {   // while a program of VU1 runs it may send SIGNAL or FINISH at any cycle: whoever wants their interrupt has to look at every one, others needn't
        Bench b;
        start(b, 1, Together({Program(Words(250, L_NOP)), {Mscal(0)}}));
        for (int k = 0; k < 1000 && !b.h.vu[1]->running; k++)
            b.Wait(10);
        const auto ahead = [&] { return Next(b.h) - b.h.now; };
        Check(b.h.vu[1]->running && ahead() == 256, "nobody wants the chip's interrupt: " + std::to_string(ahead()));
        b.Put(0x1000F010, 1);
        Check(ahead() == 256, "SIGNAL and FINISH are switched off: " + std::to_string(ahead()));
        for (const uint32_t off : {0x7E00u, 0x7D00u})
            b.Put(0x12001010, off), Check(b.h.vu[1]->running && ahead() == 1, "one of them is wanted: " + std::to_string(ahead()));
    }
    {   // is there anybody who can do something to unit 0? A transfer to VIF0, its program, a transfer out of the fast memory; not what unit 1 does
        Bench b;
        const auto until = [&](auto what) { for (int k = 0; k < 1000 && !what(); k++) b.Wait(10); return what(); };
        Check(hw::Vu0Alone(b.h), "unit 0: nobody");
        start(b, 1, Together({Program(Words(250, L_NOP)), {Mscal(0)}}));
        Check(until([&] { return b.h.vu[1]->running; }) && hw::Vu0Alone(b.h), "unit 0: unit 1 runs");
        start(b, 0, Together({Program(Words(250, L_NOP)), {Mscal(0)}}));
        Check(!hw::Vu0Alone(b.h), "unit 0: a transfer to its data unit");
        Check(until([&] { return b.h.vu[0]->running; }) && !hw::Vu0Alone(b.h), "unit 0: its program");
        Check(until([&] { vu::CatchUp(*b.h.vu[0], b.now); return hw::Vu0Alone(b.h); }) && !b.h.vu[0]->running, "unit 0: nobody again");
        b.Put(0x1000D010, 0x1000), b.Put(0x1000D080, 0), b.Put(0x1000D020, 64), b.Put(0x1000D000, 0x100);
        Check(!hw::Vu0Alone(b.h), "unit 0: a transfer out of the fast memory");
    }
    {   // a reset of the chip (CSR bit 9) leaves its memory alone
        Bench b;
        b.h.chip.memory[0x1234] = 0x5A;
        b.Put(CSR, 0x200);
        Check(b.h.chip.memory.size() == gs::MEMORY && b.h.chip.memory[0x1234] == 0x5A, "the picture stays after a reset");
    }
}

// The four timers: count, mode, compare value, hold (T0 and T1) at 0x10000000 + n * 0x800.
void TestTimers()
{
    constexpr uint32_t ON = 0x80, ZERO = 0x40, AT_COMP = 0x100, AT_OVER = 0x200, COMP = 0x400, OVER = 0x800, I_STAT = 0x1000F000;
    const auto T = [](int n, uint32_t reg) { return 0x10000000u + n * 0x800u + reg * 0x10u; };
    Bench b;
    b.Wait(1000);
    Check(b.Get(T(0, 0)) == 0 && b.Get(T(3, 1)) == 0, "the timers stand still until a program starts them");
    b.Put(T(1, 1), ON), b.Put(T(2, 1), ON | 1), b.Put(T(3, 1), ON | 2);
    b.Wait(5120);
    Check(b.Get(T(1, 0)) == 2560 && b.Get(T(2, 0)) == 160 && b.Get(T(3, 0)) == 10, "the bus clock (half the processor's), by 16, by 256");
    b.Wait(1);          // half a count
    b.Put(T(1, 1), ON); // the same mode again: the count goes on, the half count isn't lost
    b.Wait(1);
    Check(b.Get(T(1, 0)) == 2561, "writing the same mode keeps the count and its half step");
    // Running over, with its interrupt: once, until the program clears the flag.
    b.Put(T(2, 1), 0), b.Put(T(2, 0), 0xFFF0), b.Put(T(2, 1), ON | AT_OVER);
    Check(hw::Next(b.h) == b.now + 32, "the interrupt's time is known ahead: " + std::to_string(hw::Next(b.h) - b.now));
    b.Wait(31);
    Check(!(b.Get(I_STAT) >> 11 & 1) && b.Get(T(2, 0)) == 0xFFFF, "not yet");
    b.Wait(1);
    Check((b.Get(I_STAT) >> 11 & 1) && b.Get(T(2, 0)) == 0 && (b.Get(T(2, 1)) & OVER), "it runs over: interrupt 11, flag, count 0");
    b.Put(I_STAT, 1u << 11);
    b.Wait(0x20000);
    Check(!(b.Get(I_STAT) >> 11 & 1), "no second interrupt while the flag is set");
    b.Put(T(2, 1), ON | AT_OVER | OVER);
    Check(!(b.Get(T(2, 1)) & OVER), "a written one clears the flag");
    b.Wait(0x20000);
    Check((b.Get(I_STAT) >> 11 & 1), "after that, the next one comes");
    // The compare value: back to 0 with ZERO, on counting without it; a written 0 leaves a flag alone.
    b.Put(T(0, 2), 100), b.Put(T(0, 1), ON | ZERO | AT_COMP);
    b.Wait(200);
    Check((b.Get(I_STAT) >> 9 & 1) && b.Get(T(0, 0)) == 0 && (b.Get(T(0, 1)) & COMP), "timer 0 at its compare value: interrupt 9, back to 0");
    b.Wait(20);
    Check(b.Get(T(0, 0)) == 10, "and counts on from there");
    b.Put(T(1, 1), 0), b.Put(T(1, 0), 0), b.Put(T(1, 2), 5), b.Put(T(1, 1), ON);
    b.Wait(20);
    Check(b.Get(T(1, 0)) == 10 && !(b.Get(T(1, 1)) & COMP) && !(b.Get(I_STAT) >> 10 & 1), "without ZERO it counts past; without AT_COMP neither interrupt nor flag");
    b.Put(T(1, 1), 0), b.Put(T(1, 0), 0), b.Put(T(1, 1), ON | AT_COMP);
    b.Wait(20);
    b.Put(T(1, 1), ON | AT_COMP);
    Check((b.Get(T(1, 1)) & COMP) && (b.Get(I_STAT) >> 10 & 1), "a written 0 leaves the flag");
    // Running over with the interrupt off leaves no flag behind: switched on afterwards, the next time brings the interrupt.
    b.Put(T(2, 1), OVER), b.Put(I_STAT, 1u << 11), b.Put(T(2, 0), 0xFFF0), b.Put(T(2, 1), ON);
    b.Wait(2 * 0x20);
    Check(b.Get(T(2, 1)) == ON && !(b.Get(I_STAT) >> 11 & 1), "run over with the interrupt off: no flag");
    b.Put(T(2, 1), ON | AT_OVER);
    b.Wait(2 * 0x10000);
    Check((b.Get(T(2, 1)) & OVER) && (b.Get(I_STAT) >> 11 & 1), "switched on afterwards, the interrupt comes the next time");
    b.Put(T(2, 1), OVER);
    // Hold registers: only T0 and T1. A gate isn't done: counted as left out.
    b.Put(T(0, 3), 0x1234), b.Put(T(2, 3), 0x1234);
    Check(b.Get(T(0, 3)) == 0x1234 && b.Get(T(2, 3)) == 0, "hold: T0 has one, T2 not");
    const uint64_t left = b.h.left_out;
    b.Put(T(3, 1), ON | 4);
    Check(b.h.left_out == left + 1, "a gate is written down as left out");
    // A timer by lines.
    b.Put(T(3, 1), 0), b.Put(T(3, 0), 0), b.Put(T(3, 1), ON | 3);
    b.Wait(hw::LINE_CYCLES * 7 + 1);
    Check(b.Get(T(3, 0)) == 7, "counting lines");
    // Count and compare are 16 bits: a wider value keeps its low half (else the count would run past 0xFFFF and never wrap).
    b.Put(T(1, 1), 0), b.Put(T(1, 0), 0x12345), b.Put(T(1, 2), 0x1FFFF);
    Check(b.Get(T(1, 0)) == 0x2345 && b.Get(T(1, 2)) == 0xFFFF, "count and compare keep 16 bits");
    b.Put(T(1, 1), ON | AT_OVER);
    b.Wait(2 * (0x10000 - 0x2345));
    Check(b.Get(T(1, 0)) == 0 && (b.Get(T(1, 1)) & OVER), "and run over at 0xFFFF");
    // A byte or halfword store to a mode merges with what the register holds (as PCSX2: read, merge, write the word); flags read as ones
    // are written back as ones and so cleared.
    b.Put(T(1, 1), ON | OVER), b.Put(T(1, 1), ON | AT_COMP | AT_OVER);
    b.Put(T(1, 1) + 1, (AT_COMP | AT_OVER) >> 8, 1);
    Check((b.Get(T(1, 1)) & 0x3FF) == (ON | AT_COMP | AT_OVER), "a byte store to the mode's second byte keeps the first");
    b.Wait(2 * 0x10000);
    Check(b.Get(T(1, 1)) & OVER, "the flag is set again");
    b.Put(T(1, 1) + 2, 0, 2); // (the upper half: the lower one, flags included, is read and written back)
    Check((b.Get(T(1, 1)) & (OVER | COMP | 0x3FF)) == (ON | AT_COMP | AT_OVER), "a halfword store: the flags read back as ones are cleared, the rest stays");
    b.Put(T(1, 1), 0x80, 1);
    Check((b.Get(T(1, 1)) & 0x3FF) == (ON | AT_COMP | AT_OVER), "a byte store to the first byte keeps the second");
}
} // namespace

void TestHardware()
{
    TestUnpack();
    TestOrders();
    TestWays();
    TestLists();
    TestOrdersInParts();
    TestWaysMore();
    TestListsMore();
    TestRandomLists();
    TestPlantedFaults();
    TestTimers();
}
