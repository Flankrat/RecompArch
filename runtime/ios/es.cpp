// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
//
// From Dolphin (https://github.com/dolphin-emu/dolphin) at commit 44f6a70, GPL-2.0-or-later:
// /dev/es, the handlers games call, from Source/Core/Core/IOS/ES/ES.cpp (IOCtlV, GetTitleDirectory,
// GetTitleId, GetDeviceId, GetConsumption, Launch, LaunchBC, DIVerify, CheckKoreaRegion),
// ES/Views.cpp (GetTicketViewCount, GetTicketViews, GetTMDViewSize, GetTMDViews, DIGetTMDViewSize,
// DIGetTMDView, DIGetTicketView, DIGetTMDSize, DIGetTMD, ShouldReturnFakeViewsForIOSes),
// ES/TitleInformation.cpp (GetStoredContentsCount, GetStoredContents, GetTitleCount, GetTitles,
// GetStoredTMDSize, GetStoredTMD, GetOwnedTitleCount, GetOwnedTitles, GetBoot2Version,
// GetSharedContentsCount), the TMD and ticket views of ES/Formats.cpp (TMDReader::IsValid,
// GetRawView, TicketReader::GetRawTicketView) and the console's device ID of IOS/IOSC.cpp.
// RecompArch changes:
// - the title context is the release being played: its TMD and ticket are the installed disc's
//   (tmd.bin, ticket.bin in the game's data folder), its title ID the release's when there is no
//   TMD; it is always active (the game was booted from its disc);
// - "installed" titles are the running title plus those with a title.tmd (or a .tik for
//   tickets) in the NAND folder; nothing is written into the NAND for the running title (Dolphin
//   writes its TMD there at launch);
// - the TMD's and ticket's signatures are not checked, only their sizes;
// - folder and file names under /title and /ticket are read as UTF-8 by a conversion that can't
//   throw; a name that isn't a title ID half (or "<8 hex>.tik") is skipped;
// - Launch: an IOS this program can run reloads IOS (IOS_Reload); any other title (another game,
//   a channel, the system menu) ends the program, as leaving the game does on a console
//   (IOS_LeaveGame);
// - handlers no retail game calls (title installs, exports, content access, signing, deleting)
//   are left out and answer ES_EINVAL with a log line;
// - log lines worded afresh; save states left out.
#include "device.h"
#include "disc.h"
#include "host_utf8.h"

#include "../region.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <format>
#include <fstream>
#include <span>
#include <vector>

namespace IOS::HLE
{
namespace
{
namespace Titles
{
constexpr u64 SYSTEM_MENU = 0x0000000100000002;
constexpr u64 BC = 0x0000000100000100;
}  // namespace Titles

// ---- ES/Formats.cpp: the parts of the TMD and the ticket the views need
constexpr size_t kTmdHeaderSize = 0x1e4;   // sizeof(TMDHeader)
constexpr size_t kContentSize = 36;        // sizeof(Content)
constexpr size_t kContentViewSize = 16;    // Content without its hash
constexpr size_t kTmdVersionOffset = 0x180;
constexpr size_t kTmdTitleIdOffset = 0x18c;
constexpr size_t kTmdGroupIdOffset = 0x198;
constexpr size_t kTmdAccessRightsOffset = 0x1d8;
constexpr size_t kTmdTitleVersionOffset = 0x1dc;
constexpr size_t kTmdNumContentsOffset = 0x1de;
constexpr size_t kTicketSize = 0x2a4;        // sizeof(Ticket)
constexpr size_t kTicketViewSize = 0xd8;     // sizeof(TicketView)
constexpr size_t kTicketVersionOffset = 0x1bc;
constexpr size_t kTicketIdOffset = 0x1d0;

struct TMDReader
{
    std::vector<u8> bytes;

    u16 GetNumContents() const { return bytes.size() >= kTmdHeaderSize ? Common::swap16(&bytes[kTmdNumContentsOffset]) : 0; }
    bool IsValid() const
    {
        if (bytes.size() < kTmdHeaderSize)
            return false;
        if (bytes.size() < kTmdHeaderSize + GetNumContents() * kContentSize)
            return false;
        return true;
    }
    u64 GetTitleId() const { return Common::swap64(&bytes[kTmdTitleIdOffset]); }
    u16 GetGroupId() const { return Common::swap16(&bytes[kTmdGroupIdOffset]); }
    const std::vector<u8>& GetBytes() const { return bytes; }
    std::vector<u8> GetRawView() const
    {
        // Base fields
        std::vector<u8> view(bytes.cbegin() + kTmdVersionOffset, bytes.cbegin() + kTmdAccessRightsOffset);

        const auto version = bytes.cbegin() + kTmdTitleVersionOffset;
        view.insert(view.end(), version, version + sizeof(u16));

        const auto num_contents = bytes.cbegin() + kTmdNumContentsOffset;
        view.insert(view.end(), num_contents, num_contents + sizeof(u16));

        // Content views (same as Content, but without the hash)
        for (size_t i = 0; i < GetNumContents(); ++i)
        {
            const auto content_iterator = bytes.cbegin() + kTmdHeaderSize + i * kContentSize;
            view.insert(view.end(), content_iterator, content_iterator + kContentViewSize);
        }

        return view;
    }
    // the IDs of the contents (Content::id)
    std::vector<u32> GetContentIds() const
    {
        std::vector<u32> ids;
        for (size_t i = 0; i < GetNumContents(); ++i)
            ids.push_back(Common::swap32(&bytes[kTmdHeaderSize + i * kContentSize]));
        return ids;
    }
};

struct TicketReader
{
    std::vector<u8> bytes;

