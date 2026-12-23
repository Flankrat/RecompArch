// Copyright 2026 Flankrat
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The small parts of Dolphin's framework that its AX microcode HLE (ported in ax_structs.h,
// ax_ucode.h, ax_voice.h, ax_gc.cpp and ax.cpp) expects, mapped onto RecompArch's DSP and guest
// memory. Like ios/usb/usb_compat.h, this keeps the ported files close to Dolphin's text, so
// later Dolphin fixes can be carried over.
//
// The stand-ins sit in an inline namespace, ax_hle, inside Dolphin's namespace names (Common,
// Memory). The ported code still writes Common::swap16 and Memory::MemoryManager, but the
// classes and functions here are Common::ax_hle::swap16 and Memory::ax_hle::MemoryManager to
// the compiler and linker. ios/usb/usb_compat.h has its own Common::swap16/swap32 and
// Memory::MemoryManager with other bodies; without the inline namespace the program would hold
// two different definitions of one class (undefined behaviour: the linker may keep either
// one's inline functions for both). One shared header would tie the AX port to the USB port's
// larger framework, so each keeps its own. (A file may include only one of the two headers:
// in a file with both, the unqualified names would be ambiguous.)
#pragma once
#include "../hw/dsp.h"
#include "../hw/hw.h"
#include "../kernel/memory.h"
#include "../log.h"

// Dolphin's integer names (u8 ... s64), the same header its DSP core uses here
#include "dsp_lle/Common/CommonTypes.h"
#include "dsp_lle/Common/MathUtil.h"

#include <cstddef>
#include <cstring>
#include <type_traits>

// Dolphin's log macros (Common/Logging/Log.h). The first argument is Dolphin's log category,
// not used here. Info lines are kept (they are rare: one per ucode start).
#define ERROR_LOG_FMT(t, ...) LOG_ERROR("AX: " __VA_ARGS__)
#define WARN_LOG_FMT(t, ...) LOG_WARN("AX: " __VA_ARGS__)
#define INFO_LOG_FMT(t, ...) LOG_INFO("AX: " __VA_ARGS__)
#define DEBUG_LOG_FMT(t, ...) ((void)0)

// Dolphin's analytics (which games use the parts of AX that are not emulated): not collected
#define AX_REPORT_GAME_QUIRK(q) ((void)0)

namespace Common
{
inline namespace ax_hle
{
// Common/Swap.h: byte swaps between the guest's big-endian data and the host
inline u16 swap16(u16 v) { return (u16)((v >> 8) | (v << 8)); }
inline u32 swap32(u32 v)
{
    return (v >> 24) | ((v >> 8) & 0xFF00) | ((v << 8) & 0xFF0000) | (v << 24);
}
inline u32 swap32(int v) { return swap32((u32)v); }
inline u16 swap16(s16 v) { return swap16((u16)v); }
inline u16 swap16(int v) { return swap16((u16)v); }
}   // namespace ax_hle
}   // namespace Common

namespace Memory
{
inline namespace ax_hle
{
// Dolphin's MemoryManager, for the calls AX makes: copies between guest memory (by physical
// address, as the DSP sees it) and the host, with or without swapping each element.
class MemoryManager
{
public:
    // pointer to guest memory at a physical address (Dolphin checks the range; RecompArch's
    // guest memory is one reserved block, so any physical address can be formed)
    u8* GetPointerForRange(u32 address, size_t /*size*/) const { return PhysPtr(address); }

    void CopyToEmu(u32 address, const void* data, size_t size) const
    {
        std::memcpy(PhysPtr(address), data, size);
    }

    // big-endian guest values of type T, size in bytes
    template <typename T>
    void CopyFromEmuSwapped(T* data, u32 address, size_t size) const
    {
        static_assert(sizeof(T) == 2 || sizeof(T) == 4);
        const u8* src = PhysPtr(address);
        for (size_t i = 0; i < size / sizeof(T); i++)
        {
            std::make_unsigned_t<T> v;
            std::memcpy(&v, src + i * sizeof(T), sizeof(T));
            if constexpr (sizeof(T) == 2) data[i] = (T)Common::swap16(v);
            else data[i] = (T)Common::swap32(v);
        }
    }

    template <typename T>
    void CopyToEmuSwapped(u32 address, const T* data, size_t size) const
    {
        u8* dst = PhysPtr(address);
        for (size_t i = 0; i < size / sizeof(T); i++)
        {
            auto v = (std::make_unsigned_t<T>)data[i];
            if constexpr (sizeof(T) == 2) v = Common::swap16(v);
            else v = Common::swap32(v);
            std::memcpy(dst + i * sizeof(T), &v, sizeof(T));
        }
    }
};

inline MemoryManager& GetMemory()
{
    static MemoryManager s_memory;
    return s_memory;
}
}   // namespace ax_hle
}   // namespace Memory

namespace DSP::HLE
{
// Mails the microcode sends to the CPU (Dolphin's UCodes.h)
constexpr u32 DSP_SYNC = 0xDCD10004;

// Dolphin's MailHandler, for the one mail AX sends itself (the Wii version's DSP_SYNC after its
// output). RecompArch's DSP (hw/dsp.cpp) keeps the mailbox. In a frame that ends without the
// task manager (hw/dsp.cpp's direct AX frame) the game's answer to that mail is empty, so it
// is not sent.
class MailHandler
{
public:
    void PushMail(u32 mail, bool interrupt = false, int cycles_into_future = 0)
    {
        if (!DSP_InDirectAxFrame()) DSP_PushMail(mail, interrupt, (uint64_t)cycles_into_future);
    }
};

// Where AX reads its samples: the DSP's ARAM on a GameCube (filled by ARAM DMA, hw/dsp.cpp),
// at the address masked to ARAM's size, as Dolphin's DSP::ReadARAM. A Wii has no ARAM: the
// address is a physical one in main memory, read through PhysPtr (as the old code did). Unlike
// Dolphin's ReadARAM in Wii mode, it does not apply Dolphin's MEM1 RAM mask or pick MEM2 by
// bit 0x10000000 itself; PhysPtr's own mapping covers both for valid addresses.
inline u8 ReadARAM(u32 address)
{
    if (g_isGameCube) return DSP_ARAM()[address & (kAramSize - 1)];
    return *PhysPtr(address);
}
// The same memory for the accelerator's 8-byte sample blocks (address a multiple of 8)
inline const u8* SamplePointer(u32 address)
{
    if (g_isGameCube) return &DSP_ARAM()[address & (kAramSize - 1)];
    return PhysPtr(address);
}
// The accelerator's write path (Dolphin's DSPManager::WriteARAM). The AX HLE never calls it (only
// the accelerator's raw writes do, which AX doesn't use). On a Wii it writes main memory, where
// Dolphin always writes its ARAM buffer (MEM2 in Wii mode).
inline void WriteARAM(u8 value, u32 address)
{
    if (g_isGameCube) DSP_ARAM()[address & (kAramSize - 1)] = value;
    else *PhysPtr(address) = value;
}
}   // namespace DSP::HLE
