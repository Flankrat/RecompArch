// Copyright 2016 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
//
// From Dolphin (https://github.com/dolphin-emu/dolphin) at commit 44f6a70, GPL-2.0-or-later:
// Source/Core/Core/IOS/Device.cpp and IOS/DeviceStub.cpp.
// RecompArch changes (see device.h):
// - an ioctlv's vectors are read only when the vector table lies in RAM and there are at most 64
//   (RecompArch's framework has checked them already); HasNumberOfValidVectors also wants each
//   vector inside RAM;
// - the hex dumps of Dump() are left out (the requests are logged in one line);
// - the stub device logs at info level (DeviceStub is RecompArch's MakeStubDevice);
// - at the end, RecompArch's own parts: EmulationKernel (replies from other threads, the NAND
//   file system) and HleDeviceFile.
#include "device.h"

#include "fs_proxy.h"
#include "../cpu/cpu.h"
#include "../kernel/scheduler.h"

#include <deque>
#include <format>
#include <map>
#include <mutex>
#include <thread>
#include <utility>

namespace IOS::HLE
{
Request::Request(Core::System& system, const u32 address_) : address(address_)
{
    auto& memory = system.GetMemory();
    command = memory.Read_U32(address);
    fd = memory.Read_U32(address + 8);
}

OpenRequest::OpenRequest(Core::System& system, const u32 address_) : Request(system, address_)
{
    auto& memory = system.GetMemory();
    path = memory.GetString(memory.Read_U32(address + 0xc), 64);
    flags = memory.Read_U32(address + 0x10);
    const EmulationKernel& ios = EmulationKernel::Get();
    uid = ios.GetUidForPPC();
    gid = ios.GetGidForPPC();
}

OpenRequest::OpenRequest(std::string p, u32 mode) : path(std::move(p)), flags(mode)
{
    command = IPC_CMD_OPEN;
    const EmulationKernel& ios = EmulationKernel::Get();
    uid = ios.GetUidForPPC();
    gid = ios.GetGidForPPC();
}

ReadWriteRequest::ReadWriteRequest(Core::System& system, const u32 address_) : Request(system, address_)
{
    auto& memory = system.GetMemory();
    buffer = memory.Read_U32(address + 0xc);
    size = memory.Read_U32(address + 0x10);
}

SeekRequest::SeekRequest(Core::System& system, const u32 address_) : Request(system, address_)
{
    auto& memory = system.GetMemory();
    offset = memory.Read_U32(address + 0xc);
    mode = static_cast<SeekMode>(memory.Read_U32(address + 0x10));
}

IOCtlRequest::IOCtlRequest(Core::System& system, const u32 address_) : Request(system, address_)
{
    auto& memory = system.GetMemory();
    request = memory.Read_U32(address + 0x0c);
    buffer_in = memory.Read_U32(address + 0x10);
    buffer_in_size = memory.Read_U32(address + 0x14);
    buffer_out = memory.Read_U32(address + 0x18);
    buffer_out_size = memory.Read_U32(address + 0x1c);
}

IOCtlVRequest::IOCtlVRequest(Core::System& system, const u32 address_) : Request(system, address_)
{
    auto& memory = system.GetMemory();
    request = memory.Read_U32(address + 0x0c);
    const u32 in_number = memory.Read_U32(address + 0x10);
    const u32 out_number = memory.Read_U32(address + 0x14);
    const u32 vectors_base = memory.Read_U32(address + 0x18);  // address to vectors

    // (RecompArch: a table outside RAM, or a count no request has, gives no vectors)
    if ((u64)in_number + out_number > 64 || !PhysRangeOk(vectors_base, 8 * (in_number + out_number)))
        return;

    u32 offset = 0;
    for (size_t i = 0; i < (in_number + out_number); ++i)
    {
        IOVector vector;
        vector.address = memory.Read_U32(vectors_base + offset);
        vector.size = memory.Read_U32(vectors_base + offset + 4);
        offset += 8;
        if (i < in_number)
            in_vectors.emplace_back(vector);
        else
            io_vectors.emplace_back(vector);
    }
}

const IOCtlVRequest::IOVector* IOCtlVRequest::GetVector(size_t index) const
{
    if (index >= in_vectors.size() + io_vectors.size())
        return nullptr;
    if (index < in_vectors.size())
        return &in_vectors[index];
    return &io_vectors[index - in_vectors.size()];
}

bool IOCtlVRequest::HasNumberOfValidVectors(const size_t in_count, const size_t io_count) const
{
    if (in_vectors.size() != in_count || io_vectors.size() != io_count)
        return false;

    // (RecompArch: a vector must also lie in RAM)
    auto IsValidVector = [](const auto& vector) {
        return vector.size == 0 || (vector.address != 0 && PhysRangeOk(vector.address, vector.size));
    };
    for (const IOVector& v : in_vectors)
        if (!IsValidVector(v)) return false;
    for (const IOVector& v : io_vectors)
        if (!IsValidVector(v)) return false;
    return true;
}

void IOCtlRequest::Log(std::string_view device_name, Common::Log::LogType type, Common::Log::LogLevel verbosity) const
{
    GENERIC_LOG_FMT(type, verbosity, "{} (fd {}) - IOCtl {:#x} (in_size={:#x}, out_size={:#x})", device_name, fd,
                    request, buffer_in_size, buffer_out_size);
}

void IOCtlRequest::Dump(Core::System&, const std::string& description, Common::Log::LogType type,
                        Common::Log::LogLevel level) const
{
    GENERIC_LOG_FMT(type, level, "IOS: {}: ioctl {:#x}, in {:08x} ({:#x} bytes), out {:08x} ({:#x} bytes)", description,
                    request, buffer_in, buffer_in_size, buffer_out, buffer_out_size);
}

void IOCtlRequest::DumpUnknown(Core::System& system, const std::string& description, Common::Log::LogType type,
                               Common::Log::LogLevel level) const
{
    Dump(system, "unknown request to " + description, type, level);
}

void IOCtlVRequest::Dump(Core::System&, std::string_view description, Common::Log::LogType type,
                         Common::Log::LogLevel level) const
{
    GENERIC_LOG_FMT(type, level, "IOS: {} (fd {}): ioctlv {:#x}, {} in and {} io vectors", description, fd, request,
                    in_vectors.size(), io_vectors.size());
}

void IOCtlVRequest::DumpUnknown(Core::System& system, const std::string& description, Common::Log::LogType type,
                                Common::Log::LogLevel level) const
{
    Dump(system, "unknown request to " + description, type, level);
}

Device::Device(Kernel& ios, std::string device_name, const DeviceType type)
    : m_ios(ios), m_name(std::move(device_name)), m_device_type(type)
{
}

void Device::DoState(PointerWrap& p)
{
    p.Do(m_name);
    p.Do(m_device_type);
    p.Do(m_is_active);
}

std::optional<IPCReply> Device::Open(const OpenRequest& request)
{
    m_is_active = true;
    return IPCReply{IPC_SUCCESS};
}

std::optional<IPCReply> Device::Close(u32 fd)
{
    m_is_active = false;
    return IPCReply{IPC_SUCCESS};
}

std::optional<IPCReply> Device::Unsupported(const Request& request)
{
    static const std::map<u32, std::string_view> names{{
        {IPC_CMD_READ, "Read"},
        {IPC_CMD_WRITE, "Write"},
        {IPC_CMD_SEEK, "Seek"},
        {IPC_CMD_IOCTL, "IOCtl"},
        {IPC_CMD_IOCTLV, "IOCtlV"},
    }};

    const auto it = names.find(request.command);
    WARN_LOG_FMT(IOS, "IOS: {} has no {} request", m_name, it != names.end() ? it->second : "such");
    return IPCReply{IPC_EINVAL};
}

Core::System& EmulationDevice::GetSystem() const
{
    return GetEmulationKernel().GetSystem();
}

std::optional<IPCReply> DeviceStub::Open(const OpenRequest& request)
{
    INFO_LOG_FMT(IOS, "IOS: {} opened (a stand-in device)", m_name);
    m_is_active = true;
    return IPCReply(IPC_SUCCESS);
}

std::optional<IPCReply> DeviceStub::IOCtl(const IOCtlRequest& request)
{
    INFO_LOG_FMT(IOS, "IOS: {} ioctl {:#x} answered with success (a stand-in device)", m_name, request.request);
    return IPCReply(IPC_SUCCESS);
}

std::optional<IPCReply> DeviceStub::IOCtlV(const IOCtlVRequest& request)
{
    INFO_LOG_FMT(IOS, "IOS: {} ioctlv {:#x} answered with success (a stand-in device)", m_name, request.request);
    return IPCReply(IPC_SUCCESS);
}

// ---------------------------------------------------------------- RecompArch's kernel

namespace
{
// Replies sent from other threads (Dolphin's FromThread::ANY / NON_CPU) go to the game's thread
// through this queue, taken by the scheduler's poll hook (IOS_SendDelayedReply is the game
// thread's). (Moved here from usb/usb_compat.cpp.)
struct QueuedReply
{
    u32 addr;
    s32 value;
    u64 delay;
};
std::mutex s_replyLock;
std::deque<QueuedReply> s_replies;
std::thread::id s_guestThread;
bool s_bound = false;

void PollReplies()
{
    std::deque<QueuedReply> q;
    {
        std::lock_guard g(s_replyLock);
        q.swap(s_replies);
    }
    for (const QueuedReply& r : q) IOS_SendDelayedReply(r.addr, r.value, r.delay);
}
}   // namespace

EmulationKernel& EmulationKernel::Get()
{
    static EmulationKernel k;
    return k;
}

void EmulationKernel::BindGuestThread()
{
    if (s_bound) return;
    s_bound = true;
    s_guestThread = std::this_thread::get_id();
    Sched_AddPollHook(PollReplies);
}

void EmulationKernel::EnqueueIPCReply(const Request& request, s32 return_value, s64 cycles_in_future,
                                      CoreTiming::FromThread)
{
    const u64 delay = cycles_in_future > 0 ? (u64)cycles_in_future : 0;
    if (!s_bound || std::this_thread::get_id() == s_guestThread)
    {
        IOS_SendDelayedReply(request.address, return_value, delay);
        return;
    }
    std::lock_guard g(s_replyLock);
    s_replies.push_back({request.address, return_value, delay});
}

u32 EmulationKernel::GetVersion() const
{
    return Read32(0x80003140) >> 16;
}

std::shared_ptr<FS::FileSystem> EmulationKernel::GetFS()
{
    return m_fs;
}

void EmulationKernel::SetFS(std::shared_ptr<FS::FileSystem> fs)
{
    m_fs_core.reset();
    m_fs = std::move(fs);
}

FSCore& EmulationKernel::GetFSCore()
{
    if (!m_fs_core)
    {
        m_fs_core = std::make_unique<FSCore>(*this);
        m_fs_generation++;
    }
    return *m_fs_core;
}

void EmulationKernel::ResetFSCore()
{
    m_fs_core.reset();
    m_fs_core = std::make_unique<FSCore>(*this);
    m_fs_generation++;
}

// ---------------------------------------------------------------- one open file of a device

IOSReply HleDeviceFile::ToReply(const std::optional<IPCReply>& r)
{
    IOSReply out;
    if (!r)
    {
        out.pending = true;   // (the device replies later: EnqueueIPCReply)
        return out;
    }
    out.value = r->return_value;
    if (r->reply_delay_ticks) out.delayTicks = r->reply_delay_ticks;
    return out;
}

IOSReply HleDeviceFile::OpenNow(const std::string& path, uint32_t mode)
{
    OpenRequest req(path, mode);
    req.fd = m_handle;
    IOSReply r = ToReply(m_dev->Open(req));
    m_opened = r;
    return r;
}

IOSReply HleDeviceFile::Open(const std::string& path, uint32_t mode)
{
    if (m_opened) return *m_opened;
    return OpenNow(path, mode);
}

IOSReply HleDeviceFile::Close()
{
    return ToReply(m_dev->Close(m_handle));
}

IOSReply HleDeviceFile::Read(uint32_t addr, uint32_t size)
{
    // (made from its fields: no ported device answers a read later, so the request block's
    // address isn't needed)
    ReadWriteRequest req;
    req.command = IPC_CMD_READ;
    req.fd = m_handle;
    req.buffer = addr;
    req.size = size;
    return ToReply(m_dev->Read(req));
}

IOSReply HleDeviceFile::Write(uint32_t addr, uint32_t size)
{
    ReadWriteRequest req;
    req.command = IPC_CMD_WRITE;
    req.fd = m_handle;
    req.buffer = addr;
    req.size = size;
    return ToReply(m_dev->Write(req));
}

IOSReply HleDeviceFile::Seek(int32_t offset, int32_t whence)
{
    SeekRequest req;
    req.command = IPC_CMD_SEEK;
    req.fd = m_handle;
    req.offset = (u32)offset;
    req.mode = (SeekMode)whence;
    return ToReply(m_dev->Seek(req));
}

IOSReply HleDeviceFile::Ioctl(const IOSRequest& r)
{
    IOCtlRequest req(Core::System::GetInstance(), r.addr);
    if (m_handle) req.fd = m_handle;   // (else the request's own fd, as Dolphin passes it)
    return ToReply(m_dev->IOCtl(req));
}

IOSReply HleDeviceFile::Ioctlv(const IOSRequest& r)
{
    IOCtlVRequest req(Core::System::GetInstance(), r.addr);
    if (m_handle) req.fd = m_handle;
    return ToReply(m_dev->IOCtlV(req));
}
}   // namespace IOS::HLE

