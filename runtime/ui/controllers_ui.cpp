// SPDX-License-Identifier: GPL-3.0-or-later
// Options > Controllers and the controller mapping windows (controllers_ui.h). One window
// draws any kind of controller (input/mapping.h): its groups in the kind's columns, a row per
// control, a stick view for groups that are sticks and the kind's settings in their groups.
#include "controllers_ui.h"
#include "app_info.h"
#include "../input/devices.h"
#include "../input/gc_mapping.h"
#include "../input/gba_mapping.h"
#include "../platform/ui.h"
#include "../input/mapping.h"
#include "../input/wii_mapping.h"
#include "../input/classic_mapping.h"
#include "../input/hotkeys.h"
#include "../gx/freelook.h"
#include "../input/xbox_mapping.h"
#include "../game.h"
#include "hub_game.h"
#include "../install/rom_games.h"
#include "settings_ui.h"
#include "../input/wiimote_real.h"
#include "../input/gc_adapter.h"
#include "../input/dsu_client.h"
#include "../config.h"
#include "../platform/bluetooth.h"
#include "../platform/platform.h"

#include <imgui.h>

#include <algorithm>
#include <thread>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <format>
#include <string>
#include <vector>

namespace
{
const ControllerKind* s_mapKind = nullptr;   // the kind whose mapping window is open (nullptr: none)
int s_mapPort = -1;                  // ... and its port
int s_detect = -1;                   // the control waiting for "press an input" (-1: none)
bool s_detectAdd = false;            // ... added to its bindings instead of replacing them
double s_detectUntil = 0;            // when waiting gives up
char s_profileName[64] = {};         // the profile name box
bool s_allDevices = false;           // detect on every device, not only the controller's (Dolphin's "All Devices")

// Starts "press an input" for a control: on the controller's device, or every device
void StartDetect(const Mapping& m, int control, bool add)
{
    s_detect = control;
    s_detectAdd = add;
    s_detectUntil = ImGui::GetTime() + 3.0;   // Dolphin's default input detection time
    Devices_DetectStart(s_allDevices ? Devices_List() : std::vector<std::string>{ m.device });
}

// A control's bindings as one line ("Pad 1:A | Keyboard:SPACE"), or a dash when unbound
std::string BindText(const Mapping& m, int c)
{
    std::string s;
    for (const std::string& b : m.bind[c]) s += (s.empty() ? "" : " | ") + b;
    return s.empty() ? "-" : s;
}

bool IsStick(const ControllerKind& k, const char* group);

// One control's row: its name, its bindings (click: press a new input; right-click: clear,
// add another), and a bar with its value now
void ControlRow(const ControllerKind& k, int port, Mapping& m, int c)
{
    ImGui::PushID(c);
    ImGui::TextUnformatted(k.controls[c].name);
    // the binding column after the kind's longest name (at least 5 font sizes)
    float labelW = ImGui::GetFontSize() * 5;
    for (const MapControl& mc : k.controls) labelW = std::max(labelW, ImGui::CalcTextSize(mc.name).x + ImGui::GetFontSize());
    ImGui::SameLine(labelW);
    bool waiting = s_detect == c;
    std::string label = waiting ? std::format("Press an input... ({:.0f})", std::max(0.0, s_detectUntil - ImGui::GetTime())) : BindText(m, c);
    auto pm = m.press.find(c);
    const PressMode mode = pm == m.press.end() ? PressMode::Normal : pm->second;
    if (!waiting && mode != PressMode::Normal) label += mode == PressMode::Repeat ? " (repeats)" : " (stays held)";
    if (ImGui::Button((label + "###bind").c_str(), ImVec2(ImGui::GetFontSize() * 9, 0)) && !waiting)
        StartDetect(m, c, false);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s\nClick, then press the button or move the stick for it (hold several together for a "
                          "combination).\nRight-click: add another input, clear%s.", BindText(m, c).c_str(),
                          k.alwaysUsed || IsStick(k, k.controls[c].group) ? "" : ", or an easier way to press it");
    if (ImGui::BeginPopupContextItem("bindmenu"))
    {
        if (ImGui::MenuItem("Add another input")) StartDetect(m, c, true);
        if (ImGui::MenuItem("Clear"))
        {
            m.bind[c].clear();
            Mapping_Save(k, port);
        }
        // (press_mode.h; not for a stick's directions, nor the hub's hotkeys)
        if (!k.alwaysUsed && !IsStick(k, k.controls[c].group))
        {
            ImGui::Separator();
            auto choice = [&](const char* name, PressMode to) {
                const bool picked = ImGui::MenuItem(name, nullptr, mode == to);
                if (!m.custom && ImGui::IsItemHovered())
                    ImGui::SetTooltip("This also switches \"Use this mapping\" on: the game then reads this controller through the mapping shown here.");
                if (!picked || mode == to) return;
                if (to == PressMode::Normal) m.press.erase(c);
                else m.press[c] = to;
                m.pressed = std::make_shared<std::map<int, PressState>>();   // (a game reading a copy keeps its own)
                m.custom = true;
                Mapping_Save(k, port);
            };
            choice("Press as usual", PressMode::Normal);
            choice("Holding it presses it again and again", PressMode::Repeat);
            choice("One press holds it, the next lets go", PressMode::Keep);
        }
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    // how far it is pressed now
    ImGui::ProgressBar(Mapping_Value(m, c), ImVec2(ImGui::GetFontSize() * 3, ImGui::GetFontSize() * 0.6f), "");
    ImGui::PopID();
}

// Whether a group gets a stick view: it moves like a stick (Left and Right controls: a stick,
// tilt, the pointer) and has a setting (dead zone, speed, most tilt) to see it against. The
// D-pad has no settings, so it is shown as buttons.
bool IsStick(const ControllerKind& k, const char* group)
{
    bool l = false, r = false, set = false;
    for (const MapControl& c : k.controls)
        if (!strcmp(c.group, group)) { l |= !strcmp(c.name, "Left"); r |= !strcmp(c.name, "Right"); }
    for (const MapSetting& st : k.settings) set |= !strcmp(st.group, group);
    return l && r && set;
}

// A group's dead zone setting ("" when it has none)
const char* DeadZoneKey(const ControllerKind& k, const char* group)
{
    for (const MapSetting& s : k.settings)
        if (!strcmp(s.group, group) && strstr(s.key, "dead_zone")) return s.key;
    return "";
}

// A stick as the game would get it: a circle with the dead zone and a dot at the position
void StickView(const ControllerKind& k, const Mapping& m, const char* group)
{
    const char* dzKey = DeadZoneKey(k, group);
    int dz = *dzKey ? Mapping_Setting(k, m, dzKey) : 0;
    float x, y;
    Mapping_Stick(k, m, group, dz, x, y);
    float size = ImGui::GetFontSize() * 4;
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImVec2 c(p.x + size * 0.5f, p.y + size * 0.5f);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float r = size * 0.45f;
    dl->AddCircleFilled(c, r, ImGui::GetColorU32(ImGuiCol_FrameBg), 32);
    if (dz > 0) dl->AddCircle(c, r * dz / 100.0f, ImGui::GetColorU32(ImGuiCol_TextDisabled), 24);
    dl->AddCircleFilled(ImVec2(c.x + x * r, c.y - y * r), size * 0.06f, ImGui::GetColorU32(ImGuiCol_CheckMark), 12);
    ImGui::Dummy(ImVec2(size, size));
}

// A group's settings as sliders
void GroupSettings(const ControllerKind& k, int port, Mapping& m, const char* group)
{
    for (const MapSetting& s : k.settings)
    {
        if (strcmp(s.group, group) || s.choices) continue;
        ImGui::TextDisabled("%s", s.label);
        int v = Mapping_Setting(k, m, s.key);
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 8);
        if (ImGui::SliderInt((std::string("##") + s.key).c_str(), &v, s.min, s.max, s.format))
        {
            m.setting[s.key] = v;
            Mapping_Save(k, port);
        }
    }
}

// A group of controls under its name; a stick group with its view and settings beside it
void Group(const ControllerKind& k, int port, Mapping& m, const char* group)
{
    ImGui::SeparatorText(group);
    for (int i = 0; i < (int)k.controls.size(); i++)
        if (!strcmp(k.controls[i].group, group)) ControlRow(k, port, m, i);
    if (IsStick(k, group))
    {
        StickView(k, m, group);
        ImGui::SameLine();
        ImGui::BeginGroup();
        GroupSettings(k, port, m, group);
        ImGui::EndGroup();
    }
    else
        GroupSettings(k, port, m, group);
}

void CloseMapping()
{
    s_mapKind = nullptr;
    s_mapPort = -1;
    s_detect = -1;
}

// The mapping window of one port
void MappingWindow()
{
    if (!s_mapKind) return;
    const ControllerKind& k = *s_mapKind;
    int port = s_mapPort;
    Mapping& m = Mapping_Port(k, port);
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(vp->Pos.x + vp->Size.x * 0.5f, vp->Pos.y + vp->Size.y * 0.5f), ImGuiCond_Appearing,
                            ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowBgAlpha(1.0f);
    bool open = true;
    std::string title = k.ports > 1 ? std::format("{} {}###ctlmap", k.title, port + 1) : std::format("{}###ctlmap", k.title);
    // sized to what it holds (no scroll bar), with rows a little tighter than elsewhere so the
    // whole controller fits on a small screen too (1280x800, Steam Deck)
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(ImGui::GetStyle().FramePadding.x, 2.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, 3.0f));
    bool shown = ImGui::Begin(title.c_str(), &open, ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoCollapse |
                                                         ImGuiWindowFlags_AlwaysAutoResize);
    if (shown)
    {
        Devices_Update();
        // waiting for an input: what is pressed is the new binding; inputs held together
        // make a combination ("LB & A"). Inputs of the controller's own device are written
        // without it, others as "Device:Input", as Dolphin's expressions. Escape cancels.
        if (s_detect >= 0)
        {
            std::vector<DetectedInput> found;
            if (ImGui::IsKeyPressed(ImGuiKey_Escape) || ImGui::GetTime() > s_detectUntil)
                s_detect = -1;
            else if (Devices_DetectPoll(found))
            {
                std::string alt;
                for (const DetectedInput& x : found)
                    alt += (alt.empty() ? "" : " & ") + (x.device == m.device ? x.input : x.device + ":" + x.input);
                auto& b = m.bind[s_detect];
                if (!s_detectAdd) b.clear();
                if (std::find(b.begin(), b.end(), alt) == b.end()) b.push_back(alt);
                m.custom = true;
                Mapping_Save(k, port);
                s_detect = -1;
            }
        }
        // the controller's device, as Dolphin's "Device" box: bindings without a device name
        // are its inputs, and detecting listens to it (or to every device)
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Device");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14);
        if (ImGui::BeginCombo("##device", Devices_Describe(m.device).c_str()))
        {
            std::vector<std::string> list = Devices_List();
            if (std::find(list.begin(), list.end(), m.device) == list.end()) list.insert(list.begin(), m.device);   // (not connected now)
            for (const std::string& d : list)
                if (ImGui::Selectable(Devices_Describe(d).c_str(), d == m.device) && d != m.device)
                {
                    m.device = d;
                    Mapping_Save(k, port);
                }
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        if (ImGui::Button("Refresh")) Devices_Update();
        ImGui::SameLine();
        ImGui::Checkbox("All devices", &s_allDevices);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Detect inputs on every device, not only this controller's.");
        // the port: its own mapping or the built-in one (hotkeys: always their mapping)
        if (!k.alwaysUsed)
        {
            bool custom = m.custom;
            if (ImGui::Checkbox("Use this mapping", &custom))
            {
                m.custom = custom;
                Mapping_Save(k, port);
            }
            ImGui::SameLine();
            ImGui::TextDisabled(custom ? "(the game reads this controller through the mapping below)"
                                : &k == &XboxPad_Kind() ? "(off: the player's PC controller, as it is)"
                                                        : "(off: the built-in controls from the settings' Input tab)");
            ImGui::SameLine();
        }
        else
        {
            ImGui::TextDisabled("Keys or buttons for each action; several held together make a combination.");
            ImGui::SameLine();
        }
        if (ImGui::Button("Default"))
        {
            Mapping d = Mapping_Default(k, port, m.device);
            d.custom = m.custom;
            for (const MapSetting& st : k.settings)   // (the Extension choice isn't part of the layout)
                if (st.choices) d.setting[st.key] = Mapping_Setting(k, m, st.key);
            m = d;
            Mapping_Save(k, port);
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("The device's default layout: a controller's buttons and sticks, or Dolphin's keyboard keys.");
        ImGui::SameLine();
        if (ImGui::Button("Clear all"))
        {
            for (auto& b : m.bind) b.clear();
            m.press.clear();
            Mapping_Save(k, port);
        }
        // profiles: saved copies of a mapping
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 10);
        ImGui::InputTextWithHint("##profile", "Profile name", s_profileName, sizeof(s_profileName));
        ImGui::SameLine();
        // (a Wii Remote's profile holds its Classic Controller too, under the same name, as
        // Dolphin's Wii Remote profiles hold the extension's mapping)
        if (ImGui::Button("Save profile"))
        {
            Mapping_SaveProfile(k, port, s_profileName);
            if (&k == &Wiimote_Kind()) Mapping_SaveProfile(Classic_Kind(), port, s_profileName);
        }
        ImGui::SameLine();
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 10);
        if (ImGui::BeginCombo("##load", "Load profile"))
        {
            for (const std::string& p : Mapping_Profiles(k))
                if (ImGui::Selectable(p.c_str()))
                {
                    Mapping_LoadProfile(k, port, p);
                    if (&k == &Wiimote_Kind()) Mapping_LoadProfile(Classic_Kind(), port, p);
                    snprintf(s_profileName, sizeof(s_profileName), "%s", p.c_str());
                }
            ImGui::EndCombo();
        }
        // the kind's drop-down settings (the Wii Remote's Extension), as Dolphin's Extension box;
        // a Classic Controller has its own mapping window, opened from here
        // (on the profiles' line, so the window stays short enough for a small screen)
        bool hideNunchuk = false;
        for (const MapSetting& st : k.settings)
        {
            if (!st.choices) continue;
            int v = Mapping_Setting(k, m, st.key);
            ImGui::SameLine(0, ImGui::GetFontSize() * 1.5f);
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(st.label);
            ImGui::SameLine();
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 11);
            if (ImGui::Combo((std::string("##") + st.key).c_str(), &v, st.choices))
            {
                m.setting[st.key] = v;
                Mapping_Save(k, port);
            }
            if (&k == &Wiimote_Kind() && !strcmp(st.key, "extension"))
            {
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("What is plugged into this remote. Auto: a Nunchuk, or nothing in games played with "
                                      "the remote held sideways.\nThis applies with the built-in controls too.");
                WiiExtChoice e = (WiiExtChoice)v;
                hideNunchuk = e == WiiExtChoice::Classic || e == WiiExtChoice::None;
                if (e == WiiExtChoice::Classic)
                {
                    ImGui::SameLine();
                    if (ImGui::Button("Configure Classic Controller"))
                    {
                        s_mapKind = &Classic_Kind();
                        s_detect = -1;
                    }
                }
            }
        }
        ImGui::Separator();
        // the groups in the kind's columns, so the window fits a small screen without scrolling
        if (ImGui::BeginTable("groups", (int)k.columns.size(), ImGuiTableFlags_SizingFixedFit))
        {
            for (const auto& col : k.columns)
            {
                ImGui::TableNextColumn();
                for (const char* g : col)
                    if (!(hideNunchuk && !strncmp(g, "Nunchuk", 7))) Group(k, port, m, g);
            }
            ImGui::EndTable();
        }
    }
    ImGui::End();
    ImGui::PopStyleVar(2);
    if (!open) CloseMapping();
}

