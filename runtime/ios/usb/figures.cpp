// SPDX-License-Identifier: GPL-3.0-or-later
// The figures on the emulated portal and base (figures.h), as Dolphin's SkylanderPortalWindow
// (LoadSkyfilePath, ClearSlot) and InfinityBaseWindow (LoadFigurePath, ClearFigure) do it
// (DolphinQt, GPL-2.0-or-later).
#include "figures.h"
#include "../../platform/save_gate.h"
#include "figure_file.h"
#include "usb_compat.h"
#include "emulated/skylander.h"
#include "emulated/skylander_figure.h"
#include "emulated/infinity.h"
#include "../../cpu/cpu.h"
#include "../../kernel/pause_gate.h"
#include "../../notices.h"
#include "../../platform/platform.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <format>
#include <memory>
#include <mutex>
#include <thread>

namespace fs = std::filesystem;
using namespace IOS::HLE::USB;

namespace
{
std::string U8(const fs::path& p)
{
    const std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}

// One command at a time (the hub's thread, or the Android app's)
std::mutex s_commands;
// what the hub's slots hold: the file, and the portal's own slot number (Dolphin's m_sky_slots)
std::array<std::shared_ptr<FigureFile>, MAX_SKYLANDERS> s_skyFiles;
std::array<uint8_t, MAX_SKYLANDERS> s_skySlots;
std::array<std::shared_ptr<FigureFile>, 9> s_infFiles;

// what each slot was last said to hold (Figures_Shown; the Android app reads it)
std::mutex s_lock;
std::array<std::string, MAX_SKYLANDERS> s_skyShown;
std::array<std::string, 9> s_infShown;

constexpr const char* Kind(bool sky) { return sky ? "skylander" : "infinity"; }

void Send(bool sky, int slot, const std::string& text) { Platform_ParentSend(std::format("@@hub figure {} {} {}", Kind(sky), slot, text)); }

void Report(bool sky, int slot, const std::string& text)
{
    {
        std::lock_guard g(s_lock);
        (sky ? s_skyShown[slot] : s_infShown[slot]) = text;
    }
    Send(sky, slot, text);
}

// Something didn't work. A slot that still has its figure goes on showing it, so the player is told over the game too
void Failed(bool sky, int slot, const std::string& why)
{
    if (!(sky ? s_skyFiles[slot] : s_infFiles[slot])) return Report(sky, slot, "!" + why);
    Send(sky, slot, "!" + why);
    Notice_Post(NoticeKind::Warning, sky ? "Skylanders portal" : "Infinity base", why);
}

// A figure file's name, for the slot it is on. ("-" and a leading "!" mean something else in a report)
std::string FileName(const fs::path& path)
{
    const std::string name = U8(path.filename());
    return name == "-" || name[0] == '!' ? "\"" + name + "\"" : name;
}

std::string SkylanderName(const FigureFile& file)
{
    // (which one it is stands plainly in the file)
    std::array<u8, FIGURE_SIZE> data;
    file.Read(0, data.data(), data.size());
    const auto [id, var] = Core::System::GetInstance().GetSkylanderPortal().CalculateIDs(data);
    auto it = list_skylanders.find(std::make_pair(id, var));
    if (it != list_skylanders.end()) return it->second;
    return std::format("Unknown (Id:{} Var:{})", id, var);
}

std::shared_ptr<FigureFile> Open(bool sky, int slot, const fs::path& path, std::string& why)
{
    // (told on the game's thread, in the middle of its write: no lock of this file is taken here)
    auto told = [sky, slot](bool saved) {
        const char* text = saved ? "The game's progress on the figure is saved now." :
                                   "The game's progress on the figure couldn't be saved. Is the disk full, or the file's folder "
                                   "gone or write-protected? The figure's file is as it was, and it is tried again.";
        Send(sky, slot, std::string("!") + (saved ? "" : text));   // (the hub's window stops showing it once it is saved)
        Notice_Post(saved ? NoticeKind::Info : NoticeKind::Warning, sky ? "Skylanders portal" : "Infinity base", text);
    };
    return FigureFile::Open(path, sky ? FIGURE_SIZE : INFINITY_NUM_BLOCKS * INFINITY_BLOCK_SIZE, told, why);
}

// Takes a figure off. False: its progress isn't in the file, and the player was only told so now (the next time it
// comes off all the same)
bool TakeOff(bool sky, int slot)
{
    std::shared_ptr<FigureFile>& file = sky ? s_skyFiles[slot] : s_infFiles[slot];
    if (!file) return true;
    static std::shared_ptr<FigureFile> warned;
    if (!file->Save())
    {
        if (warned != file)
        {
            warned = file;
            Failed(sky, slot, "the game's progress on this figure can't be saved, so it stays on. Make room on the disk and take it "
                              "off again. If that doesn't help, it comes off without the progress.");
            return false;
        }
        file->Forget();
    }
    warned.reset();
    if (sky) Core::System::GetInstance().GetSkylanderPortal().RemoveSkylander(s_skySlots[slot]);
    else Core::System::GetInstance().GetInfinityBase().RemoveFigure((FigureUIPosition)slot);
    file.reset();
    return true;
}

// Dolphin's LoadSkyfilePath and InfinityBaseWindow::LoadFigurePath
void PutOn(bool sky, int slot, const fs::path& path)
{
    std::string why;
    std::shared_ptr<FigureFile> file = Open(sky, slot, path, why);
    if (!file) return Failed(sky, slot, why);
    // each slot has the figure in memory: two with one file would write over each other's progress
    auto elsewhere = [&](bool kind, const auto& files) {
        for (int i = 0; i < (int)files.size(); i++)
            if (files[i] && (kind != sky || i != slot) && files[i]->Is(path)) return true;
        return false;
    };
    if (elsewhere(true, s_skyFiles) || elsewhere(false, s_infFiles)) return Failed(sky, slot, "this file is already on another slot");
    if (!TakeOff(sky, slot)) return;
    file = Open(sky, slot, path, why);   // (again: it may have been the one that just came off, with its last progress)
    bool on = false;
    if (file && sky)
    {
        s_skySlots[slot] = Core::System::GetInstance().GetSkylanderPortal().LoadSkylander(std::make_unique<SkylanderFigure>(file));
        on = s_skySlots[slot] != 0xFF;
    }
    else if (file) on = Core::System::GetInstance().GetInfinityBase().LoadFigure(file, (FigureUIPosition)slot);
    if (!on) return Failed(sky, slot, !file ? why : sky ? "the portal couldn't take it" : "the base couldn't take it");
    (sky ? s_skyFiles[slot] : s_infFiles[slot]) = file;
    const std::string name = sky ? SkylanderName(*file) : FileName(path);
    if (sky) LOG_INFO("Skylanders portal: {} put on (slot {})", name, slot + 1);
    else LOG_INFO("Infinity base: a figure put on (position {})", slot);   // (not the file's name: it may say anything)
    Report(sky, slot, name);
}
}   // namespace