// ---------------------------------------------------------------- ios.h: a device's defaults

IOSReply IOSDevice::Open(const std::string&, uint32_t) { return {IPC_SUCCESS}; }
IOSReply IOSDevice::Close() { return {IPC_SUCCESS}; }
IOSReply IOSDevice::Read(uint32_t, uint32_t) { return {IPC_EINVAL}; }
IOSReply IOSDevice::Write(uint32_t, uint32_t) { return {IPC_EINVAL}; }
IOSReply IOSDevice::Seek(int32_t, int32_t) { return {IPC_EINVAL}; }

IOSReply IOSDevice::Ioctl(const IOSRequest& r)
{
    LOG_WARN("IOS: ioctl {:#x} is unknown to {}; replying EINVAL. Input: {} bytes at {:08x}, output: {} bytes at {:08x}",
             r.ioctl, m_name, r.inSize, r.inAddr, r.outSize, r.outAddr);
    return {IPC_EINVAL};
}

IOSReply IOSDevice::Ioctlv(const IOSRequest& r)
{
    auto describe = [](const std::vector<IOVec>& list) {
        std::string text;
        for (size_t i = 0; i < list.size(); i++)
            text += std::format("{}{} bytes at {:08x}", i ? ", " : "", list[i].size, list[i].addr);
        return text.empty() ? std::string("none") : text;
    };
    LOG_WARN("IOS: ioctlv {:#x} is unknown to {}; replying EINVAL. Input vectors: {}; output vectors: {}", r.ioctl,
             m_name, describe(r.in), describe(r.io));
    return {IPC_EINVAL};
}

// ---------------------------------------------------------------- Core::System

Core::System& Core::System::GetInstance()
{
    static System s;
    return s;
}

u32 SystemTimers::SystemTimersManager::GetTicksPerSecond() const
{
    return (u32)TB_FREQ;
}
