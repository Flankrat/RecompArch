// SPDX-License-Identifier: GPL-2.0-or-later
// The Mods > Gecko codes tab: the game's codes from gecko/<game ID>.ini next to the program
// (runtime/gecko/gecko_list.h), a checkbox per code, and a button that downloads every code
// the Gecko code database has for the game, like Dolphin's "Download Codes".
#include "gecko_ui.h"
#include "../gecko/gecko_list.h"
#include "../log.h"
#include "../net/http.h"
#include "../game_folder.h"
#include "../platform/platform.h"
#include "../platform/ui.h"

#include <imgui.h>

#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>
#include <thread>

namespace fs = std::filesystem;

namespace
{
std::string s_id;                       // game ID the list below is for
std::vector<GeckoListCode> s_codes;
std::string s_original;                 // the file as last read/written (its other sections are kept)
std::string s_message;
bool s_messageOk = true;

// a download running on its own thread
struct Download
{
    std::thread thread;
    std::atomic<bool> done{ false };
    std::string body, error;
    bool ok = false;
    std::string gameId;
    ~Download() { if (thread.joinable()) thread.join(); }   // quitting during a download
};
std::unique_ptr<Download> s_download;

fs::path Dir() { return GameFolder_Current() / "gecko"; }   // the game's own folder in the hub
fs::path File() { return Dir() / (s_id + ".ini"); }

void Load()
{
    std::ifstream f(File(), std::ios::binary);
    s_original = f ? std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>()) : "";
    s_codes = GeckoList_ParseIni(s_original);
}

// writes the list (to <file>.tmp, then renamed over the old one)
bool Save()
{
    std::error_code ec;
    fs::create_directories(Dir(), ec);
    std::string text = GeckoList_WriteIni(s_original, s_codes);
    fs::path tmp = File();
    tmp += ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        f << text;
        if (!f)
        {
            s_message = "Couldn't write " + File().string();
            s_messageOk = false;
            return false;
        }
    }
    fs::rename(tmp, File(), ec);
    if (ec)
    {
        s_message = "Couldn't write " + File().string() + ": " + ec.message();
        s_messageOk = false;
        return false;
    }
    s_original = text;
    return true;
}

void StartDownload()
{
    s_download = std::make_unique<Download>();
    Download* d = s_download.get();
    d->gameId = s_id;
    d->thread = std::thread([d] {
        d->ok = Http_Get(kGeckoDownloadUrl + d->gameId, d->body, d->error);
        d->done = true;
    });
    s_message = "Downloading codes for " + s_id + "...";
    s_messageOk = true;
}

void FinishDownload()
{
    if (!s_download || !s_download->done) return;
    s_download->thread.join();
    std::unique_ptr<Download> d = std::move(s_download);
    if (d->gameId != s_id) return;   // the game changed meanwhile
    std::vector<GeckoListCode> got;
    std::string error;
    if (!d->ok)
    {
        // the database answers 404 for a game it has no codes for
        bool none = d->error.find("status 404") != std::string::npos;
        s_message = none ? "The code database has no codes for " + s_id + "."
                         : "Couldn't download codes: " + d->error;
        s_messageOk = false;
        LOG_WARN("Gecko: download for {}: {}", s_id, d->error);
        return;
    }
    if (!GeckoList_ParseDownload(d->body, s_id, got, error))
    {
        s_message = "Couldn't use the download: " + error + ".";
        s_messageOk = false;
        return;
    }
    Load();   // the file may have changed since it was read
    int added = 0, updated = 0;
    GeckoList_Merge(s_codes, got, added, updated);
    if ((added || updated) && !Save()) return;
    s_message = std::format("{} codes in the database: {} new, {} updated. New codes start turned off.", got.size(),
                            added, updated);
    s_messageOk = true;
    LOG_INFO("Gecko: downloaded {} codes for {} ({} new, {} updated)", got.size(), s_id, added, updated);
}

std::string Join(const std::vector<std::string>& v)
{
    std::string s;
    for (auto& x : v) s += (s.empty() ? "" : "\n") + x;
    return s;
}

