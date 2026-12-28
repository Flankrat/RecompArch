// SPDX-License-Identifier: GPL-3.0-or-later
// Tools > Skylanders Portal / Infinity Base (figures_ui.h), after Dolphin's
// SkylanderPortalWindow and InfinityBaseWindow (DolphinQt, GPL-2.0-or-later): the Emulate
// switch and slots with Load / Clear, for figure files the player has.
#include "figures_ui.h"
#include "hub_game.h"
#include "../config.h"
#include "../ios/usb/figure_names.h"
#include "../ios/usb/figures.h"
#include "../platform/ui.h"

#include <imgui.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <format>
#include <mutex>
#include <thread>

namespace fs = std::filesystem;

namespace
{
std::string U8(const fs::path& p)
{
    const std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}

// what the game says is on each slot ("" nothing), and the last problem
std::array<std::string, 16> s_sky;
std::array<std::string, 9> s_inf;
std::string s_skyError, s_infError;
// Infinity figures by the player's own names (ios/usb/figure_names.h): the ID of the file last chosen for a
// position, of the figure that is on it, and the player's name for that one ("": none, its file's name shows)
std::array<std::string, 9> s_infChosen, s_infId, s_infName;

void Save()
{
    Config_Save();
    HubGame_SettingsChanged();   // (the game plugs it in or out: ios/usb/usb_scanner.h)
}

void EmulateSwitch(const char* label, RealPortal::Toy toy, bool& value, const char* help)
{
    if (FiguresUI_RealRow(toy)) Save();
    bool on = value;
    if (ImGui::Checkbox(label, &on))
    {
        RealPortal::SetEmulated(toy, on, g_config.usbPassthroughDevices, value);
        Save();
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", help);
}

// Where figure files of earlier versions are, when there are any (Load... takes a file from anywhere)
void FolderNote(const fs::path& folder)
{
    std::error_code ec;
    if (fs::is_empty(folder, ec) || ec) return;
    ImGui::Separator();
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TextWrapped("Figure files from earlier versions are in %s", U8(folder).c_str());
    ImGui::PopStyleColor();
}

// centred, opaque, at this size in font heights (as the Controllers window), and never larger than the hub's window
void Place(float w, float h)
{
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(vp->Pos.x + vp->Size.x * 0.5f, vp->Pos.y + vp->Size.y * 0.5f), ImGuiCond_Appearing,
                            ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(ImGui::GetFontSize() * w, ImGui::GetFontSize() * h), ImGuiCond_Appearing);
    ImGui::SetNextWindowSizeConstraints(ImVec2(0, 0), vp->WorkSize);
    ImGui::SetNextWindowBgAlpha(1.0f);
}

void DrawSkylanders(bool* open)
{
    Place(34, 29);
    if (!ImGui::Begin("Skylanders Portal", open, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings))
    {
        ImGui::End();
        return;
    }
    EmulateSwitch("Emulate Skylander Portal", RealPortal::Toy::Skylanders, g_config.usbSkylanderPortal,
                  "A Skylanders Portal of Power plugged into the Wii (Dolphin's). A game that's playing takes it at once.");
    const bool running = HubGame_Running();
    ImGui::BeginDisabled(!g_config.usbSkylanderPortal || !running);
    ImGui::SeparatorText("On the portal");
    static int slot = 0;
    // (the 16 slots in two columns: 1-8, 9-16)
    if (ImGui::BeginTable("slots", 2, ImGuiTableFlags_SizingStretchSame))
    {
        for (int row = 0; row < 8; row++)
            for (int col = 0; col < 2; col++)
            {
                const int i = col * 8 + row;
                ImGui::TableNextColumn();
                ImGui::PushID(i);
                if (ImGui::RadioButton(std::format("Slot {}", i + 1).c_str(), slot == i)) slot = i;
                ImGui::SameLine(ImGui::GetFontSize() * 6.5f);
                ImGui::TextDisabled("%s", s_sky[i].empty() ? "None" : s_sky[i].c_str());
                ImGui::PopID();
            }
        ImGui::EndTable();
    }
    if (ImGui::Button("Load..."))
    {
        fs::path file;
        if (Dialog_PickFigureFile(file, std::format("Slot {}: choose a Skylander file", slot + 1), false))
            HubGame_Send(std::format("skylander-load {} {}", slot, U8(file)));
    }
    ImGui::SameLine();
    if (ImGui::Button("Clear")) HubGame_Send(std::format("skylander-clear {}", slot));
    ImGui::EndDisabled();
    if (!running) ImGui::TextDisabled("Figures go on the portal while a game plays.");
    if (!s_skyError.empty()) ImGui::TextColored(ImVec4(1, 0.5f, 0.4f, 1), "%s", s_skyError.c_str());

    FolderNote(Figures_SkylanderFolder());
    ImGui::End();
}

// A name of the player's own for the figure on this position
void InfinityName(int pos)
{
    static char text[64] = {};
    static std::string shown;   // which figure's name the field holds
    if (s_infId[pos].empty())
    {
        shown.clear();
        return;
    }
    if (shown != s_infId[pos])
    {
        shown = s_infId[pos];
        std::snprintf(text, sizeof(text), "%s", s_infName[pos].c_str());
    }
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 16);
    const bool enter = ImGui::InputTextWithHint("##name", s_inf[pos].c_str(), text, sizeof(text), ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SameLine();
    if (ImGui::Button("Save name") || enter)
    {
        if (FigureNames_Set(shown, text)) s_infError.clear();
        else s_infError = "The name couldn't be saved (infinity_names.txt)";
        for (size_t i = 0; i < s_infId.size(); i++)
            if (s_infId[i] == shown) s_infName[i] = FigureNames_Get(shown);
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Your own name for this figure. It is kept on this computer, not in the figure's file.");
}

void DrawInfinity(bool* open)
{
    Place(34, 33);
    if (!ImGui::Begin("Infinity Base", open, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings))
    {
        ImGui::End();
        return;
    }
    EmulateSwitch("Emulate Infinity Base", RealPortal::Toy::Infinity, g_config.usbInfinityBase,
                  "A Disney Infinity Base plugged into the Wii (Dolphin's). A game that's playing takes it at once.");
    const bool running = HubGame_Running();
    ImGui::BeginDisabled(!g_config.usbInfinityBase || !running);
    ImGui::SeparatorText("On the base");
    // (Dolphin's FigureUIPosition order)
    static const char* kNames[9] = { "Play Set / Power Disc", "Power Disc Two", "Power Disc Three", "Player One",
                                     "P1 Ability One", "P1 Ability Two", "Player Two", "P2 Ability One", "P2 Ability Two" };
    static int pos = 3;
    for (int i = 0; i < 9; i++)
    {
        ImGui::PushID(i);
        if (ImGui::RadioButton(kNames[i], pos == i)) pos = i;
        ImGui::SameLine(ImGui::GetFontSize() * 13);
        ImGui::TextDisabled("%s", s_inf[i].empty() ? "None" : s_infName[i].empty() ? s_inf[i].c_str() : s_infName[i].c_str());
        if (!s_infName[i].empty() && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", s_inf[i].c_str());
        ImGui::PopID();
    }
    if (ImGui::Button("Load..."))
    {
        fs::path file;
        if (Dialog_PickFigureFile(file, std::format("{}: choose an Infinity figure file", kNames[pos]), true))
        {
            s_infChosen[pos] = FigureNames_Id(file);
            HubGame_Send(std::format("infinity-load {} {}", pos, U8(file)));
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Clear")) HubGame_Send(std::format("infinity-clear {}", pos));
    InfinityName(pos);
    ImGui::EndDisabled();
    if (!running) ImGui::TextDisabled("Figures go on the base while a game plays.");
    if (!s_infError.empty()) ImGui::TextColored(ImVec4(1, 0.5f, 0.4f, 1), "%s", s_infError.c_str());

    FolderNote(Figures_InfinityFolder());
    ImGui::End();
}
}   // namespace

bool FiguresUI_RealRow(RealPortal::Toy toy)
{
    const bool sky = toy == RealPortal::Toy::Skylanders;
    // looked for on a thread, every few seconds while a window shows this
    static std::mutex lock;
    static RealPortal::Found found[2];
    static std::atomic<bool> looking[2];
    static std::chrono::steady_clock::time_point next[2];
    const auto now = std::chrono::steady_clock::now();
    if (now >= next[(int)toy] && !looking[(int)toy].exchange(true))
    {
        next[(int)toy] = now + std::chrono::seconds(3);
        std::thread([toy] {
            const RealPortal::Found f = RealPortal::Look(toy);
            {
                std::lock_guard g(lock);
                found[(int)toy] = f;
            }
            looking[(int)toy] = false;
        }).detach();
    }
    RealPortal::Found f;
    {
        std::lock_guard g(lock);
        f = found[(int)toy];
    }
    std::string& devices = g_config.usbPassthroughDevices;
    bool& emulated = sky ? g_config.usbSkylanderPortal : g_config.usbInfinityBase;
    const bool used = RealPortal::InUse(toy, devices);
    if (!used && !f.plugged) return false;

    const char* what = sky ? "portal" : "base";
    bool changed = false;
    ImGui::PushID(RealPortal::Name(toy));
    if (used)
    {
        ImGui::TextWrapped(emulated ? "Your real %s and the emulated one are both on. A game may mix them up: turn one of them off."
                                    : "Wii games use your real %s, so the emulated one is off. While a game runs, other programs can't use it.",
                           what);
        if (!f.plugged) ImGui::TextDisabled("It isn't plugged in now.");
    }
    else ImGui::TextWrapped("A real %s is plugged in. If a Wii game uses it, the emulated one is turned off.", RealPortal::Name(toy));
    if (ImGui::Button(std::format("{} the real {}", used ? "Stop using" : "Use", what).c_str()))
    {
        RealPortal::SetReal(toy, !used, devices, emulated);
        changed = true;
    }
    const std::string advice = RealPortal::Advice(toy, f);
    if (!advice.empty()) ImGui::TextWrapped("%s", advice.c_str());
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TextWrapped("RecompArch hasn't been tested with a real %s yet.", what);
    ImGui::PopStyleColor();
    if (ImGui::SmallButton("Open the guide")) Shell_OpenUrl(RealPortal::kGuide);
    ImGui::Separator();
    ImGui::PopID();
    return changed;
}

void FiguresUI_Draw(bool* skylandersOpen, bool* infinityOpen)
{
    if (*skylandersOpen) DrawSkylanders(skylandersOpen);
    if (*infinityOpen) DrawInfinity(infinityOpen);
}

void FiguresUI_Reported(const std::string& rest)
{
    // "skylander|infinity <slot> <name>" ("-": taken off; "!...": failed)
    const bool sky = rest.rfind("skylander ", 0) == 0;
    const size_t at = rest.find(' ');
    const size_t at2 = rest.find(' ', at + 1);
    if (at == std::string::npos || at2 == std::string::npos) return;
    const int slot = atoi(rest.c_str() + at + 1);
    const std::string text = rest.substr(at2 + 1);
    std::string& err = sky ? s_skyError : s_infError;
    if (!text.empty() && text[0] == '!')
    {
        err = text == "!" ? "" : std::format("Slot {}: {}", slot + 1, text.substr(1));   // ("!" alone: it is saved now)
        return;
    }
    err.clear();
    const std::string shown = text == "-" ? "" : text;
    if (sky && slot >= 0 && slot < (int)s_sky.size()) s_sky[slot] = shown;
    if (!sky && slot >= 0 && slot < (int)s_inf.size())
    {
        s_inf[slot] = shown;
        s_infId[slot] = shown.empty() ? "" : s_infChosen[slot];
        s_infName[slot] = FigureNames_Get(s_infId[slot]);
    }
}

void FiguresUI_GameEnded()
{
    s_sky.fill({});
    s_inf.fill({});
    s_infId.fill({});
    s_infName.fill({});
}