void GbaSettings();   // (below)

// a path as UTF-8 text
std::string PathU8(const std::filesystem::path& p)
{
    const std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}

// The GameCube ports, as Dolphin's: each one's device (a controller made from this player's PC
// controller, the real one in that port of a GameCube Controller Adapter for Wii U, or none;
// config.ini controllerN, shared with the settings' Input tab; the Wii Remotes below are a
// setting of their own, wiimoteN, as in Dolphin: GameCube games have no Wii Remotes)
void GameCubeSection()
{
    const ControllerKind& k = GcPad_Kind();
    ImGui::SeparatorText("GameCube Controllers");
    ImGui::PushID("gc");
    // the adapter: whether one is plugged in (looked up every few seconds, on a thread of its
    // own: it walks the system's device lists, which can take long enough to stutter this
    // window); while a game plays it has it open and says which ports are in use
    static uint64_t nextLook = 0;
    static std::atomic<bool> plugged{ false }, looking{ false };
    if (Platform_TickMs() >= nextLook && !looking.exchange(true))
    {
        nextLook = Platform_TickMs() + 3000;
        std::thread([] {
            plugged = GcAdapter_Plugged();
            looking = false;
        }).detach();
    }
    int adapterPorts = HubGame_Running() ? HubGame_AdapterPorts() : -1;
    for (int i = 0; i < 4; i++)
    {
        ImGui::PushID(i);
        int& type = g_config.controllerType[i];
        ImGui::AlignTextToFramePadding();
        ImGui::Text("Port %d", i + 1);
        ImGui::SameLine(ImGui::GetFontSize() * 6);
        struct Choice { int value; const char* name; };
        std::vector<Choice> choices = { { 0, "Auto (by game)" }, { 1, "Standard Controller" },
                                        { 5, "GameCube Adapter for Wii U" }, { 6, "GBA (TCP)" },
#ifdef RECOMP_HAS_MGBA
                                        { 7, "GBA (Integrated)" },
#endif
                                        { 4, "None" } };
        // (no Wii Remotes here: GameCube games have none; they are set below, apart, as in Dolphin)
        const char* current = "?";
        for (const Choice& c : choices)
            if (c.value == type) current = c.name;
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 10);
        if (ImGui::BeginCombo("##device", current))
        {
            for (const Choice& c : choices)
                if (ImGui::Selectable(c.name, c.value == type) && c.value != type)
                {
                    type = c.value;
                    SettingsUI_Save();
                    HubGame_SettingsChanged();   // (a playing game takes it over)
                }
            ImGui::EndCombo();
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Auto: a GameCube controller in GameCube games and in Wii games played with one (a Wii "
                              "Remote set below comes first in Wii games); a controller on the GameCube adapter's "
                              "port %d is used first.\n"
                              "Standard Controller: made from this player's PC controller (Configure).\n"
                              "GameCube Adapter for Wii U: the real controller in port %d of the adapter, as it is.\n"
                              "GBA (TCP): a Game Boy Advance on a link cable, played in another emulator that connects "
                              "to this computer (mGBA: File > Connect to Dolphin; VBA-M: link type GameCube).\n"
                              "GBA (Integrated): a Game Boy Advance emulated here (mGBA), shown under the game and "
                              "played with this player's PC controller (Configure). It needs the GBA BIOS (below).\n"
                              "None: the game sees no controller in this port.",
                              i + 1, i + 1);
        ImGui::SameLine();
        if (type == 5)
        {
            if (adapterPorts >= 0)
                ImGui::TextDisabled((adapterPorts >> i) & 1 ? "(controller plugged in)" : "(no controller in this port)");
            else
                ImGui::TextDisabled(plugged ? "(adapter found)" : "(no adapter found)");
        }
        else if (type == 4)
            ImGui::TextDisabled("(no controller)");
        else if (type == 6)
            ImGui::TextDisabled("(waits on TCP ports 54970 / 49420)");
        else if (type == 7)
            ImGui::TextDisabled("(%s)", g_config.gbaRom[i].empty() ? "no cartridge"
                                                                   : PathU8(std::filesystem::u8path(g_config.gbaRom[i]).filename()).c_str());
        else
            ImGui::TextDisabled("(%s)", Mapping_Port(k, i).custom ? "own mapping" : "built-in mapping");
        ImGui::SameLine(ImGui::GetFontSize() * 29);
        ImGui::BeginDisabled(type >= 4 && type != 7);
        if (ImGui::Button("Configure"))
        {
            CloseMapping();
            s_mapKind = type == 7 ? &GbaPad_Kind() : &k;   // (an integrated GBA: its own buttons)
            s_mapPort = i;
        }
        ImGui::EndDisabled();
        ImGui::PopID();
    }
    GbaSettings();
    if (plugged)
        ImGui::TextDisabled("Adapter: switch it to Wii U mode; plug in both USB plugs for rumble.");
    ImGui::PopID();
}

