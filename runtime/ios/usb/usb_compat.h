// SPDX-License-Identifier: GPL-2.0-only
// The Wii's USB modules (/dev/usb/hid, /dev/usb/ven, /dev/usb/oh0) and the emulated USB devices
// (Skylanders portal, Infinity base) are Dolphin's (Core/IOS/USB, GPL-2.0-or-later), kept close
// to Dolphin's code so fixes there can be carried over. This header is the small part of
// Dolphin's IOS framework that code expects (requests, replies, guest memory, logging), made on
// RecompArch's IOS (ios/ios.h): an EmulationDevice is wrapped as an IOSDevice by UsbIosDevice.
#pragma once

#include "../ios.h"
#include "../../kernel/memory.h"
#include "../../log.h"

#include <array>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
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
#define ASSERT_MSG(cat, cond, ...) do { if (!(cond)) LOG_WARN(__VA_ARGS__); } while (0)
#define ASSERT(cond) do { if (!(cond)) LOG_WARN("ASSERT failed: {}", #cond); } while (0)
#define PanicAlertFmt(...) LOG_WARN(__VA_ARGS__)
#define PanicAlertFmtT(...) LOG_WARN(__VA_ARGS__)

namespace Common
{
inline u16 swap16(u16 v) { return (u16)((v >> 8) | (v << 8)); }
inline u32 swap32(u32 v) { return ((v >> 24) & 0xFF) | ((v >> 8) & 0xFF00) | ((v << 8) & 0xFF0000) | (v << 24); }
inline u64 swap64(u64 v) { return ((u64)swap32((u32)v) << 32) | swap32((u32)(v >> 32)); }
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
enum class LogType { IOS, IOS_USB };
enum class LogLevel { LERROR, LWARNING, LINFO, LDEBUG };
}   // namespace Log
}   // namespace Common

// ---- the settings the USB code reads (Dolphin's Config::Get of MainSettings), from config.h
namespace DolphinConfig
{
template <typename T> struct Info
{
    T (*get)(int);
    int index;
};
template <typename T> T Get(const Info<T>& i) { return i.get(i.index); }
extern const Info<std::string> MAIN_WII_SPEAK_MICROPHONE;
extern const Info<bool> MAIN_WII_SPEAK_MUTED;
extern const Info<s16> MAIN_WII_SPEAK_VOLUME_MODIFIER;
constexpr size_t EMULATED_LOGITECH_MIC_COUNT = 4;
extern const std::array<Info<std::string>, EMULATED_LOGITECH_MIC_COUNT> MAIN_LOGITECH_MIC_MICROPHONE;
extern const std::array<Info<bool>, EMULATED_LOGITECH_MIC_COUNT> MAIN_LOGITECH_MIC_MUTED;
extern const std::array<Info<s16>, EMULATED_LOGITECH_MIC_COUNT> MAIN_LOGITECH_MIC_VOLUME_MODIFIER;
extern const Info<bool> MAIN_USB_PASSTHROUGH_DISGUISE_PLAYSTATION_AS_WII;
}   // namespace DolphinConfig

namespace CoreTiming
{
enum class FromThread { CPU, NON_CPU, ANY };
}

