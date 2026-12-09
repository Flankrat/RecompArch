// SPDX-License-Identifier: GPL-2.0-or-later
// RecompArch: Dolphin's page allocation (Common/MemoryUtil.h) for its DSP code: plain zeroed
// memory. Dolphin write-protects the DSP's instruction RAM to catch its JIT's stale code; there
// is no DSP JIT here, so protecting is a no-op.
#pragma once
#include <cstddef>
#include <cstdlib>

namespace Common
{
inline void* AllocateMemoryPages(size_t size) { return std::calloc(1, size); }
inline void FreeMemoryPages(void* ptr, size_t) { std::free(ptr); }
inline void WriteProtectMemory(void*, size_t, bool = false) {}
inline void UnWriteProtectMemory(void*, size_t, bool = false) {}
}   // namespace Common