// The integrated GBAs' files (Dolphin's Config > GameCube > GBA): the BIOS they all boot, and the
// cartridge in each port set to GBA (Integrated). Shown when a port is; a change takes effect
// when the game next starts.
void GbaSettings()
{
    bool any = false;
    for (int i = 0; i < 4; i++) any |= g_config.controllerType[i] == 7;
    if (!any) return;
    ImGui::PushID("gba");
    ImGui::Spacing();
    ImGui::TextDisabled("Integrated GBA (Dolphin's, with mGBA): changes take effect when the game starts.");
    auto row = [&](const char* label, std::string& value, const char* empty, bool bios) {
        ImGui::PushID(label);
        ImGui::AlignTextToFramePadding();
        ImGui::Text("%s", label);
        ImGui::SameLine(ImGui::GetFontSize() * 6);
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 18);
        std::string shown = value.empty() ? empty : value;
        ImGui::BeginDisabled();
        ImGui::InputText("##path", shown.data(), shown.size() + 1, ImGuiInputTextFlags_ReadOnly);
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Browse..."))
        {
            std::filesystem::path picked;
            if (Dialog_PickGbaFile(picked, bios ? "Choose the GBA BIOS" : std::string(label) + ": choose a GBA ROM", bios))
            {
                value = PathU8(picked);
                SettingsUI_Save();
                HubGame_SettingsChanged();
            }
        }
        ImGui::SameLine();
        ImGui::BeginDisabled(value.empty());
        if (ImGui::Button("Clear"))
        {
            value.clear();
            SettingsUI_Save();
            HubGame_SettingsChanged();
        }
        ImGui::EndDisabled();
        ImGui::PopID();
    };
    row("BIOS", g_config.gbaBios, "gba/gba_bios.bin (next to the settings)", true);
    for (int i = 0; i < 4; i++)
        if (g_config.controllerType[i] == 7)
            row(std::format("GBA {} ROM", i + 1).c_str(), g_config.gbaRom[i], "(no cartridge: boots to the BIOS)", false);
    ImGui::PopID();
}

