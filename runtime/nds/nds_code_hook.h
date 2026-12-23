// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// nds_code_hook.h: the one place where melonDS's processor loop (melonds/ARM.cpp) and its memory
// (melonds/ARMJIT.h, NDS.cpp) meet code that was compiled ahead of time (nds_code.h).
#include <cstdint>

namespace melonDS { class ARM; }

struct NdsCodeHook
{
    enum Region { kNone = -1, kItcm, kMain, kShared, kWram7, kRegions };

    // Runs compiled code from where the processor stands. True: at least one instruction ran, and
    // the processor is as the interpreter would have left it, with the last one's time in Cycles.
    // False: nothing happened; the next instruction is the interpreter's.
    virtual bool Run(melonDS::ARM& cpu) = 0;
    // Something wrote to 16 bytes that compiled code was made from
    virtual void Written(Region region, uint32_t offset) = 0;
    // A write to the memory both processors share, by processor 0 (ARM9) or 1 (ARM7)
    virtual void WrittenShared(uint32_t num, uint32_t address) = 0;
    // The memory both processors share is about to be dealt out differently
    virtual void Remapped() = 0;
    virtual void Reset() = 0;

    // One byte for every 16 bytes of memory: not 0 where compiled code comes from
    uint8_t* marks[kRegions] = {};
    // The console's NDS::MainRAMMask, read at each write: NDS::Reset() sets it only after the hook exists
    const uint32_t* mainMask = nullptr;
    void Check(Region region, uint32_t offset)
    {
        if (marks[region][offset / 16]) Written(region, offset);
    }

protected:
    ~NdsCodeHook() = default;
};
