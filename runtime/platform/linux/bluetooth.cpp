// SPDX-License-Identifier: GPL-2.0-or-later
// Wii Remote connections on Linux through BlueZ's kernel sockets (platform/bluetooth.h), as
// Dolphin's Source/Core/Core/HW/WiimoteReal/IONix.cpp: an HCI inquiry finds devices in
// pairing mode, the ones that are Wii Remotes (their class of device, or their name) get
// their two L2CAP channels opened: 0x11 control and 0x13 data. The remote then talks over
// them as it would to a Wii, with no pairing and no system HID driver in between.
//
// The kernel structures and constants are spelled out here (as in BlueZ's lib/bluetooth/*.h)
// so no libbluetooth is needed to build or run. Normal users may do all of this: the inquiry,
// the remote name request (allowed by the kernel's HCI security filter) and L2CAP connects.
#include "../bluetooth.h"
#include "bt_l2cap.h"
#include "../../log.h"

#include <cerrno>
#include <cstdint>
#include <cstring>
#include <format>
#include <map>
#include <mutex>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

namespace
{
constexpr int kBtProtoL2cap = 0, kBtProtoHci = 1;
constexpr int kSolHci = 0, kHciFilter = 2;
constexpr unsigned long kHciGetDevList = _IOR('H', 210, int);
constexpr unsigned long kHciInquiry = _IOR('H', 240, int);
constexpr uint16_t kPsmControl = 0x11, kPsmData = 0x13;

struct DevReq { uint16_t id; uint32_t opt; };
struct DevListReq { uint16_t num; DevReq req[16]; };
// hci_inquiry_req, followed in the same buffer by the answers
struct InquiryReq { uint16_t devId; uint16_t flags; uint8_t lap[3]; uint8_t length; uint8_t numRsp; };
struct __attribute__((packed)) InquiryInfo
{
    uint8_t addr[6];
    uint8_t pscanRepMode, pscanPeriodMode, pscanMode;
    uint8_t devClass[3];
    uint16_t clockOffset;
};
struct SockaddrHci { sa_family_t family; uint16_t dev; uint16_t channel; };
struct SockaddrL2 { sa_family_t family; uint16_t psm; uint8_t addr[6]; uint16_t cid; uint8_t addrType; };
struct HciFilter { uint32_t typeMask; uint32_t eventMask[2]; uint16_t opcode; };

// connected remotes waiting for the HID layer (bt_l2cap.h)
struct Waiting { int ctl, data; };
std::mutex s_lock;
std::map<std::string, Waiting> s_waiting;

std::string AddrText(const uint8_t* a)
{
    return std::format("{:02X}:{:02X}:{:02X}:{:02X}:{:02X}:{:02X}", a[5], a[4], a[3], a[2], a[1], a[0]);
}

// The first Bluetooth adapter's number, or -1
int FirstAdapter()
{
    int s = socket(AF_BLUETOOTH, SOCK_RAW | SOCK_CLOEXEC, kBtProtoHci);
    if (s < 0) return -1;
    DevListReq dl{};
    dl.num = 16;
    int dev = -1;
    if (ioctl(s, kHciGetDevList, &dl) == 0 && dl.num > 0) dev = dl.req[0].id;
    close(s);
    return dev;
}

// Asks a device its name (HCI Remote Name Request, as BlueZ's hci_read_remote_name); "" on failure
std::string RemoteName(int dev, const InquiryInfo& info)
{
    int s = socket(AF_BLUETOOTH, SOCK_RAW | SOCK_CLOEXEC, kBtProtoHci);
    if (s < 0) return "";
    SockaddrHci a{ AF_BLUETOOTH, (uint16_t)dev, 0 };
    std::string name;
    HciFilter f{};
    f.typeMask = 1u << 4;                                 // event packets
    f.eventMask[0] = (1u << 0x07) | (1u << 0x0F);         // Remote Name Request Complete, Command Status
    if (bind(s, (sockaddr*)&a, sizeof(a)) == 0 && setsockopt(s, kSolHci, kHciFilter, &f, sizeof(f)) == 0)
    {
        // command packet: type 1, opcode (OGF 1, OCF 0x19) little-endian, length 10, then
        // address, page scan repetition mode, reserved, clock offset (valid flag 0x8000)
        uint8_t cmd[14] = { 0x01, 0x19, 0x04, 10 };
        memcpy(cmd + 4, info.addr, 6);
        cmd[10] = info.pscanRepMode;
        cmd[11] = 0;
        uint16_t clock = info.clockOffset | 0x8000;
        cmd[12] = (uint8_t)clock;
        cmd[13] = (uint8_t)(clock >> 8);
        if (write(s, cmd, sizeof(cmd)) == (ssize_t)sizeof(cmd))
        {
            // wait (up to 5 s) for this device's Remote Name Request Complete
            for (int tries = 0; tries < 20; tries++)
            {
                pollfd p{ s, POLLIN, 0 };
                if (poll(&p, 1, 250) <= 0) continue;
                uint8_t buf[260];
                ssize_t n = read(s, buf, sizeof(buf));
                // event packet: 0x04, event code, length, then for 0x07: status, address, name
                if (n >= 3 && buf[0] == 0x04 && buf[1] == 0x0F && n >= 4 && buf[3] != 0) break;   // command refused
                if (n >= 10 && buf[0] == 0x04 && buf[1] == 0x07 && !memcmp(buf + 4, info.addr, 6))
                {
                    if (buf[3] == 0) name.assign((const char*)buf + 10, strnlen((const char*)buf + 10, (size_t)n - 10));
                    break;
                }
            }
        }
    }
    close(s);
    return name;
}

// Whether an inquiry answer is a Wii Remote: by its class of device (RVL-CNT-01: 0x002504,
// RVL-CNT-01-TR: 0x000508), or for another peripheral by its name, as Dolphin's
// IsValidDeviceName
bool IsWiimote(int dev, const InquiryInfo& info)
{
    uint32_t cls = info.devClass[0] | (info.devClass[1] << 8) | (info.devClass[2] << 16);
    if (cls == 0x002504 || cls == 0x000508) return true;
    if (((cls >> 8) & 0x1F) != 0x05) return false;   // not a peripheral (keyboard, mouse, gamepad)
    return RemoteName(dev, info).rfind("Nintendo RVL-CNT-01", 0) == 0;
}

// Opens one L2CAP channel to a device; -1 on failure
int Connect(const uint8_t* addr, uint16_t psm)
{
    int s = socket(AF_BLUETOOTH, SOCK_SEQPACKET | SOCK_CLOEXEC, kBtProtoL2cap);
    if (s < 0) return -1;
    SockaddrL2 a{};
    a.family = AF_BLUETOOTH;
    a.psm = psm;   // (little-endian, as the host)
    memcpy(a.addr, addr, 6);
    if (connect(s, (sockaddr*)&a, sizeof(a)) != 0)
    {
        close(s);
        return -1;
    }
    return s;
}
}   // namespace