// The Xbox controllers of Xbox 360 and Xbox games (their own programs get them from this one:
// runtime/external.h). Each port: the PC controller in that player slot as it is, until it gets
// its own mapping (Configure). Shown when the build has such games.
void XboxSection()
{
    // (the PlayStation, the NES, the SNES and the DS only while the hub shows them: an unfinished console is left out, rom_games.h
    // RomConsole_At; their pads are read through the same Xbox profiles)
    static const auto shown = [](const char* id, bool built) {
        for (size_t i = 0; const RomConsole* c = RomConsole_At(i); i++)
            if (!std::strcmp(c->console, id)) return built;
        return false;
    };
    static const bool playStation = shown("ps1", AppInfo::kHasPlayStation), virtualBoy = shown("vb", AppInfo::kHasVirtualBoy), nes = shown("nes", AppInfo::kHasNes),
                      nds = shown("nds", AppInfo::kHasNds), snes = shown("snes", AppInfo::kHasSnes);
    // (and the consoles whose family is a library beside the program: install/library_consoles.h)
    static const std::vector<std::string> library = [] {
        std::vector<std::string> v;
        for (size_t i = 0; const RomConsole* c = RomConsole_At(i); i++)
            if (*c->library) v.push_back(c->name);
        return v;
    }();
    static const bool any = [] {
        for (size_t i = 0; i < kGameCount; i++)
            if (Game_IsExternal(kGames[i])) return true;
        return AppInfo::kHasGameBoy || AppInfo::kHasGba || AppInfo::kHasGenesis || virtualBoy || playStation || nes || snes || nds || !library.empty();
    }();
    if (!any) return;
    // the heading names the small consoles that are shown: "Xbox 360, Xbox, Game Boy, NES, Genesis and PlayStation games"
    static const std::string heading = [] {
        std::vector<std::string> names = { "Xbox 360", "Xbox" };
        if (AppInfo::kHasGameBoy) names.push_back("Game Boy");
        if (AppInfo::kHasGba) names.push_back("Game Boy Advance");
        if (nes) names.push_back("NES");
        if (snes) names.push_back("SNES");
        if (AppInfo::kHasGenesis) names.push_back("Genesis");
        if (virtualBoy) names.push_back("Virtual Boy");
        if (playStation) names.push_back("PlayStation");
        if (nds) names.push_back("Nintendo DS");
        names.insert(names.end(), library.begin(), library.end());
        std::string s = "Xbox Controllers (";
        for (size_t i = 0; i < names.size(); i++) s += (i == 0 ? "" : i + 1 == names.size() ? " and " : ", ") + names[i];
        return s + " games)";
    }();
    const ControllerKind& k = XboxPad_Kind();
    ImGui::Spacing();
    ImGui::SeparatorText(heading.c_str());
    ImGui::PushID("xbox");
    for (int i = 0; i < 4; i++)
    {
        ImGui::PushID(i);
        ImGui::AlignTextToFramePadding();
        ImGui::Text("Port %d", i + 1);
        ImGui::SameLine(ImGui::GetFontSize() * 6);
        bool own = Mapping_Port(k, i).custom;
        if (own)
            ImGui::TextDisabled("Own mapping (%s)", Devices_Describe(Mapping_Port(k, i).device).c_str());
        else if (g_config.controllerType[i] == 4)
            ImGui::TextDisabled("None (player %d's controller is set to None)", i + 1);
        else
            ImGui::TextDisabled("Player %d's PC controller, as it is", i + 1);
        ImGui::SameLine(ImGui::GetFontSize() * 29);
        if (ImGui::Button("Configure"))
        {
            CloseMapping();
            s_mapKind = &k;
            s_mapPort = i;
        }
        ImGui::PopID();
    }
    ImGui::TextDisabled("The original Xbox's Black and White buttons are LB and RB.");
    ImGui::PopID();
}

