// SPDX-License-Identifier: GPL-3.0-or-later
// Written for RecompArch.
//
// Random PlayStation 2 programs that keep the hardware busy: transfers to the graphics chip and the data units, vector unit 1, the timers, bytes
// put straight into the stores, interrupts with a handler that notes the time, and between all that registers that are asked again and again.
// ps2::System has two short cuts for the asking (hw::Machine, `quiet_until` and `seen`). TestShortCuts runs every program with and without
// them: memory, the graphics chip's memory, the time and the number of calls must be the same. The programs mean nothing.
#pragma once
#include <cstdint>
#include <cstring>
#include <random>
#include <string>
#include <vector>

#include "test_kernel.h"

class RandomProgram
{
public:
    static constexpr uint32_t CODE = 0x100000, NOTES = 0x200000, DATA = 0x300000, DATA_SIZE = 0x40000;
    std::vector<uint8_t> text, data;

    RandomProgram(uint64_t seed, bool interrupts) : data(DATA_SIZE), rng_(seed * 2 + interrupts)
    {
        MakeData();
        size_t handler = 0;
        if (interrupts)
        {
            Add(Imm(4, 0, 0, 20)), Add(0); // (over the handler)
            handler = code_.size();
            // notes[0]++; notes[1] = a hash of timer 3 and the cause; CSR: everything seen; go on with the next handler
            Load32(8, NOTES), Add(Imm(LW, 8, 9, 0)), Add(Imm(ADDIU, 9, 9, 1)), Add(Imm(SW, 8, 9, 0));
            Load32(10, 0x10001800), Add(Imm(LW, 10, 11, 0)), Add(Imm(LW, 8, 12, 4)), Add(Reg(12, 11, 12, 0, ADDU)), Add(Reg(0, 12, 13, 5, 0)), Add(Reg(12, 13, 12, 0, XOR));
            Add(Reg(12, 4, 12, 0, ADDU)), Add(Imm(SW, 8, 12, 4)), Load32(10, 0x12001000), Add(Imm(ADDIU, 0, 11, 0x1F)), Add(Imm(SW, 10, 11, 0)), Add(Imm(ADDIU, 0, 2, 0));
            Add(31u << 21 | 8), Add(0);
            code_[0] = Imm(4, 0, 0, (uint32_t)code_.size() - 1);
            Put(0x10001810, 0x80);
            for (const uint32_t cause : {0u, 2u, 3u, 5u, 9u, 10u}) // the chip, the pause and its end, VIF1, timers 0 and 1
                Handler(16, 20, cause, handler);
            for (const uint32_t cause : {1u, 2u, 8u}) // the ends of VIF1's, the chip's and the fast memory's transfers
                Handler(18, 22, cause, handler);
            Put(0x12001010, 0);
        }
        for (uint32_t n = 30 + Up(60); n; n--)
        {
            Chance(55) ? Hardware() : Ask();
            for (uint32_t k = Up(20); k; k--)
                Add(Chance(80) ? Reg(12, 13, 14, 0, 0x18) : 0); // (time passes)
        }
        Load32(16, NOTES + 0x100), Add(Imm(SW, 16, 19, 0)); // what all the asking added up to
        Add(Imm(ADDIU, 0, 3, 4)), Add(SYSCALL), Add(0);
        text.resize(code_.size() * 4);
        std::memcpy(text.data(), code_.data(), text.size());
    }
    ps2::Program Program() const
    {
        ps2::Program p;
        p.entry = CODE;
        ps2::Segment s;
        s.address = CODE, s.data = text, s.memory_size = (uint32_t)text.size(), s.executable = true;
        p.segments.push_back(s);
        s.address = DATA, s.data = data, s.memory_size = DATA_SIZE, s.executable = false;
        p.segments.push_back(s);
        return p;
    }

private:
    static constexpr uint32_t LW = 0x23, SW = 0x2B, LD = 0x37, LQ = 0x1E, SQ = 0x1F, ADDIU = 9, ADDU = 0x21, XOR = 0x26, SYSCALL = 0xC;
    struct Packet { uint32_t at, groups; };
    std::mt19937_64 rng_;
    std::vector<uint32_t> code_;
    std::vector<Packet> to_chip_, to_unit_;

