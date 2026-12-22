// SPDX-License-Identifier: GPL-3.0-or-later
#include "arm_functions.h"

#include <algorithm>

void ArmCode::Add(const ArmModule& module, uint32_t base)
{
    loaded.push_back({&module, base});
    if (module.number >= 0)
    {
        if (bases.size() <= (size_t)module.number) bases.resize(module.number + 1);
        bases[module.number] = base;
    }
    Rebuild();
}

void ArmCode::Remove(const ArmModule& module)
{
    loaded.erase(std::remove_if(loaded.begin(), loaded.end(), [&](const Loaded& l) { return l.module == &module; }), loaded.end());
    Rebuild();
}

void ArmCode::Rebuild()
{
    size_t count = 0;
    for (const Loaded& l : loaded) count += l.module->count;
    uint32_t bits = 4;
    while ((size_t)1 << bits < 2 * count) bits++;
    shift = 32 - bits;
    slots.assign((size_t)1 << bits, Slot{});
    for (const Loaded& l : loaded)
        for (size_t i = 0; i < l.module->count; i++)
        {
            const ArmEntry& e = l.module->entries[i];
            const uint32_t address = e.address + l.base;
            uint32_t k = (address * 0x9E3779B1u) >> shift;
            while (slots[k].address && slots[k].address != address) k = (k + 1) & (uint32_t)(slots.size() - 1);
            // (a function's own top before the inside of another one)
            if (!slots[k].address || !e.at) slots[k] = {address, e.at, e.function};
        }
}

bool arm_run(ArmCtx* c, uint32_t stop)
{
    for (;;)
    {
        const uint32_t to = c->r[15];
        if (to == stop) return true;
        const ArmCode::Slot* s = c->code->Find(to);
        if (!s) return false;
        s->function(c, s->at);
    }
}
