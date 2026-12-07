// SPDX-License-Identifier: GPL-2.0-only
// usb_compat.h: Dolphin's IOS framework pieces the USB code uses, on RecompArch's IOS; the USB
// device list (usb_scanner.h); which USB devices exist for a path (OpenUsbDevice).
#include "usb_compat.h"
#include "usb_scanner.h"
#include "usb_host.h"
#include "hidv4.h"
#include "hidv5.h"
#include "ven.h"
#include "oh0.h"
#include "oh0_device.h"
#include "emulated/skylander.h"
#include "emulated/infinity.h"
#include "emulated/wii_speak.h"
#include "emulated/logitech_mic.h"
#include "../../config.h"
#include "../../cpu/cpu.h"
#include "../../kernel/scheduler.h"
#include "../../platform/platform.h"
#include "../../platform/sha1.h"

#include <cstdio>
#include <deque>
#include <filesystem>
#include <mutex>
#include <random>
#include <thread>

// ---------------------------------------------------------------- the system

u32 SystemTimers::SystemTimersManager::GetTicksPerSecond() const { return (u32)TB_FREQ; }

Core::System& Core::System::GetInstance()
{
    static System s;
    return s;
}

// (kept for the program's life, never destroyed: the USB hosts take themselves off the list
// as they go, whenever that is at exit)
IOS::HLE::USBScanner& Core::System::GetUSBScanner()
{
    static IOS::HLE::USBScanner* s = new IOS::HLE::USBScanner;
    return *s;
}

IOS::HLE::USB::SkylanderPortal& Core::System::GetSkylanderPortal()
{
    static IOS::HLE::USB::SkylanderPortal* p = new IOS::HLE::USB::SkylanderPortal;
    return *p;
}

IOS::HLE::USB::InfinityBase& Core::System::GetInfinityBase()
{
    static IOS::HLE::USB::InfinityBase* b = new IOS::HLE::USB::InfinityBase;
    return *b;
}

void Core::DisplayMessage(const std::string& message, int) { LOG_INFO("USB: {}", message); }

// ---------------------------------------------------------------- the settings

namespace DolphinConfig
{
// (the microphone to record from: the computer's default, so no ID)
const Info<std::string> MAIN_WII_SPEAK_MICROPHONE{ [](int) { return std::string(); }, 0 };
const Info<bool> MAIN_WII_SPEAK_MUTED{ [](int) { return g_config.wiiSpeakMuted; }, 0 };
const Info<s16> MAIN_WII_SPEAK_VOLUME_MODIFIER{ [](int) { return (s16)g_config.wiiSpeakVolume; }, 0 };
#define RA_MIC4(f) { Info<decltype(f(0))>{ f, 0 }, Info<decltype(f(0))>{ f, 1 }, Info<decltype(f(0))>{ f, 2 }, Info<decltype(f(0))>{ f, 3 } }
static std::string MicId(int) { return {}; }
static bool MicMuted(int i) { return g_config.logitechMicMuted[i & 3]; }
static s16 MicVolume(int i) { return (s16)g_config.logitechMicVolume[i & 3]; }
const std::array<Info<std::string>, EMULATED_LOGITECH_MIC_COUNT> MAIN_LOGITECH_MIC_MICROPHONE = RA_MIC4(MicId);
const std::array<Info<bool>, EMULATED_LOGITECH_MIC_COUNT> MAIN_LOGITECH_MIC_MUTED = RA_MIC4(MicMuted);
const std::array<Info<s16>, EMULATED_LOGITECH_MIC_COUNT> MAIN_LOGITECH_MIC_VOLUME_MODIFIER = RA_MIC4(MicVolume);
#undef RA_MIC4
}   // namespace DolphinConfig