    uint32_t Up(uint32_t n) { return (uint32_t)(rng_() % n); } // below n
    bool Chance(uint32_t percent) { return Up(100) < percent; }
    void Add(uint32_t w) { code_.push_back(w); }
    static uint32_t Imm(uint32_t op, uint32_t rs, uint32_t rt, uint32_t v) { return op << 26 | rs << 21 | rt << 16 | (v & 0xFFFF); }
    static uint32_t Reg(uint32_t rs, uint32_t rt, uint32_t rd, uint32_t shift, uint32_t op) { return rs << 21 | rt << 16 | rd << 11 | shift << 6 | op; }
    void Load32(uint32_t r, uint32_t v) { Add(Imm(0x0F, 0, r, v >> 16)), Add(Imm(0x0D, r, r, v)); }
    void Put(uint32_t address, uint32_t v) { Load32(8, address), Load32(9, v), Add(Imm(SW, 8, 9, 0)); }
    void Back(size_t top) { Add(Imm(5, 20, 0, (uint32_t)(top - code_.size() - 1))), Add(0); } // while r20
    void Handler(uint32_t add, uint32_t enable, uint32_t cause, size_t at)
    {
        Load32(4, cause), Load32(5, CODE + (uint32_t)at * 4), Load32(6, 0), Load32(7, 0), Add(Imm(ADDIU, 0, 3, add)), Add(SYSCALL);
        Load32(4, cause), Add(Imm(ADDIU, 0, 3, enable)), Add(SYSCALL);
    }

    // --- what is sent ---
    void Data32(uint32_t at, uint32_t v) { std::memcpy(&data[at], &v, 4); }
    void Data64(uint32_t at, uint64_t v) { std::memcpy(&data[at], &v, 8); }
    uint32_t ChipPacket(uint32_t at, uint32_t n) // n register writes; gives its groups of 16 bytes
    {
        Data64(at, n | 1u << 15 | 1ull << 60), Data64(at + 8, 0xE);
        for (uint32_t k = 1; k <= n; k++)
        {
            uint64_t v = 0;
            uint32_t reg = 5;
            switch (Up(12))
            {
            case 0: reg = 0, v = Up(7) | (Chance(40) ? 8 : 0); break; // a shape
            case 1: reg = 1, v = rng_() & 0xFFFFFFFF; break;          // a colour
            case 2: reg = 0x47, v = 1 << 16 | Up(4) << 17; break;     // the test of the depth
            case 3: reg = Chance(50) ? 0x60 : 0x62, v = 0xFFFFFFFF00000000ull | Up(1000); break; // SIGNAL, LABEL
            case 4: reg = 0x61; break;                                // FINISH
            case 5: reg = 0x40, v = 63ull << 16 | 63ull << 48; break; // the window
            case 6: reg = 0x4C, v = 1ull << 16 | Up(8); break;        // the picture
            case 7: reg = 0x4E, v = 40; break;                        // the depth
            default: v = Up(1200) | (uint64_t)Up(1200) << 16 | (rng_() & 0xFFFF) << 32; // a corner
            }
            Data64(at + k * 16, v), Data64(at + k * 16 + 8, reg);
        }
        return n + 1;
    }
    void MakeData()
    {
        for (uint8_t& b : data)
            b = (uint8_t)rng_();
        for (uint32_t k = 0; k < 16; k++)
        {
            const uint32_t at = 0x10000 + k * 0x1000, n = 1 + Up(Chance(30) ? 200 : 25);
            to_chip_.push_back({at, ChipPacket(at, n)});
        }
        for (uint32_t k = 0; k < 16; k++) // orders for data unit 1
        {
            const uint32_t begin = 0x20000 + k * 0x1000;
            uint32_t at = begin;
            const auto word = [&](uint32_t v) { Data32(at, v), at += 4; };
            for (uint32_t steps = 1 + Up(4); steps; steps--)
                switch (Up(5))
                {
                case 0: // a packet for the chip, perhaps after the unit's last program
                {
                    const uint32_t n = 1 + Up(20);
                    word(0), word(Chance(50) ? 0x11000000 : 0), word(0), word((Chance(50) ? 0x50000000 : 0x51000000) | (n + 1));
                    at += ChipPacket(at, n) * 16;
                    break;
                }
                case 1: // a program of nothing, perhaps with a kick of what lies at 0
                {
                    const uint32_t n = 2 + Up(30), kick = Chance(60) ? Up(n) : 99;
                    word(0), word(0x11000000), word(0), word(0x4A000000 | (n + 2) << 16);
                    for (uint32_t i = 0; i < n + 2; i++)
                        word(i == kick ? 0x800006FC : 0x8000033C), word(i == n ? 0x400002FF : 0x000002FF);
                    while (at & 15)
                        word(0);
                    break;
                }
                case 2: // data for the unit: a packet that a kick sends
                {
                    const uint32_t n = 1 + Up(12);
                    word(0), word(0x01000404), word(0), word(0x6C000000 | (n + 1) << 16);
                    at += ChipPacket(at, n) * 16;
                    break;
                }
                case 3: word(Chance(70) ? 0x14000000 : 0x17000000), word(Chance(50) ? 0x10000000 : 0x13000000), word(Chance(20) ? 0x80000000 : 0), word(0x07000000 | Up(65536)); break;
                default: word(0x06000000 | (Chance(30) ? 0x8000 : 0)), word(0), word(0x05000000 | Up(3)), word(0);
                }
            to_unit_.push_back({begin, (at - begin) / 16});
        }
    }