// ---- Dolphin's Core::System, as far as the USB code goes
namespace Memory
{
// guest memory by physical address (big-endian, as the console's)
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

namespace SystemTimers
{
// Dolphin counts in CPU ticks; RecompArch's IOS delays are in timebase ticks, so "ticks per
// second" is the timebase's (cpu/cpu.h TB_FREQ)
class SystemTimersManager
{
public:
    u32 GetTicksPerSecond() const;
};
}   // namespace SystemTimers

namespace IOS::HLE
{
class USBScanner;
namespace USB
{
class SkylanderPortal;
class InfinityBase;
}   // namespace USB
}   // namespace IOS::HLE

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

// ---- files, random bytes, hashes and AES (Dolphin's File::IOFile, Common::Random, Common::MD5,
// Common::SHA1, Common::AES), for the figures' files and their encryption (usb_crypto.cpp)
namespace File
{
enum class SeekOrigin { Begin, Current, End };
class IOFile
{
public:
    IOFile() = default;
    IOFile(const std::string& path, const char* mode);
    ~IOFile();
    IOFile(IOFile&& o) noexcept : m_file(o.m_file) { o.m_file = nullptr; }
    IOFile& operator=(IOFile&& o) noexcept;
    IOFile(const IOFile&) = delete;
    IOFile& operator=(const IOFile&) = delete;
    bool IsOpen() const { return m_file != nullptr; }
    bool operator!() const { return m_file == nullptr; }
    explicit operator bool() const { return m_file != nullptr; }
    bool Close();
    bool ReadBytes(void* data, size_t n);
    bool WriteBytes(const void* data, size_t n);
    bool Seek(s64 off, SeekOrigin origin);
    bool Flush();
    u64 GetSize() const;

private:
    void* m_file = nullptr;   // (a FILE*)
};
}   // namespace File

namespace Core
{
void DisplayMessage(const std::string& message, int time_ms);
}

namespace Common
{
namespace Random
{
void Generate(void* data, size_t size);
}
void ComputeMD5(const u8* data, size_t size, u8* out);
template <typename C> void ComputeMD5(const C& data, u8* out) { ComputeMD5((const u8*)std::data(data), std::size(data), out); }
namespace SHA1
{
using Digest = std::array<u8, 20>;
Digest CalculateDigest(const u8* data, size_t size);
template <typename C> Digest CalculateDigest(const C& data) { return CalculateDigest((const u8*)std::data(data), std::size(data)); }
}   // namespace SHA1
namespace AES
{
// AES-128, CBC with a zero IV (Dolphin's CryptIvZero: one block of it is ECB)
class Context
{
public:
    Context(const u8* key, bool encrypt);
    bool CryptIvZero(const u8* src, u8* dst, size_t size) const;

private:
    u8 m_roundKeys[176];
    bool m_encrypt;
};
inline std::unique_ptr<Context> CreateContextEncrypt(const u8* key) { return std::make_unique<Context>(key, true); }
inline std::unique_ptr<Context> CreateContextDecrypt(const u8* key) { return std::make_unique<Context>(key, false); }
}   // namespace AES
}   // namespace Common

namespace IOS::HLE
{
// Dolphin's IOS return codes (Core/IOS/Device.h), as far as the USB code uses them
enum ReturnCode : s32
{
    IPC_SUCCESS = 0, IPC_EACCES = -1, IPC_EEXIST = -2, IPC_STALL = -3, IPC_EINVAL = -4, IPC_EMAX = -5, IPC_ENOENT = -6,
    IPC_EQUEUEFULL = -8, IPC_UNKNOWN = -9, IPC_EIO = -12, IPC_ENOMEM = -22, USB_ECANCELED = -7022,
};
// the IOS versions with the new USB modules (Dolphin's Feature::NewUSB: IOS57-59)
enum class Feature { NewUSB };
inline bool HasFeature(u32 version, Feature) { return version >= 57 && version <= 59; }

// ---- requests, read from the request block in guest memory as Dolphin's are
struct Request
{
    u32 address = 0;
    u32 command = 0;
    u32 fd = 0;
    Request() = default;
    Request(Core::System&, u32 addr);
    virtual ~Request() = default;
};

struct OpenRequest final : Request
{
    std::string path;
    u32 flags = 0;
    OpenRequest(Core::System& s, u32 addr);
    explicit OpenRequest(std::string p) : path(std::move(p)) {}
};

struct IOCtlRequest final : Request
{
    u32 request = 0;
    u32 buffer_in = 0, buffer_in_size = 0, buffer_out = 0, buffer_out_size = 0;
    IOCtlRequest(Core::System& s, u32 addr);
    void Log(std::string_view, Common::Log::LogType = Common::Log::LogType::IOS,
             Common::Log::LogLevel = Common::Log::LogLevel::LINFO) const {}
    void Dump(Core::System&, const std::string&, Common::Log::LogType = Common::Log::LogType::IOS,
              Common::Log::LogLevel = Common::Log::LogLevel::LINFO) const {}
    void DumpUnknown(Core::System&, const std::string& description, Common::Log::LogType = Common::Log::LogType::IOS,
                     Common::Log::LogLevel = Common::Log::LogLevel::LERROR) const;
};

struct IOCtlVRequest final : Request
{
    struct IOVector
    {
        u32 address = 0;
        u32 size = 0;
    };
    u32 request = 0;
    std::vector<IOVector> in_vectors, io_vectors;
    const IOVector* GetVector(size_t index) const;
    bool HasNumberOfValidVectors(size_t in_count, size_t io_count) const;
    IOCtlVRequest(Core::System& s, u32 addr);
    void Dump(Core::System&, std::string_view, Common::Log::LogType = Common::Log::LogType::IOS,
              Common::Log::LogLevel = Common::Log::LogLevel::LINFO) const {}
    void DumpUnknown(Core::System&, const std::string& description, Common::Log::LogType = Common::Log::LogType::IOS,
                     Common::Log::LogLevel = Common::Log::LogLevel::LERROR) const;
};

struct IPCReply
{
    IPCReply(s32 value, u64 delay = 0) : return_value(value), reply_delay_ticks(delay) {}
    s32 return_value;
    u64 reply_delay_ticks;
};

// ---- the kernel: replies sent later (from any thread)
class EmulationKernel
{
public:
    Core::System& GetSystem() { return Core::System::GetInstance(); }
    void EnqueueIPCReply(const Request& request, s32 return_value, s64 cycles_in_future = 0,
                         CoreTiming::FromThread from = CoreTiming::FromThread::CPU);
    u32 GetVersion() const;   // the IOS the game runs (0x3140)
    std::shared_ptr<class EmulationDevice> GetDeviceByName(const std::string& name);
    static EmulationKernel& Get();
};

// Dolphin's EmulationDevice: an IOS device of the emulated kernel
class EmulationDevice
{
public:
    enum class DeviceType { Static, OH0 };
    EmulationDevice(EmulationKernel& ios, std::string name, DeviceType = DeviceType::Static) : m_ios(ios), m_name(std::move(name)) {}
    virtual ~EmulationDevice() = default;
    const std::string& GetDeviceName() const { return m_name; }
    Core::System& GetSystem() const { return m_ios.GetSystem(); }
    EmulationKernel& GetEmulationKernel() const { return m_ios; }
    bool IsOpened() const { return m_is_active; }
    virtual std::optional<IPCReply> Open(const OpenRequest&)
    {
        m_is_active = true;
        return IPCReply(IPC_SUCCESS);
    }
    virtual std::optional<IPCReply> Close(u32)
    {
        m_is_active = false;
        return IPCReply(IPC_SUCCESS);
    }
    virtual std::optional<IPCReply> IOCtl(const IOCtlRequest&) { return IPCReply(IPC_EINVAL); }
    virtual std::optional<IPCReply> IOCtlV(const IOCtlVRequest&) { return IPCReply(IPC_EINVAL); }
    virtual void Update() {}
    virtual void DoState(PointerWrap&) {}

protected:
    EmulationKernel& m_ios;
    std::string m_name;
    bool m_is_active = false;
};

// (Dolphin's devices derive from IOS::HLE::Device)
using Device = EmulationDevice;

// One of these per open file of a USB device: hands RecompArch's requests to the
// (persistent) Dolphin device and its replies back
class UsbIosDevice : public IOSDevice
{
public:
    UsbIosDevice(std::shared_ptr<EmulationDevice> dev, std::string name) : IOSDevice(std::move(name)), m_dev(std::move(dev)) {}
    IOSReply Open(const std::string& path, uint32_t mode) override;
    IOSReply Close() override;
    IOSReply Ioctl(const IOSRequest& r) override;
    IOSReply Ioctlv(const IOSRequest& r) override;

private:
    static IOSReply ToReply(const std::optional<IPCReply>& r);
    std::shared_ptr<EmulationDevice> m_dev;
};

// The USB devices for a path, if it is one (nullptr: not a USB path, or not in this IOS):
// /dev/usb/hid (v4 before IOS57, v5 after), /dev/usb/ven (IOS57+), /dev/usb/oh0 and its
// /dev/usb/oh0/<vid>/<pid> devices (before IOS57)
std::shared_ptr<IOSDevice> OpenUsbDevice(const std::string& path, int32_t* err);
}   // namespace IOS::HLE
