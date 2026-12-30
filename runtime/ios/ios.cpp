// Copyright 2017 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
//
// RecompArch's IOS request framework (ios.h). The request handling follows Dolphin
// (https://github.com/dolphin-emu/dolphin) at commit 44f6a70, GPL-2.0-or-later,
// Source/Core/Core/IOS/IOS.cpp: EmulationKernel::EnqueueIPCRequest (the 500-tick acknowledgement
// delay), EnqueueIPCReply (what a reply writes into the request block), HandleIPCEvent and
// UpdateIPC (one queued request, else one queued reply, while IPC is ready and no IOS reload
// runs), ExecuteIPCCommand (replies kept in order), HandleIPCCommand and OpenDevice (the fd table,
// the reply times of their errors), BootIOS / FinishIOSBoot / GetIOSBootTicks (an IOS reload).
// RecompArch changes:
// - RecompArch's devices are ios.h IOSDevices, one object per open fd; the Dolphin-style devices
//   are reached through device.h HleDeviceFile;
// - 32 fds; with none free, an open answers FS_ENFILE (-107) (Dolphin: 24 fds and IPC_EMAX);
// - every guest buffer a device will touch is checked once here (read/write buffer, ioctl buffers,
//   the ioctlv vector table and its vectors, at most 64 vectors): one outside RAM answers
//   IPC_EINVAL without calling the device; a request block outside RAM is ignored;
// - opens are routed by name (/dev/di, /dev/es, /dev/fs, /dev/stm/*, /dev/net/kd/*,
//   /dev/sdio/slot0 and slot1, /dev/usb/*); another /dev/ name does not exist; any other path is a NAND
//   file opened through /dev/fs;
// - an IOS reload is only for IOSes this program can run (version_info.cpp, IOS30 and newer);
//   it closes every fd, drops STM's pending event hook unanswered, drops the queued requests,
//   and when the new IOS is up writes its version to 0x80003140, starts /dev/fs (/tmp cleared)
//   and /dev/di afresh, and sends the second acknowledgement;
// - leaving the game (ES launching another title, STM power off) ends the program, a hot reset
//   restarts it;
// - IOS_Init leaves the state Dolphin's emulated Wii boot leaves (Source/Core/Core/Boot/
//   Boot_BS2Emu.cpp, EmulatedBS2_Wii): /dev/di with the disc's data partition open;
// - RECOMP_IOS_TRACE logs every request and reply; all log text is RecompArch's own.
#include "ios.h"

#include "device.h"
#include "di_backend.h"
#include "disc.h"
#include "nand_host.h"
#include "version_info.h"

#include "../cpu/cpu.h"
#include "../hub_link.h"
#include "../hw/hw.h"
#include "../input/gamepad.h"
#include "../kernel/memory.h"
#include "../kernel/pause_gate.h"
#include "../kernel/scheduler.h"
#include "../kernel/threads.h"
#include "../log.h"
#include "../platform/platform.h"

#include <array>
#include <chrono>
#include <cstdlib>
#include <deque>
#include <format>
#include <thread>

// hw/hollywood.cpp
bool IPC_IsReady();
void IPC_ClearX1();

namespace IOS::HLE
{
std::shared_ptr<IOSDevice> OpenUsbDevice(const std::string& path, int32_t* err);
}

