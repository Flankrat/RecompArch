// SPDX-License-Identifier: GPL-3.0-or-later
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

// What a device answers: the result for the block, whether that result comes later instead,
// and how many timebase ticks pass before the reply. Built positionally: keep this order.
// A pending request gets its answer later from the device through IOS_SendDelayedReply.
struct IOSReply
{
    int32_t value = 0;
    bool pending = false;
    uint64_t delayTicks = 200;
};

// One guest buffer of an ioctlv (physical address, byte count); built positionally too
struct IOVec
{
    uint32_t addr = 0;
    uint32_t size = 0;
};

// Result codes, only the ones RecompArch uses (Dolphin's IOS/Device.h ReturnCode lists them all).
// Generic IPC answers:
constexpr int32_t IPC_SUCCESS = 0, IPC_EINVAL = -4, IPC_ENOENT = -6, IPC_EACCES = -1, IPC_EEXIST = -2;
// file system (/dev/fs and NAND files):
constexpr int32_t FS_ENOENT = -106, FS_ENFILE = -107, FS_EINVAL = -101, FS_EEXIST = -105, FS_EACCESS = -102;
// titles (/dev/es):
constexpr int32_t ES_EINVAL = -1017;

struct IOSRequest;

// Base of every device. A descriptor the game opens owns one of these; the framework hands it
// each request on that descriptor.
class IOSDevice
{
public:
    explicit IOSDevice(const std::string& deviceName) : m_name(deviceName) {}
    virtual ~IOSDevice() = default;
    const std::string& Name() const { return m_name; }

    // Request-numbered calls; the base logs a number it doesn't know and answers invalid
    virtual IOSReply Ioctlv(const IOSRequest& request);
    virtual IOSReply Ioctl(const IOSRequest& request);
    // Moving data and the position; invalid in the base
    virtual IOSReply Write(uint32_t address, uint32_t size);
    virtual IOSReply Seek(int32_t offset, int32_t origin);
    virtual IOSReply Read(uint32_t address, uint32_t size);
    // A descriptor's lifetime; the base accepts both
    virtual IOSReply Close();
    virtual IOSReply Open(const std::string& path, uint32_t mode);

protected:
    std::string m_name;
};

// One request block as the framework decoded it for a device
struct IOSRequest
{
    uint32_t ioctl = 0;                 // request number (ioctl, ioctlv)
    std::vector<IOVec> in;              // ioctlv buffers the device only reads
    std::vector<IOVec> io;              // ioctlv buffers the device may fill
    uint32_t outAddr = 0, outSize = 0;  // ioctl reply buffer
    uint32_t inAddr = 0, inSize = 0;    // ioctl argument buffer
    uint32_t fd = 0;
    uint32_t addr = 0;                  // where the block itself is (physical)
    uint32_t command = 0;               // IPC command (1 open ... 7 ioctlv)
};

using SharedDevicePointer = std::shared_ptr<IOSDevice>;

// ---- the framework (ios.cpp)
// Start-up with the host folder that holds the emulated NAND, and that folder afterwards.
// IOS_Init keeps the root (UTF-8 text) and sets up the request timing; nothing on disk changes.
// Call Disc_Open first: for a Wii disc the game then starts with /dev/di holding the data
// partition open.
void IOS_Init(const std::string& storageRoot);
const std::string& IOS_NandRoot();
// The program is about to end (any thread but the game's): waits until what the game is saving is
// in the NAND folder, at most limitMs. False: it isn't, and the files there are the old ones.
bool IOS_FinishNandSaves(uint32_t limitMs);
// The game rang the doorbell for the block at this address (hw/hollywood.cpp)
void IOS_EnqueueRequest(uint32_t requestBlockAddress);
// Puts the result in the block and lets the game know after delayTicks
void IOS_SendDelayedReply(uint32_t requestBlockAddress, int32_t value, uint64_t delayTicks = 0);
// Passes on one waiting request or reply when IPC allows it
void IOS_UpdateIPC();
// Switches to another IOS (ES asks for it); false when this program cannot run that one. On true,
// IPC stops until the new IOS is up.
bool IOS_Reload(uint64_t titleIdentifier);
// Return addresses up the guest's stack frames, for log lines
std::string IOS_GuestCallChain(int depth = 12);
// NUL-terminated guest text at a physical address, cut off at `limit` bytes
std::string ReadGuestString(uint32_t physicalAddress, uint32_t limit = 64);

// ---- the devices it can make
// Storage: the NAND file system, a single NAND file (null with *error set when it can't be
// opened) and the SD card slot
SharedDevicePointer MakeFSDevice();
SharedDevicePointer MakeNandFile(const std::string& path, uint32_t mode, int32_t* error);
SharedDevicePointer MakeSDIODevice();
// Titles, tickets and launching (ES); the disc drive (DI)
SharedDevicePointer MakeESDevice();
SharedDevicePointer MakeDIDevice();
// A named placeholder that logs each ioctl and answers success
SharedDevicePointer MakeStubDevice(const std::string& name);
// Power and system events (STM)
SharedDevicePointer MakeSTMImmediate();
SharedDevicePointer MakeSTMEventHook();
// WiiConnect24's offline daemon: its clock, then its request channel
SharedDevicePointer MakeKDTime();
SharedDevicePointer MakeKDRequest();
