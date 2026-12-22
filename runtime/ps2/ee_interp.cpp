// SPDX-License-Identifier: GPL-3.0-or-later
#include "ee_interp.h"

#include <type_traits>

namespace ee
{
namespace
{
// Every instruction's function behind one shape. What it returns depends on its kind: taken or not
// for a branch, the address for a jump through a register, nothing (0) for the rest.
using Fn = uint32_t (*)(State&, uint32_t);
template <auto F> uint32_t Call(State& s, uint32_t i)
{
    if constexpr (std::is_void_v<decltype(F(s, i))>)
        return F(s, i), 0;
    else
        return (uint32_t)F(s, i);
}
void op_j(State&, uint32_t) {} // the target is all there is to them
void op_jal(State&, uint32_t) {}

struct Entry
{
    OpInfo info;
    Fn fn;
    bool links; // jal, jalr, bltzal...: writes the return address
};
constexpr bool Links(uint32_t value, Flow flow)
{
    return value >> 26 == 3 || (flow == Flow::JUMPREG && (value & 63) == 9) ||
           (value >> 26 == 1 && (value >> 20 & 1) && flow != Flow::PLAIN);
}
constexpr Entry kOps[] = {
#define EE_OP(name, mask, value, flow) {{#name, mask, value, Flow::flow}, Call<op_##name>, Links(value, Flow::flow)},
#include "ee_isa.inc"
#undef EE_OP
};
constexpr int kCount = sizeof(kOps) / sizeof(kOps[0]);

// The table's rows, sorted by main opcode.
struct Index
{
    uint16_t row[kCount];
    uint16_t first[65];
    constexpr Index() : row{}, first{}
    {
        int n = 0;
        for (uint32_t op = 0; op < 64; op++)
        {
            first[op] = (uint16_t)n;
            for (int k = 0; k < kCount; k++)
                if (kOps[k].info.value >> 26 == op)
                    row[n++] = (uint16_t)k;
        }
        first[64] = (uint16_t)n;
    }
};
constexpr Index kIndex;

const Entry* Find(uint32_t word)
{
    const uint32_t op = word >> 26;
    for (int n = kIndex.first[op]; n < kIndex.first[op + 1]; n++)
    {
        const Entry& e = kOps[kIndex.row[n]];
        if ((word & e.info.mask) == e.info.value)
            return &e;
    }
    return nullptr;
}

// A branch or jump at `pc` up to its delay slot: its link is made, and this is where it goes.
uint32_t Jump(State& s, const Entry& e, uint32_t word, uint32_t pc, bool& taken)
{
    const bool by_register = e.info.flow == Flow::JUMPREG;
    const uint32_t result = e.fn(s, word);
    taken = by_register || e.info.flow == Flow::JUMP || result != 0;
    if (e.links)
        Link(s, by_register ? RD(word) : 31, pc);
    return by_register ? result : taken ? BranchTarget(word, pc) : pc + 8;
}
} // namespace

const OpInfo* Decode(uint32_t word)
{
    const Entry* e = Find(word);
    return e ? &e->info : nullptr;
}

uint32_t BranchTarget(uint32_t word, uint32_t pc)
{
    const uint32_t op = word >> 26;
    if (op == 2 || op == 3)
        return ((pc + 4) & 0xF0000000) | (word & 0x03FFFFFF) << 2;
    return pc + 4 + ((uint32_t)SIMM(word) << 2);
}

uint32_t InterpretBlock(State& s)
{
    uint32_t done = 0;
    for (;;)
    {
        const uint32_t pc = s.pc, word = Load<uint32_t>(s, pc);
        const Entry* e = Find(word);
        if (!e)
        {
            s.trap(s, Trap::Unimplemented, word);
            return done;
        }
        done++;
        s.cycles++;
        s.pc = pc + 4;
        if (e->info.flow == Flow::PLAIN)
        {
            e->fn(s, word);
            if (done >= 4096) // a long straight run: let the caller look at the clock
                return done;
            continue;
        }
        if (e->info.flow == Flow::TRAP)
        {
            e->fn(s, word); // may have changed s.pc
            return done;
        }
        // The condition or address first, then the link, then the delay slot, then the jump.
        bool taken;
        uint32_t next = Jump(s, *e, word, pc, taken);
        if (!taken && e->info.flow == Flow::LIKELY)
        {
            s.pc = pc + 8;
            return done;
        }
        const uint32_t slot = Load<uint32_t>(s, pc + 4);
        const Entry* d = Find(slot);
        if (d && d->info.flow != Flow::PLAIN && d->info.flow != Flow::TRAP)
        {
            // Another branch in the delay slot. After a branch that isn't taken it is an ordinary one.
            // After a taken one the manual forbids it; the console then follows the second branch
            // (ps2autotests cpu/ee/branchdelay; its floating-point twin differs in one case of two).
            if (!taken)
            {
                s.pc = pc + 4;
                return done;
            }
            bool second;
            const uint32_t to = Jump(s, *d, slot, pc + 4, second);
            done++;
            s.cycles++;
            if (second)
            {
                next = to;
                const uint32_t after = Load<uint32_t>(s, pc + 8);
                if (const Entry* a = Find(after); a && a->info.flow == Flow::PLAIN)
                    a->fn(s, after);
            }
            s.pc = next;
            return done;
        }
        if (!d)
        {
            s.trap(s, Trap::Unimplemented, slot);
            return done;
        }
        s.pc = next; // where a trap in the slot goes on
        done++;
        s.cycles++; // (before it runs, as everywhere: it may read the clock)
        d->fn(s, slot);
        return done;
    }
}
} // namespace ee
