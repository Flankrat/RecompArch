// SPDX-License-Identifier: GPL-3.0-or-later
// The small part of Dolphin's common framework (types, logging, guest memory, timing, save
// states, results) that the code ported from Dolphin's IOS expects, made on RecompArch's
// runtime. One header for every IOS port: the request framework (device.h), /dev/fs, /dev/es,
// /dev/di, /dev/stm, SYSCONF, setting.txt and the USB modules (usb/usb_compat.h adds only what
// is theirs alone). Everything Dolphin-named is defined here once, so no two ports carry
// different bodies for the same class or inline function (a one-definition clash).
// Parts of this file were moved here from usb/usb_compat.h, which defined them first.
#pragma once

#include "../kernel/memory.h"
#include "../log.h"

#include <array>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

using u8 = uint8_t;
using u16 = uint16_t;
using u32 = uint32_t;
using u64 = uint64_t;
using s8 = int8_t;
using s16 = int16_t;
using s32 = int32_t;
using s64 = int64_t;

// ---- logging (Dolphin's *_LOG_FMT; the category is dropped, debug lines are off)
#define INFO_LOG_FMT(cat, ...) LOG_INFO(__VA_ARGS__)
#define NOTICE_LOG_FMT(cat, ...) LOG_INFO(__VA_ARGS__)
#define WARN_LOG_FMT(cat, ...) LOG_WARN(__VA_ARGS__)
#define ERROR_LOG_FMT(cat, ...) LOG_WARN(__VA_ARGS__)
#define DEBUG_LOG_FMT(cat, ...) do {} while (0)
// (a level chosen at run time: errors and warnings as warnings, the rest as info lines)
#define GENERIC_LOG_FMT(cat, level, ...)                                               \
    do                                                                                  \
    {                                                                                   \
        if ((level) <= Common::Log::LogLevel::LWARNING) LOG_WARN(__VA_ARGS__);          \
        else if ((level) <= Common::Log::LogLevel::LINFO) LOG_INFO(__VA_ARGS__);        \
    } while (0)
#define ASSERT_MSG(cat, cond, ...) do { if (!(cond)) LOG_WARN(__VA_ARGS__); } while (0)
#define ASSERT(cond) do { if (!(cond)) LOG_WARN("ASSERT failed: {}", #cond); } while (0)
#define PanicAlertFmt(...) LOG_WARN(__VA_ARGS__)
#define PanicAlertFmtT(...) LOG_WARN(__VA_ARGS__)

namespace Common
{
inline u16 swap16(u16 v) { return (u16)((v >> 8) | (v << 8)); }
inline u32 swap32(u32 v) { return ((v >> 24) & 0xFF) | ((v >> 8) & 0xFF00) | ((v << 8) & 0xFF0000) | (v << 24); }
inline u64 swap64(u64 v) { return ((u64)swap32((u32)v) << 32) | swap32((u32)(v >> 32)); }
// (Dolphin's swaps of bytes in memory: big-endian words read from a byte buffer)
inline u16 swap16(const u8* p) { return (u16)(p[0] << 8 | p[1]); }
inline u32 swap32(const u8* p) { return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3]; }
inline u64 swap64(const u8* p) { return (u64)swap32(p) << 32 | swap32(p + 4); }
// a value in big-endian byte order to host order and back (the host is little-endian)
template <typename T> T FromBigEndian(T v)
{
    if constexpr (sizeof(T) == 1) return v;
    else if constexpr (sizeof(T) == 2) return (T)swap16((u16)v);
    else if constexpr (sizeof(T) == 4) return (T)swap32((u32)v);
    else return (T)swap64((u64)v);
}
// a value kept in big-endian order inside a struct copied to or from guest memory
template <typename T> struct BigEndianValue
{
    BigEndianValue() = default;
    BigEndianValue(T v) { *this = v; }
    BigEndianValue& operator=(T v)
    {
        raw = FromBigEndian(v);
        return *this;
    }
    operator T() const { return FromBigEndian(raw); }
    T raw{};
};
template <typename T> constexpr T AlignUp(T v, size_t a) { return (T)((v + (a - 1)) & ~(T)(a - 1)); }
template <typename T> constexpr bool ExtractBit(T v, unsigned bit) { return (v >> bit) & 1; }
// a T read from (or written to) bytes that may be unaligned, in host order
template <typename T> class BitCastPtr
{
public:
    explicit BitCastPtr(const void* p) : m_p((u8*)p) {}
    operator T() const
    {
        T v;
        std::memcpy(&v, m_p, sizeof(T));
        return v;
    }
    BitCastPtr& operator=(const T& v)
    {
        std::memcpy(m_p, &v, sizeof(T));
        return *this;
    }

private:
    u8* m_p;
};
// (C++23's Common::ToUnderlying; the program is C++20 on Linux and Android)
template <typename E> constexpr std::underlying_type_t<E> ToUnderlying(E e) { return static_cast<std::underlying_type_t<E>>(e); }
inline bool IsPrintableCharacter(char c) { return c >= 0x20 && c < 0x7F; }
namespace Log
{
enum class LogType { IOS, IOS_USB, IOS_FS, IOS_ES, IOS_DI, IOS_STM, CORE };
enum class LogLevel { LERROR = 1, LWARNING, LNOTICE, LINFO, LDEBUG };
}   // namespace Log