bool Figures_Command(const std::string& cmd)
{
    // "<verb> <slot>[ <path>]"
    for (const bool sky : { true, false })
        for (const bool on : { true, false })
        {
            const std::string verb = std::string(Kind(sky)) + (on ? "-load " : "-clear ");
            if (cmd.rfind(verb, 0) != 0) continue;
            const int slot = atoi(cmd.c_str() + verb.size());
            if (slot < 0 || slot >= (int)(sky ? s_skyFiles.size() : s_infFiles.size())) return true;
            std::lock_guard g(s_commands);
            if (on)
            {
                const size_t at = cmd.find(' ', verb.size());
                const std::string path = at == std::string::npos ? "" : cmd.substr(at + 1);
                PutOn(sky, slot, fs::path(std::u8string(path.begin(), path.end())));
            }
            else if (TakeOff(sky, slot)) Report(sky, slot, "-");
            return true;
        }
    return false;
}

std::string Figures_ForLog(const std::string& cmd)
{
    for (const char* verb : { "skylander-load ", "infinity-load " })
        if (cmd.rfind(verb, 0) == 0) return cmd.substr(0, cmd.find(' ', std::string(verb).size())) + " <file>";
    return cmd;
}

void Figures_FinishSaves(uint32_t limitMs)
{
    using namespace std::chrono;
    const auto end = steady_clock::now() + milliseconds(limitMs);
    std::vector<std::shared_ptr<FigureFile>> files;
    {
        std::lock_guard g(s_commands);
        for (const auto& f : s_skyFiles) if (f) files.push_back(f);
        for (const auto& f : s_infFiles) if (f) files.push_back(f);
    }
    // a save is many blocks, a few hundredths of a second apart: it is through when none has come for a while
    constexpr milliseconds kQuiet{ 300 };
    // Paused, or slowed down so far that its next block takes longer than that, the game may be in the middle of one
    // without a sign of it. So whenever it has written to a figure it gets that while at full speed to go on. (Not
    // only if it is paused now: the memory cards' wait, on another thread, may have lifted the pause already.)
    if (std::any_of(files.begin(), files.end(), [](const auto& f) { return f->Written(); }))
    {
        if (Timebase_Speed() < 100) Timebase_SetSpeed(100);
        g_pauseLifted = true;
        std::this_thread::sleep_for(std::min(kQuiet, milliseconds(limitMs)));
    }
    while (steady_clock::now() < end &&
           std::any_of(files.begin(), files.end(), [&](const auto& f) { return f->WrittenWithin(kQuiet); }))
        std::this_thread::sleep_for(milliseconds(10));
    // (this also waits for a block being written right now)
    const SaveWriting writing;   // (all figures: platform/save_gate.h)
    for (const auto& f : files) f->Save();
}

std::vector<std::string> Figures_Shown(bool skylander)
{
    std::lock_guard g(s_lock);
    if (skylander) return { s_skyShown.begin(), s_skyShown.end() };
    return { s_infShown.begin(), s_infShown.end() };
}

fs::path Figures_SkylanderFolder() { return Platform_UserDir() / "skylanders"; }
fs::path Figures_InfinityFolder() { return Platform_UserDir() / "infinity"; }
