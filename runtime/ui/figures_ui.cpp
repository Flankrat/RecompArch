// SPDX-License-Identifier: GPL-3.0-or-later
// Tools > Skylanders Portal / Infinity Base (figures_ui.h), after Dolphin's
// SkylanderPortalWindow and InfinityBaseWindow (DolphinQt, GPL-2.0-or-later): the Emulate
// switch; slots with Load / Create / Clear; a searchable list of the figures to create.
#include "figures_ui.h"
#include "hub_game.h"
#include "../config.h"
#include "../ios/usb/figures.h"
#include "../platform/ui.h"

#include <imgui.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <filesystem>
#include <format>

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

// the figure picked in each window's list, and the list's filter
int s_skyPick = -1, s_infPick = -1;
char s_skyFilter[64] = {}, s_infFilter[64] = {};

bool Matches(const std::string& name, const char* filter)
{
    if (!*filter) return true;
    std::string a = name, b = filter;
    for (char& c : a) c = (char)tolower((unsigned char)c);
    for (char& c : b) c = (char)tolower((unsigned char)c);
    return a.find(b) != std::string::npos;
}

// a file name from a figure's name (letters, digits, spaces and a few marks)
std::string FileName(const std::string& name)
{
    std::string f;
    for (char c : name)
        f += (isalnum((unsigned char)c) || c == ' ' || c == '-' || c == '(' || c == ')') ? c : '_';
    return f;
}

void EmulateSwitch(const char* label, bool& value, const char* help)
{
    if (ImGui::Checkbox(label, &value))
    {
        Config_Save();
        HubGame_SettingsChanged();   // (the game plugs it in or out: ios/usb/usb_scanner.h)
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", help);
}

// A searchable list of names; returns the picked index (into the full list) or -1
template <typename List> void FigureList(const char* id, const List& list, int& pick, char* filter, size_t filterSize)
{
    ImGui::SetNextItemWidth(-1);
    ImGui::InputTextWithHint(std::format("##filter{}", id).c_str(), "Search", filter, filterSize);
    if (ImGui::BeginListBox(std::format("##list{}", id).c_str(), ImVec2(-1, ImGui::GetTextLineHeightWithSpacing() * 10)))
    {
        for (int i = 0; i < (int)list.size(); i++)
        {
            if (!Matches(list[i].name, filter)) continue;
            if (ImGui::Selectable(std::format("{}##{}", list[i].name, i).c_str(), pick == i)) pick = i;
        }
        ImGui::EndListBox();
    }
}

// centred, opaque, at this size in font heights (as the Controllers window)
void Place(float w, float h)
{
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(vp->Pos.x + vp->Size.x * 0.5f, vp->Pos.y + vp->Size.y * 0.5f), ImGuiCond_Appearing,
                            ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(ImGui::GetFontSize() * w, ImGui::GetFontSize() * h), ImGuiCond_Appearing);
    ImGui::SetNextWindowBgAlpha(1.0f);
}

void DrawSkylanders(bool* open)
{
    Place(34, 33);
    if (!ImGui::Begin("Skylanders Portal", open, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings))
    {
        ImGui::End();
        return;
    }
    EmulateSwitch("Emulate Skylander Portal", g_config.usbSkylanderPortal,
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
                ImGui::SameLine(ImGui::GetFontSize() * 5.5f);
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

    ImGui::SeparatorText("Create a Skylander");
    const auto& list = Figures_Skylanders();
    FigureList("sky", list, s_skyPick, s_skyFilter, sizeof(s_skyFilter));
    ImGui::BeginDisabled(s_skyPick < 0);
    if (ImGui::Button("Create"))
    {
        const SkylanderInfo& f = list[s_skyPick];
        fs::path file = Figures_SkylanderFolder() / (FileName(f.name) + ".sky");
        for (int n = 2; fs::exists(file); n++) file = Figures_SkylanderFolder() / std::format("{} ({}).sky", FileName(f.name), n);
        std::string why;
        if (!Figures_CreateSkylander(file, f.id, f.var, why)) s_skyError = why;
        else if (running && g_config.usbSkylanderPortal) HubGame_Send(std::format("skylander-load {} {}", slot, U8(file)));
        else s_skyError = "Made " + U8(file);
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::TextDisabled("(saved in %s; put on the chosen slot while a game plays)", U8(Figures_SkylanderFolder()).c_str());
    ImGui::End();
}

void DrawInfinity(bool* open)
{
    Place(34, 34);
    if (!ImGui::Begin("Infinity Base", open, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings))
    {
        ImGui::End();
        return;
    }
    EmulateSwitch("Emulate Infinity Base", g_config.usbInfinityBase,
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
        ImGui::SameLine(ImGui::GetFontSize() * 11);
        ImGui::TextDisabled("%s", s_inf[i].empty() ? "None" : s_inf[i].c_str());
        ImGui::PopID();
    }
    if (ImGui::Button("Load..."))
    {
        fs::path file;
        if (Dialog_PickFigureFile(file, std::format("{}: choose an Infinity figure file", kNames[pos]), true))
            HubGame_Send(std::format("infinity-load {} {}", pos, U8(file)));
    }
    ImGui::SameLine();
    if (ImGui::Button("Clear")) HubGame_Send(std::format("infinity-clear {}", pos));
    ImGui::EndDisabled();
    if (!running) ImGui::TextDisabled("Figures go on the base while a game plays.");
    if (!s_infError.empty()) ImGui::TextColored(ImVec4(1, 0.5f, 0.4f, 1), "%s", s_infError.c_str());

    ImGui::SeparatorText("Create a figure");
    const auto& list = Figures_Infinity();
    FigureList("inf", list, s_infPick, s_infFilter, sizeof(s_infFilter));
    ImGui::BeginDisabled(s_infPick < 0);
    if (ImGui::Button("Create"))
    {
        const InfinityInfo& f = list[s_infPick];
        fs::path file = Figures_InfinityFolder() / (FileName(f.name) + ".bin");
        for (int n = 2; fs::exists(file); n++) file = Figures_InfinityFolder() / std::format("{} ({}).bin", FileName(f.name), n);
        std::string why;
        if (!Figures_CreateInfinity(file, f.number, why)) s_infError = why;
        else if (running && g_config.usbInfinityBase) HubGame_Send(std::format("infinity-load {} {}", pos, U8(file)));
        else s_infError = "Made " + U8(file);
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::TextDisabled("(saved in %s)", U8(Figures_InfinityFolder()).c_str());
    ImGui::End();
}
}   // namespace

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
        err = std::format("Slot {}: {}", slot + 1, text.substr(1));
        return;
    }
    err.clear();
    const std::string shown = text == "-" ? "" : text;
    if (sky && slot >= 0 && slot < (int)s_sky.size()) s_sky[slot] = shown;
    if (!sky && slot >= 0 && slot < (int)s_inf.size()) s_inf[slot] = shown;
}

void FiguresUI_GameEnded()
{
    s_sky.fill({});
    s_inf.fill({});
}