// std::expected / std::unexpected (C++23; the program is built as C++20): a value or an error
template <typename E> struct Unexpected
{
    explicit Unexpected(E e) : value(e) {}
    E value;
};
template <typename E> Unexpected(E) -> Unexpected<E>;
template <typename T, typename E> class Expected
{
public:
    Expected(T v) : m_v(std::in_place_index<0>, std::move(v)) {}
    template <typename G> Expected(Unexpected<G> e) : m_v(std::in_place_index<1>, E(e.value)) {}
    // (a result of another value type: its value converted, or its error)
    template <typename U>
    Expected(const Expected<U, E>& o)
        : m_v(o.has_value() ? std::variant<T, E>(std::in_place_index<0>, T(o.value()))
                            : std::variant<T, E>(std::in_place_index<1>, o.error()))
    {
    }
    bool has_value() const { return m_v.index() == 0; }
    explicit operator bool() const { return has_value(); }
    T& value() { return std::get<0>(m_v); }
    const T& value() const { return std::get<0>(m_v); }
    T& operator*() { return value(); }
    const T& operator*() const { return value(); }
    T* operator->() { return &value(); }
    const T* operator->() const { return &value(); }
    E error() const { return std::get<1>(m_v); }

private:
    std::variant<T, E> m_v;
};
}   // namespace Common

// ---- guest memory by physical address (big-endian, as the console's), Dolphin's MemoryManager
namespace Memory
{
class MemoryManager
{
public:
    u8 Read_U8(u32 a) const { return PhysRangeOk(a, 1) ? *PhysPtr(a) : 0; }
    u16 Read_U16(u32 a) const { return Common::swap16(Raw<u16>(a)); }
    u32 Read_U32(u32 a) const { return Common::swap32(Raw<u32>(a)); }
    u64 Read_U64(u32 a) const { return Common::swap64(Raw<u64>(a)); }
    void Write_U8(u8 v, u32 a) { if (PhysRangeOk(a, 1)) *PhysPtr(a) = v; }
    void Write_U16(u16 v, u32 a) { RawW<u16>(a, Common::swap16(v)); }
    void Write_U32(u32 v, u32 a) { RawW<u32>(a, Common::swap32(v)); }
    void Write_U64(u64 v, u32 a) { RawW<u64>(a, Common::swap64(v)); }
    void CopyFromEmu(void* dst, u32 a, size_t n) const { if (n && PhysRangeOk(a, (u32)n)) std::memcpy(dst, PhysPtr(a), n); }
    void CopyToEmu(u32 a, const void* src, size_t n) { if (n && PhysRangeOk(a, (u32)n)) std::memcpy(PhysPtr(a), src, n); }
    void Memset(u32 a, u8 v, size_t n) { if (n && PhysRangeOk(a, (u32)n)) std::memset(PhysPtr(a), v, n); }
    u8* GetPointerForRange(u32 a, size_t n) { return n && PhysRangeOk(a, (u32)n) ? PhysPtr(a) : nullptr; }
    std::string GetString(u32 a, size_t max = 0) const
    {
        std::string s;
        for (size_t i = 0; (max == 0 || i < max) && PhysRangeOk(a + (u32)i, 1); i++)
        {
            const char c = (char)*PhysPtr(a + (u32)i);
            if (!c) break;
            s += c;
        }
        return s;
    }

private:
    template <typename T> T Raw(u32 a) const
    {
        T v{};
        if (PhysRangeOk(a, sizeof(T))) std::memcpy(&v, PhysPtr(a), sizeof(T));
        return v;
    }
    template <typename T> void RawW(u32 a, T v)
    {
        if (PhysRangeOk(a, sizeof(T))) std::memcpy(PhysPtr(a), &v, sizeof(T));
    }
};
}   // namespace Memory

// ---- time. Dolphin counts IOS delays in CPU ticks and writes them in timebase ticks
// (TimeBaseTick, "_tbticks"); RecompArch's IOS delays are timebase ticks, so the ratio is 1
namespace SystemTimers
{
// "ticks per second" is the timebase's (cpu/cpu.h TB_FREQ)
class SystemTimersManager
{
public:
    u32 GetTicksPerSecond() const;
};
struct TimeBaseTick
{
    constexpr TimeBaseTick() = default;
    constexpr explicit TimeBaseTick(u64 tb) : ticks(tb) {}
    constexpr explicit TimeBaseTick(double tb) : ticks((u64)tb) {}
    constexpr operator u64() const { return ticks; }
    u64 ticks = 0;
};
}   // namespace SystemTimers
constexpr SystemTimers::TimeBaseTick operator""_tbticks(unsigned long long v) { return SystemTimers::TimeBaseTick((u64)v); }

namespace CoreTiming
{
enum class FromThread { CPU, NON_CPU, ANY };
}

namespace IOS::HLE
{
class USBScanner;
namespace USB
{
class SkylanderPortal;
class InfinityBase;
}   // namespace USB
}   // namespace IOS::HLE

// ---- Dolphin's Core::System, as far as the IOS ports go
namespace Core
{
class System
{
public:
    static System& GetInstance();
    Memory::MemoryManager& GetMemory() { return m_memory; }
    SystemTimers::SystemTimersManager& GetSystemTimers() { return m_timers; }
    // (the USB device list, and the emulated portal / base the figures are put on: usb_host.cpp)
    IOS::HLE::USBScanner& GetUSBScanner();
    IOS::HLE::USB::SkylanderPortal& GetSkylanderPortal();
    IOS::HLE::USB::InfinityBase& GetInfinityBase();

private:
    Memory::MemoryManager m_memory;
    SystemTimers::SystemTimersManager m_timers;
};
inline bool WantsDeterminism() { return false; }
void DisplayMessage(const std::string& message, int time_ms);
}   // namespace Core

// ---- save states: RecompArch has none, so a device's DoState does nothing
class PointerWrap
{
public:
    template <typename T> void Do(T&) {}
    template <typename T> void DoArray(T*, size_t) {}
    bool IsReadMode() const { return false; }
    bool IsWriteMode() const { return false; }
    bool IsVerifyMode() const { return false; }
    void SetVerifyMode() {}
};