// The Wii Remotes, as Dolphin's: each one's source (emulated from a PC controller, a real
// remote, or none; config.ini wiimoteN, apart from the GameCube ports), and the
// real remotes' Bluetooth buttons: Pair Up, Refresh, Continuous Scanning
void WiiSection()
{
    const ControllerKind& k = Wiimote_Kind();
    ImGui::SeparatorText("Wii Remotes");
    ImGui::PushID("wii");
    for (int i = 0; i < 4; i++)
    {
        ImGui::PushID(i);
        // the player's Wii Remote, a setting of its own (Config::wiimoteType), apart from the
        // GameCube port above as in Dolphin
        int& type = g_config.wiimoteType[i];
        ImGui::AlignTextToFramePadding();
        ImGui::Text("Wii Remote %d", i + 1);
        ImGui::SameLine(ImGui::GetFontSize() * 6);
        struct Choice { int value; const char* name; };
        std::vector<Choice> choices = { { 0, "Auto (by game)" }, { 2, "Emulated Wii Remote" }, { 3, "Real Wii Remote" }, { 4, "None" } };
        const char* current = "?";
        for (const Choice& c : choices)
            if (c.value == type) current = c.name;
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 10);
        if (ImGui::BeginCombo("##source", current))
        {
            for (const Choice& c : choices)
                if (ImGui::Selectable(c.name, c.value == type) && c.value != type)
                {
                    type = c.value;
                    SettingsUI_Save();
                    HubGame_SettingsChanged();   // (a playing game takes it over)
                }
            ImGui::EndCombo();
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Wii games only (GameCube games use the GameCube controllers above).\n"
                              "Auto: the game decides (a Wii Remote + Nunchuk, or the GameCube controller in games "
                              "played with one).\nEmulated: made from this player's PC controller (Configure).\nReal: an "
                              "actual Wii Remote over Bluetooth or a DolphinBar.\nNone: no Wii Remote for this player.");
        ImGui::SameLine();
        if (type == 3)
        {
            int battery = WiimoteReal_Battery(i);
            if (battery >= 0)
            {
                RealExt e = WiimoteReal_Extension(i);
                ImGui::TextDisabled("Connected (%d%%)%s", battery,
                                    e == RealExt::Nunchuk ? " + Nunchuk" : e == RealExt::Classic ? " + Classic" : "");
            }
            else
                ImGui::TextDisabled("Not connected");
        }
        else if (type == 4)
            ImGui::TextDisabled("No controller");
        else
        {
            static const char* kExt[] = { "", " + Nunchuk", " + Classic", ", no extension" };
            ImGui::TextDisabled("(%s%s)", Mapping_Port(k, i).custom ? "own mapping" : "built-in",
                                kExt[(int)WiiExt_Choice(i)]);
        }
        ImGui::SameLine(ImGui::GetFontSize() * 29);
        ImGui::BeginDisabled(type == 3 || type == 4);
        if (ImGui::Button("Configure"))
        {
            CloseMapping();
            s_mapKind = &k;
            s_mapPort = i;
        }
        ImGui::EndDisabled();
        ImGui::PopID();
    }
    // real remotes over the PC's Bluetooth
    ImGui::Spacing();
    // A playing game drives the real remotes, so it scans (and connects what it finds); else
    // this program does. On Linux remotes are connected straight to the game (L2CAP), so there
    // they connect only while a game plays.
    bool gameOn = HubGame_Running();
    auto scan = [&](bool pair) {
        if (gameOn) HubGame_Send(pair ? "wiimote-scan 1" : "wiimote-scan 0");
        else if (Bt_CanPairForGood()) WiimoteReal_Scan(pair);
    };
    bool scanning = !gameOn && WiimoteReal_Scanning();
    ImGui::BeginDisabled(scanning);
    ImGui::BeginDisabled(!gameOn && !Bt_CanPairForGood());
    if (ImGui::Button("Pair Up")) scan(true);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip(Bt_CanPairForGood()
                              ? "Press the red sync button under the remote's battery cover, then this: the remote is "
                                "paired for good and later any of its buttons connects it.\n(A remote in 1+2 mode is "
                                "connected until it is switched off.)"
                              : "Press 1+2 on the remote (or the red sync button), then this: the remote is connected "
                                "until it is switched off.\nFor a remote that reconnects with any button, pair it once in "
                                "the system's Bluetooth settings.");
    ImGui::SameLine();
    if (ImGui::Button("Refresh")) scan(false);
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Press 1+2 on the remote, then this: the PC looks for remotes in pairing mode for a few seconds "
                          "and connects them.");
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Checkbox("Continuous Scanning", &g_config.wiimoteScan))
    {
        SettingsUI_Save();
        HubGame_SettingsChanged();
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Keep looking for remotes in pairing mode while a Wii Remote set to Real has none, so pressing "
                          "1+2 is enough.\n(A scan slows the other remotes for a moment, so it stops once each has one.)");
    ImGui::SameLine();
    if (scanning)
        ImGui::TextDisabled("Scanning...");
    else
        ImGui::TextDisabled("%d connected", WiimoteReal_Count());
    std::string msg = gameOn ? HubGame_ScanMessage() : WiimoteReal_ScanMessage();
    if (msg.empty() && !gameOn && !Bt_CanPairForGood())
        msg = "Real Wii Remotes connect to the game while it plays: start it, then press 1+2 and Refresh.";
    if (!msg.empty()) ImGui::TextDisabled("%s", msg.c_str());
    ImGui::TextDisabled("A DolphinBar (mode 4) or a remote paired in the system's Bluetooth settings works too.");
    ImGui::PopID();
}