namespace
{
constexpr size_t kMaxFds = 32;
// timebase ticks (IOS.cpp)
constexpr uint64_t kAckTicks = 500;             // a request is taken this long after the doorbell
constexpr uint64_t kBadCommandTicks = 978;      // an unknown command
constexpr uint64_t kBadFdTicks = 550;           // a command for an fd that isn't open
constexpr uint64_t kNoFreeFdTicks = 5000;       // an open with every fd in use
constexpr uint64_t kNoDeviceTicks = 3700;       // an open of a device that doesn't exist

std::string s_internalStorageDir;
int s_evtRequest = -1, s_replyEventId = -1, s_evtBoot = -1;
std::deque<uint32_t> s_requests;   // ppc -> arm
std::deque<uint32_t> s_replies;    // arm -> ppc
uint64_t s_lastReplyTime = 0;
bool s_ipcPaused = false;
std::array<std::shared_ptr<IOSDevice>, kMaxFds> s_openDevices;

bool Trace()
{
    static const bool on = std::getenv("RECOMP_IOS_TRACE") != nullptr;
    return on;
}

const char* CommandName(uint32_t c)
{
    static const char* const names[] = {"?", "open", "close", "read", "write", "seek", "ioctl", "ioctlv", "reply"};
    return c < 9 ? names[c] : "?";
}

uint32_t GuestLR()
{
    return g_curThread ? g_curThread->ctx.lr : 0;
}

// Both scheduler events end here: the block address joins its queue and IPC gets another look
void EnqueueAndUpdate(std::deque<uint32_t>& queue, uint64_t blockAddress)
{
    queue.push_back(static_cast<uint32_t>(blockAddress));
    IOS_UpdateIPC();
}

void DeliverReply(uint64_t blockAddress, int64_t /*lateness*/) { EnqueueAndUpdate(s_replies, blockAddress); }

void OnRequest(uint64_t blockAddress, int64_t /*lateness*/) { EnqueueAndUpdate(s_requests, blockAddress); }

// ---- opening (IOS.cpp OpenDevice)
// The second SD host is there on every Wii, whatever is plugged in (the wireless chip hangs on it).
// As Dolphin's IOS.cpp AddStaticDevices has it: a stand-in that opens and answers every ioctl with
// success
std::shared_ptr<IOSDevice> MakeSdioSlot1() { return MakeStubDevice("/dev/sdio/slot1"); }

// Device nodes served by a device object of their own, with the factory that builds it
struct DevicePathEntry
{
    const char* devicePath;
    std::shared_ptr<IOSDevice> (*factory)();
};
const DevicePathEntry kDevicePathTable[] = {
    // titles and the disc drive
    {"/dev/es", MakeESDevice},
    {"/dev/di", MakeDIDevice},
    // storage: NAND file system and SD slot
    {"/dev/fs", MakeFSDevice},
    {"/dev/sdio/slot0", MakeSDIODevice},
    {"/dev/sdio/slot1", MakeSdioSlot1},
    // WiiConnect24
    {"/dev/net/kd/time", MakeKDTime},
    {"/dev/net/kd/request", MakeKDRequest},
    // power and state events
    {"/dev/stm/eventhook", MakeSTMEventHook},
    {"/dev/stm/immediate", MakeSTMImmediate},
};

std::shared_ptr<IOSDevice> MakeDevice(const std::string& path, uint32_t mode, int32_t* error)
{
    *error = IPC_SUCCESS;
    for (const DevicePathEntry& entry : kDevicePathTable)
        if (path == entry.devicePath) return entry.factory();
    if (path.starts_with("/dev/usb/"))
    {
        std::shared_ptr<IOSDevice> usbDevice = IOS::HLE::OpenUsbDevice(path, error);
        if (usbDevice == nullptr) *error = IPC_ENOENT;
        return usbDevice;
    }
    if (!path.starts_with("/dev/")) return MakeNandFile(path, mode, error);
    LOG_INFO("IOS: {} names a device this console doesn't have", path);
    *error = IPC_ENOENT;
    return nullptr;
}

IOSReply Open(const std::string& path, uint32_t mode)
{
    size_t fd = 0;
    while (fd < kMaxFds && s_openDevices[fd]) fd++;
    if (fd == kMaxFds)
    {
        LOG_WARN("IOS: every fd is in use; {} not opened", path);
        return {FS_ENFILE, false, kNoFreeFdTicks};
    }
    int32_t err = IPC_SUCCESS;
    std::shared_ptr<IOSDevice> dev = MakeDevice(path, mode, &err);
    if (!dev)
    {
        if (Trace()) LOG_INFO("IOS: open {} (mode {}) -> {}", path, mode, err);
        return {err, false, err == IPC_ENOENT ? kNoDeviceTicks : IOSReply{}.delayTicks};
    }
    IOSReply r = dev->Open(path, mode);
    if (!r.pending && r.value >= IPC_SUCCESS)
    {
        s_openDevices[fd] = dev;
        r.value = (int32_t)fd;
        LOG_INFO("IOS: {} opened (mode {}) as fd {}", path, mode, fd);
    }
    else if (Trace())
    {
        LOG_INFO("IOS: open {} (mode {}) -> {}", path, mode, r.value);
    }
    return r;
}

// ---- one request (IOS.cpp HandleIPCCommand)
// a guest buffer a device may touch: in RAM (an empty one always passes)
bool BufferOk(uint32_t addr, uint32_t size)
{
    return size == 0 || PhysRangeOk(addr, size);
}

// Request block commands the framework accepts (1..7)
enum : uint32_t
{
    kIoctlvCommand = 7,
    kOpenCommand = 1,
    kSeekCommand = 5,
    kCloseCommand = 2,
    kIoctlCommand = 6,
    kReadCommand = 3,
    kWriteCommand = 4,
};

// `Count` big-endian guest words in a row, starting `byteOffset` past a physical address and
// fetched through the cached mirror
template <size_t Count>
std::array<uint32_t, Count> CachedMirrorWords(uint32_t physicalAddress, uint32_t byteOffset)
{
    std::array<uint32_t, Count> words{};
    const uint32_t mirrored = 0x80000000u | physicalAddress;
    for (size_t wordIndex = 0; wordIndex < Count; ++wordIndex)
        words[wordIndex] = Read32(mirrored + byteOffset + static_cast<uint32_t>(wordIndex * 4));
    return words;
}

// A request member that is a plain copy of one block word, and where in the block that word is
struct RequestFieldBinding
{
    uint32_t IOSRequest::*member;
    uint32_t byteOffset;
};
// taken for any command
const RequestFieldBinding kEveryRequestFields[] = {{&IOSRequest::fd, 0x08}, {&IOSRequest::command, 0x00}};
// taken for an ioctl: its buffers, then the request number
const RequestFieldBinding kIoctlFields[] = {
    {&IOSRequest::outAddr, 0x18}, {&IOSRequest::inSize, 0x14}, {&IOSRequest::outSize, 0x1C},
    {&IOSRequest::inAddr, 0x10},  {&IOSRequest::ioctl, 0x0C},
};

template <size_t Count>
void CopyRequestFields(IOSRequest& request, const RequestFieldBinding (&bindings)[Count])
{
    for (const RequestFieldBinding& binding : bindings)
        request.*binding.member = CachedMirrorWords<1>(request.addr, binding.byteOffset)[0];
}

// RECOMP_IOS_TRACE line for a read or write, with a peek at the buffer's opening two words
void TraceTransfer(const IOSRequest& request, const IOSDevice& device, uint32_t bufferAddress, uint32_t size)
{
    std::array<uint32_t, 2> leadingWords{};
    for (size_t wordIndex = 0; wordIndex < leadingWords.size(); ++wordIndex)
    {
        const uint32_t wordOffset = static_cast<uint32_t>(wordIndex * 4);
        if (size >= wordOffset + 4 && BufferOk(bufferAddress + wordOffset, 4))
            leadingWords[wordIndex] = CachedMirrorWords<1>(bufferAddress, wordOffset)[0];
    }
    LOG_INFO("IOS: {} for fd {} ({}), {:#x} bytes at {:08x} [{:08x} {:08x}]; guest LR {:08x}, call chain {}",
             CommandName(request.command), request.fd, device.Name(), size, bufferAddress, leadingWords[0],
             leadingWords[1], GuestLR(), IOS_GuestCallChain());
}

IOSReply Handle(uint32_t blockAddress, std::shared_ptr<IOSDevice>& deviceOut)
{
    // invalid-argument answer; the delay is the usual one unless a specific one is given
    const auto invalid = [](uint64_t delayTicks = IOSReply{}.delayTicks) { return IOSReply{IPC_EINVAL, false, delayTicks}; };

    IOSRequest request;
    request.addr = blockAddress;
    CopyRequestFields(request, kEveryRequestFields);
    if (request.command < kOpenCommand || request.command > kIoctlvCommand) return invalid(kBadCommandTicks);

    if (request.command == kOpenCommand)
    {
        const auto [pathAddress, mode] = CachedMirrorWords<2>(blockAddress, 0x0C);
        return Open(ReadGuestString(pathAddress), mode);
    }

    // every other command acts on an open descriptor
    if (request.fd >= kMaxFds || s_openDevices[request.fd] == nullptr) return invalid(kBadFdTicks);
    deviceOut = s_openDevices[request.fd];
    IOSDevice& device = *deviceOut;

    switch (request.command)
    {
    case kSeekCommand:
    {
        const auto [offsetWord, originWord] = CachedMirrorWords<2>(blockAddress, 0x0C);
        return device.Seek(static_cast<int32_t>(offsetWord), static_cast<int32_t>(originWord));
    }
    case kCloseCommand:
        s_openDevices[request.fd].reset();   // (deviceOut keeps the object alive for the call below)
        return device.Close();
    case kReadCommand:
    case kWriteCommand:
    {
        const auto [bufferAddress, size] = CachedMirrorWords<2>(blockAddress, 0x0C);
        if (!BufferOk(bufferAddress, size)) return invalid();
        if (Trace()) TraceTransfer(request, device, bufferAddress, size);
        return request.command == kWriteCommand ? device.Write(bufferAddress, size) : device.Read(bufferAddress, size);
    }
    case kIoctlCommand:
        CopyRequestFields(request, kIoctlFields);
        if (!BufferOk(request.inAddr, request.inSize) || !BufferOk(request.outAddr, request.outSize)) return invalid();
        return device.Ioctl(request);
    default:   // kIoctlvCommand
    {
        const auto [requestNumber, inputCount, inOutCount, vectorTable] = CachedMirrorWords<4>(blockAddress, 0x0C);
        request.ioctl = requestNumber;
        const uint64_t vectorCount = uint64_t{inputCount} + inOutCount;
        if (vectorCount > 64 || !BufferOk(vectorTable, static_cast<uint32_t>(vectorCount * 8))) return invalid();
        for (uint32_t vectorIndex = 0; vectorIndex < vectorCount; ++vectorIndex)
        {
            // each table entry: address word, then size word
            const auto [vectorAddress, vectorSize] = CachedMirrorWords<2>(vectorTable, vectorIndex * 8);
            if (!BufferOk(vectorAddress, vectorSize)) return invalid();
            std::vector<IOVec>& destinationList = vectorIndex < inputCount ? request.in : request.io;
            destinationList.push_back(IOVec{vectorAddress, vectorSize});
        }
        return device.Ioctlv(request);
    }
    }
}

// (IOS.cpp ExecuteIPCCommand)
void Execute(uint32_t addr)
{
    IOS::HLE::EmulationKernel::Get().BindGuestThread();
    if (!PhysRangeOk(addr, 0x40))
    {
        LOG_ERROR("IOS: request block {:08x} is not in RAM; ignored", addr);
        return;
    }
    std::shared_ptr<IOSDevice> dev;
    const uint32_t command = Read32(0x80000000 | addr);
    IOSReply r = Handle(addr, dev);
    if (Trace() && command != 1)
    {
        const uint32_t a = 0x80000000 | addr;
        const std::string what = command == 6 || command == 7 ? std::format("ioctl {:#x}", Read32(a + 0x0C))
                                 : command == 3 || command == 4 ? std::format("{:#x} bytes", Read32(a + 0x10))
                                                                : std::string();
        LOG_INFO("IOS: {} fd {} ({}) {} -> {}", CommandName(command), Read32(a + 8), dev ? dev->Name() : "none", what,
                 r.pending ? std::string("answered later") : std::to_string(r.value));
    }
    if (r.pending) return;

    // Ensure replies happen in order
    const uint64_t now = Timebase_Now();
    uint64_t delay = r.delayTicks;
    if (s_lastReplyTime > now) delay += s_lastReplyTime - now;
    s_lastReplyTime = now + delay;
    IOS_SendDelayedReply(addr, r.value, delay);
}

// The new IOS is up (IOS.cpp FinishIOSBoot)
void OnBoot(uint64_t version, int64_t)
{
    Write32(0x80003140, (uint32_t)version);
    LOG_INFO("IOS: IOS{} is running", (uint32_t)version >> 16);
    IOS::HLE::EmulationKernel::Get().ResetFSCore();   // (/dev/fs starts again: /tmp cleared)
    IOS::HLE::ResetDIDevice();
    s_ipcPaused = false;
    IPC_GenerateAck();   // (the new IOS's acknowledgement)
    IOS_UpdateIPC();
}
}   // namespace

