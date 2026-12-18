// SPDX-License-Identifier: GPL-2.0-or-later
// The figures on the emulated portal and base (figures.h), as Dolphin's SkylanderPortalWindow
// (LoadSkyfilePath, ClearSlot, CreateSkyfile) and InfinityBaseWindow (LoadFigurePath,
// ClearFigure, CreateFigureDialog) do it (DolphinQt, GPL-2.0-or-later).
#include "figures.h"
#include "usb_compat.h"
#include "emulated/skylander.h"
#include "emulated/skylander_figure.h"
#include "emulated/infinity.h"
#include "../../platform/platform.h"

#include <algorithm>
#include <array>
#include <format>
#include <mutex>
#include <optional>

namespace fs = std::filesystem;
using namespace IOS::HLE::USB;

namespace
{
std::string U8(const fs::path& p)
{
    const std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}

// what the hub's slots hold: the portal's own slot number for each (Dolphin's m_sky_slots)
std::mutex s_lock;
std::array<std::optional<uint8_t>, MAX_SKYLANDERS> s_skySlots;

// what each slot was last said to hold (Figures_Shown; the Android app reads it)
std::array<std::string, MAX_SKYLANDERS> s_skyShown;
std::array<std::string, 9> s_infShown;

void Report(const char* kind, int slot, const std::string& text)
{
    {
        std::lock_guard g(s_lock);
        if (kind[0] == 's' && slot >= 0 && slot < (int)s_skyShown.size()) s_skyShown[slot] = text;
        if (kind[0] == 'i' && slot >= 0 && slot < (int)s_infShown.size()) s_infShown[slot] = text;
    }
    Platform_ParentSend(std::format("@@hub figure {} {} {}", kind, slot, text));
}

std::string SkylanderName(uint16_t id, uint16_t var)
{
    auto it = list_skylanders.find(std::make_pair(id, var));
    if (it != list_skylanders.end()) return it->second.name;
    return std::format("Unknown (Id:{} Var:{})", id, var);
}

void ClearSkylander(int slot)
{
    std::lock_guard g(s_lock);
    if (s_skySlots[slot])
    {
        Core::System::GetInstance().GetSkylanderPortal().RemoveSkylander(*s_skySlots[slot]);
        s_skySlots[slot].reset();
    }
}

// Dolphin's LoadSkyfilePath
void LoadSkylander(int slot, const std::string& path)
{
    File::IOFile file(path, "r+b");
    if (!file)
    {
        Report("skylander", slot, "!can't open the file (it may already be on the portal)");
        return;
    }
    std::array<u8, 0x40 * 0x10> data;
    if (!file.ReadBytes(data.data(), data.size()))
    {
        Report("skylander", slot, "!the file is too small");
        return;
    }
    ClearSkylander(slot);
    auto& portal = Core::System::GetInstance().GetSkylanderPortal();
    const std::pair<u16, u16> ids = portal.CalculateIDs(data);
    const u8 portalSlot = portal.LoadSkylander(std::make_unique<SkylanderFigure>(std::move(file)));
    if (portalSlot == 0xFF)
    {
        Report("skylander", slot, "!the portal couldn't take it");
        return;
    }
    {
        std::lock_guard g(s_lock);
        s_skySlots[slot] = portalSlot;
    }
    LOG_INFO("Skylanders portal: {} put on (slot {})", SkylanderName(ids.first, ids.second), slot + 1);
    Report("skylander", slot, SkylanderName(ids.first, ids.second));
}

// Dolphin's InfinityBaseWindow::LoadFigurePath
void LoadInfinity(int pos, const std::string& path)
{
    File::IOFile file(path, "r+b");
    if (!file)
    {
        Report("infinity", pos, "!can't open the file (it may already be on the base)");
        return;
    }
    std::array<u8, INFINITY_NUM_BLOCKS * INFINITY_BLOCK_SIZE> data;
    if (!file.ReadBytes(data.data(), data.size()))
    {
        Report("infinity", pos, "!the file is too small");
        return;
    }
    auto& base = Core::System::GetInstance().GetInfinityBase();
    base.RemoveFigure((FigureUIPosition)pos);
    const std::string name = base.LoadFigure(data, std::move(file), (FigureUIPosition)pos);
    LOG_INFO("Infinity base: {} put on (position {})", name, pos);
    Report("infinity", pos, name);
}
}   // namespace

