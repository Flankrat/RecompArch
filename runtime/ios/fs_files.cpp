// SPDX-License-Identifier: GPL-2.0-or-later
// /dev/fs and the NAND files opened through it, as RecompArch's request framework (ios.cpp)
// makes them: each open file is an HleDeviceFile over the one FSDevice (Dolphin's proxy,
// fs_proxy.cpp), known to it by its own handle number.
#include "device.h"
#include "fs_proxy.h"

namespace IOS::HLE
{
namespace
{
// the proxy device for the current FS core (a new one after an IOS reload made a new core)
std::shared_ptr<FSDevice> FsDevice()
{
    static std::shared_ptr<FSDevice> s_dev;
    static u32 s_generation = 0;
    EmulationKernel& k = EmulationKernel::Get();
    FSCore& core = k.GetFSCore();
    if (!s_dev || s_generation != k.GetFSCoreGeneration())
    {
        s_dev = std::make_shared<FSDevice>(k, core, "/dev/fs");
        s_generation = k.GetFSCoreGeneration();
    }
    return s_dev;
}

// The proxy keys its open files by fd; the framework's own fds (0-31) are not used, so a file's
// handle number stays its own while it is open. (Above the numbers FSCore gives its own opens.)
u32 NextHandle()
{
    static u32 s_next = 0x10000000;
    if (++s_next == 0) s_next = 0x10000000;
    return s_next;
}
}   // namespace
}   // namespace IOS::HLE

std::shared_ptr<IOSDevice> MakeFSDevice()
{
    using namespace IOS::HLE;
    return std::make_shared<HleDeviceFile>(FsDevice(), "/dev/fs", NextHandle());
}

std::shared_ptr<IOSDevice> MakeNandFile(const std::string& path, uint32_t mode, int32_t* err)
{
    using namespace IOS::HLE;
    auto file = std::make_shared<HleDeviceFile>(FsDevice(), path, NextHandle());
    const IOSReply r = file->OpenNow(path, mode);
    *err = r.value < 0 ? r.value : 0;
    if (r.value < 0) return nullptr;
    return file;
}