// Alternate input sources, as Dolphin's: the DSU client (input/dsu_client.h), for motion from
// DS4Windows, BetterJoy, a phone app ... Its controllers show up as devices "DSU 1".. in the
// mapping windows; a Wii Remote's IMU groups take their motion from "DSU <its number>" by
// default.
void DsuSection()
{
    ImGui::SeparatorText("Alternate Input Sources");
    ImGui::PushID("dsu");
    bool changed = ImGui::Checkbox("DSU client (motion)", &g_config.dsuEnabled);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Motion, buttons and sticks from a DSU (\"cemuhook\") server: DS4Windows, BetterJoy, "
                          "SteamDeckGyroDSU, a phone app ...\nIts controllers are the devices DSU 1, DSU 2, ... in the "
                          "mapping windows: a Wii Remote with its own mapping takes real motion from them (its IMU "
                          "groups; Default binds DSU <remote number>).");
    ImGui::SameLine();
    static char servers[256] = {};
    static bool loaded = false;
    if (!loaded)
    {
        loaded = true;
        snprintf(servers, sizeof(servers), "%s", g_config.dsuServers.c_str());
    }
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14);
    ImGui::BeginDisabled(!g_config.dsuEnabled);
    if (ImGui::InputText("Servers", servers, sizeof(servers), ImGuiInputTextFlags_EnterReturnsTrue) ||
        ImGui::IsItemDeactivatedAfterEdit())
    {
        g_config.dsuServers = servers;
        changed = true;
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("address:port of each server, ; between (the usual one on this PC: 127.0.0.1:26760; a phone: "
                          "its address on the network)");
    ImGui::EndDisabled();
    if (changed)
    {
        SettingsUI_Save();
        HubGame_SettingsChanged();   // (a playing game listens to the same servers)
    }
    ImGui::SameLine();
    ImGui::TextDisabled("%s", DsuClient_Status().c_str());
    ImGui::PopID();
}
}   // namespace