bool Figures_Command(const std::string& cmd)
{
    // "<verb> <slot>[ <path>]"
    auto args = [&](size_t skip, int& slot, std::string& path) {
        size_t sp = cmd.find(' ', skip);
        slot = atoi(cmd.c_str() + skip);
        path = sp == std::string::npos ? "" : cmd.substr(sp + 1);
    };
    int slot;
    std::string path;
    if (cmd.rfind("skylander-load ", 0) == 0)
    {
        args(15, slot, path);
        if (slot >= 0 && slot < MAX_SKYLANDERS) LoadSkylander(slot, path);
        return true;
    }
    if (cmd.rfind("skylander-clear ", 0) == 0)
    {
        args(16, slot, path);
        if (slot >= 0 && slot < MAX_SKYLANDERS)
        {
            ClearSkylander(slot);
            Report("skylander", slot, "-");
        }
        return true;
    }
    if (cmd.rfind("infinity-load ", 0) == 0)
    {
        args(14, slot, path);
        if (slot >= 0 && slot <= 8) LoadInfinity(slot, path);
        return true;
    }
    if (cmd.rfind("infinity-clear ", 0) == 0)
    {
        args(15, slot, path);
        if (slot >= 0 && slot <= 8)
        {
            Core::System::GetInstance().GetInfinityBase().RemoveFigure((FigureUIPosition)slot);
            Report("infinity", slot, "-");
        }
        return true;
    }
    return false;
}

const std::vector<SkylanderInfo>& Figures_Skylanders()
{
    static const std::vector<SkylanderInfo> list = [] {
        std::vector<SkylanderInfo> v;
        for (const auto& [ids, data] : list_skylanders) v.push_back({ data.name, ids.first, ids.second });
        std::sort(v.begin(), v.end(), [](const SkylanderInfo& a, const SkylanderInfo& b) { return a.name < b.name; });
        return v;
    }();
    return list;
}

const std::vector<InfinityInfo>& Figures_Infinity()
{
    static const std::vector<InfinityInfo> list = [] {
        std::vector<InfinityInfo> v;
        for (const auto& [name, number] : InfinityBase::GetFigureList()) v.push_back({ name, number });
        std::sort(v.begin(), v.end(), [](const InfinityInfo& a, const InfinityInfo& b) { return a.name < b.name; });
        return v;
    }();
    return list;
}

std::vector<std::string> Figures_Shown(bool skylander)
{
    std::lock_guard g(s_lock);
    if (skylander) return { s_skyShown.begin(), s_skyShown.end() };
    return { s_infShown.begin(), s_infShown.end() };
}

fs::path Figures_SkylanderFolder() { return Platform_UserDir() / "skylanders"; }
fs::path Figures_InfinityFolder() { return Platform_UserDir() / "infinity"; }

bool Figures_CreateSkylander(const fs::path& file, uint16_t id, uint16_t var, std::string& why)
{
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    SkylanderFigure figure(U8(file));
    if (!figure.Create(id, var))
    {
        why = "couldn't make " + U8(file) + " (the figure may already be on the portal)";
        return false;
    }
    figure.Close();
    return true;
}

bool Figures_CreateInfinity(const fs::path& file, uint32_t number, std::string& why)
{
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    if (!Core::System::GetInstance().GetInfinityBase().CreateFigure(U8(file), number))
    {
        why = "couldn't make " + U8(file);
        return false;
    }
    return true;
}
