// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
//
// From Dolphin (https://github.com/dolphin-emu/dolphin) at commit 44f6a70, GPL-2.0-or-later:
// Source/Core/Core/IOS/Device.h (requests, return codes, the device base class),
// IOS/DeviceStub.h, and from IOS/IOS.h the reply type (IPCReply, Ticks, MakeIPCReply), the IPC
// command numbers and IPC_OVERHEAD_TICKS.
// RecompArch changes:
// - built on the shared framework stand-ins of dolphin_compat.h (guest memory, logging);
// - IPCReply's one-argument form keeps the delay unset (0), and HleDeviceFile turns that into
//   RecompArch's default reply delay (ios.h IOSReply), as the USB port always did; Dolphin's
//   default is 4000 timebase ticks;
// - the requests can also be made from their fields (HleDeviceFile builds the read, write and
//   seek requests itself), and an ioctlv's vector table is only read when it lies in RAM;
// - EmulationKernel is RecompArch's: one per program, not the full IOS kernel of IOS.h. It
//   keeps what the ports ask of a kernel (replies, the IOS version, the NAND file system, the
//   PPC's uid and gid);
// - HleDeviceFile (RecompArch's) is one open file of a Dolphin-style device, as RecompArch's
//   request framework (ios.h IOSDevice) sees it;
// - save states are left out (PointerWrap does nothing).
#pragma once

