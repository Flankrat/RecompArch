// SPDX-License-Identifier: GPL-3.0-or-later
// make_ps1_bios.h: a made-up 512 KB "BIOS" for the tests of the player's own file (runtime/install/player_bios.h). It is a few
// instructions written here, from nocash's public description of the disc drive's registers: it waits for the drive, reads one
// program from given sectors into memory and jumps there. It has none of the console's system calls. No real BIOS is involved.
#pragma once

#include <cstdint>
#include <cstring>
#include <vector>

namespace make_ps1_bios
{
// Instructions one after another
struct Code
{
    uint32_t base;
    std::vector<uint32_t> w;
    uint32_t pc() const { return base + 4 * (uint32_t)w.size(); }
    void i(uint32_t op, uint32_t rs, uint32_t rt, uint32_t imm) { w.push_back(op << 26 | rs << 21 | rt << 16 | (imm & 0xFFFF)); }
    void nop() { w.push_back(0); }
    void li(uint32_t reg, uint32_t v) { i(15, 0, reg, v >> 16), i(13, reg, reg, v); }
    void branch(uint32_t op, uint32_t a, uint32_t b, uint32_t to) { i(op, a, b, (to - pc() - 4) >> 2), nop(); }   // 4: equal, 5: not
    void jr(uint32_t reg) { w.push_back(reg << 21 | 8), nop(); }
    void byte(uint32_t v, uint32_t at) { i(9, 0, 8, v), i(40, 16, 8, at); }   // to the drive's register s0 + at
    void word(uint32_t v, uint32_t at) { li(8, v), i(43, 16, 8, at); }
    void copy(uint8_t* to) const { for (size_t n = 0; n < w.size() * 4; n++) to[n] = (uint8_t)(w[n / 4] >> 8 * (n % 4)); }
};
constexpr uint32_t kProgram = 0x80010000;

// waits for the drive's next answer (its number stays unread) and, with `done`, takes it back
inline void Answer(Code& c, bool done = true)
{
    c.byte(1, 0);
    const uint32_t again = c.pc();
    c.i(36, 16, 8, 3), c.nop(), c.i(12, 8, 8, 7), c.branch(4, 8, 0, again);
    if (done) c.byte(0x1F, 3);
}
inline void Command(Code& c, uint32_t command, const std::vector<uint32_t>& with = {})
{
    c.byte(0, 0);
    for (const uint32_t v : with) c.byte(v, 2);
    c.byte(command, 1);
    Answer(c);
}
// Loads `sectors` sectors from `first` on to kProgram and jumps there; hang: does nothing at all, for ever
inline std::vector<uint8_t> Bios(uint32_t first, uint32_t sectors, bool hang = false)
{
    Code c{ 0xBFC00000, {} };
    c.li(16, 0x1F801800);
    if (hang) c.branch(4, 0, 0, c.pc());
    c.li(9, 6000000);   // (until the disc has come up to speed)
    const uint32_t wait = c.pc();
    c.i(9, 9, 9, 0xFFFF), c.branch(5, 9, 0, wait);
    c.byte(1, 0), c.byte(0x1F, 3), c.byte(0x1F, 2);   // no old answers, and all of them wanted
    const auto bcd = [](uint32_t v) { return v / 10 << 4 | v % 10; };
    const uint32_t at = first + 150;
    Command(c, 0x0E, { 0x80 });   // double speed, 2048 bytes a sector
    Command(c, 0x02, { bcd(at / 4500), bcd(at / 75 % 60), bcd(at % 75) });
    Command(c, 0x06);             // read
    c.li(17, kProgram), c.li(18, sectors);
    const uint32_t next = c.pc();
    Answer(c, false);
    c.byte(0, 0), c.byte(0x80, 3), c.li(9, 2048);
    const uint32_t copy = c.pc();
    c.i(36, 16, 8, 2), c.nop(), c.i(40, 17, 8, 0), c.i(9, 17, 17, 1), c.i(9, 9, 9, 0xFFFF), c.branch(5, 9, 0, copy);
    c.byte(0, 3), c.byte(1, 0), c.byte(0x1F, 3);
    c.i(9, 18, 18, 0xFFFF), c.branch(5, 18, 0, next);
    c.li(8, kProgram), c.jr(8);
    std::vector<uint8_t> b(512 * 1024);
    c.copy(b.data());
    return b;
}
// The program's last part: fills the picture with one colour
inline std::vector<uint8_t> Paint(Code& c, uint32_t colour);
// A program (PS-X EXE) that does only that, without the console's system
inline std::vector<uint8_t> Painter(uint32_t colour)
{
    Code c{ kProgram, {} };
    return Paint(c, colour);
}
// One that uses the lists of the system's functions as games do (nocash's document, "BIOS Patches"), and paints only if all went well:
// 1 what B(56h) and B(57h) give, and the function at C(06h) that they lead to, written over at +28h, +70h and +80h, and at what its
// instructions at +70h name; 2 the one at B(5Bh), written over from +594h on, and called at +884h; 3 A(1Bh), the length of a text,
// called through the list at 200h; 4 the same call after its place in the list was given to a function of the program's own, which
// goes on to the first one and adds 100. Then: 5 timer 2 counts though nobody has set it; 6 the controllers' port takes in the first
// byte that nobody has read the port for (a program that waits for it would stay there)
inline std::vector<uint8_t> Lists()
{
    Code c{ kProgram, {} };
    const auto call = [&](uint32_t reg) { c.w.push_back(reg << 21 | 31 << 11 | 9), c.nop(); };   // jalr
    const auto lists = [&](uint32_t n) { c.i(9, 0, 9, n), c.i(9, 0, 10, 0xB0), call(10); };
    const auto load = [&](uint32_t to, uint32_t from, uint32_t at) { c.i(35, from, to, at), c.nop(); };
    std::vector<size_t> bad;   // (branches to the end that paints nothing)
    const auto unless = [&](uint32_t reg, uint32_t is) { c.li(8, is), bad.push_back(c.w.size()), c.branch(5, reg, 8, c.pc()); };
    c.li(29, 0x801FFF00);
    lists(0x56), load(17, 2, 6 * 4);
    for (const uint32_t at : { 0x28u, 0x2Cu, 0x80u, 0x84u, 0x88u, 0x8Cu }) c.i(43, 17, 0, at);
    c.i(37, 17, 8, 0x70), c.nop(), c.w.push_back(8 << 16 | 8 << 11 | 16 << 6);   // lhu t0; sll t0,t0,16
    c.i(37, 17, 9, 0x74), c.nop(), c.w.push_back(8u << 21 | 9u << 16 | 8 << 11 | 0x21), c.li(9, 0x03E00008), c.i(43, 8, 9, 0x28);
    lists(0x57), load(17, 2, 0x5B * 4);
    for (uint32_t at = 0x594; at < 0x594 + 44; at += 4) c.i(43, 17, 0, at);
    c.i(43, 17, 0, 0x1988), c.i(9, 17, 2, 0x884), call(2);
    const uint32_t text = kProgram + 0x700, own = kProgram + 0x600;
    c.li(8, 0x00636261), c.li(9, text), c.i(43, 9, 8, 0);   // "abc"
    c.li(16, 0x80000200), load(18, 16, 0x1B * 4);
    c.li(4, text), call(18), unless(2, 3);
    // own: saves ra, calls the first one (s2), adds 100
    const uint32_t function[] = { 0x03E09825u, 18u << 21 | 31u << 11 | 9, 0, 0x02600008u, 0x24420064u };   // or s3,ra,0; jalr s2; nop; jr s3; addiu v0,v0,100
    for (uint32_t n = 0; n < 5; n++) c.li(8, function[n]), c.li(9, own + 4 * n), c.i(43, 9, 8, 0);
    c.i(9, 0, 9, 0x44), c.i(9, 0, 10, 0xA0), call(10);   // (FlushCache)
    c.li(8, own), c.i(43, 16, 8, 0x1B * 4);
    c.li(4, text), c.i(9, 0, 9, 0x1B), c.i(9, 0, 10, 0xA0), call(10), unless(2, 103);
    c.li(8, 0x1F801120), c.i(37, 8, 2, 0), c.nop(), c.w.push_back(2 << 16 | 2 << 11 | 0x2B), unless(2, 1);   // lhu v0; sltu v0,0,v0
    const auto half = [&](uint32_t v, uint32_t at) { c.i(9, 0, 8, v), c.i(41, 16, 8, at); };
    c.li(16, 0x1F801040), half(0x40, 10), half(0x0D, 8), half(0x88, 14), half(0x1003, 10);
    c.li(9, 1000);
    const uint32_t wait = c.pc();
    c.i(9, 9, 9, 0xFFFF), c.branch(5, 9, 0, wait), c.byte(1, 0);
    const uint32_t again = c.pc();
    c.i(37, 16, 8, 4), c.nop(), c.i(12, 8, 8, 2), c.branch(4, 8, 0, again);
    half(0, 10);
    const std::vector<uint8_t> none = Paint(c, 0x2040F8);
    for (const size_t at : bad) c.w[at] = 5u << 26 | 2u << 21 | 8u << 16 | ((uint32_t)(c.w.size() - 2 - at - 1) & 0xFFFF);   // (its last loop)
    Code all = c;
    std::vector<uint8_t> p = none;
    all.copy(p.data() + 0x800);
    return p;
}
inline std::vector<uint8_t> Paint(Code& c, uint32_t colour)
{
    c.li(16, 0x1F801810);
    c.word(0, 4), c.word(0x08000001, 4), c.word(0x06C60260, 4), c.word(0x07040010, 4), c.word(0x05000000, 4);
    c.word(0x02000000 | colour, 0), c.word(0, 0), c.word(0x00F00140, 0), c.word(0x03000000, 4);
    c.branch(4, 0, 0, c.pc());
    std::vector<uint8_t> p(0x1000);
    std::memcpy(p.data(), "PS-X EXE", 8);
    const auto put = [&](size_t n, uint32_t v) { for (int k = 0; k < 4; k++) p[n + (size_t)k] = (uint8_t)(v >> 8 * k); };
    put(0x10, kProgram), put(0x18, kProgram), put(0x1C, 0x800), put(0x30, 0x801FFF00);
    c.copy(p.data() + 0x800);
    return p;
}
}   // namespace make_ps1_bios
