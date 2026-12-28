// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// What Cemu's graphics files expect to be there without an #include of theirs (its Common/precompiled.h),
// on top of cafe_base.h. Included before each of them by the build. Everything in this folder is written for
// RecompArch: it answers the names those files use, under the paths they use.
#include <cassert>
#include <bit>
#include <bitset>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <format>
#include <fstream>
#include <future>
#include <list>
#include <optional>
#include <queue>
#include <ranges>
#include <set>
#include <shared_mutex>
#include <span>
#include <sstream>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <variant>
#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#define ENABLE_VULKAN
#if defined(__x86_64__)
#include <immintrin.h>
#endif

#include "../cafe_legacy.h"
#include "../cafe_loader.h"
#include "../common/PPCCallback.h"
#include "../cafe_life.h"
#include "../coreinit/coreinit_Scheduler.h"
#include "../coreinit/coreinit_Thread.h"
#include "../coreinit/coreinit_Time.h"

namespace fs = std::filesystem;
#ifdef _WIN32
using ssize_t = ptrdiff_t;
#endif

// -- the PC's system, as boost names it --
#ifdef _WIN32
#define BOOST_OS_WINDOWS 1
#else
#define BOOST_OS_WINDOWS 0
#endif
#define BOOST_OS_LINUX (!BOOST_OS_WINDOWS)
#define BOOST_OS_UNIX BOOST_OS_LINUX
#define BOOST_OS_MACOS 0
#define BOOST_OS_BSD 0

// -- text --
// (an enumeration is written as its number)
template <class E> requires std::is_enum_v<E>
struct std::formatter<E> : std::formatter<std::underlying_type_t<E>>
{
    auto format(E value, auto& context) const { return std::formatter<std::underlying_type_t<E>>::format((std::underlying_type_t<E>)value, context); }
};
// (a big-endian number as its value)
template <class T>
struct std::formatter<betype<T>> : std::formatter<T>
{
    auto format(const betype<T>& value, auto& context) const { return std::formatter<T>::format(value.value(), context); }
};
namespace fmt
{
using std::format;
using std::format_to;
using std::format_to_n;
using std::make_format_args;
using std::vformat;
}
inline std::string _pathToUtf8(const fs::path& path)
{
    const std::u8string text = path.generic_u8string();
    return { text.begin(), text.end() };
}
inline fs::path _utf8ToPath(std::string_view text) { return fs::path(std::u8string(text.begin(), text.end())); }
template <class T> std::string _tr(T&& text) { return std::string(text); }

// -- small things --
using uint64le = uint64;
template <class T> auto reverse_itr(T& list) { return std::views::reverse(list); }
namespace glm
{
struct vec2
{
    float x, y;
    constexpr vec2(float a, float b) : x(a), y(b) {}
    constexpr vec2 operator/(float by) const { return { x / by, y / by }; }
};
}
#undef ENABLE_BITMASK_OPERATORS
#define ENABLE_BITMASK_OPERATORS(Type) \
    constexpr Type operator|(Type a, Type b) { return (Type)((std::underlying_type_t<Type>)a | (std::underlying_type_t<Type>)b); } \
    constexpr Type operator&(Type a, Type b) { return (Type)((std::underlying_type_t<Type>)a & (std::underlying_type_t<Type>)b); } \
    constexpr Type& operator|=(Type& a, Type b) { return a = a | b; } \
    constexpr bool operator==(Type a, int b) { return (std::underlying_type_t<Type>)a == (std::underlying_type_t<Type>)b; }
inline void debugBreakpoint() {}
class SlimRWLock
{
public:
    void LockWrite() { m_lock.lock(); }
    void UnlockWrite() { m_lock.unlock(); }

private:
    std::mutex m_lock;
};
#define ppcDefineParamTypePtr(name, type, index) ppcDefineParamStructPtr(name, type, index)
#ifndef DEFINE_ENUM_FLAG_OPERATORS
#define DEFINE_ENUM_FLAG_OPERATORS(Type) \
    ENABLE_BITMASK_OPERATORS(Type) \
    constexpr Type operator~(Type a) { return (Type)~(std::underlying_type_t<Type>)a; } \
    constexpr Type operator^(Type a, Type b) { return (Type)((std::underlying_type_t<Type>)a ^ (std::underlying_type_t<Type>)b); } \
    constexpr Type& operator&=(Type& a, Type b) { return a = a & b; }