// ---------------------------------------------------------------- ios.h

std::shared_ptr<IOSDevice> MakeStubDevice(const std::string& name)
{
    using namespace IOS::HLE;
    return std::make_shared<HleDeviceFile>(std::make_shared<DeviceStub>(EmulationKernel::Get(), name), name);
}

static std::shared_ptr<IOS::HLE::FS::NandHostFileSystem> s_nand;

void IOS_Init(const std::string& storageFolder)
{
    s_internalStorageDir = storageFolder;
    if (s_evtRequest < 0)
    {
        s_evtRequest = Sched_RegisterEvent("IOSRequest", OnRequest);
        s_replyEventId = Sched_RegisterEvent("IOSReply", DeliverReply);
        s_evtBoot = Sched_RegisterEvent("IOSBoot", OnBoot);
    }
    DIBackend_Init();
    // (Boot_BS2Emu.cpp EmulatedBS2_Wii) a Wii game starts with its disc's data partition open in
    // /dev/di; main.cpp opened the disc before this
    if (!g_isGameCube) IOS::HLE::BootDIWithPartition(Disc_PartitionOffset());
    // (the NAND is only read or changed from the first request on; nothing on disk changes here)
    const bool first = !s_nand;
    s_nand = std::make_shared<IOS::HLE::FS::NandHostFileSystem>(storageFolder,
                                                                [] { return (uint64_t)(Timebase_Now() / (TB_FREQ / 1000)); });
    IOS::HLE::EmulationKernel::Get().SetFS(s_nand);
    if (first) Sched_AddPollHook([] { s_nand->Settle(); });   // (the game's changes reach the disk when they are complete)
}