    bool IsValid() const { return !bytes.empty() && bytes.size() % kTicketSize == 0; }
    size_t GetNumberOfTickets() const { return bytes.size() / kTicketSize; }
    std::vector<u8> GetRawTicketView(u32 ticket_num) const
    {
        // A ticket view is composed of a version + part of a ticket starting from the ticket_id field.
        const auto ticket_start = bytes.cbegin() + kTicketSize * ticket_num;
        const auto view_start = ticket_start + kTicketIdOffset;

        std::vector<u8> view(sizeof(u32));
        view[0] = bytes[kTicketSize * ticket_num + kTicketVersionOffset];

        // Copy the rest of the ticket view structure from the ticket.
        view.insert(view.end(), view_start, view_start + (kTicketViewSize - sizeof(u32)));
        return view;
    }
};

// IOSC.cpp DEFAULT_DEVICE_ID: the console ID Dolphin's NAND has
constexpr u32 kDeviceId = 0x0403AC68;

std::vector<u8> ReadHostFile(const std::filesystem::path& p)
{
    std::ifstream f(p, std::ios::binary);
    if (!f) return {};
    return std::vector<u8>(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

std::filesystem::path NandPath(const std::string& nandPath)
{
    const std::string& root = IOS_NandRoot();
    const std::string rel = nandPath.substr(1);
    return std::filesystem::path(std::u8string(root.begin(), root.end())) / std::u8string(rel.begin(), rel.end());
}

// an 8-digit hex folder or file name (a title ID half)
bool IsHex8(const std::string& s)
{
    if (s.size() != 8) return false;
    for (char c : s)
        if (!std::isxdigit((unsigned char)c)) return false;
    return true;
}

bool IsTitleType(u64 title_id, u32 type)
{
    return static_cast<u32>(title_id >> 32) == type;
}
}  // namespace

class ESDevice final : public EmulationDevice
{
public:
    ESDevice(EmulationKernel& ios, const std::string& name) : EmulationDevice(ios, name) {}

    std::optional<IPCReply> IOCtlV(const IOCtlVRequest& request) override;

private:
    enum : u32
    {
        IOCTL_ES_GETDEVICEID = 0x07,
        IOCTL_ES_LAUNCH = 0x08,
        IOCTL_ES_GETOWNEDTITLECNT = 0x0C,
        IOCTL_ES_GETOWNEDTITLES = 0x0D,
        IOCTL_ES_GETTITLECNT = 0x0E,
        IOCTL_ES_GETTITLES = 0x0F,
        IOCTL_ES_GETTITLECONTENTSCNT = 0x10,
        IOCTL_ES_GETTITLECONTENTS = 0x11,
        IOCTL_ES_GETVIEWCNT = 0x12,
        IOCTL_ES_GETVIEWS = 0x13,
        IOCTL_ES_GETTMDVIEWCNT = 0x14,
        IOCTL_ES_GETTMDVIEWS = 0x15,
        IOCTL_ES_GETCONSUMPTION = 0x16,
        IOCTL_ES_DIGETTMDVIEWSIZE = 0x19,
        IOCTL_ES_DIGETTMDVIEW = 0x1A,
        IOCTL_ES_DIGETTICKETVIEW = 0x1B,
        IOCTL_ES_DIVERIFY = 0x1C,
        IOCTL_ES_GETTITLEDIR = 0x1D,
        IOCTL_ES_GETTITLEID = 0x20,
        IOCTL_ES_LAUNCHBC = 0x25,
        IOCTL_ES_GETBOOT2VERSION = 0x2E,
        IOCTL_ES_GETSTOREDCONTENTCNT = 0x32,
        IOCTL_ES_GETSTOREDCONTENTS = 0x33,
        IOCTL_ES_GETSTOREDTMDSIZE = 0x34,
        IOCTL_ES_GETSTOREDTMD = 0x35,
        IOCTL_ES_GETSHAREDCONTENTCNT = 0x36,
        IOCTL_ES_DIGETTMDSIZE = 0x39,
        IOCTL_ES_DIGETTMD = 0x3A,
        IOCTL_ES_DIVERIFY_WITH_VIEW = 0x3B,
        IOCTL_ES_CHECKKOREAREGION = 0x45,
    };

    // ---- the title context (RecompArch: the release being played)
    void LoadTitleContext();
    u64 RunningTitleId();
    TMDReader FindInstalledTMD(u64 title_id);
    TicketReader FindSignedTicket(u64 title_id);
    std::vector<u64> GetInstalledTitles();
    std::vector<u64> GetTitlesWithTickets();
    static bool ShouldReturnFakeViewsForIOSes(u64 title_id);

    IPCReply GetTitleDirectory(const IOCtlVRequest& request);
    IPCReply GetTitleId(const IOCtlVRequest& request);
    IPCReply GetDeviceId(const IOCtlVRequest& request);
    IPCReply GetConsumption(const IOCtlVRequest& request);
    std::optional<IPCReply> Launch(const IOCtlVRequest& request);
    std::optional<IPCReply> LaunchBC(const IOCtlVRequest& request);
    std::optional<IPCReply> LaunchTitle(u64 title_id);
    IPCReply CheckKoreaRegion(const IOCtlVRequest& request);
    IPCReply GetTicketViewCount(const IOCtlVRequest& request);
    IPCReply GetTicketViews(const IOCtlVRequest& request);
    IPCReply GetTMDViewSize(const IOCtlVRequest& request);
    IPCReply GetTMDViews(const IOCtlVRequest& request);
    IPCReply DIGetTMDViewSize(const IOCtlVRequest& request);
    IPCReply DIGetTMDView(const IOCtlVRequest& request);
    IPCReply DIGetTicketView(const IOCtlVRequest& request);
    IPCReply DIGetTMDSize(const IOCtlVRequest& request);
    IPCReply DIGetTMD(const IOCtlVRequest& request);
    IPCReply GetStoredContentsCount(const TMDReader& tmd, const IOCtlVRequest& request);
    IPCReply GetStoredContents(const TMDReader& tmd, const IOCtlVRequest& request);
    IPCReply GetStoredContentsCount(const IOCtlVRequest& request);
    IPCReply GetStoredContents(const IOCtlVRequest& request);
    IPCReply GetTMDStoredContentsCount(const IOCtlVRequest& request);
    IPCReply GetTitleCount(std::span<const u64> titles, const IOCtlVRequest& request);
    IPCReply GetTitles(std::span<const u64> titles, const IOCtlVRequest& request);
    IPCReply GetStoredTMDSize(const IOCtlVRequest& request);
    IPCReply GetStoredTMD(const IOCtlVRequest& request);
    IPCReply GetBoot2Version(const IOCtlVRequest& request);
    IPCReply GetSharedContentsCount(const IOCtlVRequest& request);

    bool m_loaded = false;
    TMDReader m_tmd;         // the running title's (tmd.bin; may be empty)
    TicketReader m_ticket;   // (ticket.bin; may be empty)
};

void ESDevice::LoadTitleContext()
{
    if (m_loaded) return;
    m_loaded = true;
    const std::filesystem::path dir = std::filesystem::path(std::u8string(Disc_DataDir().begin(), Disc_DataDir().end()));
    m_tmd.bytes = ReadHostFile(dir / "tmd.bin");
    m_ticket.bytes = ReadHostFile(dir / "ticket.bin");
    if (!m_tmd.IsValid()) m_tmd.bytes.clear();
    if (!m_ticket.IsValid()) m_ticket.bytes.clear();
    // the PPC's uid and gid, as ES sets them for a title (Dolphin: UpdateUIDAndGID)
    GetEmulationKernel().SetUidForPPC(0x1000);
    if (m_tmd.IsValid()) GetEmulationKernel().SetGidForPPC(m_tmd.GetGroupId());
}

u64 ESDevice::RunningTitleId()
{
    LoadTitleContext();
    if (m_tmd.IsValid()) return m_tmd.GetTitleId();
    return Region_Selected() ? Region_Current().titleId : 0;
}

TMDReader ESDevice::FindInstalledTMD(u64 title_id)
{
    LoadTitleContext();
    if (m_tmd.IsValid() && title_id == m_tmd.GetTitleId()) return m_tmd;
    TMDReader tmd{ReadHostFile(NandPath(std::format("/title/{:08x}/{:08x}/content/title.tmd", (u32)(title_id >> 32), (u32)title_id)))};
    if (!tmd.IsValid()) tmd.bytes.clear();
    return tmd;
}

TicketReader ESDevice::FindSignedTicket(u64 title_id)
{
    LoadTitleContext();
    if (m_ticket.IsValid() && title_id == RunningTitleId()) return m_ticket;
    TicketReader t{ReadHostFile(NandPath(std::format("/ticket/{:08x}/{:08x}.tik", (u32)(title_id >> 32), (u32)title_id)))};
    if (!t.IsValid()) t.bytes.clear();
    return t;
}

// Titles with a title.tmd in the NAND, and the running title (ES/NandUtils.cpp GetInstalledTitles)
std::vector<u64> ESDevice::GetInstalledTitles()
{
    std::vector<u64> titles;
    std::error_code ec;
    for (std::filesystem::directory_iterator hi(NandPath("/title"), ec), end; !ec && hi != end; hi.increment(ec))
    {
        std::error_code e2;
        for (std::filesystem::directory_iterator lo(hi->path(), e2); !e2 && lo != end; lo.increment(e2))
        {
            // (names as UTF-8: one that isn't a title ID half is skipped, never a throw)
            const std::string h = FileNameUtf8(hi->path()), l = FileNameUtf8(lo->path());
            if (!IsHex8(h) || !IsHex8(l)) continue;
            std::error_code e3;
            if (!std::filesystem::is_regular_file(lo->path() / "content" / "title.tmd", e3)) continue;
            titles.push_back((u64)std::stoull(h, nullptr, 16) << 32 | std::stoull(l, nullptr, 16));
        }
    }
    const u64 running = RunningTitleId();
    if (running && std::find(titles.begin(), titles.end(), running) == titles.end()) titles.push_back(running);
    return titles;
}

// Titles with a ticket in the NAND, and the running title when its disc has one
std::vector<u64> ESDevice::GetTitlesWithTickets()
{
    std::vector<u64> titles;
    std::error_code ec;
    for (std::filesystem::directory_iterator hi(NandPath("/ticket"), ec), end; !ec && hi != end; hi.increment(ec))
    {
        std::error_code e2;
        for (std::filesystem::directory_iterator lo(hi->path(), e2); !e2 && lo != end; lo.increment(e2))
        {
            // (names as UTF-8: "<8 hex>.tik", anything else is skipped, never a throw)
            const std::string h = FileNameUtf8(hi->path()), name = FileNameUtf8(lo->path());
            if (!IsHex8(h) || name.size() != 12 || name.compare(8, 4, ".tik") != 0) continue;
            const std::string l = name.substr(0, 8);
            if (!IsHex8(l)) continue;
            titles.push_back((u64)std::stoull(h, nullptr, 16) << 32 | std::stoull(l, nullptr, 16));
        }
    }
    LoadTitleContext();
    const u64 running = RunningTitleId();
    if (m_ticket.IsValid() && std::find(titles.begin(), titles.end(), running) == titles.end())
        titles.push_back(running);
    return titles;
}

// HACK (Dolphin's): IOSes are faked for disc titles booted from the game list, as every game here is
bool ESDevice::ShouldReturnFakeViewsForIOSes(u64 title_id)
{
    const bool ios = IsTitleType(title_id, 0x00000001) && title_id != Titles::SYSTEM_MENU;
    return ios;
}

std::optional<IPCReply> ESDevice::IOCtlV(const IOCtlVRequest& request)
{
    switch (request.request)
    {
    case IOCTL_ES_GETDEVICEID:
        return GetDeviceId(request);
    case IOCTL_ES_GETTITLEDIR:
        return GetTitleDirectory(request);
    case IOCTL_ES_GETTITLEID:
        return GetTitleId(request);
    case IOCTL_ES_DIVERIFY:
    case IOCTL_ES_DIVERIFY_WITH_VIEW:
        // This is technically an ioctlv in IOS's ES, but it is an internal API which cannot be
        // used from the PowerPC (for unpatched and up-to-date IOSes anyway).
        return IPCReply(ES_EINVAL);
    case IOCTL_ES_GETOWNEDTITLECNT:
        return GetTitleCount(GetTitlesWithTickets(), request);
    case IOCTL_ES_GETOWNEDTITLES:
        return GetTitles(GetTitlesWithTickets(), request);
    case IOCTL_ES_GETTITLECNT:
        return GetTitleCount(GetInstalledTitles(), request);
    case IOCTL_ES_GETTITLES:
        return GetTitles(GetInstalledTitles(), request);
    case IOCTL_ES_GETTITLECONTENTSCNT:
        return GetStoredContentsCount(request);
    case IOCTL_ES_GETTITLECONTENTS:
        return GetStoredContents(request);
    case IOCTL_ES_GETSTOREDCONTENTCNT:
        return GetTMDStoredContentsCount(request);
    case IOCTL_ES_GETSHAREDCONTENTCNT:
        return GetSharedContentsCount(request);
    case IOCTL_ES_GETVIEWCNT:
        return GetTicketViewCount(request);
    case IOCTL_ES_GETVIEWS:
        return GetTicketViews(request);
    case IOCTL_ES_DIGETTICKETVIEW:
        return DIGetTicketView(request);
    case IOCTL_ES_GETTMDVIEWCNT:
        return GetTMDViewSize(request);
    case IOCTL_ES_GETTMDVIEWS:
        return GetTMDViews(request);
    case IOCTL_ES_DIGETTMDVIEWSIZE:
        return DIGetTMDViewSize(request);
    case IOCTL_ES_DIGETTMDVIEW:
        return DIGetTMDView(request);
    case IOCTL_ES_DIGETTMDSIZE:
        return DIGetTMDSize(request);
    case IOCTL_ES_DIGETTMD:
        return DIGetTMD(request);
    case IOCTL_ES_GETCONSUMPTION:
        return GetConsumption(request);
    case IOCTL_ES_GETSTOREDTMDSIZE:
        return GetStoredTMDSize(request);
    case IOCTL_ES_GETSTOREDTMD:
        return GetStoredTMD(request);
    case IOCTL_ES_LAUNCH:
        return Launch(request);
    case IOCTL_ES_LAUNCHBC:
        return LaunchBC(request);
    case IOCTL_ES_CHECKKOREAREGION:
        return CheckKoreaRegion(request);
    case IOCTL_ES_GETBOOT2VERSION:
        return GetBoot2Version(request);
    default:
        WARN_LOG_FMT(IOS_ES, "/dev/es: ioctlv {:#x} is not handled here ({} in, {} io vectors); answered invalid",
                     request.request, request.in_vectors.size(), request.io_vectors.size());
        return IPCReply(ES_EINVAL);
    }
}

// ---- ES.cpp

IPCReply ESDevice::GetTitleDirectory(const IOCtlVRequest& request)
{
    if (!request.HasNumberOfValidVectors(1, 1))
        return IPCReply(ES_EINVAL);

    auto& system = GetSystem();
    auto& memory = system.GetMemory();

    const u64 title_id = memory.Read_U64(request.in_vectors[0].address);
    const auto path = std::format("/title/{:08x}/{:08x}/data", static_cast<u32>(title_id >> 32), static_cast<u32>(title_id));

    const auto path_dst = request.io_vectors[0].address;
    memory.CopyToEmu(path_dst, path.data(), path.size());

    INFO_LOG_FMT(IOS_ES, "/dev/es: the data folder of {:016x} is {}", title_id, path);
    return IPCReply(IPC_SUCCESS);
}

IPCReply ESDevice::GetTitleId(const IOCtlVRequest& request)
{
    if (!request.HasNumberOfValidVectors(0, 1))
        return IPCReply(ES_EINVAL);

    const u64 title_id = RunningTitleId();
    if (!title_id)
        return IPCReply(ES_EINVAL);

    auto& system = GetSystem();
    auto& memory = system.GetMemory();

    memory.Write_U64(title_id, request.io_vectors[0].address);
    INFO_LOG_FMT(IOS_ES, "/dev/es: running title {:08x}-{:08x}", static_cast<u32>(title_id >> 32),
                 static_cast<u32>(title_id));
    return IPCReply(IPC_SUCCESS);
}

IPCReply ESDevice::GetDeviceId(const IOCtlVRequest& request)
{
    if (!request.HasNumberOfValidVectors(0, 1) || request.io_vectors[0].size != sizeof(u32))
        return IPCReply(ES_EINVAL);

    auto& system = GetSystem();
    auto& memory = system.GetMemory();
    memory.Write_U32(kDeviceId, request.io_vectors[0].address);
    return IPCReply(IPC_SUCCESS);
}

IPCReply ESDevice::GetConsumption(const IOCtlVRequest& request)
{
    if (!request.HasNumberOfValidVectors(1, 2))
        return IPCReply(ES_EINVAL);

    // This is at least what crediar's ES module does
    auto& system = GetSystem();
    auto& memory = system.GetMemory();
    memory.Write_U32(0, request.io_vectors[1].address);
    return IPCReply(IPC_SUCCESS);
}

std::optional<IPCReply> ESDevice::Launch(const IOCtlVRequest& request)
{
    if (!request.HasNumberOfValidVectors(2, 0))
        return IPCReply(ES_EINVAL);

    auto& system = GetSystem();
    auto& memory = system.GetMemory();

    const u64 title_id = memory.Read_U64(request.in_vectors[0].address);
    INFO_LOG_FMT(IOS_ES, "/dev/es: launch {:016x}", title_id);
    return LaunchTitle(title_id);
}

std::optional<IPCReply> ESDevice::LaunchBC(const IOCtlVRequest& request)
{
    if (!request.HasNumberOfValidVectors(0, 0))
        return IPCReply(ES_EINVAL);

    // Here, IOS checks the clock speed and prevents ioctlv 0x25 from being used in GC mode.
    // An alternative way to do this is to check whether the current active IOS is MIOS.
    if (GetEmulationKernel().GetVersion() == 0x101)
        return IPCReply(ES_EINVAL);

    return LaunchTitle(Titles::BC);
}

// (RecompArch) an IOS reloads IOS; anything else leaves the game. In both cases the request is
// not answered (ES_LAUNCH: IOS restarts; nothing is written to the command buffer)
std::optional<IPCReply> ESDevice::LaunchTitle(u64 title_id)
{
    if (IsTitleType(title_id, 0x00000001) && title_id != Titles::SYSTEM_MENU && IOS_Reload(title_id))
        return std::nullopt;
    IOS_LeaveGame(std::format("title {:08x}-{:08x}", (u32)(title_id >> 32), (u32)title_id));
}

IPCReply ESDevice::CheckKoreaRegion(const IOCtlVRequest& request)
{
    if (!request.HasNumberOfValidVectors(0, 0))
        return IPCReply(ES_EINVAL);

    // IOS70 has this to let system menu 4.2 check if the console is region changed. it returns
    // -1017 if the IOS didn't find the Korean keys and 0 if it does. 0 leads to a error 003
    return IPCReply(ES_EINVAL);
}

// ---- Views.cpp

IPCReply ESDevice::GetTicketViewCount(const IOCtlVRequest& request)
{
    if (!request.HasNumberOfValidVectors(1, 1))
        return IPCReply(ES_EINVAL);

    auto& system = GetSystem();
    auto& memory = system.GetMemory();

    const u64 TitleID = memory.Read_U64(request.in_vectors[0].address);

    const TicketReader ticket = FindSignedTicket(TitleID);
    u32 view_count = ticket.IsValid() ? static_cast<u32>(ticket.GetNumberOfTickets()) : 0;

    if (!IsEmulated(TitleID))
    {
        view_count = 0;
        WARN_LOG_FMT(IOS_ES, "/dev/es: IOS title {:016x} can't run here: no ticket views", TitleID);
    }
    else if (ShouldReturnFakeViewsForIOSes(TitleID))
    {
        view_count = 1;
    }

    memory.Write_U32(view_count, request.io_vectors[0].address);
    return IPCReply(IPC_SUCCESS);
}

IPCReply ESDevice::GetTicketViews(const IOCtlVRequest& request)
{
    if (!request.HasNumberOfValidVectors(2, 1))
        return IPCReply(ES_EINVAL);

    auto& system = GetSystem();
    auto& memory = system.GetMemory();

    const u64 TitleID = memory.Read_U64(request.in_vectors[0].address);
    const u32 maxViews = memory.Read_U32(request.in_vectors[1].address);

    const TicketReader ticket = FindSignedTicket(TitleID);

    if (!IsEmulated(TitleID))
    {
        WARN_LOG_FMT(IOS_ES, "/dev/es: IOS title {:016x} can't run here: no ticket views", TitleID);
    }
    else if (ticket.IsValid())
    {
        u32 number_of_views = std::min(maxViews, static_cast<u32>(ticket.GetNumberOfTickets()));
        for (u32 view = 0; view < number_of_views; ++view)
        {
            const std::vector<u8> ticket_view = ticket.GetRawTicketView(view);
            memory.CopyToEmu(request.io_vectors[0].address + view * (u32)kTicketViewSize, ticket_view.data(),
                             ticket_view.size());
        }
    }
    else if (ShouldReturnFakeViewsForIOSes(TitleID))
    {
        memory.Memset(request.io_vectors[0].address, 0, kTicketViewSize);
    }

    return IPCReply(IPC_SUCCESS);
}

IPCReply ESDevice::GetTMDViewSize(const IOCtlVRequest& request)
{
    if (!request.HasNumberOfValidVectors(1, 1))
        return IPCReply(ES_EINVAL);

    auto& system = GetSystem();
    auto& memory = system.GetMemory();

    const u64 TitleID = memory.Read_U64(request.in_vectors[0].address);
    const TMDReader tmd = FindInstalledTMD(TitleID);

    if (!tmd.IsValid())
        return IPCReply(FS_ENOENT);

    const u32 view_size = static_cast<u32>(tmd.GetRawView().size());
    memory.Write_U32(view_size, request.io_vectors[0].address);
    return IPCReply(IPC_SUCCESS);
}

IPCReply ESDevice::GetTMDViews(const IOCtlVRequest& request)
{
    auto& system = GetSystem();
    auto& memory = system.GetMemory();

    if (!request.HasNumberOfValidVectors(2, 1) || request.in_vectors[0].size != sizeof(u64) ||
        request.in_vectors[1].size != sizeof(u32) ||
        memory.Read_U32(request.in_vectors[1].address) != request.io_vectors[0].size)
    {
        return IPCReply(ES_EINVAL);
    }

    const u64 title_id = memory.Read_U64(request.in_vectors[0].address);
    const TMDReader tmd = FindInstalledTMD(title_id);

    if (!tmd.IsValid())
        return IPCReply(FS_ENOENT);

    const std::vector<u8> raw_view = tmd.GetRawView();
    if (request.io_vectors[0].size < raw_view.size())
        return IPCReply(ES_EINVAL);

    memory.CopyToEmu(request.io_vectors[0].address, raw_view.data(), raw_view.size());
    return IPCReply(IPC_SUCCESS);
}

IPCReply ESDevice::DIGetTMDViewSize(const IOCtlVRequest& request)
{
    if (!request.HasNumberOfValidVectors(1, 1))
        return IPCReply(ES_EINVAL);

    // Sanity check the TMD size.
    if (request.in_vectors[0].size >= 4 * 1024 * 1024)
        return IPCReply(ES_EINVAL);

    if (request.io_vectors[0].size != sizeof(u32))
        return IPCReply(ES_EINVAL);

    auto& system = GetSystem();
    auto& memory = system.GetMemory();

    const bool has_tmd = request.in_vectors[0].size != 0;
    size_t tmd_view_size = 0;

    if (has_tmd)
    {
        std::vector<u8> tmd_bytes(request.in_vectors[0].size);
        memory.CopyFromEmu(tmd_bytes.data(), request.in_vectors[0].address, tmd_bytes.size());
        const TMDReader tmd{std::move(tmd_bytes)};

        // Yes, this returns -1017, not ES_INVALID_TMD.
        // IOS simply checks whether the TMD has all required content entries.
        if (!tmd.IsValid())
            return IPCReply(ES_EINVAL);

        tmd_view_size = tmd.GetRawView().size();
    }
    else
    {
        // If no TMD was passed in and no title is active, IOS returns -1017.
        LoadTitleContext();
        if (!m_tmd.IsValid())
            return IPCReply(ES_EINVAL);

        tmd_view_size = m_tmd.GetRawView().size();
    }

    memory.Write_U32(static_cast<u32>(tmd_view_size), request.io_vectors[0].address);
    return IPCReply(IPC_SUCCESS);
}

IPCReply ESDevice::DIGetTMDView(const IOCtlVRequest& request)
{
    if (!request.HasNumberOfValidVectors(2, 1))
        return IPCReply(ES_EINVAL);

    // Sanity check the TMD size.
    if (request.in_vectors[0].size >= 4 * 1024 * 1024)
        return IPCReply(ES_EINVAL);

    auto& system = GetSystem();
    auto& memory = system.GetMemory();

    // Check whether the TMD view size is consistent.
    if (request.in_vectors[1].size != sizeof(u32) ||
        memory.Read_U32(request.in_vectors[1].address) != request.io_vectors[0].size)
    {
        return IPCReply(ES_EINVAL);
    }

    const bool has_tmd = request.in_vectors[0].size != 0;
    std::vector<u8> tmd_view;

    if (has_tmd)
    {
        std::vector<u8> tmd_bytes(request.in_vectors[0].size);
        memory.CopyFromEmu(tmd_bytes.data(), request.in_vectors[0].address, tmd_bytes.size());
        const TMDReader tmd{std::move(tmd_bytes)};

        if (!tmd.IsValid())
            return IPCReply(ES_EINVAL);

        tmd_view = tmd.GetRawView();
    }
    else
    {
        // If no TMD was passed in and no title is active, IOS returns -1017.
        LoadTitleContext();
        if (!m_tmd.IsValid())
            return IPCReply(ES_EINVAL);

        tmd_view = m_tmd.GetRawView();
    }

    if (tmd_view.size() > request.io_vectors[0].size)
        return IPCReply(ES_EINVAL);

    memory.CopyToEmu(request.io_vectors[0].address, tmd_view.data(), tmd_view.size());
    return IPCReply(IPC_SUCCESS);
}

IPCReply ESDevice::DIGetTicketView(const IOCtlVRequest& request)
{
    if (!request.HasNumberOfValidVectors(1, 1) || request.io_vectors[0].size != kTicketViewSize)
        return IPCReply(ES_EINVAL);

    const bool has_ticket_vector = request.in_vectors[0].size == kTicketSize;

    // This ioctlv takes either a signed ticket or no ticket, in which case the ticket size must be 0.
    if (!has_ticket_vector && request.in_vectors[0].size != 0)
        return IPCReply(ES_EINVAL);

    auto& system = GetSystem();
    auto& memory = system.GetMemory();

    std::vector<u8> view;

    // If no ticket was passed in, IOS returns the ticket view for the current title.
    // Of course, this returns -1017 if no title is active and no ticket is passed.
    if (!has_ticket_vector)
    {
        LoadTitleContext();
        if (!m_ticket.IsValid())
            return IPCReply(ES_EINVAL);

        view = m_ticket.GetRawTicketView(0);
    }
    else
    {
        std::vector<u8> ticket_bytes(request.in_vectors[0].size);
        memory.CopyFromEmu(ticket_bytes.data(), request.in_vectors[0].address, ticket_bytes.size());
        const TicketReader ticket{std::move(ticket_bytes)};

        view = ticket.GetRawTicketView(0);
    }

    memory.CopyToEmu(request.io_vectors[0].address, view.data(), view.size());
    return IPCReply(IPC_SUCCESS);
}

IPCReply ESDevice::DIGetTMDSize(const IOCtlVRequest& request)
{
    if (!request.HasNumberOfValidVectors(0, 1) || request.io_vectors[0].size != sizeof(u32))
        return IPCReply(ES_EINVAL);

    LoadTitleContext();
    if (!m_tmd.IsValid())
        return IPCReply(ES_EINVAL);

    auto& system = GetSystem();
    auto& memory = system.GetMemory();
    memory.Write_U32(static_cast<u32>(m_tmd.GetBytes().size()), request.io_vectors[0].address);
    return IPCReply(IPC_SUCCESS);
}

IPCReply ESDevice::DIGetTMD(const IOCtlVRequest& request)
{
    if (!request.HasNumberOfValidVectors(1, 1) || request.in_vectors[0].size != sizeof(u32))
        return IPCReply(ES_EINVAL);

    auto& system = GetSystem();
    auto& memory = system.GetMemory();

    const u32 tmd_size = memory.Read_U32(request.in_vectors[0].address);
    if (tmd_size != request.io_vectors[0].size)
        return IPCReply(ES_EINVAL);

    LoadTitleContext();
    if (!m_tmd.IsValid())
        return IPCReply(ES_EINVAL);

    const std::vector<u8>& tmd_bytes = m_tmd.GetBytes();

    if (static_cast<u32>(tmd_bytes.size()) > tmd_size)
        return IPCReply(ES_EINVAL);

    memory.CopyToEmu(request.io_vectors[0].address, tmd_bytes.data(), tmd_bytes.size());
    return IPCReply(IPC_SUCCESS);
}

// ---- TitleInformation.cpp
// (RecompArch: every content listed in a TMD counts as stored; Dolphin checks the content files)

// Used by the GetStoredContents ioctlvs. This assumes that the first output vector
// is used for the content count (u32).
IPCReply ESDevice::GetStoredContentsCount(const TMDReader& tmd, const IOCtlVRequest& request)
{
    if (request.io_vectors[0].size != sizeof(u32) || !tmd.IsValid())
        return IPCReply(ES_EINVAL);

    const u16 num_contents = static_cast<u16>(tmd.GetContentIds().size());
    auto& system = GetSystem();
    auto& memory = system.GetMemory();
    memory.Write_U32(num_contents, request.io_vectors[0].address);
    return IPCReply(IPC_SUCCESS);
}

// Used by the GetStoredContents ioctlvs. This assumes that the second input vector is used
// for the content count and the output vector is used to store a list of content IDs (u32s).
IPCReply ESDevice::GetStoredContents(const TMDReader& tmd, const IOCtlVRequest& request)
{
    if (!tmd.IsValid())
        return IPCReply(ES_EINVAL);

    auto& system = GetSystem();
    auto& memory = system.GetMemory();
    if (request.in_vectors[1].size != sizeof(u32) ||
        request.io_vectors[0].size != memory.Read_U32(request.in_vectors[1].address) * sizeof(u32))
    {
        return IPCReply(ES_EINVAL);
    }

    const auto contents = tmd.GetContentIds();
    const u32 max_content_count = memory.Read_U32(request.in_vectors[1].address);
    for (u32 i = 0; i < std::min(static_cast<u32>(contents.size()), max_content_count); ++i)
        memory.Write_U32(contents[i], request.io_vectors[0].address + i * sizeof(u32));

    return IPCReply(IPC_SUCCESS);
}

IPCReply ESDevice::GetStoredContentsCount(const IOCtlVRequest& request)
{
    if (!request.HasNumberOfValidVectors(1, 1) || request.in_vectors[0].size != sizeof(u64))
        return IPCReply(ES_EINVAL);

    auto& system = GetSystem();
    auto& memory = system.GetMemory();
    const u64 title_id = memory.Read_U64(request.in_vectors[0].address);
    const TMDReader tmd = FindInstalledTMD(title_id);
    if (!tmd.IsValid())
        return IPCReply(FS_ENOENT);
    return GetStoredContentsCount(tmd, request);
}

IPCReply ESDevice::GetStoredContents(const IOCtlVRequest& request)
{
    if (!request.HasNumberOfValidVectors(2, 1) || request.in_vectors[0].size != sizeof(u64))
        return IPCReply(ES_EINVAL);

    auto& system = GetSystem();
    auto& memory = system.GetMemory();
    const u64 title_id = memory.Read_U64(request.in_vectors[0].address);
    const TMDReader tmd = FindInstalledTMD(title_id);
    if (!tmd.IsValid())
        return IPCReply(FS_ENOENT);
    return GetStoredContents(tmd, request);
}

IPCReply ESDevice::GetTMDStoredContentsCount(const IOCtlVRequest& request)
{
    if (!request.HasNumberOfValidVectors(1, 1))
        return IPCReply(ES_EINVAL);

    std::vector<u8> tmd_bytes(request.in_vectors[0].size);
    auto& system = GetSystem();
    auto& memory = system.GetMemory();
    memory.CopyFromEmu(tmd_bytes.data(), request.in_vectors[0].address, tmd_bytes.size());
    return GetStoredContentsCount(TMDReader{std::move(tmd_bytes)}, request);
}

IPCReply ESDevice::GetTitleCount(std::span<const u64> titles, const IOCtlVRequest& request)
{
    if (!request.HasNumberOfValidVectors(0, 1) || request.io_vectors[0].size != 4)
        return IPCReply(ES_EINVAL);

    auto& system = GetSystem();
    auto& memory = system.GetMemory();
    memory.Write_U32(static_cast<u32>(titles.size()), request.io_vectors[0].address);

    return IPCReply(IPC_SUCCESS);
}

IPCReply ESDevice::GetTitles(std::span<const u64> titles, const IOCtlVRequest& request)
{
    if (!request.HasNumberOfValidVectors(1, 1))
        return IPCReply(ES_EINVAL);

    auto& system = GetSystem();
    auto& memory = system.GetMemory();
    const size_t max_count = memory.Read_U32(request.in_vectors[0].address);
    for (size_t i = 0; i < std::min(max_count, titles.size()); i++)
        memory.Write_U64(titles[i], request.io_vectors[0].address + static_cast<u32>(i) * sizeof(u64));
    return IPCReply(IPC_SUCCESS);
}

IPCReply ESDevice::GetStoredTMDSize(const IOCtlVRequest& request)
{
    if (!request.HasNumberOfValidVectors(1, 1))
        return IPCReply(ES_EINVAL);

    auto& system = GetSystem();
    auto& memory = system.GetMemory();

    const u64 title_id = memory.Read_U64(request.in_vectors[0].address);
    const TMDReader tmd = FindInstalledTMD(title_id);
    if (!tmd.IsValid())
        return IPCReply(FS_ENOENT);

    const u32 tmd_size = static_cast<u32>(tmd.GetBytes().size());
    memory.Write_U32(tmd_size, request.io_vectors[0].address);
    return IPCReply(IPC_SUCCESS);
}

IPCReply ESDevice::GetStoredTMD(const IOCtlVRequest& request)
{
    if (!request.HasNumberOfValidVectors(2, 1))
        return IPCReply(ES_EINVAL);

    auto& system = GetSystem();
    auto& memory = system.GetMemory();

    const u64 title_id = memory.Read_U64(request.in_vectors[0].address);
    const TMDReader tmd = FindInstalledTMD(title_id);
    if (!tmd.IsValid())
        return IPCReply(FS_ENOENT);

    const std::vector<u8>& raw_tmd = tmd.GetBytes();
    if (raw_tmd.size() != request.io_vectors[0].size)
        return IPCReply(ES_EINVAL);

    memory.CopyToEmu(request.io_vectors[0].address, raw_tmd.data(), raw_tmd.size());
    return IPCReply(IPC_SUCCESS);
}

IPCReply ESDevice::GetBoot2Version(const IOCtlVRequest& request)
{
    if (!request.HasNumberOfValidVectors(0, 1))
        return IPCReply(ES_EINVAL);

    // as of 26/02/2012, this was latest bootmii version
    auto& system = GetSystem();
    auto& memory = system.GetMemory();
    memory.Write_U32(4, request.io_vectors[0].address);
    return IPCReply(IPC_SUCCESS);
}

IPCReply ESDevice::GetSharedContentsCount(const IOCtlVRequest& request)
{
    if (!request.HasNumberOfValidVectors(0, 1) || request.io_vectors[0].size != sizeof(u32))
        return IPCReply(ES_EINVAL);

    // (RecompArch: no shared contents in the NAND)
    auto& system = GetSystem();
    auto& memory = system.GetMemory();
    memory.Write_U32(0, request.io_vectors[0].address);
    return IPCReply(IPC_SUCCESS);
}

namespace
{
std::shared_ptr<ESDevice> s_es;
}  // namespace
}  // namespace IOS::HLE

std::shared_ptr<IOSDevice> MakeESDevice()
{
    using namespace IOS::HLE;
    if (!s_es)
        s_es = std::make_shared<ESDevice>(EmulationKernel::Get(), "/dev/es");
    return std::make_shared<HleDeviceFile>(s_es, "/dev/es");
}