    // --- what the program does ---
    uint32_t Asked()
    {
        static constexpr uint32_t REGISTERS[] = {
            0x1000E010, 0x1000E000, 0x1000E020, 0x1000F000, 0x1000F010, 0x12001000, 0x12001000, 0x12001000, 0x1000A000, 0x1000A000, 0x1000A010, 0x1000A020,
            0x1000A030, 0x10009000, 0x10009010, 0x10009020, 0x10009030, 0x1000D000, 0x1000D010, 0x1000D020, 0x1000D080, 0x1000D400, 0x1000D420, 0x10003020,
            0x10003020, 0x10003C00, 0x10003C00, 0x10000000, 0x10000010, 0x10000800, 0x10000810, 0x10003010, 0x10003C20, 0x1000F520, 0x12001080, 0x1000C000};
        return REGISTERS[Up(sizeof REGISTERS / sizeof *REGISTERS)];
    }
    void Ask() // one register, or two in turns, many times; what they say goes into r19
    {
        const uint32_t op = Chance(60) ? LW : Chance(60) ? LD : Chance(50) ? 0x21 : 0x24; // (lh, lbu)
        Load32(8, Asked()), Load32(9, Asked()), Load32(20, Chance(10) ? 3000 + Up(9000) : 1 + Up(200));
        const bool two = Chance(20);
        const size_t top = code_.size();
        Add(Imm(op, 8, 10, op == 0x24 ? Up(4) : 0));
        if (two)
            Add(Imm(LW, 9, 11, 0)), Add(Reg(19, 11, 19, 0, ADDU));
        Add(Reg(19, 10, 19, 0, ADDU)), Add(Reg(0, 19, 11, 3, 0)), Add(Reg(19, 11, 19, 0, XOR)), Add(Imm(ADDIU, 20, 20, 0xFFFF));
        Back(top);
    }
    void ByHand(uint32_t store, const Packet& p) // group by group into a store: the processor waits when it is full
    {
        Load32(8, store), Load32(9, DATA + p.at), Load32(20, p.groups);
        const size_t top = code_.size();
        Add(Imm(LQ, 9, 10, 0)), Add(Imm(SQ, 8, 10, 0)), Add(Imm(ADDIU, 9, 9, 16)), Add(Imm(ADDIU, 20, 20, 0xFFFF));
        Back(top);
    }
    void Hardware()
    {
        const auto send = [&](uint32_t channel, const Packet& p) { Put(channel + 0x10, DATA + p.at), Put(channel + 0x20, p.groups), Put(channel, 0x101); };
        switch (Up(17))
        {
        case 0: case 1: send(0x1000A000, to_chip_[Up(16)]); break;
        case 2: case 3: send(0x10009000, to_unit_[Up(16)]); break;
        case 4: Put(0x1000D010, DATA + 0x8000 + Up(64) * 16), Put(0x1000D080, Up(1024) * 16), Put(0x1000D020, 1 + Up(300)), Put(0x1000D000, 0x100); break;
        case 5: Put(0x1000D410, DATA + 0x8000 + Up(64) * 16), Put(0x1000D420, 1 + Up(300)), Put(0x1000D400, 0x100); break;
        case 6:
        {
            const uint32_t timer = 0x10000000 + Up(4) * 0x800;
            Put(timer + 0x20, 1 + Up(3000)), Put(timer, Up(100));
            Put(timer + 0x10, 0x80 | Up(3) | (Chance(60) ? 0x100 : 0) | (Chance(60) ? 0x200 : 0) | (Chance(60) ? 0x40 : 0) | (Chance(50) ? 0xC00 : 0));
            break;
        }
        case 7: Put(0x12001000, 1u << Up(4) | (Chance(30) ? 3 : 0)); break;
        case 8: Put(0x1000F000, 1u << Up(16)); break;
        case 9: Put(0x1000E010, Up(1024)); break;
        case 10: Put(0x10003010, Up(2) | (Chance(30) ? 4 : 0)); break;
        case 11: case 12: ByHand(0x10006000, to_chip_[Up(16)]); break;
        case 13: ByHand(0x10005000, to_unit_[Up(16)]); break;
        case 14: Put(0x12001010, Up(32) << 8); break;
        case 15: Put(0x1000F590, Chance(70) ? 0x1201 : 0x11201), Ask(), Put(0x1000F590, 0x1201); break; // the transfers held for a while
        default: Chance(30) ? Put(0x10003C10, 1u << Up(4)) : Chance(50) ? Put(0x1000A000, 0) : Put(0x1000E000, 1);
        }
    }
};