#endif
#define NOEXPORT
#define EMULATOR_NAME "RecompArch"
#define EMULATOR_VERSION_MAJOR 0
#define EMULATOR_VERSION_MINOR 0
#define EMULATOR_VERSION_PATCH 0
#define EMULATOR_VERSION_SUFFIX ""
constexpr sint32 _swapEndianS32(sint32 v) { return (sint32)_swapEndianU32((uint32)v); }
constexpr sint16 _swapEndianS16(sint16 v) { return (sint16)_swapEndianU16((uint16)v); }
#undef HAS_FLAG
template <class T> constexpr uint64 FlagNumber(T value)
{
    if constexpr (requires { value.value(); }) return (uint64)value.value();
    else return (uint64)value;
}
template <class A, class B> constexpr bool HAS_FLAG(A flags, B flag) { return (FlagNumber(flags) & FlagNumber(flag)) == FlagNumber(flag); }
template <class A, class B> constexpr bool HAS_BIT(A value, B index) { return (value & ((A)1 << index)) != 0; }
#define cemu_assert_error() cemu_assert(!"this must not happen")
// (a finished text, or a format and its values)
template <std::same_as<std::string> T> void LogText(T&& text) { LOG_WARN("{}", text); }
template <class... A> void LogText(std::format_string<A...> format, A&&... values) { LOG_WARN("{}", std::format(format, std::forward<A>(values)...)); }
#define cemuLog_logOnce(type, ...) do { static bool said = false; if (!said) { said = true; LogText(__VA_ARGS__); } } while (0)
inline void cemuLog_waitForFlush() {}
#define cemuLog_logDebugOnce(type, ...) ((void)0)
constexpr bool cemuLog_isLoggingEnabled(LogType) { return false; }
#define FORCE_INLINE inline __attribute__((always_inline))
#ifndef UNREACHABLE
#define UNREACHABLE __builtin_unreachable()
#endif
#define ASSUME(condition) __builtin_assume(condition)
#define memcpy_dwords(to, from, count) memcpy((to), (from), (count) * 4)
#define memcpy_qwords(to, from, count) memcpy((to), (from), (count) * 8)
#ifndef TRUE
#define TRUE 1
#define FALSE 0
#endif
inline int BSF(uint32 v) { return __builtin_ctz(v); }
template <class T> T GetBits(T value, uint32 index, uint32 count) { return (value >> index) & (T)((1u << count) - 1); }
template <class T> void vectorAppendUnique(std::vector<T>& list, const T& value) { if (std::ranges::find(list, value) == list.end()) list.push_back(value); }
template <class T> void vectorRemoveByValue(std::vector<T>& list, const T& value) { std::erase(list, value); }
template <class T> void vectorRemoveByIndex(std::vector<T>& list, size_t index) { list.erase(list.begin() + (ptrdiff_t)index); }
template <class T, class... Others> bool match_any_of(const T& value, const Others&... others) { return ((value == others) || ...); }
template <class T> std::atomic<T>* _rawPtrToAtomic(T* p) { return reinterpret_cast<std::atomic<T>*>(p); }
inline std::chrono::steady_clock::time_point tick_cached() { return std::chrono::steady_clock::now(); }
inline std::chrono::high_resolution_clock::time_point now_cached() { return std::chrono::high_resolution_clock::now(); }
#if defined(__aarch64__)
inline void _mm_pause() { __asm__ volatile("yield"); }
#endif
#ifndef _WIN32
using HWND = void*;
#endif

// -- memory: in RecompArch every address of the game is one of its virtual ones --
inline uint8* memory_getPointerFromPhysicalOffset(uint32 address) { return memory_base + address; }
inline uint32 memory_virtualToPhysical(uint32 address) { return address; }
inline uint32 memory_physicalToVirtual(uint32 address) { return address; }
inline uint32 PPCInterpreter_getCurrentCoreIndex() { return (uint32)coreinit::OSGetCoreId(); }
inline void SetThreadName(const char*) {}
#define MEMORY_TILINGAPERTURE_AREA_ADDR 0xE8000000u
#define MEMORY_TILINGAPERTURE_AREA_SIZE 0x02000000u
inline void memory_writeU64(uint32 address, uint64 value) { memory_writeU32(address, (uint32)(value >> 32)); memory_writeU32(address + 4, (uint32)value); }
template <class T> T memory_read(uint32 address) { T value; memcpy(&value, memory_base + address, sizeof(T)); return SwapEndian(value); }
inline uint32 coreinit_allocFromSysArea(uint32 size, uint32 alignment) { return cafe::AllocSystem(size, alignment); }

// -- the processor's state, as Cemu names it --
using PPCInterpreter_t = PPCContext;
// Cemu lengthens a thread's time share while it holds AX's voice lock (snd_core/ax_voice.cpp): RecompArch's scheduler has no
// such knob yet, so nothing (a game that misses its voice updates for it would show it).
inline void PPCCore_boostQuantum(sint32) {}
inline void PPCCore_deboostQuantum(sint32) {}
inline PPCContext* PPCInterpreter_getCurrentInstance() { return cafe::CurrentCpu(); }
inline uint32 PPCInterpreter_getCoreIndex(PPCContext*) { return (uint32)coreinit::OSGetCoreId(); }
inline uint64 PPCInterpreter_getMainCoreCycleCounter() { return cafe::CurrentCpu() ? cafe::Cycles() : 0; }   // (0: the graphics thread, for its own statistics)
#define PPCInterpreter_makeCallableExportDepr(function) cafe::MakeCallable(&cafeOldExport<function>)

// -- time on the PC in milliseconds; not Windows' own, which steps by 16 --
inline uint32 PcMilliseconds() { return (uint32)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
#undef GetTickCount
#define GetTickCount PcMilliseconds
namespace stdx { template <class T> using atomic_ref = std::atomic_ref<T>; }

// -- messages: only what goes wrong, not every call of a game --
#undef cemuLog_log
#define cemuLog_log(type, ...) do { if ((type) == LogType::Force || (type) == LogType::APIErrors) LogText(__VA_ARGS__); } while (0)