#include "dolphin_compat.h"
#include "ios.h"
#include "version_info.h"

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace IOS::HLE
{
namespace FS
{
class FileSystem;
}
class FSCore;

enum ReturnCode : s32
{
    IPC_SUCCESS = 0,         // Success
    IPC_EACCES = -1,         // Permission denied
    IPC_EEXIST = -2,         // File exists
    IPC_STALL = -3,          // Fail stall
    IPC_EINVAL = -4,         // Invalid argument or fd
    IPC_EMAX = -5,           // Too many file descriptors open
    IPC_ENOENT = -6,         // File not found
    IPC_EQUEUEFULL = -8,     // Queue full
    IPC_UNKNOWN = -9,        // Unknown
    IPC_EIO = -12,           // ECC error
    IPC_ENOMEM = -22,        // Alloc failed during request
    FS_EINVAL = -101,        // Invalid path
    FS_EACCESS = -102,       // Permission denied
    FS_ECORRUPT = -103,      // Corrupted NAND
    FS_EEXIST = -105,        // File exists
    FS_ENOENT = -106,        // No such file or directory
    FS_ENFILE = -107,        // Too many fds open
    FS_EFBIG = -108,         // Max block count reached?
    FS_EFDEXHAUSTED = -109,  // Too many fds open
    FS_ENAMELEN = -110,      // Pathname is too long
    FS_EFDOPEN = -111,       // FD is already open
    FS_EIO = -114,           // ECC error
    FS_ENOTEMPTY = -115,     // Directory not empty
    FS_EDIRDEPTH = -116,     // Max directory depth exceeded
    FS_EBUSY = -118,         // Resource busy
    ES_SHORT_READ = -1009,   // Short read
    ES_EIO = -1010,          // Write failure
    ES_INVALID_SIGNATURE_TYPE = -1012,
    ES_FD_EXHAUSTED = -1016,  // Max of 3 ES handles exceeded
    ES_EINVAL = -1017,        // Invalid argument
    ES_DEVICE_ID_MISMATCH = -1020,
    ES_HASH_MISMATCH = -1022,  // Decrypted content hash doesn't match with the hash from the TMD
    ES_ENOMEM = -1024,         // Alloc failed during request
    ES_EACCES = -1026,         // Incorrect access rights (according to TMD)
    ES_UNKNOWN_ISSUER = -1027,
    ES_NO_TICKET = -1028,
    ES_INVALID_TICKET = -1029,
    IOSC_EACCES = -2000,
    IOSC_EEXIST = -2001,
    IOSC_EINVAL = -2002,
    IOSC_EMAX = -2003,
    IOSC_ENOENT = -2004,
    IOSC_INVALID_OBJTYPE = -2005,
    IOSC_INVALID_RNG = -2006,
    IOSC_INVALID_FLAG = -2007,
    IOSC_INVALID_FORMAT = -2008,
    IOSC_INVALID_VERSION = -2009,
    IOSC_INVALID_SIGNER = -2010,
    IOSC_FAIL_CHECKVALUE = -2011,
    IOSC_FAIL_INTERNAL = -2012,
    IOSC_FAIL_ALLOC = -2013,
    IOSC_INVALID_SIZE = -2014,
    IOSC_INVALID_ADDR = -2015,
    IOSC_INVALID_ALIGN = -2016,
    USB_ECANCELED = -7022,  // USB OH0 insertion hook cancelled
};

// ---- from IOS.h
struct IPCReply
{
    // (RecompArch: no delay given = the framework's default, see the note at the top)
    IPCReply(s32 return_value_, u64 reply_delay_ticks_ = 0)
        : return_value(return_value_), reply_delay_ticks(reply_delay_ticks_)
    {
    }

    s32 return_value;
    u64 reply_delay_ticks;
};

constexpr SystemTimers::TimeBaseTick IPC_OVERHEAD_TICKS = 2700_tbticks;

// Used to make it more convenient for functions to return timing information
// without having to explicitly keep track of ticks in callers.
class Ticks
{
public:
    Ticks(u64* ticks = nullptr) : m_ticks(ticks) {}

    void Add(u64 ticks)
    {
        if (m_ticks != nullptr)
            *m_ticks += ticks;
    }

private:
    u64* m_ticks = nullptr;
};

template <typename ResultProducer>
IPCReply MakeIPCReply(u64 ticks, const ResultProducer& fn)
{
    const s32 result_value = fn(Ticks{&ticks});
    return IPCReply{result_value, ticks};
}

template <typename ResultProducer>
IPCReply MakeIPCReply(const ResultProducer& fn)
{
    return MakeIPCReply(0, fn);
}

enum IPCCommandType : u32
{
    IPC_CMD_OPEN = 1,
    IPC_CMD_CLOSE = 2,
    IPC_CMD_READ = 3,
    IPC_CMD_WRITE = 4,
    IPC_CMD_SEEK = 5,
    IPC_CMD_IOCTL = 6,
    IPC_CMD_IOCTLV = 7,
    // This is used for replies to commands.
    IPC_REPLY = 8,
};

// ---- from Device.h
struct Request
{
    u32 address = 0;
    u32 command = IPC_CMD_OPEN;
    u32 fd = 0;
    Request() = default;
    Request(Core::System& system, u32 address);
    virtual ~Request() = default;
};

enum OpenMode : s32
{
    IOS_OPEN_NONE = 0,
    IOS_OPEN_READ = 1,
    IOS_OPEN_WRITE = 2,
    IOS_OPEN_RW = (IOS_OPEN_READ | IOS_OPEN_WRITE)
};

struct OpenRequest final : Request
{
    std::string path;
    u32 flags = IOS_OPEN_READ;
    // The UID and GID are not part of the IPC request sent from the PPC to the Starlet,
    // but they are set after they reach IOS and are dispatched to the appropriate module.
    u32 uid = 0;
    u16 gid = 0;
    OpenRequest(Core::System& system, u32 address);
    // (RecompArch: made from the path and mode the framework already read)
    explicit OpenRequest(std::string p, u32 mode = 0);
};

struct ReadWriteRequest final : Request
{
    u32 buffer = 0;
    u32 size = 0;
    ReadWriteRequest() = default;
    ReadWriteRequest(Core::System& system, u32 address);
};

enum SeekMode : s32
{
    IOS_SEEK_SET = 0,
    IOS_SEEK_CUR = 1,
    IOS_SEEK_END = 2,
};

struct SeekRequest final : Request
{
    u32 offset = 0;
    SeekMode mode = IOS_SEEK_SET;
    SeekRequest() = default;
    SeekRequest(Core::System& system, u32 address);
};

struct IOCtlRequest final : Request
{
    u32 request = 0;
    u32 buffer_in = 0;
    u32 buffer_in_size = 0;
    // Contrary to the name, the output buffer can also be used for input.
    u32 buffer_out = 0;
    u32 buffer_out_size = 0;
    IOCtlRequest(Core::System& system, u32 address);
    void Log(std::string_view description, Common::Log::LogType type = Common::Log::LogType::IOS,
             Common::Log::LogLevel level = Common::Log::LogLevel::LINFO) const;
    void Dump(Core::System& system, const std::string& description,
              Common::Log::LogType type = Common::Log::LogType::IOS,
              Common::Log::LogLevel level = Common::Log::LogLevel::LINFO) const;
    void DumpUnknown(Core::System& system, const std::string& description,
                     Common::Log::LogType type = Common::Log::LogType::IOS,
                     Common::Log::LogLevel level = Common::Log::LogLevel::LERROR) const;
};

struct IOCtlVRequest final : Request
{
    struct IOVector
    {
        u32 address = 0;
        u32 size = 0;
    };
    u32 request = 0;
    // In vectors are *mostly* used for input buffers. Sometimes they are also used as
    // output buffers (notably in the network code).
    // IO vectors are *mostly* used for output buffers. However, as indicated in the name,
    // they're also used as input buffers.
    // So both of them are technically IO vectors. But we're keeping them separated because
    // merging them into a single std::vector would make using the first out vector more complicated.
    std::vector<IOVector> in_vectors;
    std::vector<IOVector> io_vectors;

    /// Returns the specified vector or nullptr if the index is out of bounds.
    const IOVector* GetVector(size_t index) const;

    IOCtlVRequest(Core::System& system, u32 address);
    bool HasNumberOfValidVectors(size_t in_count, size_t io_count) const;
    void Dump(Core::System& system, std::string_view description,
              Common::Log::LogType type = Common::Log::LogType::IOS,
              Common::Log::LogLevel level = Common::Log::LogLevel::LINFO) const;
    void DumpUnknown(Core::System& system, const std::string& description,
                     Common::Log::LogType type = Common::Log::LogType::IOS,
                     Common::Log::LogLevel level = Common::Log::LogLevel::LERROR) const;
};

class EmulationKernel;
using Kernel = EmulationKernel;

class Device
{
public:
    enum class DeviceType : u32
    {
        Static,  // Devices which appear in s_device_map.
        OH0,     // OH0 child devices which are created dynamically.
    };

    Device(Kernel& ios, std::string device_name, DeviceType type = DeviceType::Static);

    virtual ~Device() = default;
    virtual void DoState(PointerWrap& p);

    const std::string& GetDeviceName() const { return m_name; }
    // Replies to Open and Close requests are sent by the IPC request handler (HandleCommand),
    // not by the devices themselves.
    virtual std::optional<IPCReply> Open(const OpenRequest& request);
    virtual std::optional<IPCReply> Close(u32 fd);
    virtual std::optional<IPCReply> Seek(const SeekRequest& seek) { return Unsupported(seek); }
    virtual std::optional<IPCReply> Read(const ReadWriteRequest& read) { return Unsupported(read); }
    virtual std::optional<IPCReply> Write(const ReadWriteRequest& write) { return Unsupported(write); }
    virtual std::optional<IPCReply> IOCtl(const IOCtlRequest& ioctl) { return Unsupported(ioctl); }
    virtual std::optional<IPCReply> IOCtlV(const IOCtlVRequest& ioctlv) { return Unsupported(ioctlv); }
    virtual void Update() {}
    virtual void UpdateWantDeterminism(bool new_want_determinism) {}
    virtual DeviceType GetDeviceType() const { return m_device_type; }
    virtual bool IsOpened() const { return m_is_active; }

protected:
    Kernel& m_ios;

    std::string m_name;
    // STATE_TO_SAVE
    DeviceType m_device_type;
    bool m_is_active = false;

private:
    std::optional<IPCReply> Unsupported(const Request& request);
};

// Helper class for Devices that we know are only ever instantiated under an EmulationKernel.
class EmulationDevice : public Device
{
public:
    EmulationDevice(EmulationKernel& ios, const std::string& device_name, DeviceType type = DeviceType::Static)
        : Device(ios, device_name, type)
    {
    }

    EmulationKernel& GetEmulationKernel() const { return m_ios; }

    Core::System& GetSystem() const;
};

// ---- from DeviceStub.h
class DeviceStub final : public Device
{
public:
    // Inherit the constructor from the Device class, since we don't need to do anything special.
    using Device::Device;
    std::optional<IPCReply> Open(const OpenRequest& request) override;
    std::optional<IPCReply> IOCtl(const IOCtlRequest& request) override;
    std::optional<IPCReply> IOCtlV(const IOCtlVRequest& request) override;
};

// ---- RecompArch's kernel: what the ported devices ask of IOS
class EmulationKernel
{
public:
    static EmulationKernel& Get();
    Core::System& GetSystem() const { return Core::System::GetInstance(); }

    // A reply sent later (Dolphin's EnqueueIPCReply): writes the reply into the request block and
    // delivers it cycles_in_future timebase ticks from now. From another thread it is handed to
    // the game's thread first (RecompArch's IOS runs on the game's thread).
    void EnqueueIPCReply(const Request& request, s32 return_value, s64 cycles_in_future = 0,
                         CoreTiming::FromThread from = CoreTiming::FromThread::CPU);
    // (the thread that runs IOS: replies from any other thread are queued for it)
    void BindGuestThread();

    u32 GetVersion() const;   // the IOS the game runs (the word at 0x80003140)

    // the USB modules of this IOS (usb/usb_compat.cpp)
    std::shared_ptr<class EmulationDevice> GetDeviceByName(const std::string& name);

    // The NAND file system (made by SetFS) and its proxy's state (FSCore, made on first use and
    // again by ResetFSCore: that clears /tmp, as IOS's FS does when it starts)
    std::shared_ptr<FS::FileSystem> GetFS();
    void SetFS(std::shared_ptr<FS::FileSystem> fs);
    FSCore& GetFSCore();
    void ResetFSCore();
    // (counts the FS cores made: a holder of the old one can tell it is gone)
    u32 GetFSCoreGeneration() const { return m_fs_generation; }

    // the uid and gid of the PPC's requests (as ES sets them for the running title)
    void SetUidForPPC(u32 uid) { m_ppc_uid = uid; }
    u32 GetUidForPPC() const { return m_ppc_uid; }
    void SetGidForPPC(u16 gid) { m_ppc_gid = gid; }
    u16 GetGidForPPC() const { return m_ppc_gid; }

private:
    std::shared_ptr<FS::FileSystem> m_fs;
    std::unique_ptr<FSCore> m_fs_core;
    u32 m_fs_generation = 0;
    u32 m_ppc_uid = 0x1000;
    u16 m_ppc_gid = 0;
};

// ---- RecompArch: leaving the game (ios.cpp). The game asked to exit (ES launching another
// title, STM power off): logged with what it asked for and where from, rumble stopped, and the
// program ends. A hot reset (STM) starts the program again.
[[noreturn]] void IOS_LeaveGame(const std::string& what);
[[noreturn]] void IOS_HotReset();
// (di.cpp) /dev/di starts afresh after an IOS reload
void ResetDIDevice();
// (di.cpp) the game starts with this data partition open in /dev/di (Dolphin's Wii boot)
void BootDIWithPartition(u64 partition_offset);
// (stm.cpp) an IOS reload: /dev/stm/* start afresh and a pending event hook is dropped unanswered
void ResetSTMDevices();

// ---- RecompArch: one open file of a Dolphin-style device, as RecompArch's request framework
// (ios.h) sees it. The device itself is shared by every open file (Dolphin's devices live as long
// as IOS); `handle` is the fd the device knows this file by.
class HleDeviceFile : public IOSDevice
{
public:
    HleDeviceFile(std::shared_ptr<Device> dev, std::string name, u32 handle = 0)
        : IOSDevice(std::move(name)), m_dev(std::move(dev)), m_handle(handle)
    {
    }
    IOSReply Open(const std::string& path, uint32_t mode) override;
    IOSReply Close() override;
    IOSReply Read(uint32_t addr, uint32_t size) override;
    IOSReply Write(uint32_t addr, uint32_t size) override;
    IOSReply Seek(int32_t offset, int32_t whence) override;
    IOSReply Ioctl(const IOSRequest& r) override;
    IOSReply Ioctlv(const IOSRequest& r) override;

    // Opens it now (MakeNandFile: the open's result decides whether the file exists); the
    // framework's later Open answers with this result
    IOSReply OpenNow(const std::string& path, uint32_t mode);

    static IOSReply ToReply(const std::optional<IPCReply>& r);

private:
    std::shared_ptr<Device> m_dev;
    u32 m_handle;
    std::optional<IOSReply> m_opened;
};
}   // namespace IOS::HLE
