// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The Nintendo 3DS's processor as a game sees it: an ARM11 MPCore in user mode (ARMv6K, with the
// VFPv2 floating-point unit). No banked registers and no processor modes: a 3DS game never leaves
// user mode, and what the system does for it is done by the runtime's own code.
#include <cstdint>

namespace n3ds
{
// The FPSCR a thread starts with on the 3DS: default NaNs, denormals flushed to zero and, unlike a
// PC's usual setting, ROUND TOWARDS ZERO. Azahar: src/core/hle/kernel/thread.cpp, 47578f8.
constexpr uint32_t kThreadStartFpscr = 0x03C00010;

struct Arm11State
{
    uint32_t r[16] = {};   // r15: the address of the instruction being run + 8 (ARM) or + 4 (Thumb)

    // The CPSR's parts, each on its own (compiled code sets them one by one): 0 or 1
    uint8_t n = 0, z = 0, c = 0, v = 0;
    uint8_t q = 0;    // sticky: something saturated
    uint8_t ge = 0;   // four bits, one per byte lane: set by the parallel adds, read by SEL

    // VFP registers. s0-s31; the double dN is the pair s(2N) (low word), s(2N+1) (high word)
    uint32_t s[32] = {};
    uint32_t fpscr = kThreadStartFpscr;

    uint32_t threadLocal = 0;       // CP15 c13,c0,3: the thread's local storage (read only)
    uint32_t threadLocalUser = 0;   // CP15 c13,c0,2: a word the program may use as it likes

    // LDREX's reservation. The scheduler clears it (CancelExclusive) whenever another guest thread
    // or core gets the host, so between LDREX and a STREX that succeeds nobody else ran: guest
    // cores take turns on one host thread, which makes that all there is to an atomic update.
    bool exclusive = false;
    uint32_t exclusiveAddress = 0;
    uint32_t exclusiveBytes = 0;
    void CancelExclusive() { exclusive = false; }

    uint64_t D(int d) const { return (uint64_t)s[2 * d + 1] << 32 | s[2 * d]; }
    void SetD(int d, uint64_t value)
    {
        s[2 * d] = (uint32_t)value;
        s[2 * d + 1] = (uint32_t)(value >> 32);
    }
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