namespace IOS::HLE
{
// ---------------------------------------------------------------- requests

Request::Request(Core::System&, u32 addr) : address(addr)
{
    command = Read32(0x80000000 | addr);
    fd = Read32(0x80000000 | (addr + 8));
}

OpenRequest::OpenRequest(Core::System& s, u32 addr) : Request(s, addr)
{
    path = ReadGuestString(Read32(0x80000000 | (addr + 0x0C)));
    flags = Read32(0x80000000 | (addr + 0x10));
}

IOCtlRequest::IOCtlRequest(Core::System& s, u32 addr) : Request(s, addr)
{
    const u32 a = 0x80000000 | addr;
    request = Read32(a + 0x0C);
    buffer_in = Read32(a + 0x10);
    buffer_in_size = Read32(a + 0x14);
    buffer_out = Read32(a + 0x18);
    buffer_out_size = Read32(a + 0x1C);
}

void IOCtlRequest::DumpUnknown(Core::System&, const std::string& description, Common::Log::LogType,
                               Common::Log::LogLevel) const
{
    LOG_WARN("IOS: {} unknown ioctl {:x} (in {:x}/{:x} out {:x}/{:x})", description, request, buffer_in, buffer_in_size,
             buffer_out, buffer_out_size);
}

IOCtlVRequest::IOCtlVRequest(Core::System& s, u32 addr) : Request(s, addr)
{
    const u32 a = 0x80000000 | addr;
    request = Read32(a + 0x0C);
    const u32 nIn = Read32(a + 0x10), nIo = Read32(a + 0x14), vec = Read32(a + 0x18);
    if ((u64)nIn + nIo > 64 || !PhysRangeOk(vec, 8 * (nIn + nIo))) return;
    for (u32 i = 0; i < nIn + nIo; i++)
    {
        IOVector v{ Read32(0x80000000 | (vec + 8 * i)), Read32(0x80000000 | (vec + 8 * i + 4)) };
        (i < nIn ? in_vectors : io_vectors).push_back(v);
    }
}

const IOCtlVRequest::IOVector* IOCtlVRequest::GetVector(size_t index) const
{
    if (index < in_vectors.size()) return &in_vectors[index];
    index -= in_vectors.size();
    return index < io_vectors.size() ? &io_vectors[index] : nullptr;
}

bool IOCtlVRequest::HasNumberOfValidVectors(size_t in_count, size_t io_count) const
{
    if (in_vectors.size() != in_count || io_vectors.size() != io_count) return false;
    auto ok = [](const IOVector& v) { return v.size == 0 || (v.address != 0 && PhysRangeOk(v.address, v.size)); };
    for (const IOVector& v : in_vectors)
        if (!ok(v)) return false;
    for (const IOVector& v : io_vectors)
        if (!ok(v)) return false;
    return true;
}

void IOCtlVRequest::DumpUnknown(Core::System&, const std::string& description, Common::Log::LogType,
                                Common::Log::LogLevel) const
{
    LOG_WARN("IOS: {} unknown ioctlv {:x} ({} in, {} io)", description, request, in_vectors.size(), io_vectors.size());
}

// ---------------------------------------------------------------- replies

namespace
{
// Replies sent from other threads (Dolphin's FromThread::ANY / NON_CPU) go to the game's thread
// through this queue, taken by the scheduler's poll hook (IOS_SendDelayedReply is the game's
// thread's)
struct QueuedReply { u32 addr; s32 value; u64 delay; };
std::mutex s_replyLock;
std::deque<QueuedReply> s_replies;
std::thread::id s_guestThread;
bool s_hooked = false;

void PollHook()
{
    {
        std::deque<QueuedReply> q;
        {
            std::lock_guard g(s_replyLock);
            q.swap(s_replies);
        }
        for (const QueuedReply& r : q) IOS_SendDelayedReply(r.addr, r.value, r.delay);
    }
    // the device list, a few times a second (settings turned on or off while playing)
    static u64 next = 0;
    const u64 now = Timebase_Now();
    if (now >= next)
    {
        next = now + TB_FREQ / 4;
        Core::System::GetInstance().GetUSBScanner().Poll();
    }
}

void Hook()
{
    if (s_hooked) return;
    s_hooked = true;
    s_guestThread = std::this_thread::get_id();
    Sched_AddPollHook(PollHook);
}
}   // namespace

EmulationKernel& EmulationKernel::Get()
{
    static EmulationKernel k;
    return k;
}

void EmulationKernel::EnqueueIPCReply(const Request& request, s32 return_value, s64 cycles_in_future,
                                      CoreTiming::FromThread)
{
    const u64 delay = cycles_in_future > 0 ? (u64)cycles_in_future : 0;
    if (std::this_thread::get_id() == s_guestThread)
    {
        IOS_SendDelayedReply(request.address, return_value, delay);
        return;
    }
    std::lock_guard g(s_replyLock);
    s_replies.push_back({ request.address, return_value, delay });
}

u32 EmulationKernel::GetVersion() const { return Read32(0x80003140) >> 16; }

// ---------------------------------------------------------------- the USB devices of IOS

namespace
{
// Dolphin's devices live as long as IOS: one each, whatever opens them
std::shared_ptr<EmulationDevice> s_hid, s_ven, s_oh0;
u32 s_hidVersion = 0;

bool NewUSB() { const u32 v = EmulationKernel::Get().GetVersion(); return v >= 57 && v <= 59; }
}   // namespace

std::shared_ptr<EmulationDevice> EmulationKernel::GetDeviceByName(const std::string& name)
{
    if (name == "/dev/usb/oh0")
    {
        if (!s_oh0) s_oh0 = std::make_shared<OH0>(*this, "/dev/usb/oh0");
        return s_oh0;
    }
    if (name == "/dev/usb/hid")
    {
        // (IOS57-59 have the new USB modules: HID v5; the older ones v4, as Dolphin's features)
        const u32 v = NewUSB() ? 5 : 4;
        if (!s_hid || s_hidVersion != v)
        {
            if (v == 5) s_hid = std::make_shared<USB_HIDv5>(*this, "/dev/usb/hid");
            else s_hid = std::make_shared<USB_HIDv4>(*this, "/dev/usb/hid");
            s_hidVersion = v;
        }
        return s_hid;
    }
    if (name == "/dev/usb/ven" && NewUSB())
    {
        if (!s_ven) s_ven = std::make_shared<USB_VEN>(*this, "/dev/usb/ven");
        return s_ven;
    }
    return nullptr;
}

std::shared_ptr<IOSDevice> OpenUsbDevice(const std::string& path, int32_t* err)
{
    *err = IPC_ENOENT;
    if (path.rfind("/dev/usb/", 0) != 0) return nullptr;
    Hook();
    EmulationKernel& k = EmulationKernel::Get();
    std::shared_ptr<EmulationDevice> dev;
    // (an OH0 device file of the old USB modules: one for a vendor / product, made when opened)
    if (path.rfind("/dev/usb/oh0/", 0) == 0 && !NewUSB())
        dev = std::make_shared<OH0Device>(k, path);
    else
        dev = k.GetDeviceByName(path);
    if (!dev) return nullptr;
    *err = IPC_SUCCESS;
    return std::make_shared<UsbIosDevice>(dev, path);
}

IOSReply UsbIosDevice::ToReply(const std::optional<IPCReply>& r)
{
    IOSReply out;
    if (!r)
    {
        out.pending = true;   // (the device replies later: EnqueueIPCReply)
        return out;
    }
    out.value = r->return_value;
    out.delayTicks = r->reply_delay_ticks ? r->reply_delay_ticks : 200;
    return out;
}

IOSReply UsbIosDevice::Open(const std::string&, uint32_t)
{
    // (the request block is the open request being handled: ios.cpp passes its fields, so the
    // Dolphin device gets an OpenRequest made from them)
    OpenRequest req(Name());
    return ToReply(m_dev->Open(req));
}

IOSReply UsbIosDevice::Close() { return ToReply(m_dev->Close(0)); }

IOSReply UsbIosDevice::Ioctl(const IOSRequest& r)
{
    return ToReply(m_dev->IOCtl(IOCtlRequest(Core::System::GetInstance(), r.addr)));
}

IOSReply UsbIosDevice::Ioctlv(const IOSRequest& r)
{
    return ToReply(m_dev->IOCtlV(IOCtlVRequest(Core::System::GetInstance(), r.addr)));
}

// ---------------------------------------------------------------- the device list

bool USBScanner::AddClient(USBHost* client) { return m_clients.insert(client).second; }
bool USBScanner::RemoveClient(USBHost* client) { return m_clients.erase(client) != 0; }

void USBScanner::WaitForFirstScan()
{
    if (!m_scanned) UpdateDevices();
}

USBScanner::DeviceMap USBScanner::GetDevices()
{
    std::lock_guard g(m_devices_mutex);
    return m_devices;
}

void USBScanner::AddEmulatedDevices(DeviceMap* new_devices)
{
    // (Dolphin's AddEmulatedDevices; each device made once and kept while it's turned on)
    // test aid: RECOMP_USB_EMULATE=skylander,infinity plugs them in for this run
    static const char* test = getenv("RECOMP_USB_EMULATE");
    if (test && strstr(test, "skylander")) g_config.usbSkylanderPortal = true;
    if (test && strstr(test, "infinity")) g_config.usbInfinityBase = true;
    if (g_config.usbSkylanderPortal)
    {
        if (!m_skylander) m_skylander = std::make_shared<USB::SkylanderUSB>();
        (*new_devices)[m_skylander->GetId()] = m_skylander;
    }
    if (g_config.usbInfinityBase)
    {
        if (!m_infinity) m_infinity = std::make_shared<USB::InfinityUSB>();
        (*new_devices)[m_infinity->GetId()] = m_infinity;
    }
    if (test && strstr(test, "wiispeak")) g_config.usbWiiSpeak = true;
    if (g_config.usbWiiSpeak)
    {
        if (!m_wiiSpeak) m_wiiSpeak = std::make_shared<USB::WiiSpeak>();
        (*new_devices)[m_wiiSpeak->GetId()] = m_wiiSpeak;
    }
    for (u8 i = 0; i < DolphinConfig::EMULATED_LOGITECH_MIC_COUNT; i++)
    {
        if (!g_config.usbLogitechMic[i]) continue;
        if (!m_logitech[i]) m_logitech[i] = std::make_shared<USB::LogitechMic>(i);
        (*new_devices)[m_logitech[i]->GetId()] = m_logitech[i];
    }
}

bool USBScanner::UpdateDevices()
{
    DeviceMap new_devices;
    AddEmulatedDevices(&new_devices);
    m_scanned = true;
    std::lock_guard g(m_devices_mutex);
    bool same = new_devices.size() == m_devices.size();
    for (auto a = new_devices.begin(), b = m_devices.begin(); same && a != new_devices.end(); ++a, ++b) same = a->first == b->first;
    if (same) return false;
    m_devices = std::move(new_devices);
    return true;
}

void USBScanner::Poll()
{
    if (!UpdateDevices()) return;
    const DeviceMap devices = GetDevices();
    for (USBHost* client : m_clients) client->OnDevicesChanged(devices);
}
}   // namespace IOS::HLE