void ControllersUI_OpenHotkeys()
{
    CloseMapping();
    s_mapKind = &Hotkeys_Kind();
    s_mapPort = 0;
}

void ControllersUI_OpenFreeLook()
{
    CloseMapping();
    s_mapKind = &FreeLook_Kind();
    s_mapPort = 0;
}

void ControllersUI_Draw(bool* open)
{
    // test aids: RECOMP_UI_GCMAP / RECOMP_UI_WIIMAP / RECOMP_UI_CLASSICMAP / RECOMP_UI_XBOXMAP / RECOMP_UI_GBAMAP=<1-4>
    // open that port's mapping window
    static bool once = [] {
        if (const char* v = getenv("RECOMP_UI_GCMAP")) { s_mapKind = &GcPad_Kind(); s_mapPort = std::clamp(atoi(v), 1, 4) - 1; }
        if (const char* v = getenv("RECOMP_UI_WIIMAP")) { s_mapKind = &Wiimote_Kind(); s_mapPort = std::clamp(atoi(v), 1, 4) - 1; }
        if (const char* v = getenv("RECOMP_UI_XBOXMAP")) { s_mapKind = &XboxPad_Kind(); s_mapPort = std::clamp(atoi(v), 1, 4) - 1; }
        if (const char* v = getenv("RECOMP_UI_GBAMAP")) { s_mapKind = &GbaPad_Kind(); s_mapPort = std::clamp(atoi(v), 1, 4) - 1; }
        if (getenv("RECOMP_UI_HOTKEYS")) ControllersUI_OpenHotkeys();
        if (getenv("RECOMP_UI_FREELOOKMAP")) ControllersUI_OpenFreeLook();
        if (const char* v = getenv("RECOMP_UI_CLASSICMAP")) { s_mapKind = &Classic_Kind(); s_mapPort = std::clamp(atoi(v), 1, 4) - 1; }
        // RECOMP_UI_WIISCAN=refresh / pairup presses that button once
        if (const char* v = getenv("RECOMP_UI_WIISCAN")) WiimoteReal_Scan(!strcmp(v, "pairup"));
        return true;
    }();
    (void)once;
    // the keyboard counts as a device while these windows are up (the launcher is in front)
    Devices_SetLauncherFocused(*open || s_mapKind);
    // the DSU servers' controllers are devices here too, while these windows are up
    if (*open || s_mapKind) DsuClient_Configure(g_config.dsuEnabled, g_config.dsuServers);
    if (*open)
    {
        const ImGuiViewport* vp = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(ImVec2(vp->Pos.x + vp->Size.x * 0.5f, vp->Pos.y + vp->Size.y * 0.5f), ImGuiCond_Appearing,
                                ImVec2(0.5f, 0.5f));
        ImGui::SetNextWindowBgAlpha(1.0f);
        if (ImGui::Begin("Controllers", open, ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoCollapse |
                                                  ImGuiWindowFlags_AlwaysAutoResize))
        {
            GameCubeSection();
            ImGui::Spacing();
            WiiSection();
            XboxSection();
            ImGui::Spacing();
            DsuSection();
        }
        ImGui::End();
    }
    MappingWindow();
}
