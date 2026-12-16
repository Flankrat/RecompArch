// SPDX-License-Identifier: GPL-2.0-only
// RecompArch's IOS: the Wii's I/O processor as the game sees it through IPC. The game writes a
// request block (open, close, read, write, seek, ioctl, ioctlv) and rings the IPC doorbell
// (hw/hollywood.cpp); IOS hands the request to the device the fd belongs to and writes the
// reply back into the block. The devices are mostly Dolphin's, ported (device.h, fs_proxy.cpp,
// es.cpp, di.cpp, stm.cpp, usb/); this header is what the rest of the program uses: the
// request framework (ios.cpp), the device interface its devices implement, and the devices it
// can make.
#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

// One buffer of an ioctlv: guest physical address and size
struct IOVec
{
    uint32_t addr = 0;
    uint32_t size = 0;
};

// A request as the framework read it from its request block
struct IOSRequest
{
    uint32_t addr = 0;      // the request block (guest physical)
    uint32_t command = 0;   // IPC command (1 open ... 7 ioctlv)
    uint32_t fd = 0;
    uint32_t ioctl = 0;     // ioctl / ioctlv number
    uint32_t inAddr = 0, inSize = 0;     // ioctl input buffer
    uint32_t outAddr = 0, outSize = 0;   // ioctl output buffer
    std::vector<IOVec> in;  // ioctlv: the vectors IOS reads ...
    std::vector<IOVec> io;  // ... and the ones it may write
};

// A device's answer: the value written to the request block, after delayTicks timebase ticks.
// pending: no answer yet; the device answers later with IOS_SendDelayedReply.
struct IOSReply
{
    int32_t value = 0;
    bool pending = false;
    uint64_t delayTicks = 200;
};

// A device as one open file sees it (one object per open fd). The defaults: open and close
// succeed; read, write and seek are invalid; an unknown ioctl or ioctlv is logged and invalid.
class IOSDevice
{
public:
    explicit IOSDevice(std::string name) : m_name(std::move(name)) {}
    virtual ~IOSDevice() = default;
    const std::string& Name() const { return m_name; }

    virtual IOSReply Open(const std::string& path, uint32_t mode);
    virtual IOSReply Close();
    virtual IOSReply Read(uint32_t addr, uint32_t size);
    virtual IOSReply Write(uint32_t addr, uint32_t size);
    virtual IOSReply Seek(int32_t offset, int32_t whence);
    virtual IOSReply Ioctl(const IOSRequest& r);
    virtual IOSReply Ioctlv(const IOSRequest& r);

protected:
    std::string m_name;
};

// IOS's own result codes (Dolphin's IOS/Device.h ReturnCode has the full set)
enum : int32_t
{
    IPC_SUCCESS = 0,
    IPC_EACCES = -1,
    IPC_EEXIST = -2,
    IPC_EINVAL = -4,
    IPC_ENOENT = -6,
    FS_EINVAL = -101,
    FS_EACCESS = -102,
    FS_EEXIST = -105,
    FS_ENOENT = -106,
    FS_ENFILE = -107,
    ES_EINVAL = -1017,
};

// ---- the framework (ios.cpp)

// Stores the NAND root (UTF-8) and sets up the request timing; changes nothing on disk. For a
// Wii disc (Disc_Open first) the game starts with its data partition open in /dev/di.
void IOS_Init(const std::string& nandRoot);
const std::string& IOS_NandRoot();
// The game rang the IPC doorbell with this request block (hw/hollywood.cpp)
void IOS_EnqueueRequest(uint32_t addr);
// The IPC state changed: take one queued request, or deliver one queued reply
void IOS_UpdateIPC();
// A device's answer to a request it left pending, delivered delay timebase ticks from now
void IOS_SendDelayedReply(uint32_t addr, int32_t value, uint64_t delay = 0);
// ES's IOS reload: true if titleId is an IOS this program can run (then IPC stops until it is up)
bool IOS_Reload(uint64_t titleId);
// The guest thread's call chain (saved LRs from its stack frames), for logs
std::string IOS_GuestCallChain(int depth = 12);
// The NUL-terminated text at a guest physical address, at most limit bytes
std::string ReadGuestString(uint32_t addr, uint32_t limit = 64);

// ---- the devices
std::shared_ptr<IOSDevice> MakeDIDevice();
std::shared_ptr<IOSDevice> MakeESDevice();
std::shared_ptr<IOSDevice> MakeFSDevice();
std::shared_ptr<IOSDevice> MakeSTMImmediate();
std::shared_ptr<IOSDevice> MakeSTMEventHook();
std::shared_ptr<IOSDevice> MakeKDRequest();
std::shared_ptr<IOSDevice> MakeKDTime();
std::shared_ptr<IOSDevice> MakeSDIODevice();
// A NAND file opened through /dev/fs (nullptr with *err set when it can't be opened)
std::shared_ptr<IOSDevice> MakeNandFile(const std::string& path, uint32_t mode, int32_t* err);
// A device that answers every ioctl with success (logged)
std::shared_ptr<IOSDevice> MakeStubDevice(const std::string& name);
