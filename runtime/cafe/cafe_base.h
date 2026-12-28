// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// What the Wii U system code in this folder stands on. The files with the MPL notice come from Cemu
// one by one and are written against Cemu's own basic types and helpers; this header gives them those
// names on top of RecompArch's processor state (PPCContext) and scheduler (cafe_threads.h).
#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "../cpu/ppc_context.h"
#include "../cpu/ppc_espresso.h"
#include "../log.h"

using uint8 = uint8_t;
using uint16 = uint16_t;
using uint32 = uint32_t;
using uint64 = uint64_t;
using sint8 = int8_t;
using sint16 = int16_t;
using sint32 = int32_t;
using sint64 = int64_t;

// cemu_assert_debug: things that can only be wrong through a mistake of ours or a very odd game; Cemu
// checks them in its debug builds only, RecompArch in its tests (CAFE_CHECKS).
#define cemu_assert(condition) \
    do { if (!(condition)) [[unlikely]] FATAL("Wii U system code: {} ({}:{})", #condition, __FILE__, __LINE__); } while (0)
#ifdef CAFE_CHECKS
#define cemu_assert_debug(condition) cemu_assert(condition)
#define CEMU_DEBUG_ASSERT
#else
#define cemu_assert_debug(condition) ((void)0)
#endif
#define cemu_assert_suspicious() LOG_WARN("Wii U system code: something unexpected ({}:{})", __FILE__, __LINE__)

// Cemu's log calls name a kind of message; what a game does wrong is a warning here too.
enum class LogType { Force, APIErrors, GX2, OpenGLLogging, Placeholder, TextureCache, TextureReadback, VulkanValidation, SoundAPI };
#define cemuLog_log(type, ...) LOG_WARN(__VA_ARGS__)
#define cemuLog_logDebug(type, ...) LOG_DEBUG(__VA_ARGS__)

#include "common/betype.h"
#include "common/MemPtr.h"
#include "common/CafeStaticVar.h"

constexpr uint16 _swapEndianU16(uint16 v) { return SwapEndian(v); }
constexpr uint32 _swapEndianU32(uint32 v) { return SwapEndian(v); }
constexpr uint64 _swapEndianU64(uint64 v) { return SwapEndian(v); }
inline uint32 memory_readU32(uint32 address) { return ld32n(memory_base, address); }
inline uint64 memory_readU64(uint32 address) { return espresso_ld64(memory_base, address); }
inline void memory_writeU32(uint32 address, uint32 value) { st32n(memory_base, address, value); }
inline uint32 memory_getVirtualOffsetFromPointer(const void* p) { return p ? (uint32)((const uint8*)p - memory_base) : 0; }

namespace Espresso
{
constexpr int CORE_COUNT = 3;
constexpr uint64 CORE_CLOCK = 1243125000;              // cycles per second
constexpr uint64 BUS_CLOCK = 248625000;
constexpr uint64 TIMER_CLOCK = BUS_CLOCK / 4;          // OSGetTime's ticks per second
}
#define PPC_CORE_COUNT (Espresso::CORE_COUNT)
#define ESPRESSO_TIMER_CLOCK (Espresso::TIMER_CLOCK)

namespace cafe
{
// -- the console's functions and the game's --
// Makes a function of the console's libraries known by name; the loader hands the game's imports out
// of these (g_cafeImports).
void AddExport(const char* library, const char* name, PPCFunc function);
PPCFunc FindExport(const char* library, const char* name);
bool HasLibrary(const char* library);          // whether anything of it is there
// A guest address for a function of ours, for places where the console has a code address.
uint32 MakeCallable(PPCFunc function);
// The recompiled function at a guest address, a function of ours made callable, an import's, or else the
// interpreter, which looks at espresso(cpu).target: call through CallGuest (cafe_cpu.h), which sets it.
PPCFunc FindFunction(uint32 address);
bool HasFunction(uint32 address);              // one that doesn't need the interpreter
void CallGuest(PPCContext& cpu, uint32 address);
// A call into the console's functions takes guest time too: without it a loop around one would go on for
// ever before another core's turn came (cafe_threads.cpp).
void ChargeCall(PPCContext& cpu);
// The game's thread did something others can see without the scheduler (an atomic operation that changed its word): it doesn't
// only wait (cafe_threads.cpp, CostOfWaiting)
void CountAsked();
// The opposite, under the scheduler lock: what the thread just did there concerns nobody else (a mutex nobody waits for)
void AskedNothing();
// How long a sleep of so many ticks lasts: a thread that sleeps for a moment again and again only waits (cafe_threads.cpp)
uint64 SleepLength(uint64 ticks);
// The game's code as it was loaded: its function table and its imports (cafe_tables.cpp's tables)
void SetCode(const PPCFuncMapping* functions, uint32 functionCount, const CafeImport* names, PPCFunc* imports, uint32 importCount);

// -- memory for the console's own data (thread stacks, queues) --
constexpr uint32 kSystemArea = 0x0E000000, kSystemAreaEnd = 0x0FC00000;
uint32 AllocSystem(uint32 size, uint32 alignment);
void ResetSystem();

// the small data areas' addresses the game was linked with (r13, r2)
extern uint32 g_sda1Base, g_sda2Base;
}

namespace coreinit
{
extern COSStaticData g_coreinitStaticData;
int32_t OSGetCoreId();
}

#include "cafe_threads.h"
#include "common/OSUtil.h"