bool Bt_CanPairForGood() { return false; }

BtScanResult Bt_ScanWiimotes(bool)
{
    BtScanResult res;
    int dev = FirstAdapter();
    if (dev < 0)
    {
        res.error = "No Bluetooth adapter found";
        return res;
    }
    int s = socket(AF_BLUETOOTH, SOCK_RAW | SOCK_CLOEXEC, kBtProtoHci);
    if (s < 0)
    {
        res.error = std::format("Bluetooth unavailable ({})", strerror(errno));
        return res;
    }
    // inquiry: the general access code 0x9E8B33, 3 x 1.28 s, forgetting earlier answers
    constexpr int kMax = 32;
    struct
    {
        InquiryReq req;
        InquiryInfo info[kMax];
    } buf{};
    buf.req.devId = (uint16_t)dev;
    buf.req.flags = 0x0001;   // IREQ_CACHE_FLUSH
    buf.req.lap[0] = 0x33;
    buf.req.lap[1] = 0x8B;
    buf.req.lap[2] = 0x9E;
    buf.req.length = 3;
    buf.req.numRsp = kMax;
    int r = ioctl(s, kHciInquiry, &buf);
    int err = errno;
    close(s);
    if (r < 0)
    {
        res.error = err == ENETDOWN ? "Bluetooth is off" : std::format("Bluetooth scan failed ({})", strerror(err));
        return res;
    }
    for (int i = 0; i < buf.req.numRsp && i < kMax; i++)
    {
        const InquiryInfo& info = buf.info[i];
        if (!IsWiimote(dev, info)) continue;
        res.found++;
        std::string addr = AddrText(info.addr);
        {
            std::lock_guard<std::mutex> g(s_lock);
            if (s_waiting.count(addr)) continue;
        }
        int ctl = Connect(info.addr, kPsmControl);
        int data = ctl >= 0 ? Connect(info.addr, kPsmData) : -1;
        if (data < 0)
        {
            LOG_WARN("Bluetooth: Wii Remote {} didn't connect ({})", addr, strerror(errno));
            if (ctl >= 0) close(ctl);
            continue;
        }
        LOG_INFO("Bluetooth: Wii Remote {} connected", addr);
        res.connected++;
        std::lock_guard<std::mutex> g(s_lock);
        s_waiting[addr] = { ctl, data };
    }
    return res;
}

std::vector<std::string> L2cap_Waiting()
{
    std::lock_guard<std::mutex> g(s_lock);
    std::vector<std::string> out;
    for (auto& [addr, w] : s_waiting) out.push_back(addr);
    return out;
}

bool L2cap_Take(const std::string& address, int& ctl, int& data)
{
    std::lock_guard<std::mutex> g(s_lock);
    auto it = s_waiting.find(address);
    if (it == s_waiting.end()) return false;
    ctl = it->second.ctl;
    data = it->second.data;
    s_waiting.erase(it);
    return true;
}
