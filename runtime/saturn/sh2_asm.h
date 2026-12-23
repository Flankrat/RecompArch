// SPDX-License-Identifier: GPL-3.0-or-later
// A very small SH-2 assembler, for the programs that stand in for the console's BIOS (bios.cpp) and the test programs
// (tools/saturn_test). One function per instruction, registers by number, the first one is where the result goes.
#pragma once
#include <cstdint>
#include <vector>

namespace saturn {

struct Asm
{
    uint16_t* words; // where the word at address `base` goes
    uint32_t base, pc;
    struct Literal { uint32_t at; uint32_t value; };
    std::vector<Literal> literals;

    Asm(uint16_t* to, uint32_t first_address, uint32_t start) : words(to), base(first_address), pc(start) {}
    uint16_t& Word(uint32_t address) { return words[(address - base) / 2]; }
    uint32_t Op(uint16_t w) { Word(pc) = w; pc += 2; return pc - 2; }
    void Long(uint32_t v) { Op(uint16_t(v >> 16)); Op(uint16_t(v)); }

    void Nop() { Op(0x0009); }
    void Set(int n, int imm) { Op(uint16_t(0xE000 | n << 8 | (imm & 0xFF))); }
    void Const(int n, uint32_t v) { literals.push_back({ Op(uint16_t(0xD000 | n << 8)), v }); } // from the pool
    void Mov(int n, int m) { Op(uint16_t(0x6003 | n << 8 | m << 4)); }
    void Load(int n, int m) { Op(uint16_t(0x6002 | n << 8 | m << 4)); }
    void LoadAt(int n, int m, int disp) { Op(uint16_t(0x5000 | n << 8 | m << 4 | disp / 4)); }
    void LoadNext(int n, int m) { Op(uint16_t(0x6006 | n << 8 | m << 4)); }     // @Rm+
    void LoadIndexed(int n, int m) { Op(uint16_t(0x000E | n << 8 | m << 4)); }  // @(R0,Rm)
    void StoreIndexed(int n, int m) { Op(uint16_t(0x0006 | n << 8 | m << 4)); } // Rm to @(R0,Rn)
    void Store(int n, int m) { Op(uint16_t(0x2002 | n << 8 | m << 4)); }        // Rm to @Rn
    void StoreW(int n, int m) { Op(uint16_t(0x2001 | n << 8 | m << 4)); }
    void StoreB(int n, int m) { Op(uint16_t(0x2000 | n << 8 | m << 4)); }
    void LoadB(int n, int m) { Op(uint16_t(0x6000 | n << 8 | m << 4)); }
    void Push(int m) { Op(uint16_t(0x2F06 | m << 4)); }
    void Pop(int n) { LoadNext(n, 15); }
    void Add(int n, int imm) { Op(uint16_t(0x7000 | n << 8 | (imm & 0xFF))); }
    void AddReg(int n, int m) { Op(uint16_t(0x300C | n << 8 | m << 4)); }
    void Or(int n, int m) { Op(uint16_t(0x200B | n << 8 | m << 4)); }
    void And(int n, int m) { Op(uint16_t(0x2009 | n << 8 | m << 4)); }
    void Test(int n, int m) { Op(uint16_t(0x2008 | n << 8 | m << 4)); }         // T = no bit in common
    void Times4(int n) { Op(uint16_t(0x4008 | n << 8)); }
    void LoadSr(int m) { Op(uint16_t(0x400E | m << 8)); }
    void LoadVbr(int m) { Op(uint16_t(0x402E | m << 8)); }
    void ReadVbr(int n) { Op(uint16_t(0x0022 | n << 8)); }
    void Jump(int n) { Op(uint16_t(0x402B | n << 8)); Nop(); }
    void Call(int n) { Op(uint16_t(0x400B | n << 8)); Nop(); }
    void Return() { Op(0x000B); Nop(); }
    void ReturnFromInterrupt() { Op(0x002B); Nop(); }
    void Bra(uint32_t to) { Op(uint16_t(0xA000 | ((int(to) - int(pc) - 4) / 2 & 0xFFF))); } // the next one still runs
    uint32_t BranchLater(bool if_true) { return Op(if_true ? 0x8900 : 0x8B00); }
    void Land(uint32_t branch) { Word(branch) |= uint16_t((int(pc) - int(branch) - 4) / 2 & 0xFF); }
    void BranchBack(bool if_true, uint32_t to) { Op(uint16_t((if_true ? 0x8900 : 0x8B00) | ((int(to) - int(pc) - 4) / 2 & 0xFF))); }
    // The constants must be within 1 KB: puts them here, with a jump over them.
    void PoolHere()
    {
        const uint32_t jump = Op(0xA000);
        Nop();
        Pool();
        Word(jump) |= uint16_t((pc - jump - 4) / 2);
    }
    // Writes the constants behind the code; call it where nothing runs into them.
    void Pool()
    {
        if (pc & 2) Nop();
        for (const Literal& l : literals)
        {
            Word(l.at) |= uint16_t((pc - ((l.at + 4) & ~3u)) / 4);
            Long(l.value);
        }
        literals.clear();
    }
};

} // namespace saturn
