// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The Nintendo 3DS's processor as a game sees it: an ARM11 MPCore in user mode (ARMv6K, with the
// VFPv2 floating-point unit). No banked registers and no processor modes: a 3DS game never leaves
// user mode, and what the system does for it is done by the runtime's own code.
#include <cstdint>

#include "arm/arm_state.h"

namespace n3ds
{
// The FPSCR a thread starts with on the 3DS: default NaNs, denormals flushed to zero and, unlike a
// PC's usual setting, ROUND TOWARDS ZERO. Azahar: src/core/hle/kernel/thread.cpp, 47578f8.
constexpr uint32_t kThreadStartFpscr = 0x03C00010;

class Arm11Host;

// One guest thread's processor state: what every ARM processor has (ArmCtx) and the 3DS's own. A thread
// has its own for as long as it lives, so switching threads copies nothing.
struct Arm11State : ArmCtx
{
    Arm11State() : ArmCtx{} { fpscr = kThreadStartFpscr; }

    uint32_t threadLocal = 0;       // CP15 c13,c0,3: the thread's local storage (read only)
    uint32_t threadLocalUser = 0;   // CP15 c13,c0,2: a word the program may use as it likes

    // LDREX's reservation. The scheduler clears it (CancelExclusive) whenever another guest thread
    // or core gets the host, so between LDREX and a STREX that succeeds nobody else ran: guest
    // cores take turns on one host thread, which makes that all there is to an atomic update.
    bool exclusive = false;
    uint32_t exclusiveAddress = 0;
    uint32_t exclusiveBytes = 0;
    void CancelExclusive() { exclusive = false; }

    // For compiled code (n3ds_code.h)
    uint8_t* const* readPages = nullptr;    // 2^20 host addresses, one per 4 KB of the guest's; null: ask the host
    uint8_t* const* writePages = nullptr;
    Arm11Host* host = nullptr;

    uint64_t D(int d) const { return (uint64_t)s[2 * d + 1] << 32 | s[2 * d]; }
    void SetD(int d, uint64_t value) { arm_set_double(this, (uint32_t)d, value); }
};

// Guest memory as the instructions below use it (little-endian values).
class Arm11Memory
{
public:
    virtual ~Arm11Memory() = default;
    virtual uint8_t Read8(uint32_t address) = 0;
    virtual uint16_t Read16(uint32_t address) = 0;
    virtual uint32_t Read32(uint32_t address) = 0;
    virtual void Write8(uint32_t address, uint8_t value) = 0;
    virtual void Write16(uint32_t address, uint16_t value) = 0;
    virtual void Write32(uint32_t address, uint32_t value) = 0;
};
}   // namespace n3ds
