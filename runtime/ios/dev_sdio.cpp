// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
//
// The SD card slot, /dev/sdio/slot0: a card image (sd.raw in the game's data folder, made by
// tools/sd_image.py from its sd/ folder) the game's own FAT driver reads and writes a block
// at a time, through the SD commands IOS passes on. Without an image the slot is there but
// empty, as on a Wii with no card in it: the device opens and its status says no card is
// inserted, so a game's SD code takes its "no card" path. (Excite Truck stopped at boot when
// the device didn't open at all: its SD driver reported a failed mount, and its MP3 player,
// for the player's own music on SD, then gave up with "ABEND: mp3: can't get info".)
//
// Modified for RecompArch from Dolphin (commit 44f6a70), Source/Core/Core/IOS/SDIO/SDIOSlot0.cpp and .h (SDIOSlot0Device): the
// ioctls and SD commands with their names, the replies the SDK's driver expects, the host controller's registers, the status, and
// the empty slot (the device always opens, the status is CARD_NOT_EXIST, 0, when there is no card). The card's ID (SEND_CID) and
// the reply to a reset are those of Dolphin 5.0 (Source/Core/Core/IPC_HLE/WII_IPC_HLE_Device_sdio_slot0.cpp; also Copyright 2008
// Dolphin Emulator Project, GPLv2+).
// RecompArch's: the image file (none is made when there is none), the capacity register's sums, single block reads and writes,
// checks that the data lies in guest memory, no write protection, and no card put in or taken out while playing.
#include "ios.h"
#include "disc.h"
#include "host_utf8.h"
#include "../kernel/memory.h"
#include "../log.h"
#include "../platform/save_gate.h"

#include <array>
#include <cstdio>
#include <filesystem>
#include <mutex>

namespace
{
enum : uint32_t
{
    // ioctls
    IOCTL_WRITEHCR = 1,
    IOCTL_READHCR = 2,
    IOCTL_RESETCARD = 4,
    IOCTL_SETCLK = 6,
    IOCTL_SENDCMD = 7,
    IOCTL_GETSTATUS = 11,
    IOCTL_GETOCR = 12,
    IOCTLV_SENDCMD = 7,
    // SD commands
    GO_IDLE_STATE = 0,
    ALL_SEND_CID = 2,
    SEND_RELATIVE_ADDR = 3,
    ACMD_SETBUSWIDTH = 6,
    SELECT_CARD = 7,
    SEND_IF_COND = 8,
    SEND_CSD = 9,
    SEND_CID = 10,
    SEND_STATUS = 13,
    SET_BLOCKLEN = 16,
    READ_SINGLE_BLOCK = 17,
    READ_MULTIPLE_BLOCK = 18,
    WRITE_BLOCK = 24,
    WRITE_MULTIPLE_BLOCK = 25,
    ACMD_SENDOPCOND = 41,
    APP_CMD_NEXT = 55,
    EVENT_REGISTER = 0x40,
    EVENT_UNREGISTER = 0x41,
    // status bits
    CARD_INSERTED = 1,
    CARD_INITIALIZED = 0x10000,
    CARD_SDHC = 0x100000,
    // host controller registers
    HCR_CLOCKCONTROL = 0x2C,
    HCR_SOFTWARERESET = 0x2F,
};

constexpr uint64_t kSdscMax = 0x80000000ull;   // a card over 2 GiB is SDHC (block addresses)

std::filesystem::path ImagePath() { return std::filesystem::path(Disc_DataDir()) / "sd.raw"; }

class SDIODevice : public IOSDevice
{
public:
    SDIODevice() : IOSDevice("/dev/sdio/slot0") {}

    IOSReply Open(const std::string&, uint32_t) override
    {
        std::lock_guard<std::mutex> g(m_lock);
        if (!m_card)
        {
            std::filesystem::path p = ImagePath();
            m_card = _wfopen(p.c_str(), L"r+b");
            if (!m_card)
            {
                // no image: the empty slot (status: no card; reads and writes fail)
                if (!m_emptyLogged) LOG_INFO("SD card: none (no {} in the game's folder): the slot is empty", IOS::HLE::FileNameUtf8(p));
                m_emptyLogged = true;
                return { IPC_SUCCESS };
            }
            _fseeki64(m_card, 0, SEEK_END);
            m_size = (uint64_t)_ftelli64(m_card);
            m_sdhc = m_size > kSdscMax;
            LOG_INFO("SD card: {} ({} MiB{})", IOS::HLE::PathUtf8(p), m_size >> 20, m_sdhc ? ", SDHC" : "");
        }
        return { IPC_SUCCESS };
    }

    IOSReply Close() override
    {
        std::lock_guard<std::mutex> g(m_lock);
        if (m_card) fflush(m_card);
        return { IPC_SUCCESS };
    }

