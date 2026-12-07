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
#include "libusb_device.h"
#ifdef __LIBUSB__
#include <libusb.h>
#endif
#include "libusb_utils.h"
#include "usb_utils.h"
#include "../../config.h"
#include "../../cpu/cpu.h"
#include "../../kernel/scheduler.h"
#include "../../platform/platform.h"
#include "../../platform/sha1.h"

#include <atomic>
#include <chrono>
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
// (read by a new passthrough device on the scan thread: the game's thread copies the setting
// here, USBScanner::Poll)
static std::atomic<bool> s_disguisePlayStation{true};
const Info<bool> MAIN_USB_PASSTHROUGH_DISGUISE_PLAYSTATION_AS_WII{ [](int) { return s_disguisePlayStation.load(); }, 0 };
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

// (Dolphin's: the scan thread runs while a host is there to tell)
bool USBScanner::AddClient(USBHost* client)
{
    const bool first = m_clients.empty();
    const bool added = m_clients.insert(client).second;
    if (first && added) StartScanning();
    return added;
}

bool USBScanner::RemoveClient(USBHost* client)
{
    const bool removed = m_clients.erase(client) != 0;
    if (removed && m_clients.empty() && m_thread_running.exchange(false))
    {
        m_thread.join();
        std::lock_guard g(m_real_mutex);
        m_real.clear();
    }
    return removed;
}

// The passthrough settings change on the hub link's thread (hub_link.cpp, a reload while
// playing) and are read here on others: both under this lock. The list is a std::string, and
// reassigning it while it was copied was a data race (Dec 5 bug scan).
static std::mutex s_settingsLock;

void USB_SetPassthroughSettings(const std::string& devices, bool disguisePlayStation)
{
    std::lock_guard g(s_settingsLock);
    g_config.usbPassthroughDevices = devices;
    g_config.usbDisguisePlayStation = disguisePlayStation;
}

// the settings the scan thread needs
static void CopyPassthroughSettings(std::mutex& lock, std::string& whitelist)
{
    std::string devices;
    {
        std::lock_guard s(s_settingsLock);
        devices = g_config.usbPassthroughDevices;
        DolphinConfig::s_disguisePlayStation = g_config.usbDisguisePlayStation;
    }
    std::lock_guard g(lock);
    whitelist = devices;
    // test aid: RECOMP_USB_PASSTHROUGH=vid:pid,... adds devices to the list for this run
    if (const char* test = getenv("RECOMP_USB_PASSTHROUGH"))
        whitelist += std::string(whitelist.empty() ? "" : ",") + test;
}

void USBScanner::WaitForFirstScan()
{
    if (m_scanned) return;
    // (Dolphin waits for its scan thread's first look; here the first look is made now, so the
    // passthrough devices are there when the game first asks)
    CopyPassthroughSettings(m_real_mutex, m_whitelist);
    ScanRealDevices();
    UpdateDevices();
}

void USBScanner::StartScanning()
{
#ifdef __LIBUSB__
    if (m_thread_running.exchange(true)) return;
    m_thread = std::thread([this] {
        while (m_thread_running)
        {
            ScanRealDevices();
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    });
#endif
}

#ifdef __LIBUSB__
// Santroller devices emulate various instruments for multiple consoles. On an actual console,
// santroller detects the console based on how it communicates with usb devices. Since the
// underlying operating system is doing that here, the check doesn't work, so we need to send a
// special command to make the device jump to wii emulation mode. (Dolphin's
// WakeupSantrollerDevice)
static void WakeupSantrollerDevice(libusb_device* device)
{
    libusb_device_handle* lusb_handle;
    if (libusb_open(device, &lusb_handle) == LIBUSB_SUCCESS)
    {
#ifdef __linux__
        libusb_set_auto_detach_kernel_driver(lusb_handle, true);
        libusb_claim_interface(lusb_handle, 2);
#endif
        libusb_control_transfer(lusb_handle,
                                +LIBUSB_ENDPOINT_IN | +LIBUSB_REQUEST_TYPE_CLASS | +LIBUSB_RECIPIENT_INTERFACE, 0x01,
                                0x03f2, 2, nullptr, 0x11, 5000);
        libusb_close(lusb_handle);
    }
}
#endif

void USBScanner::ScanRealDevices()
{
#ifdef __LIBUSB__
    std::lock_guard scan(m_scan_mutex);
    std::string list;
    DeviceMap old;
    {
        std::lock_guard g(m_real_mutex);
        list = m_whitelist;
        old = m_real;
    }
    const auto whitelist = DolphinConfig::LoadUSBWhitelistFromString(list);
    DeviceMap found;
    if (!whitelist.empty())
    {
        // (made the first time a device is whitelisted, not at start as Dolphin's is: libusb only
        // runs for people who use passthrough. Kept for the program's life: its event thread
        // runs the transfers' callbacks)
        static LibusbUtils::Context* context = new LibusbUtils::Context;
        // (Dolphin wakes a Santroller at each scan; here the first time it's seen, so the
        // device isn't opened 20 times a second)
        static std::set<u64> woken;
        if (context->IsValid())
        {
            const int ret = context->GetDeviceList([&](libusb_device* device) {
                libusb_device_descriptor descriptor;
                libusb_get_device_descriptor(device, &descriptor);
                // (LibusbDevice's id: the same device on the same port keeps it)
                const u64 id = (u64)descriptor.idVendor << 32 | (u64)descriptor.idProduct << 16 |
                               (u64)libusb_get_bus_number(device) << 8 | libusb_get_device_address(device);
                if (descriptor.idVendor == 0x1209 && descriptor.idProduct == 0x2882 && woken.insert(id).second)
                    WakeupSantrollerDevice(device);
                const USBUtils::DeviceInfo device_info{ descriptor.idVendor, descriptor.idProduct };
                if (!whitelist.contains(device_info)) return true;
                // a device already found is kept (it may be open, with transfers going)
                if (const auto it = old.find(id); it != old.end())
                    found[id] = it->second;
                else
                {
                    auto usb_device = std::make_shared<USB::LibusbDevice>(device, descriptor);
                    LOG_INFO("USB passthrough: {:04x}:{:04x} plugged in (bus {}, address {})", descriptor.idVendor,
                             descriptor.idProduct, libusb_get_bus_number(device), libusb_get_device_address(device));
                    found[usb_device->GetId()] = std::move(usb_device);
                }
                return true;
            });
            if (ret != LIBUSB_SUCCESS)
            {
                WARN_LOG_FMT(IOS_USB, "GetDeviceList failed: {}", LibusbUtils::ErrorWrap(ret));
                return;   // (the devices found before stay)
            }
        }
    }
    std::lock_guard g(m_real_mutex);
    m_real = std::move(found);
#endif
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
    {
        std::lock_guard g(m_real_mutex);
        for (const auto& [id, device] : m_real) new_devices[id] = device;
    }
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
    CopyPassthroughSettings(m_real_mutex, m_whitelist);
    if (!UpdateDevices()) return;
    const DeviceMap devices = GetDevices();
    for (USBHost* client : m_clients) client->OnDevicesChanged(devices);
}
}   // namespace IOS::HLE