// As hw/exi.cpp EXI_FinishCardSaves for the GameCube's cards: the game's thread writes, this one
// waits, and a paused or slowed-down game runs on for that moment. Only while the game is in the
// middle of something: usually there is nothing to wait for, and a paused game stays paused.
bool IOS_FinishNandSaves(uint32_t limitMs)
{
    if (!s_nand) return true;
    s_nand->BeginEnding();
    if (!s_nand->Unfinished()) return true;
    LOG_INFO("NAND: the game is saving; finishing that before the program ends");
    if (Timebase_Speed() < 100) Timebase_SetSpeed(100);
    g_pauseLifted = true;
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(limitMs);
    while (s_nand->Unfinished())
    {
        if (std::chrono::steady_clock::now() >= until)
        {
            LOG_WARN("NAND: the game was still saving after {} ms; what it hadn't finished is not in its files, which stay as they were",
                     limitMs);
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return true;
}

const std::string& IOS_NandRoot() { return s_internalStorageDir; }

// IOS's side of the link for the hang watchdog (kernel/crash.cpp), read from its own thread
// while the game runs: the queue sizes only (a snapshot)
std::string IOS_DebugState()
{
    const uint64_t now = Timebase_Now();
    return std::format("requests waiting {}, replies waiting {}, last reply due {}{}", s_requests.size(), s_replies.size(),
                       s_lastReplyTime > now ? std::format("in {} ticks", s_lastReplyTime - now) : std::string("already"),
                       s_ipcPaused ? "; paused for an IOS reload" : "");
}

// (IOS.cpp EnqueueIPCRequest) IOS takes between 5 and 10 us to acknowledge a request
void IOS_EnqueueRequest(uint32_t addr)
{
    if (Trace()) LOG_INFO("IOS: request {:08x} queued at {}", addr, Timebase_Now());
    Sched_ScheduleIn(s_evtRequest, kAckTicks, addr);
}

// (IOS.cpp UpdateIPC)
void IOS_UpdateIPC()
{
    if (s_ipcPaused || !IPC_IsReady()) return;

    if (!s_requests.empty())
    {
        IPC_ClearX1();
        IPC_GenerateAck();
        const uint32_t addr = s_requests.front();
        s_requests.pop_front();
        Execute(addr);
        return;
    }

    if (!s_replies.empty())
    {
        if (Trace()) LOG_INFO("IOS: reply to {:08x} delivered at {}", s_replies.front(), Timebase_Now());
        IPC_GenerateReply(s_replies.front());
        s_replies.pop_front();
    }
}

// (IOS.cpp EnqueueIPCReply)
void IOS_SendDelayedReply(uint32_t addr, int32_t value, uint64_t delay)
{
    if (!PhysRangeOk(addr, 0x40))
    {
        LOG_ERROR("IOS: reply to request block {:08x}, which is not in RAM; dropped", addr);
        return;
    }
    // The answered command is fetched before the command word is overwritten with the reply marker
    const uint32_t block = 0x80000000u | addr;
    const uint32_t answeredCommand = Read32(block);
    struct ReplyWord
    {
        uint32_t byteOffset;
        uint32_t word;
    };
    // As real IOS does it (Dolphin's IOS.cpp notes both): the fd field (0x08) is given the command
    // being answered, and the command field (0x00) is given the reply type, 8; the result goes to 0x04
    const ReplyWord replyWords[] = {{0x08, answeredCommand}, {0x00, 8}, {0x04, static_cast<uint32_t>(value)}};
    for (const ReplyWord& replyWord : replyWords) Write32(block + replyWord.byteOffset, replyWord.word);
    Sched_ScheduleIn(s_replyEventId, delay, addr);
}

// (IOS.cpp BootIOS, GetIOSBootTicks; VersionInfo.cpp)
bool IOS_Reload(uint64_t titleId)
{
    if ((titleId >> 32) != 1) return false;
    const uint32_t number = (uint32_t)titleId;
    uint32_t version = 0;
    for (const IOS::HLE::MemoryValues& v : IOS::HLE::GetMemoryValues())
        if (v.ios_number == number && number >= 30) version = v.ios_version;
    if (!version) return false;

    LOG_INFO("IOS: the game reloads IOS, now IOS{}", number);
    for (std::shared_ptr<IOSDevice>& dev : s_openDevices)
    {
        if (dev) dev->Close();
        dev.reset();
    }
    // (the old IOS's devices are gone: STM's pending event hook is dropped, never answered)
    IOS::HLE::ResetSTMDevices();
    s_requests.clear();
    // IOS suspends regular PPC<->ARM IPC before loading a new IOS.
    s_ipcPaused = true;
    Sched_ScheduleIn(s_evtBoot, 2'600'000, version);
    return true;
}

std::string IOS_GuestCallChain(int depth)
{
    if (!g_curThread) return {};
    std::string out;
    auto inRange = [](uint32_t a) { return a >= 0x80000000 && a <= 0x935FFFFF - 8; };
    uint32_t frame = g_curThread->ctx.r[1];
    if (!inRange(frame)) return {};
    frame = Read32(frame);   // (the caller's frame: where this function saved its LR)
    for (int i = 0; i < depth && inRange(frame); i++)
    {
        out += std::format("{:08x} ", Read32(frame + 4));
        frame = Read32(frame);
    }
    return out;
}

std::string ReadGuestString(uint32_t addr, uint32_t limit)
{
    std::string s;
    for (uint32_t i = 0; i < limit && PhysRangeOk(addr + i, 1); i++)
    {
        const char c = (char)*PhysPtr(addr + i);
        if (!c) break;
        s += c;
    }
    return s;
}

// ---------------------------------------------------------------- leaving the game

void IOS::HLE::IOS_LeaveGame(const std::string& what)
{
    LOG_INFO("IOS: the game asked to exit ({}); LR {:08x}, calls {}", what, GuestLR(), IOS_GuestCallChain());
    Gamepad_StopRumble();
    if (s_nand) s_nand->WriteAll();   // (on the game's thread: nothing more comes)
    Platform_ExitProcess(0);
}

void IOS::HLE::IOS_HotReset()
{
    LOG_INFO("IOS: the game asked for a reset; starting it again");
    if (s_nand) s_nand->WriteAll();
#ifdef _WIN32
    // A program started from here is a new process, which the hub knows nothing of: it would take this one's end for the game's, and
    // end the new one with it (platform.cpp Platform_ChildDone). So the hub starts the game again. Until it has said "stop" and this
    // process is gone, this thread goes on writing for whoever waits for that (IOS_FinishNandSaves). (Linux: the new program takes
    // this process over, with the hub's pipes)
    if (HubLink_AskRestart())
        for (;; std::this_thread::sleep_for(std::chrono::milliseconds(5)))
            if (s_nand) s_nand->Settle();
#endif
    Platform_Restart(false, false);
}