    IOSReply Ioctl(const IOSRequest& r) override
    {
        const uint32_t in = 0x80000000 | r.inAddr, out = 0x80000000 | r.outAddr;
        static int logged = 0;
        if (logged < 24 && r.ioctl != IOCTL_SENDCMD)
        {
            logged++;
            LOG_INFO("SD card: ioctl {} (in {:08x} {:08x})", r.ioctl, r.inSize >= 4 ? Read32(in) : 0, r.inSize >= 20 ? Read32(in + 16) : 0);
        }
        switch (r.ioctl)
        {
        case IOCTL_WRITEHCR:
        {
            uint32_t reg = Read32(in), val = Read32(in + 16);
            if (reg >= m_regs.size()) return { IPC_EINVAL };
            if (reg == HCR_CLOCKCONTROL && (val & 1)) m_regs[reg] = val | 2;   // clock stable
            else if (reg == HCR_SOFTWARERESET && val) m_regs[reg] = 0;        // reset done
            else m_regs[reg] = val;
            return { IPC_SUCCESS };
        }
        case IOCTL_READHCR:
        {
            uint32_t reg = Read32(in);
            if (reg >= m_regs.size()) return { IPC_EINVAL };
            Write32(out, m_regs[reg]);
            return { IPC_SUCCESS };
        }
        case IOCTL_RESETCARD:
            if (!m_card)
            {
                Write32(out, 0);   // (the empty slot: no card to reset, as Dolphin's status reply)
                return { IPC_SUCCESS };
            }
            Write32(out, 0x9F620000);   // the card's address (RCA) and 0: success
            m_status |= CARD_INITIALIZED;
            return { IPC_SUCCESS };
        case IOCTL_SETCLK:
            return { IPC_SUCCESS };
        case IOCTL_SENDCMD:
            return Command(r, in, 0, 0, out);
        case IOCTL_GETSTATUS:
        {
            std::lock_guard<std::mutex> g(m_lock);
            if (!m_card)
            {
                Write32(out, 0);   // CARD_NOT_EXIST: the slot is empty
                return { IPC_SUCCESS };
            }
            // IOS sets a standard card up itself: it reads as ready from the start (an SDHC
            // card on IOS versions without SDHC support is set up by the game's commands)
            if (!m_sdhc) m_status |= CARD_INITIALIZED;
            Write32(out, m_status | CARD_INSERTED | (m_sdhc ? CARD_SDHC : 0));
            return { IPC_SUCCESS };
        }
        case IOCTL_GETOCR:
            Write32(out, Ocr());
            return { IPC_SUCCESS };
        default:
            LOG_WARN("SD card: unknown ioctl {}", r.ioctl);
            return { IPC_SUCCESS };
        }
    }

    IOSReply Ioctlv(const IOSRequest& r) override
    {
        if (r.ioctl != IOCTLV_SENDCMD || r.in.size() < 2 || r.io.empty())
        {
            LOG_WARN("SD card: unknown ioctlv {}", r.ioctl);
            return { IPC_SUCCESS };
        }
        // the command, the data buffer, and the reply
        return Command(r, 0x80000000 | r.in[0].addr, 0x80000000 | r.in[1].addr, r.in[1].size, 0x80000000 | r.io[0].addr);
    }

private:
    uint32_t Ocr() const { return 0x80FF8000 | (m_sdhc ? 0x40000000 : 0); }

    // The card's CSD register: version 1 (capacity from C_SIZE and C_SIZE_MULT, 2 KiB read
    // blocks) for a standard card, version 2 (C_SIZE in 512 KiB units) for SDHC.
    std::array<uint32_t, 4> Csd() const
    {
        if (m_sdhc)
        {
            uint32_t c = (uint32_t)(m_size / (512 * 1024) - 1);
            return { 0x400E0032, 0x5B590000 | (c >> 16), (c << 16) | 0x7F80, 0x0A400001 };
        }
        uint64_t c = m_size;
        uint32_t mult = 0;
        while (c > 4096) { c >>= 1; mult++; }   // size = (c_size + 1) << (mult + 2 + 11)
        mult = mult >= 13 ? mult - 13 : 0;
        uint32_t cs = (uint32_t)(c ? c - 1 : 0);
        uint32_t w0 = 0x007F0032;                                   // TAAC, NSAC, TRAN_SPEED
        uint32_t w1 = 0x5B5F8000 | (cs >> 2);                         // CCC, READ_BL_LEN 11, partial reads
        uint32_t w2 = (cs << 30) | (7u << 27) | (7u << 24) | (6u << 21) | (6u << 18) | (mult << 15) | (1u << 14) |
                      (0x7Fu << 7);                                   // currents, C_SIZE_MULT, erase
        uint32_t w3 = (1u << 26) | (0xFu << 22) | (1u << 14) | 1;     // R2W, WRITE_BL_LEN, COPY
        return { w0, w1, w2, w3 };
    }

    uint64_t Address(uint32_t arg) const { return m_sdhc ? (uint64_t)arg * 512 : arg; }

