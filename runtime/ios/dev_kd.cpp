// SPDX-License-Identifier: GPL-3.0-or-later
// /dev/net/kd/request and /dev/net/kd/time: WiiConnect24's KD (the background mail/download
// daemon) as on a Wii that is never online. After Dolphin's NetKDRequest and NetKDTime
// (Source/Core/Core/IOS/Network/KD), without their network side.
//
// Every Wii has these devices, and the SDK's NWC24 library opens /dev/net/kd/request in
// NWC24OpenLib before anything else. Mario Kart Wii opens it right after making its save file
// and, when the device is missing, gives up with "Could not write to/read from Wii system
// memory" (and then finds the save "corrupted" on the next boot).
#include "ios.h"
#include "../kernel/memory.h"
#include "../log.h"
#include <algorithm>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>

namespace
{
// WiiConnect24 results (Dolphin's NWC24Config.h)
constexpr int32_t WC24_OK = 0;
constexpr int32_t WC24_ERR_FATAL = -1;
constexpr int32_t WC24_ERR_NETWORK = -31;
constexpr int32_t WC24_ERR_ID_GENERATED = -35;
constexpr int32_t WC24_ERR_ID_REGISTERED = -36;

// The IPC reply of this device is usually 0; the outcome the game checks sits in the first word
// of its output buffer, written here when there is room for it (Dolphin: WriteReturnValue)
void PutResult(uint32_t outputAddress, uint32_t outputSize, int32_t value)
{
    if (outputAddress == 0 || outputSize < 4) return;
    Write32(0x80000000u | outputAddress, static_cast<uint32_t>(value));
}

class KDRequest : public IOSDevice
{
public:
    KDRequest() : IOSDevice("/dev/net/kd/request") {}

    IOSReply Ioctl(const IOSRequest& r) override
    {
        const uint32_t out = r.outAddr, outSize = r.outSize;
        switch (r.ioctl)
        {
        case 0x01:   // SUSPEND_SCHEDULER
        case 0x03:   // EXEC_RESUME_SCHEDULER
            PutResult(out, outSize, WC24_OK);
            break;
        case 0x02:   // EXEC_TRY_SUSPEND_SCHEDULER
        case 0x07:   // CLEANUP_SOCKET
        case 0x08:   // LOCK_SOCKET
        case 0x09:   // UNLOCK_SOCKET
        case 0x0D:   // SAVE_MAIL_NOW
            break;
        case 0x06:   // STARTUP_SOCKET
            PutResult(out, outSize, WC24_OK);
            if (outSize >= 8) Write32(0x80000000 | (out + 4), 0);
            break;
        case 0x04:   // KD_GET_TIME_TRIGGERS: mail and download spans (Dolphin's defaults, minutes)
            if (!out || outSize < 12) return { IPC_EINVAL };
            Write32(0x80000000 | (out + 4), 1);
            Write32(0x80000000 | (out + 8), 2);
            PutResult(out, outSize, WC24_OK);
            break;
        case 0x0A:   // CHECK_MAIL_NOW
        case 0x0B:   // SEND_MAIL_NOW
        case 0x0E:   // DOWNLOAD_NOW_EX
            PutResult(out, outSize, WC24_ERR_NETWORK);   // never online
            break;
        case 0x0F:   // REQUEST_GENERATED_USER_ID
            if (outSize >= 16)
            {
                // the user ID and how far its account got, from WiiConnect24's settings (the NAND's
                // nwc24msg.cfg: id at 0x08, creation stage at 0x14). As Dolphin: already generated
                // or registered answers that (the seed file from nand_init.cpp is registered); with no
                // usable file, a fatal error (Dolphin makes a new ID there; nothing here needs one)
                uint8_t cfg[0x18] = {};
                const std::string& root = IOS_NandRoot();   // (UTF-8, as nand_host.cpp's HostPath reads it)
                std::ifstream f(std::filesystem::path(std::u8string(root.begin(), root.end())) / "shared2/wc24/nwc24msg.cfg",
                                std::ios::binary);
                bool ok = f.read((char*)cfg, sizeof(cfg)) && memcmp(cfg, "WcCf", 4) == 0;
                auto be32 = [&](int o) { return (uint32_t)cfg[o] << 24 | (uint32_t)cfg[o + 1] << 16 | (uint32_t)cfg[o + 2] << 8 | cfg[o + 3]; };
                uint32_t stage = ok ? be32(0x14) : 0;
                PutResult(out, outSize, stage == 2 ? WC24_ERR_ID_REGISTERED : stage == 1 ? WC24_ERR_ID_GENERATED : WC24_ERR_FATAL);
                Write32(0x80000000 | (out + 4), ok ? be32(0x08) : 0);   // the ID, high word
                Write32(0x80000000 | (out + 8), ok ? be32(0x0C) : 0);   // low word
                Write32(0x80000000 | (out + 12), stage);
            }
            break;
        case 0x1E:   // GET_SCHEDULER_STAT: KD's error list, empty
            if (!out || outSize < 16) return { IPC_EINVAL };
            memset(PhysPtr(out), 0, std::min<uint32_t>(outSize, 256));
            break;
        case 0x28:   // REQUEST_SHUTDOWN
            break;
        default:
            LOG_INFO("IOS: {} ioctl {:x} (not handled; answered 0)", m_name, r.ioctl);
            break;
        }
        return { IPC_SUCCESS };
    }
};

class KDTime : public IOSDevice
{
public:
    KDTime() : IOSDevice("/dev/net/kd/time") {}

    IOSReply Ioctl(const IOSRequest& r) override
    {
        const uint32_t in = 0x80000000 | r.inAddr, out = 0x80000000 | r.outAddr;
        int32_t result = 0;
        switch (r.ioctl)
        {
        case 0x14:   // GET_UNIVERSAL_TIME: seconds since 1970 (UTC), as the game last set it
            if (r.outSize >= 12) Write64(out + 4, Utc());
            break;
        case 0x15:   // SET_UNIVERSAL_TIME
            if (r.inSize >= 8) m_diff = (int64_t)std::time(nullptr) - (int64_t)Read64(in);
            break;
        case 0x17:   // SET_RTC_COUNTER
            if (r.inSize >= 4) m_rtc = Read32(in);
            break;
        case 0x18:   // GET_TIME_DIFF
            if (r.outSize >= 12) Write64(out + 4, Utc() - m_rtc);
            break;
        case 0x16:   // (unimplemented on a Wii too)
            result = -9;
            break;
        default:
            LOG_INFO("IOS: {} ioctl {:x} (not handled)", m_name, r.ioctl);
            break;
        }
        if (r.outSize >= 4) Write32(out, 0);   // the common result word
        return { result };
    }

private:
    uint64_t Utc() const { return (uint64_t)((int64_t)std::time(nullptr) - m_diff); }
    int64_t m_diff = 0;    // set by SET_UNIVERSAL_TIME
    uint32_t m_rtc = 0;    // set by SET_RTC_COUNTER
};
}   // namespace

std::shared_ptr<IOSDevice> MakeKDRequest() { return std::make_shared<KDRequest>(); }
std::shared_ptr<IOSDevice> MakeKDTime() { return std::make_shared<KDTime>(); }