// The last item's help is wanted while the mouse is over it, or while it holds focus and the
// keyboard/controller cursor is showing. A clicked control keeps ImGui focus after the mouse moves
// on, so focus alone would keep its help up; the rest of the Mods tab and the settings screens
// follow the same rule.
bool ItemWantsHelp(ImGuiHoveredFlags hoverFlags = ImGuiHoveredFlags_None)
{
    return ImGui::IsItemHovered(hoverFlags) || (ImGui::IsItemFocused() && ImGui::GetIO().NavVisible);
}
}   // namespace

void GeckoUI_Draw(SettingsHost host, const std::string& gameId, std::string& help)
{
    if (gameId.empty())
    {
        ImGui::TextDisabled("Install the game first.");
        return;
    }
    if (gameId != s_id)
    {
        s_id = gameId;
        s_message.clear();
        Load();
    }
    // test aid: RECOMP_GECKO_AUTODOWNLOAD=1 presses "Download codes" once
    static bool autoDownload = getenv("RECOMP_GECKO_AUTODOWNLOAD") != nullptr;
    if (autoDownload && !s_download)
    {
        autoDownload = false;
        StartDownload();
    }
    FinishDownload();

    ImGui::TextWrapped("Cheats and tweaks as Gecko codes, the format Dolphin uses. They are kept in "
                       "gecko/%s.ini next to the program, where a Dolphin game settings file works too.",
                       s_id.c_str());
    if (host == SettingsHost::InGame) ImGui::TextDisabled("Changes apply the next time the game starts.");

    ImGui::BeginDisabled(s_download != nullptr);
    if (ImGui::Button("Download codes")) StartDownload();
    ImGui::EndDisabled();
    if (ItemWantsHelp(ImGuiHoveredFlags_AllowWhenDisabled))
        help = "Get every code the Gecko code database (codes.rc24.xyz, where Dolphin gets them too) has for " + s_id +
               ". Codes you already have are kept; new ones are added turned off.";
    ImGui::SameLine();
    if (ImGui::Button("Open the folder"))
    {
        std::error_code ec;
        fs::create_directories(Dir(), ec);
        Shell_OpenFolder(Dir());
    }
    if (ItemWantsHelp())
        help = "Edit the code file by hand, or put a Dolphin game settings file (" + s_id + ".ini) here.";
    if (!s_message.empty())
        ImGui::TextColored(s_messageOk ? ImVec4(0.45f, 0.80f, 0.40f, 1) : ImVec4(0.90f, 0.55f, 0.30f, 1), "%s",
                           s_message.c_str());

    if (s_codes.empty())
    {
        ImGui::TextDisabled("No codes yet.");
        return;
    }
    bool changed = false;
    if (ImGui::BeginTable("gecko", 2, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_RowBg))
    {
        for (size_t i = 0; i < s_codes.size(); i++)
        {
            GeckoListCode& c = s_codes[i];
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::PushID((int)i);
            bool values = c.NeedsValues();
            ImGui::BeginDisabled(values && !c.enabled);   // can always be turned off
            if (ImGui::Checkbox(c.name.c_str(), &c.enabled)) changed = true;
            ImGui::EndDisabled();
            std::string tip = c.name + (c.creator.empty() ? "" : " (by " + c.creator + ")");
            if (!c.notes.empty()) tip += "\n\n" + Join(c.notes);
            if (values) tip += "\n\nThis code has a value to fill in (letters such as XXXX in its lines): edit it in the "
                               "code file first.";
            if (c.HasAssembly())
                tip += "\n\nThis code changes the game's instructions (insert or execute assembly): it only works "
                       "when the game is built with it (tools/build_generated.py --gecko, see the README).";
            if (ItemWantsHelp(ImGuiHoveredFlags_AllowWhenDisabled)) help = tip;
            ImGui::TableNextColumn();
            if (values) ImGui::TextDisabled("fill in a value");
            else if (c.HasAssembly()) ImGui::TextDisabled("needs a build");
            else if (!c.creator.empty()) ImGui::TextDisabled("%s", c.creator.c_str());
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    if (changed && Save())
    {
        s_message = host == SettingsHost::InGame ? "Saved; applies the next time the game starts." : "Saved.";
        s_messageOk = true;
    }
}