    IOSReply Command(const IOSRequest& r, uint32_t in, uint32_t rw, uint32_t rwSize, uint32_t out)
    {
        // the request: command, type, response type, argument, blocks, block size, data
        // address (physical), DMA flag
        uint32_t cmd = Read32(in), arg = Read32(in + 12), blocks = Read32(in + 16), bsize = Read32(in + 20),
                 addr = Read32(in + 24);
        std::lock_guard<std::mutex> g(m_lock);
        // the first commands in the log (the card's setup), to see how far the game got
        static int logged = 0;
        if (logged < 24)
        {
            logged++;
            LOG_INFO("SD card: command {} arg {:08x} blocks {} size {} at {:08x}", cmd, arg, blocks, bsize, addr);
        }
        switch (cmd)
        {
        case GO_IDLE_STATE: Write32(out, 0); break;
        case SEND_RELATIVE_ADDR: Write32(out, 0x9F62); break;
        case SELECT_CARD:
            Write32(out, 0x700);
            Write32(out + 12, 0x900);
            break;
        case SEND_IF_COND: Write32(out, arg); break;   // echoes the voltage and check pattern
        case SEND_CSD:
        {
            auto csd = Csd();
            for (int i = 0; i < 4; i++) Write32(out + 4 * i, csd[i]);
            break;
        }
        case ALL_SEND_CID:
        case SEND_CID:
            Write32(out, 0x80114D1C);
            Write32(out + 4, 0x80080000);
            Write32(out + 8, 0x8007B520);
            Write32(out + 12, 0x80080000);
            break;
        case SEND_STATUS: Write32(out, 0x900); break;
        case SET_BLOCKLEN:
            m_blockLen = arg;
            Write32(out, 0x900);
            break;
        case APP_CMD_NEXT:
        case ACMD_SETBUSWIDTH: Write32(out, 0x920); break;
        case ACMD_SENDOPCOND: Write32(out, Ocr()); break;
        case READ_SINGLE_BLOCK:
        case READ_MULTIPLE_BLOCK:
        {
            uint64_t a = Address(arg);
            uint32_t size = bsize * blocks;
            // (the game's block size and count: their product must fit and lie in RAM)
            if ((uint64_t)bsize * blocks > 0xFFFFFFFFull || !PhysRangeOk(addr, size)) { Write32(out, 0x900); return { -1 }; }
            if (!m_card || _fseeki64(m_card, (int64_t)a, SEEK_SET) != 0 ||
                fread(GuestPtr(0x80000000 | addr), 1, size, m_card) != size)
            {
                LOG_WARN("SD card: read of {} bytes at {:x} failed", size, a);
                Write32(out, 0x900);
                return { -1 };
            }
            Write32(out, 0x900);
            break;
        }
        case WRITE_BLOCK:
        case WRITE_MULTIPLE_BLOCK:
        {
            uint64_t a = Address(arg);
            uint32_t size = bsize * blocks;
            if ((uint64_t)bsize * blocks > 0xFFFFFFFFull || !PhysRangeOk(addr, size)) { Write32(out, 0x900); return { -1 }; }
            const SaveWriting writing;   // (the card is written in place: no write of the game's is cut in two. platform/save_gate.h)
            if (!m_card || _fseeki64(m_card, (int64_t)a, SEEK_SET) != 0 ||
                fwrite(GuestPtr(0x80000000 | addr), 1, size, m_card) != size ||
                fflush(m_card) != 0)   // (at once: the program ends without closing the file, and what is still in its buffer would be lost)
            {
                LOG_WARN("SD card: write of {} bytes at {:x} failed", size, a);
                Write32(out, 0x900);
                return { -1 };
            }
            Write32(out, 0x900);
            break;
        }
        case EVENT_REGISTER:
            // insert/remove notifications: the card never changes while playing, so the
            // request just stays open (replied when it is cancelled)
            if (m_eventRequest) IOS_SendDelayedReply(m_eventRequest, 0);
            m_eventRequest = r.addr;
            return { 0, true };
        case EVENT_UNREGISTER:
            if (m_eventRequest) IOS_SendDelayedReply(m_eventRequest, 0);
            m_eventRequest = 0;
            break;
        default:
            LOG_WARN("SD card: unknown command {} (arg {:08x})", cmd, arg);
            break;
        }
        (void)rw;
        (void)rwSize;
        return { IPC_SUCCESS };
    }

    std::mutex m_lock;
    FILE* m_card = nullptr;
    bool m_emptyLogged = false;
    uint64_t m_size = 0;
    bool m_sdhc = false;
    uint32_t m_status = 0;
    uint32_t m_blockLen = 512;
    uint32_t m_eventRequest = 0;   // an EVENT_REGISTER request left open
    std::array<uint32_t, 0x200 / 4> m_regs{};
};
}   // namespace

// The slot: always there, as on a real Wii; with no card image in the game's data folder it is empty.
std::shared_ptr<IOSDevice> MakeSDIODevice() { return std::make_shared<SDIODevice>(); }
