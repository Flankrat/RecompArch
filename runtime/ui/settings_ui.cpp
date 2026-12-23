// SPDX-License-Identifier: GPL-3.0-or-later
#include "achievements_ui.h"
#include "settings_ui.h"
#include "../platform/platform.h"
#include "../config.h"
#include "../game.h"
#include "../game_addrs.h"
#include "../cpu/ppc_context.h"
#include "../gecko/gecko.h"
#include "../gx/gfx.h"
#include "../gx/postprocess.h"
#include "../gx/video.h"
#include "../input/gamepad.h"
#include "../input/hotkeys.h"
#include "../input/wiimote_real.h"
#include "../input/motion.h"
#include "../family/family_settings.h"
#include "../input/mapping.h"
#include "../input/gc_mapping.h"
#include "../input/xbox_mapping.h"
#include "../input/wii_mapping.h"
#include "mods_ui.h"
#include "controllers_ui.h"
#include "camera_ui.h"
#include "hub_game.h"
#include "ui_console.h"
#include "../game_folder.h"
#include "../settings_table.h"
#include "../version.h"
#include "../platform/input.h"
#include "../ios/usb/usb_utils.h"

#include <imgui.h>
#include <type_traits>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <format>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <span>
#include <string>
#include <thread>
#include <vector>


namespace
{
bool s_restartConfirmed = false;   // the player chose "restart now" (SettingsUI_TakeRestartRequest)
// rebinding a keyboard row: which row waits for a key (-1: none), whether the key is added to
// the row's keys or replaces them, and whether every key was let go since the click (so the
// click itself isn't taken as the new binding)
int s_keyWait = -1;
bool s_keyAdd = false;
bool s_keysReleased = false;
bool s_openRestartPrompt = false;    // show the "restart the game?" box on the next frame
const char* s_hoverHelp = nullptr;   // what the setting under the mouse or keyboard cursor does

void (*s_liveHook)() = nullptr;   // the hub: a playing game takes the saved settings over

// Called after a setting was changed: saves the settings. In the hub, a running game takes the saved
// values (hub_link.h applies the ones that may change during play). A setting that needs a restart
// brings up the restart question. For host InGame, the edited settings belong to the running game.
void Changed(SettingsHost shownIn, bool relaunchRequired)
{
    Config_Save();
    if (s_liveHook != nullptr) s_liveHook();
    // the launcher stops here: hotkeys and the restart box belong to a running game
    if (shownIn != SettingsHost::InGame) return;
    Hotkeys_ApplySettings();   // (in the game's own window: its speed, volume and texture dumping at once)
    if (relaunchRequired) s_openRestartPrompt = true;
}

// True when the last item holds focus and the keyboard/controller cursor is showing. A control
// keeps ImGui focus after a mouse click, so focus alone would keep its help up while the mouse
// is somewhere else; the Mods tab uses the same rule.
bool FocusedByNavigation()
{
    return ImGui::IsItemFocused() && ImGui::GetIO().NavVisible;
}

// The last item's explanation goes to the help area while the mouse is over it or the
// keyboard/controller cursor is on it. Copied, since some texts are built for one frame only.
void Help(const char* text)
{
    static std::string kept;
    if (!text || !(ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) || FocusedByNavigation())) return;
    kept = text;
    s_hoverHelp = kept.c_str();
}

// A note after the label of a setting the running game only takes when it starts again
std::string RestartSuffix(SettingsHost host, bool needsRestart)
{
    return host == SettingsHost::InGame && needsRestart ? " (needs a restart)" : "";
}

// The label with that note, put before any "##" so the widget's ID stays the same
std::string Tagged(const char* label, SettingsHost host, bool needsRestart)
{
    std::string l = label;
    std::string tag = RestartSuffix(host, needsRestart);
    size_t hidden = l.find("##");
    if (hidden == std::string::npos) return l + tag;
    return l.insert(hidden, tag);
}

// In the hub settings lie in layers (config.h Config_UseLayered): the global ones, a console's
// (Options > Settings), a game's. After a setting that is this page's own, a mark saying so and a
// button that puts back the value below it (as Dolphin shows a game's own settings in its
// properties); after one a game takes from its console, a note that it does. True: put back.
std::string ConsoleOfGame()
{
    // (not UiGame's: that is none for a game whose code isn't built, and its settings can be changed too)
    return Console_Name(GameFolder_SettingsConsole());
}
bool LayerMark(const void* id, bool own, bool belowIsConsoles)
{
    if (!own)
    {
        if (!belowIsConsoles) return false;
        ImGui::SameLine();
        ImGui::TextDisabled("(from %s)", ConsoleOfGame().c_str());
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Set for every %s game in Options > Settings. A change here is for this game only.", ConsoleOfGame().c_str());
        return false;
    }
    const bool console = Config_EditsConsole();
    ImGui::SameLine();
    ImGui::TextColored(ImGui::GetStyleColorVec4(ImGuiCol_CheckMark), console ? "(this console)" : "(this game)");
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip(console ? "Set for every game of this console; a game can still have its own in its Properties > Settings."
                                  : "Set for this game only. What is set for its console or for all games is in Options > Settings.");
    ImGui::SameLine();
    ImGui::PushID(id);
    const std::string label = belowIsConsoles ? "Use " + ConsoleOfGame() + "'s" : "Use global";
    const bool back = ImGui::SmallButton((label + "###back").c_str());
    ImGui::PopID();
    return back;
}

bool GameMark(SettingsHost host, void* member, size_t size, bool needsRestart)
{
    if (!LayerMark(member, Config_IsGameOverride(member, size), Config_BelowIsConsoles(member, size))) return false;
    Config_ResetToGlobal(member, size);
    Changed(host, needsRestart);
    return true;
}

// The same for a text setting (a button or key binding)
bool GameMarkStr(SettingsHost host, std::string* member)
{
    if (!LayerMark(member, Config_IsGameOverride(member), Config_BelowIsConsoles(member))) return false;
    Config_ResetToGlobal(member);
    Changed(host, false);
    return true;
}

// An on/off setting: saved as soon as it changes. True when it changed or went back to the
// global value.
bool Check(SettingsHost host, const char* label, bool& value, bool needsRestart, const char* help)
{
    bool changed = ImGui::Checkbox(Tagged(label, host, needsRestart).c_str(), &value);
    Help(help);
    if (changed)
    {
        Changed(host, needsRestart);
    }
    changed |= GameMark(host, &value, sizeof(value), needsRestart);
    return changed;
}

// A setting picked from a list: names[i] is shown for values[i]. True when the player picked
// another entry; the caller then calls Changed (after anything else that goes with it).
template <typename T>
bool Combo(SettingsHost host, const char* label, T& value, const T* values, const char* const* names, int count,
           bool needsRestart, const char* help)
{
    // the entry shown: the one holding the current value, else the first
    int shown = 0;
    for (int i = 0; i < count; i++)
        if (values[i] == value)
        {
            shown = i;
            break;
        }
    bool picked = false;
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14);
    if (ImGui::BeginCombo(Tagged(label, host, needsRestart).c_str(), count > 0 ? names[shown] : ""))
    {
        for (int i = 0; count > i; ++i)
        {
            ImGui::PushID(i);
            if (ImGui::Selectable(names[i], i == shown) && i != shown)
            {
                value = values[i];
                picked = true;
            }
            if (i == shown) ImGui::SetItemDefaultFocus();
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    Help(help);
    // the "this game" mark (its reset saves by itself and isn't counted as a pick)
    if constexpr (std::is_arithmetic_v<T> || std::is_enum_v<T>) GameMark(host, &value, sizeof(T), needsRestart);
    else if constexpr (std::is_same_v<T, std::string>) GameMarkStr(host, &value);
    return picked;
}

// a game of another core (Xbox 360, Xbox) is chosen: its console family plays it (external.h);
// its pages are the settings every console shares that apply to it, and its family's own rows.
// Never in a build without such games (ui_console.h).
bool ExternalGame() { return UiExternal(); }

// the settings are shown for a game whose code is loaded, so what it uses can be asked (GameAddr);
// not on a console's page or in the global settings, whatever game is chosen in the list
bool ShownGameKnown() { return !g_uiAllConsoles && !g_uiConsole && g_gameAddrs; }

// ---------------------------------------------------------------- console families' own rows
// (family/family_settings.h: the Xbox 360's and the Xbox's rows, drawn from their tables and kept
// in config.ini's [x360] / [xbox]; batch 8 of the Xbox cores plan)

// The chosen game's family table (nullptr: a GameCube/Wii game, or none chosen)
const FamilySettingsTable* GameFamilyTable()
{
    if (g_uiConsole) return FamilySettings_ForConsole(g_uiConsole);
    const GameInfo* g = UiGame();
    return g && Game_IsExternal(g) ? FamilySettings_ForConsole(g->console) : nullptr;
}

// A family row's mark and its button, as GameMark's. The button's ID is fixed: FamilyRow has pushed the
// row's key (the key's address, made anew each frame, would be another button on release than on press)
const char kFamilyRow = 0;
void FamilyMark(SettingsHost host, const std::string& key, bool needsRestart)
{
    if (!LayerMark(&kFamilyRow, Config_FamilyIsGameOverride(key), Config_FamilyBelowIsConsoles(key))) return;
    Config_FamilyResetToGlobal(key);
    Changed(host, needsRestart);
}

// One family row: a check box, a list, a number or a text, saved as soon as it changes (a row
// the game takes only at its next start says so while playing)
void FamilyRow(SettingsHost host, const FamilySettingsTable& t, const RaSetting& row)
{
    const std::string key = std::string(t.id) + "." + row.key;
    const bool restart = !row.live;
    const std::string label = Tagged(row.label, host, restart);
    const std::string value = Config_Family(g_config, key);
    std::string next = value;
    ImGui::PushID(key.c_str());
    switch (row.type)
    {
    case RA_SETTING_BOOL:
    {
        bool on = value == "1";
        if (ImGui::Checkbox(label.c_str(), &on)) next = on ? "1" : "0";
        break;
    }
    case RA_SETTING_CHOICE:
    {
        const auto choices = FamilySettings_Choices(row);
        size_t shown = 0;
        for (size_t i = 0; i < choices.size(); i++)
            if (choices[i].first == value) shown = i;
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14);
        if (ImGui::BeginCombo(label.c_str(), choices.empty() ? "" : choices[shown].second.c_str()))
        {
            for (size_t i = 0; i < choices.size(); i++)
            {
                if (ImGui::Selectable(choices[i].second.c_str(), i == shown) && i != shown) next = choices[i].first;
                if (i == shown) ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
        }
        break;
    }
    case RA_SETTING_INT:
    {
        int v = std::atoi(value.c_str());
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 7);
        if (ImGui::InputInt(label.c_str(), &v)) next = std::to_string(std::clamp(v, (int)row.min, (int)row.max));
        break;
    }
    case RA_SETTING_FLOAT:
    {
        float v = (float)std::atof(value.c_str());
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14);
        if (ImGui::SliderFloat(label.c_str(), &v, (float)row.min, (float)row.max, "%.2f")) next = std::format("{}", v);
        break;
    }
    case RA_SETTING_TEXT:
    {
        char buf[512];
        std::snprintf(buf, sizeof(buf), "%s", value.c_str());
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14);
        ImGui::InputText(label.c_str(), buf, sizeof(buf));
        if (ImGui::IsItemDeactivatedAfterEdit()) next = buf;
        break;
    }
    }
    Help(row.help);
    if (next != value && Config_SetFamily(key, next)) Changed(host, restart);
    FamilyMark(host, key, restart);
    ImGui::PopID();
}

// A table's rows of one page ("graphics", "controllers", "audio", "system"); false: none
bool FamilyRows(SettingsHost host, const FamilySettingsTable& t, const char* page)
{
    bool any = false;
    for (uint32_t i = 0; i < t.count; i++)
        if (strcmp(t.rows[i].page, page) == 0)
        {
            FamilyRow(host, t, t.rows[i]);
            any = true;
        }
    return any;
}

// Whether the family these settings are for has rows on a page
bool FamilyHasPage(const char* page)
{
    const FamilySettingsTable* t = GameFamilyTable();
    for (uint32_t i = 0; t && i < t->count; i++)
        if (strcmp(t->rows[i].page, page) == 0) return true;
    return false;
}

// A page's rows of the family the settings are for (the chosen game's, or a console's page)
void FamilyPage(SettingsHost host, const char* page)
{
    if (const FamilySettingsTable* t = GameFamilyTable()) FamilyRows(host, *t, page);
}

// How big the game's own window opens
void WindowSizeRow(SettingsHost host)
{
    Config& c = g_config;
    // the size the game's own window opens at (both members change together)
    static const int kSizes[][2] = { { 1280, 720 }, { 1600, 900 }, { 1920, 1080 }, { 2560, 1440 }, { 3840, 2160 } };
    int shown = -1;
    for (int i = 0; i < 5; i++)
        if (c.windowWidth == kSizes[i][0] && c.windowHeight == kSizes[i][1]) shown = i;
    std::string current = shown >= 0 ? std::format("{} x {}", kSizes[shown][0], kSizes[shown][1])
                                     : std::format("{} x {} (set by hand)", c.windowWidth, c.windowHeight);
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14);
    if (ImGui::BeginCombo("Window size", current.c_str()))
    {
        for (int i = 0; i < 5; i++)
        {
            std::string name = std::format("{} x {}", kSizes[i][0], kSizes[i][1]);
            if (ImGui::Selectable(name.c_str(), i == shown) && i != shown)
            {
                c.windowWidth = kSizes[i][0];
                c.windowHeight = kSizes[i][1];
                Changed(host, false);
            }
            if (i == shown) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }
    Help("How big the game's own window is when it isn't fullscreen.");
}

// Display, as Dolphin's Graphics settings: General for every console (the game's window),
// then how the console's games are drawn. The global settings have General only; a console's page
// (Options > Settings) and a game's settings both.
void DisplayGeneral(SettingsHost host)
{
    Config& c = g_config;
    ImGui::SeparatorText("Window");
#ifdef _WIN32
    Check(host, "Render to the main window", c.renderToMain, true,
          "The game plays inside this window, where the game list is (as Dolphin's \"Render to Main Window\"). "
          "Off: it opens a window of its own.");
#else
    ImGui::BeginDisabled();
    bool own = false;
    ImGui::Checkbox("Render to the main window", &own);
    ImGui::EndDisabled();
    Help("Not on Linux yet: the game opens a window of its own.");
#endif
    Check(host, "Fullscreen", c.fullscreen, false,
          "Fills the whole screen with the game. F11 or Alt+Enter switch it while playing; with the game inside "
          "the main window, it is the main window that goes fullscreen.");
    WindowSizeRow(host);
    Check(host, "Auto-adjust window size", c.autoAdjustWindow, false,
          "The game's own window takes the picture's size at the internal resolution (not in the main window or fullscreen).");
    Check(host, "Keep window on top", c.keepOnTop, false,
          "The game's window stays above other windows (with the game in the main window, the main window does).");
    // as Dolphin's "Show Mouse Cursor"
    const int cursors[] = { 0, 1, 2 };
    const char* cursorNames[] = { "On movement", "Always", "Never" };
    if (Combo(host, "Mouse cursor", c.mouseCursor, cursors, cursorNames, 3, false,
              "The mouse cursor over the game. On movement: shown while the mouse moves, hidden after 3 seconds still. "
              "(The Wii Remote pointer is the game's own.)"))
        Changed(host, false);
    ImGui::SeparatorText("Presentation");
    Check(host, "VSync", c.vsync, false,
          "Shows each frame in step with the screen's refresh. Only worth turning on if moving pictures tear "
          "(look split in two across the screen).");
    ImGui::SeparatorText("On-screen display");
    Check(host, "Show frame rate", c.showFps, false, "The frames per second the game shows, in the picture's top left corner.");
    Check(host, "Show graphics statistics", c.showGxStats, false,
          "Below the frame rate, as Dolphin's Show Statistics: frame times and their variation, the game's speed, "
          "how long the game's own thread and the graphics thread take each frame (and what they wait for), and "
          "what the game sends: draws, vertices, register loads, EFB copies, new textures, shaders and pipelines. "
          "For finding out why a game runs slowly.");
}

// A whole number setting typed in (with - and + buttons), kept within lo..hi
bool IntInput(SettingsHost host, const char* label, int& v, int lo, int hi, const char* help)
{
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 7);
    bool changed = ImGui::InputInt(label, &v);
    v = std::clamp(v, lo, hi);
    Help(help);
    if (changed) Changed(host, false);
    changed |= GameMark(host, &v, sizeof(v), false);
    return changed;
}

// A setting with a fractional value on a slider, kept within lo..hi
bool FloatSlider(SettingsHost host, const char* label, float& v, float lo, float hi, const char* format, const char* help)
{
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14);   // (all value controls line up)
    bool changed = ImGui::SliderFloat(label, &v, lo, hi, format, ImGuiSliderFlags_AlwaysClamp);
    Help(help);
    if (changed) Changed(host, false);
    changed |= GameMark(host, &v, sizeof(v), false);
    return changed;
}

// A whole number setting on a slider, kept within lo..hi
bool IntSlider(SettingsHost host, const char* label, int& v, int lo, int hi, const char* format, const char* help)
{
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14);   // (all value controls line up)
    bool changed = ImGui::SliderInt(label, &v, lo, hi, format, ImGuiSliderFlags_AlwaysClamp);
    Help(help);
    if (changed) Changed(host, false);
    changed |= GameMark(host, &v, sizeof(v), false);
    return changed;
}

// Stereoscopic 3D (Dolphin's Graphics > Enhancements > Stereoscopy: mode, depth, convergence,
// swap eyes). Changes while the game plays (gx/renderer.cpp ApplyStereo).
void Stereoscopy(SettingsHost host)
{
    Config& c = g_config;
    ImGui::SeparatorText("Stereoscopic 3D");
    const int modes[] = { 0, 1, 2, 3, 4 };
    const char* modeNames[] = { "Off", "Side-by-side", "Top-and-bottom", "Anaglyph", "Passive" };
    const int before = c.stereoMode;
    if (Combo(host, "Stereoscopic 3D mode", c.stereoMode, modes, modeNames, 5, false,
              "3D for 3D TVs and glasses: each eye gets its own picture. Side-by-side and top-and-bottom are "
              "for 3D TVs and VR viewers (set the TV to the same mode); anaglyph is for red/cyan glasses; passive "
              "is for passive 3D screens (alternate rows). Anaglyph and passive use the post-processing effect "
              "below, picked from Dolphin's anaglyph or passive shaders. Every scene is drawn twice, so it costs "
              "about twice the graphics work."))
    {
        // (as Dolphin: the effect follows the mode, its anaglyph / passive default or none)
        if (c.stereoMode == 3) c.postProcessingShader = "dubois";
        else if (c.stereoMode == 4) c.postProcessingShader = "horizontal";
        else if (before == 3 || before == 4) c.postProcessingShader = "";
        Changed(host, false);
    }
    if (c.stereoMode == 0) return;
    ImGui::Indent();
    IntSlider(host, "Depth", c.stereoDepth, 0, 100, "%d%%",
              "How far apart the eyes' pictures are: more depth, a stronger 3D effect.");
    IntSlider(host, "Convergence", c.stereoConvergence, 0, 1000, "%d",
              "The distance that appears at the screen's surface: what is nearer comes out of the screen, what "
              "is farther goes into it. Lower values bring the scene out.");
    Check(host, "Swap eyes", c.stereoSwapEyes, false,
          "Each eye gets the other's picture: for a TV or glasses that expect them the other way round.");
    ImGui::Unindent();
}

// The post-processing effect (Dolphin's Enhancements > Post-Processing Effect and its
// configuration window) and colour correction (Dolphin's Color Correction window): both
// change the picture while the game plays (gx/postprocess.h)
void PostEffect(SettingsHost host)
{
    Config& c = g_config;
    // the shaders to pick from, looked up once per settings window
    // (in the Anaglyph / Passive stereo modes, Dolphin's shaders of that kind: Stereoscopy)
    static std::vector<std::string> s_names;
    static int s_listedMode = -1;
    if (s_listedMode != c.stereoMode || ImGui::IsWindowAppearing())
    {
        s_names = PostProcess_ShaderList(c.stereoMode);
        s_listedMode = c.stereoMode;
    }
    std::vector<std::string> values = { "" };
    std::vector<const char*> names = { "Off" };
    bool known = c.postProcessingShader.empty();
    for (const std::string& n : s_names)
    {
        values.push_back(n);
        known |= n == c.postProcessingShader;
    }
    if (!known) values.push_back(c.postProcessingShader);   // (set by hand, not found: still shown)
    for (size_t i = 1; i < values.size(); i++) names.push_back(values[i].c_str());
    if (Combo(host, "Post-processing effect", c.postProcessingShader, values.data(), names.data(), (int)values.size(), false,
              "A shader run over the whole picture: Dolphin's post-processing effects (FXAA smooths edges, "
              "crt_lottes_fast and crt_pi look like a CRT TV, others change the colours), or your own "
              "Dolphin-format .glsl files in the shaders folder next to config.ini."))
        Changed(host, false);

    // the shader's options (its [configuration]), saved in postprocess.ini as they change
    static std::string s_optionsFor = "\x01";
    static std::vector<PPOption> s_options;
    if (s_optionsFor != c.postProcessingShader || ImGui::IsWindowAppearing())
    {
        s_options = PostProcess_LoadOptions(c.postProcessingShader);
        s_optionsFor = c.postProcessingShader;
    }
    if (!s_options.empty())
    {
        ImGui::Indent();
        bool edited = false;
        for (PPOption& o : s_options)
        {
            // an option that only matters while another (a bool) is on: under it, greyed out while off
            const PPOption* parent = nullptr;
            for (const PPOption& p : s_options)
                if (!o.dependent.empty() && p.name == o.dependent) parent = &p;
            if (parent) ImGui::Indent();
            ImGui::BeginDisabled(parent && parent->type == PPOption::Type::Bool && !parent->boolValue);
            ImGui::PushID(o.name.c_str());
            const char* label = o.guiName.empty() ? o.name.c_str() : o.guiName.c_str();
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14);   // (all value controls line up)
            if (o.type == PPOption::Type::Bool) edited |= ImGui::Checkbox(label, &o.boolValue);
            else
            {
                // one slider per value, each kept to its range and step (Dolphin's sliders)
                bool isFloat = o.type == PPOption::Type::Float;
                size_t count = isFloat ? o.floatValues.size() : o.intValues.size();
                for (size_t i = 0; i < count; i++)
                {
                    std::string l = count == 1 ? std::string(label) : std::format("{} ({})", label, "xyzw"[i]);
                    ImGui::PushID((int)i);
                    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14);   // (all value controls line up)
                    if (isFloat)
                    {
                        auto at = [&](const std::vector<float>& v, float d) { return i < v.size() ? v[i] : d; };
                        float lo = at(o.floatMin, 0.0f), hi = at(o.floatMax, 1.0f), step = at(o.floatStep, 0.0f);
                        if (ImGui::SliderFloat(l.c_str(), &o.floatValues[i], lo, hi, "%.3f", ImGuiSliderFlags_AlwaysClamp))
                        {
                            if (step > 0) o.floatValues[i] = std::clamp(lo + std::round((o.floatValues[i] - lo) / step) * step, lo, hi);
                            edited = true;
                        }
                    }
                    else
                    {
                        auto at = [&](const std::vector<int>& v, int d) { return i < v.size() ? v[i] : d; };
                        int lo = at(o.intMin, 0), hi = at(o.intMax, 100), step = at(o.intStep, 1);
                        if (ImGui::SliderInt(l.c_str(), &o.intValues[i], lo, hi, "%d", ImGuiSliderFlags_AlwaysClamp))
                        {
                            if (step > 1) o.intValues[i] = std::clamp(lo + (o.intValues[i] - lo + step / 2) / step * step, lo, hi);
                            edited = true;
                        }
                    }
                    ImGui::PopID();
                }
            }
            Help("An option of this effect (its own setting, kept for it in postprocess.ini).");
            ImGui::PopID();
            ImGui::EndDisabled();
            if (parent) ImGui::Unindent();
        }
        if (ImGui::SmallButton("Default options"))
        {
            // (the shader's own defaults: its options without the saved values)
            PostProcess_SaveOptions(c.postProcessingShader, {});
            s_options = PostProcess_LoadOptions(c.postProcessingShader);
            edited = true;
        }
        if (edited)
        {
            PostProcess_SaveOptions(c.postProcessingShader, s_options);
            Changed(host, false);   // (a game the hub plays reads them again)
        }
        ImGui::Unindent();
    }
}

// Dolphin's Color Correction window
void ColourCorrection(SettingsHost host)
{
    Config& c = g_config;
    if (ImGui::TreeNode("Color correction"))
    {
        Check(host, "Correct color space", c.correctColorSpace, false,
              "Converts the game's colours from the TV standard it was made for to your screen's (sRGB), "
              "so they look as they did on a TV of the time.");
        const int spaces[] = { 0, 1, 2 };
        const char* spaceNames[] = { "NTSC-M (America)", "NTSC-J (Japan)", "PAL (Europe)" };
        if (Combo(host, "Game color space", c.gameColorSpace, spaces, spaceNames, 3, false,
                  "The TV standard the game was made for: NTSC-M for American games, NTSC-J for Japanese ones "
                  "(bluer whites), PAL for European ones."))
            Changed(host, false);
        FloatSlider(host, "Game gamma", c.gameGamma, 2.2f, 2.8f, "%.2f",
                    "The gamma of the TVs the game was made on (2.35: a CRT TV's). Used by Correct SDR gamma, and "
                    "when the picture is sampled in linear light.");
        Check(host, "Correct SDR gamma", c.correctGamma, false,
              "Converts the game's gamma (above) to your screen's, so dark scenes are as dark as on a TV of the time.");
        ImGui::BeginDisabled(!c.correctGamma);
        Check(host, "sRGB display gamma", c.sdrDisplayGammaSRGB, false,
              "Your screen uses sRGB's gamma (most PC monitors). Off: the custom gamma below (TVs are often 2.2-2.4).");
        ImGui::BeginDisabled(c.sdrDisplayGammaSRGB);
        FloatSlider(host, "Custom display gamma", c.sdrDisplayCustomGamma, 2.2f, 2.8f, "%.2f",
                    "Your screen's gamma, when it isn't sRGB.");
        ImGui::EndDisabled();
        ImGui::EndDisabled();
        ImGui::TreePop();
    }
}

// GameCube and Wii games (this program draws them: GX translated to Direct3D 11)
// Display > GameCube / Wii > Backend (Dolphin's Graphics > General > Backend): the backends this
// build has (gx/gfx.h), each one this computer can't use greyed out with why. Whether each can
// be used is asked once, in the background (each check makes a device or a hidden window).
void BackendCombo(SettingsHost host)
{
    Config& c = g_config;
    static std::atomic<bool> asked{ false };
    if (!asked.exchange(true))
        std::thread([] {
            for (const GfxBackend* b : Gfx_Backends()) Gfx_BackendUsable(b);
        }).detach();
    const std::vector<const GfxBackend*>& list = Gfx_Backends();
    // Auto's pick: the first one that can be used (as Video_Init picks it)
    std::string autoName = "Auto";
    for (const GfxBackend* b : list)
    {
        bool ok = false;
        if (!Gfx_BackendKnown(b, ok))
        {
            autoName = "Auto (checking...)";
            break;
        }
        if (ok)
        {
            autoName = std::string("Auto (") + b->name + ")";
            break;
        }
    }
    const GfxBackend* cur = Gfx_FindBackend(c.gfxBackend);
    std::string curName = cur ? cur->name : autoName;
    if (bool ok; cur && Gfx_BackendKnown(cur, ok) && !ok) curName += " (can't be used here)";
    bool changed = false;
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14);
    if (ImGui::BeginCombo(Tagged("Graphics backend", host, true).c_str(), curName.c_str()))
    {
        if (ImGui::Selectable(autoName.c_str(), !cur) && cur)
        {
            c.gfxBackend = "auto";
            changed = true;
        }
        for (const GfxBackend* b : list)
        {
            bool ok = true;
            std::string why;
            bool known = Gfx_BackendKnown(b, ok, &why);
            std::string name = std::string(b->name) + (!known ? " (checking...)" : ok ? "" : " (can't be used here)");
            ImGui::PushID(b->id);
            if (ImGui::Selectable(name.c_str(), b == cur, known && !ok ? ImGuiSelectableFlags_Disabled : 0) && b != cur)
            {
                c.gfxBackend = b->id;
                changed = true;
            }
            // (the GPU it would draw with, or what's missing)
            if (known && !why.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", why.c_str());
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    Help("The graphics API that draws the game, as Dolphin's Backend. Auto takes the first one this computer can "
         "use (Direct3D 11 where there is one). Another one can help when a game draws wrongly or slowly with "
         "the first. Ones this computer can't use are greyed out (hover one for why).");
    if (changed) Changed(host, true);
    else GameMarkStr(host, &c.gfxBackend);
}

void AspectRows(SettingsHost host)
{
    Config& c = g_config;
    // the shape the picture is shown in, apart from what the game draws (Dolphin's Aspect Ratio)
    const int aspects[] = { 0, 1, 2, 3, 4 };
    const char* aspectNames[] = { "Auto", "Force 16:9", "Force 4:3", "Stretch to window", "Custom" };
    if (Combo(host, "Aspect ratio", c.aspectRatio, aspects, aspectNames, 5, false,
              "The picture's shape on screen. Auto: 16:9 with Widescreen on, else 4:3. Stretch fills the window. "
              "Custom: the width : height below (e.g. 21 : 9 for an ultrawide monitor)."))
        Changed(host, false);
    if (c.aspectRatio == 4)
    {
        ImGui::Indent();
        const char* h = "The custom shape, width : height (21 : 9 ultrawide, 16 : 10, 32 : 9 ...).";
        IntInput(host, "Width##aspect", c.customAspectW, 1, 1000, h);
        IntInput(host, "Height##aspect", c.customAspectH, 1, 1000, h);
        ImGui::Unindent();
    }
}

void CropRows(SettingsHost host)
{
    Config& c = g_config;
    // Dolphin's Custom Crop: the game's own pixels off each edge (overscan borders, black bars
    // some games draw), the picture keeping its pixel shape
    Check(host, "Crop", c.cropCustom, false,
          "Cut the edges off the picture: black borders some games draw, or the overscan a TV would hide. In the game's own pixels.");
    if (c.cropCustom)
    {
        ImGui::Indent();
        const char* h = "Pixels of the game's own picture (640 wide, about 480 high) cut off this edge.";
        IntInput(host, "Left##crop", c.crop[0], 0, 200, h);
        IntInput(host, "Right##crop", c.crop[1], 0, 200, h);
        IntInput(host, "Top##crop", c.crop[2], 0, 200, h);
        IntInput(host, "Bottom##crop", c.crop[3], 0, 200, h);
        ImGui::Unindent();
    }
}

void DisplayGcWii(SettingsHost host)
{
    Config& c = g_config;
    ImGui::SeparatorText("Backend");
    BackendCombo(host);
    ImGui::SeparatorText("Picture");
    Check(host, "Widescreen (16:9)", c.widescreen, true,
          UiWii() && !UiGameCube() ? "Same as the Wii's own 16:9 system option. Unchecked gives 4:3." : "Draws a 16:9 picture. Unchecked keeps the original 4:3.");
    AspectRows(host);
    // (Dolphin's Widescreen Hack)
    Check(host, "Widescreen hack", c.widescreenHack, false,
          "With Aspect ratio Force 16:9, Stretch or Custom, a 4:3 game's 3D scenes are widened to fill "
          "the picture, showing more at the sides, instead of being stretched. The HUD and menus still "
          "stretch, and some games hide things at the edges they never expected to show.");
    CropRows(host);
    // only games with a frame-rate patch (game_addrs.txt FrameRateTarget) can change it;
    // shown while the game isn't known yet, and in the global settings (every game's)
    if (!ShownGameKnown() || GameAddr(GA::FrameRateTarget))
    {
        const int rates[] = { 30, 60 };
        const char* rateNames[] = { "30 FPS (as the original)", "60 FPS" };
        if (Combo(host, "Frame rate", c.frameRate, rates, rateNames, 2, true,
                  "60 shows twice as many frames each second for smoother motion; the game itself still runs at "
                  "its usual speed. Takes effect when the game starts again."))
            Changed(host, true);
    }
    ImGui::SeparatorText("Enhancements");
    // each step multiplies the console's 640 x 528 frame buffer
    const int scales[] = { 1, 2, 3, 4, 5, 6 };
    const char* resolutionScaleLabels[] = { "1x (640 x 528)",    "2x (1280 x 1056)", "3x (1920 x 1584)",
                                 "4x (2560 x 2112)", "5x (3200 x 2640)", "6x (3840 x 3168)" };
    // (both change while the game plays: gx/renderer.cpp ApplyLiveSettings)
    if (Combo(host, "Internal resolution", c.internalScale, scales, resolutionScaleLabels, 6, false, "The size the game's image is drawn at before it is scaled to the window. Higher is sharper but costs more GPU time."))
        Changed(host, false);
    {
        const int levels[] = { 1, 2, 4, 8, 16 };
        const char* levelNames[] = { "Game's choice (off by default)", "2x", "4x", "8x", "16x" };
        if (Combo(host, "Anisotropic filtering", c.anisotropy, levels, levelNames, 5, false,
                  "Keeps textures sharp when they are seen at a shallow angle, such as floors and roads "
                  "stretching away into the distance."))
            Changed(host, false);
    }
    {
        // (Dolphin's Texture Filtering)
        const int modes[] = { 0, 1, 2 };
        const char* modeNames[] = { "Game's choice (default)", "Force nearest", "Force linear" };
        if (Combo(host, "Texture filtering", c.textureFilter, modes, modeNames, 3, false,
                  "Game's choice (default): each texture is filtered the way the game requests it. "
                  "Force nearest: every texture is sampled with nearest-neighbour, giving hard, blocky pixel edges. "
                  "Force linear: every texture is smoothed with bilinear sampling, which can blur text or HUD art the game meant to be sharp."))
            Changed(host, false);
    }
    // (Dolphin's Disable Fog)
    Check(host, "Disable fog", c.disableFog, false,
          "Removes the game's fog, so distant things are clear. Some games use fog for other effects "
          "(Mario Kart Wii's depth blur, darkening in some scenes): those break with it.");
    {
        // (Dolphin's Anti-Aliasing: MSAA, or SSAA with the box below; the EFB is made with it at start)
        const int counts[] = { 1, 2, 4, 8 };
        const char* countNames[] = { "None", "2x", "4x", "8x" };
        if (Combo(host, "Anti-aliasing", c.msaa, counts, countNames, 4, true,
                  "Smooths the jagged edges of 3D models by taking several samples per pixel (MSAA). 4x is a "
                  "good start; more costs the graphics card more, at a high internal resolution most of all. "
                  "Takes effect when the game starts again."))
            Changed(host, true);
        Check(host, "Supersampling (SSAA)", c.ssaa, true,
              "With anti-aliasing on: shades every sample, not only each pixel's edges, so textures and "
              "shimmering lights are smoothed too. Much slower than MSAA alone. Takes effect when the game "
              "starts again.");
    }
    // (Dolphin's Per-Pixel Lighting; the shaders are made for it at start)
    Check(host, "Per-pixel lighting", c.perPixelLighting, true,
          "Works out the lighting for each pixel instead of each corner of the 3D models, so lights, "
          "spotlights and shine on low-polygon models are smooth instead of blotchy. A little slower on "
          "the graphics card. Takes effect when the game starts again.");
    {
        // (Dolphin's Arbitrary Mipmap Detection, with Dolphin's per-game choice as Auto)
        const int modes[] = { 0, 1, 2 };
        const char* modeNames[] = { "Auto (as Dolphin runs the game)", "On", "Off" };
        if (Combo(host, "Arbitrary mipmap detection", c.arbitraryMipmaps, modes, modeNames, 3, false,
                  "Some games draw their smaller texture versions by hand for effects that switch on at a "
                  "distance (fog, water, the sky in Mario Galaxy). At a higher internal resolution those "
                  "effects would move farther away; this keeps them where they are at 1x. Auto: for the games "
                  "Dolphin's settings turn it on for."))
            Changed(host, false);
    }
    Check(host, "Load custom textures", c.texturePack, false,
          "Loads HD replacement textures made for Dolphin. It searches texture_pack_dir from config.ini; "
          "without that, a textures folder beside the program, game/textures, "
          "and Dolphin's Load/Textures, in this order.");
    // (Dolphin's Dump Textures: the start of a texture pack)
    Check(host, "Dump textures", c.dumpTextures, false,
          "Writes every texture the game uses as a PNG in dump/textures/<game ID>, named as texture packs "
          "name them, to make a pack from. Slows the game while new textures appear.");
    // (Dolphin's Graphics > Advanced > Enable Graphics Mods)
    Check(host, "Graphics mods", c.graphicsMods, false,
          "Dolphin's graphics mods: small fixes and changes to what a game draws (removing or fixing bloom, "
          "depth of field or the HUD, effects at their original resolution). Which ones are on is picked in "
          "each game's Properties > Graphics Mods; off here, none of them is used.");
    // (Dolphin's Post-Processing Effect and Color Correction, then its Stereoscopy)
    PostEffect(host);
    ColourCorrection(host);
    Stereoscopy(host);
    // (Dolphin's Free Look Settings: Enable, Camera Control, Configure Controller)
    ImGui::SeparatorText("Free Look");
    Check(host, "Free Look", c.freeLook, false,
          "A camera of your own, moved around the game's 3D scenes with the Free Look controls (by default "
          "Shift + W/A/S/D to move, Shift + Q/E down and up, Shift + R back to the game's view, and dragging "
          "with the right mouse button to look around). The HUD stays where it is. Also the Toggle Free Look hotkey.");
    {
        const int types[] = { 0, 1, 2 };
        const char* typeNames[] = { "Six Axis", "First Person", "Orbital" };
        if (Combo(host, "Camera control", c.freeLookControl, types, typeNames, 3, false,
                  "Six Axis: every move and turn is relative to the camera, as in a fly-through. First Person: "
                  "turns are only up/down and left/right, moves go where the camera looks. Orbital: the scene "
                  "turns around its centre, forward and backward zoom in and out."))
            Changed(host, false);
    }
    if (ImGui::Button("Free Look controls...")) ControllersUI_OpenFreeLook();
    // engine internals: the game's graphics are still GPU commands translated as the game
    // runs, so these exist, but nobody needs to change them to play
    ImGui::SeparatorText("Advanced");
    {
        // (Dolphin's Shader Compilation)
        const int modes[] = { 0, 1, 2, 3 };
        const char* modeNames[] = { "Specialized", "Skip drawing", "Hybrid ubershaders (default)", "Exclusive ubershaders" };
        if (Combo(host, "Shader compilation", c.shaderMode, modes, modeNames, 4, false,
                  "How new effects are made ready. Specialized (as in Dolphin): the game waits the "
                  "first time an effect needs a new shader, a short hitch once; the cheapest while playing. "
                  "Skip drawing: made in the background, an object may show up a frame or two late. "
                  "Hybrid ubershaders (default): made in the background and drawn with ubershaders meanwhile, so nothing "
                  "is missing or hitches, but those draws are slow on phones and weaker graphics cards. "
                  "Exclusive ubershaders: always them, no compiling while playing, slower on the graphics card."))
            Changed(host, false);
    }
    {
        // (Dolphin's Store EFB Copies to Texture Only, the other way round)
        const int modes[] = { 0, 1, 2 };
        const char* modeNames[] = { "Auto (as Dolphin runs the game)", "Always (slower)", "Never (GPU only, fastest)" };
        if (Combo(host, "EFB copies to RAM", c.efbCopies, modes, modeNames, 3, true,
              "Copies the game makes of its picture (reflections, blur, screen wipes) stay on the graphics card. "
              "Some games read them with the CPU too, so they also have to be written to RAM, which is slower. "
              "Auto does that for the games Dolphin's settings mark (e.g. Super Mario Sunshine). "
              "Always: for an effect that looks wrong in a game not marked. Never: fastest, but such effects can break."))
            Changed(host, true);
    }
    {
        // (Dolphin's Hacks > Scaled EFB Copy, with Dolphin's per-game choice as Auto)
        const int modes[] = { 0, 1, 2 };
        const char* modeNames[] = { "Auto (on; off where Dolphin turns it off)", "On", "Off (the console's resolution)" };
        if (Combo(host, "Scaled EFB copies", c.scaledEfbCopies, modes, modeNames, 3, false,
                  "The game's copies of its picture (reflections, blur, bloom) at the internal resolution, or at "
                  "the console's own. Off makes those effects blockier, and fixes the few games whose effects "
                  "look wrong at a higher resolution."))
            Changed(host, false);
    }
    Check(host, "GPU on its own thread", c.gpuThread, true,
          "Processes the game's GPU command stream on a separate thread (a second core). Recommended on; turn it off only for debugging.");
}

// Xbox 360 games: the internal resolution (a setting kept with the others, "xbox_scale"), then
// the Xbox 360 family's graphics rows (cores/x360/host/x360_settings.h)
void DisplayXbox360(SettingsHost host)
{
    Config& c = g_config;
    ImGui::SeparatorText("Picture");
    const int xs[] = { 1, 2, 3 };
    const char* xsNames[] = { "1x (1280 x 720)", "2x (2560 x 1440)", "3x (3840 x 2160)" };
    // (ReXGlue makes its render targets at the start: a new scale needs the game started again)
    if (Combo(host, "Internal resolution##x360", c.xboxScale, xs, xsNames, 3, true, "Resolution Xbox 360 games are rendered at."))
        Changed(host, true);
    if (const FamilySettingsTable* t = FamilySettings_ForId("x360")) FamilyRows(host, *t, "graphics");
}

// original Xbox games: the Xbox family's graphics rows (cores/xbox/host/xbox_settings.h)
void DisplayXbox(SettingsHost host)
{
    ImGui::SeparatorText("Picture");
    if (const FamilySettingsTable* t = FamilySettings_ForId("xbox")) FamilyRows(host, *t, "graphics");
}

// The Display tab: General, then the console's own
void DrawDisplayPane(SettingsHost host)
{
    // the console this shows: the page's or the chosen game's (none in the global settings)
    bool gcWii = !g_uiAllConsoles && UiGcWii() && !ExternalGame();
    bool x360 = !g_uiAllConsoles && UiXbox360();
    bool xbox = !g_uiAllConsoles && UiXbox();
    // test aid: RECOMP_UI_SHOT_DISPLAYTAB=<tab name> opens that Display tab first (UI screenshots)
    static const char* captureTabName = getenv("RECOMP_UI_SHOT_DISPLAYTAB");
    static int tabShotFrameCount = 0;
    const bool shot = captureTabName && tabShotFrameCount++ < 2;   // (only while the first two frames are drawn)
    auto pick = [&](const char* name) { return shot && !_stricmp(captureTabName, name) ? ImGuiTabItemFlags_SetSelected : 0; };
    if (ImGui::BeginTabBar("display"))
    {
        if (ImGui::BeginTabItem("General", nullptr, pick("General")))
        {
            DisplayGeneral(host);
            ImGui::EndTabItem();
        }
        if (gcWii && ImGui::BeginTabItem("GameCube / Wii", nullptr, pick("GameCube / Wii")))
        {
            DisplayGcWii(host);
            ImGui::EndTabItem();
        }
        if (x360 && ImGui::BeginTabItem("Xbox 360", nullptr, pick("Xbox 360")))
        {
            DisplayXbox360(host);
            ImGui::EndTabItem();
        }
        if (xbox && ImGui::BeginTabItem("Xbox", nullptr, pick("Xbox")))
        {
            DisplayXbox(host);
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
}

// ---------------------------------------------------------------- binding names
// The 12 bindings (Config::bind) drive the logical buttons A, X, B, Y, RB, LB, Start, Back,
// LS, RS, RT, LT (input/gamepad.cpp). What that is to the game depends on player 1's
// controller type: GameCube buttons (input/pad_status.cpp) or Wii Remote + Nunchuk actions
// (input/motion.cpp). "" = the binding does nothing there, and its row is hidden.

// player 1 is a GameCube controller
// (on a console's page no game says so: what Auto gives most of its games, as Gamepad_Type)
PadType PlayerType(int i)
{
    if (!g_uiConsole) return Gamepad_Type(i);
    if (UiGameCube()) return PadType::GameCube;
    const int gc = g_config.controllerType[i], wii = g_config.wiimoteType[i];
    if (wii == 3) return PadType::RealWiiRemote;
    if (wii != 2 && (gc == 1 || gc == 5)) return PadType::GameCube;
    return wii == 4 ? PadType::None : PadType::WiiRemote;
}
bool BindingsAsGameCube() { return PlayerType(0) == PadType::GameCube; }

// games with sword motion: X, Y, RT, LT make gestures (motion.cpp); otherwise they do nothing
bool HasSwordMotion()
{
    const GameInfo* g = UiGame();
    return g && strcmp(g->motionProfile, "sword") == 0;
}

const char* ActionLabel(int i)
{
    static const char* const kGameCube[12] = { "GameCube A", "GameCube X", "GameCube B", "GameCube Y", "GameCube Z", "",
                                               "GameCube Start", "", "", "", "GameCube R (trigger)", "GameCube L (trigger)" };
    static const char* const kWii[12] = { "Wii A", "Swing the Remote", "Wii B", "Shake the Nunchuk", "Nunchuk Z", "Nunchuk C",
                                          "Wii +", "Wii -", "Wii 1", "Wii 2", "Thrust the Remote forward", "Pull the Remote back" };
    if (BindingsAsGameCube()) return kGameCube[i];
    const GameInfo* g = UiGame();
    if (g && g->inputActions) return g->inputActions[i];
    bool gesture = i == 1 || i == 3 || i == 10 || i == 11;
    return (gesture && !HasSwordMotion()) ? "" : kWii[i];
}

// the 21 keyboard rows (Config::keys): the 12 above, HOME, the D-pad, the movement stick
const char* KeyActionLabel(int i)
{
    if (i < 12) return ActionLabel(i);
    bool gc = BindingsAsGameCube();
    static const char* const kDpad[4] = { "D-pad up", "D-pad down", "D-pad left", "D-pad right" };
    static const char* const kGcStick[4] = { "Control stick up", "Control stick down", "Control stick left", "Control stick right" };
    static const char* const kNunchuk[4] = { "Nunchuk stick up", "Nunchuk stick down", "Nunchuk stick left", "Nunchuk stick right" };
    static const char* const kMove[4] = { "Move up", "Move down", "Move left", "Move right" };
    if (i == 12) return gc ? "" : "Wii HOME button";
    if (i < 17) return kDpad[i - 13];
    if (gc) return kGcStick[i - 17];
    return Motion_Sideways() ? kMove[i - 17] : kNunchuk[i - 17];   // sideways: the D-pad moves
}

// One player's controller profile for this game: "(port's mapping)" or a profile saved in
// Options > Controllers (config.h padProfile / wiimoteProfile)
void ProfileCombo(SettingsHost host, const char* label, const ControllerKind& k, int port, std::string& value)
{
    const char* none = "(the port's own mapping)";
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14);
    if (ImGui::BeginCombo(label, value.empty() ? none : value.c_str()))
    {
        std::vector<std::string> names = Mapping_Profiles(k);
        names.insert(names.begin(), "");
        for (const std::string& n : names)
            if (ImGui::Selectable(n.empty() ? none : n.c_str(), n == value) && n != value)
            {
                Mapping_SetGameProfile(k, port, n);
                Changed(host, false);
            }
        ImGui::EndCombo();
    }
    GameMarkStr(host, &value);
}

// The Input tab: controllers, their button bindings, and the keyboard and mouse
void DrawControlsPane(SettingsHost host)
{
    Config& c = g_config;
    ImGui::SeparatorText("Controller");
    Check(host, "Rumble", c.rumble, false, "Lets the controller vibrate whenever the game asks for rumble.");
    ImGui::BeginDisabled(!c.rumble);
    IntSlider(host, "Rumble strength", c.rumbleStrength, 10, 100, "%d%%",
              "How strong it is. A real Wii Remote and a controller on the GameCube adapter only know on and off.");
    ImGui::EndDisabled();
    if (g_uiAllConsoles)
    {
        ImGui::Spacing();
        ImGui::TextDisabled("Which controller each player has is in Options > Controllers; a console's buttons and keys are on its");
        ImGui::TextDisabled("page in Options > Settings.");
        return;
    }
    if (ExternalGame())
    {
        // (its console family reads four Xbox controllers from this program's mappings:
        // family/family_host.cpp RaHost.pad, input/xbox_mapping.h)
        ImGui::Spacing();
        ImGui::TextDisabled("Each player's PC controller is that player's Xbox controller, as it is. A port can have its");
        ImGui::TextDisabled("own mapping (any controller, the keyboard) in Options > Controllers > Xbox Controllers.");
        // a Kinect game played without a sensor (batch 9): which Xbox control makes which body
        // action, so each can be put on any key or controller through those mappings
        const GameInfo* g = UiGame();
        if (g && g->bodyActions)
        {
            // what plays the body (batch 14; batch 13 adds its Kinect sensors to this list):
            // Controller is the default and opens nothing; Webcam is offered only in a game's own
            // settings (off by default, per game: FRR-STUDY 5.2) and lists the cameras only once
            // picked (motion/camera_gate.h)
            ImGui::SeparatorText("Kinect input");
            // (batch 13: a real Kinect through its open driver, libfreenect / libfreenect2; on
            // Windows the sensor needs the WinUSB driver, set once with Zadig: docs/kinect.md.
            // Windows and Linux only: the driver library isn't in the Android app)
#if defined(__ANDROID__)
            static const std::string kBodyInputs[] = { "controller", "webcam" };
            static const char* const kBodyInputNames[] = { "Controller (no camera)", "Webcam" };
#else
            static const std::string kBodyInputs[] = { "controller", "webcam", "kinect1", "kinect2" };
            static const char* const kBodyInputNames[] = { "Controller (no camera)", "Webcam", "Kinect (Xbox 360 sensor)",
                                                           "Kinect (Xbox One sensor)" };
#endif
            constexpr int kBodyInputCount = int(sizeof(kBodyInputs) / sizeof(kBodyInputs[0]));
            const bool perGame = !g_uiConsole && (Config_Layered() || host == SettingsHost::InGame);
            if (!perGame)
                ImGui::TextDisabled("A webcam or a Kinect is chosen in each game's own settings (Properties > Input); off unless picked there.");
            else
            {
                const bool wasWebcam = c.bodyInput == "webcam";
                if (Combo(host, "Body##bodyinput", c.bodyInput, kBodyInputs, kBodyInputNames, kBodyInputCount, false,
                          "Controller: the body is made from the Xbox controls below; no camera is used.\n"
                          "Webcam: a camera in front of you finds your body (ONNX Runtime and the MediaPipe pose model, "
                          "on this PC only); player 1 plays with the body, a controller takes over while it is touched.\n"
                          "Kinect: a real Kinect plays both players, as on a console (its own driver, no Microsoft runtime). "
                          "On Windows the sensor needs the WinUSB driver, set once with Zadig (docs/kinect.md).\n"
                          "While the camera is on the hub says \"Camera on\"; one click there (or Ctrl+Shift+C) turns it off."))
                    Changed(host, false);
                if (c.bodyInput == "webcam")
                {
                    if (!wasWebcam) CameraUI_Devices(true);   // (picked just now: list them now)
                    const std::vector<std::string>& cams = CameraUI_Devices();
                    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14);
                    if (ImGui::BeginCombo("Camera##cameradevice", c.cameraDevice.empty() ? (cams.empty() ? "(none found)" : cams[0].c_str())
                                                                                         : c.cameraDevice.c_str()))
                    {
                        for (const std::string& n : cams)
                            if (ImGui::Selectable(n.c_str(), n == c.cameraDevice) && n != c.cameraDevice)
                            {
                                c.cameraDevice = n;
                                Changed(host, false);
                            }
                        ImGui::EndCombo();
                    }
                    Help("The camera by its name (the first one when none is picked).");
                    GameMarkStr(host, &c.cameraDevice);
                    ImGui::SameLine();
                    if (ImGui::SmallButton("Look again##cameras")) CameraUI_Devices(true);
                    Check(host, "The camera mirrors its picture", c.cameraMirror, false,
                          "Some cameras (phone webcam apps) hand over a mirrored picture; nothing in a picture tells, so say so here "
                          "if your left and right come out swapped.");
                    CameraUI_Preview(c.cameraDevice, c.cameraMirror, HubGame_Running() && HubGame_CameraOn());
                    ImGui::TextDisabled("Pictures stay on this PC: none is saved or sent.");
                }
            }
            ImGui::SeparatorText("Kinect actions (no sensor needed)");
            ImGui::TextDisabled("This game is played with Kinect. Without a sensor these Xbox controls make the motions; map");
            ImGui::TextDisabled(c.bodyInput == "webcam" ? "them to any keys or controller like any Xbox control (they take over from the webcam while used)."
                                                        : "them to any keys or controller like any Xbox control. No camera or microphone is used.");
            if (ImGui::BeginTable("##bodyactions", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit))
            {
                for (const char* const* a = g->bodyActions; *a; a++)
                {
                    const char* eq = std::strchr(*a, '=');
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    ImGui::TextUnformatted(*a, eq ? eq : *a + std::strlen(*a));
                    ImGui::TableNextColumn();
                    ImGui::TextUnformatted(eq ? eq + 1 : "");
                }
                ImGui::EndTable();
            }
        }
        if (Config_Layered() || host == SettingsHost::InGame)
        {
            ImGui::SeparatorText(g_uiConsole ? "Controller profiles for this console" : "Controller profiles for this game");
            ImGui::TextDisabled(g_uiConsole ? "A profile saved in Options > Controllers that its games use instead of the port's own mapping."
                                            : "A profile saved in Options > Controllers that this game uses instead of the port's own mapping.");
            for (int i = 0; i < 4; i++)
            {
                ImGui::PushID(300 + i);
                ProfileCombo(host, std::format("Player {} Xbox controller", i + 1).c_str(), XboxPad_Kind(), i, c.xboxProfile[i]);
                ImGui::PopID();
            }
        }
        FamilyPage(host, "controllers");   // (its family's own controller rows, if it has any)
        return;
    }
    // button names as printed on player 1's controller
    const bool ps = Pad_PlayStation(0);
    // what each PC controller is to the game (Gamepad_Type): one device each. Only the kinds
    // the chosen game can use: GameCube controllers for GameCube games and Wii games that
    // read one (PADRead), Wii Remotes for Wii games
    bool readsPad = ShownGameKnown() ? GameAddr(GA::PADRead) != 0 : true;
    bool gcPad = UiGameCube() || (UiWii() && readsPad);
    bool wiiRemote = UiWii();
    // Two settings per player, apart as in Dolphin: the GameCube port (Config::controllerType)
    // and, in Wii games, the Wii Remote (Config::wiimoteType); Gamepad_Type picks the device.
    // A GameCube game has no Wii Remotes, so it lists none.
    int gcTypes[8], gcN = 0, wiiTypes[4], wiiN = 0;
    const char* gcNames[8];
    const char* wiiNames[4];
    auto offerGc = [&](int id, const char* name) { gcTypes[gcN] = id; gcNames[gcN++] = name; };
    auto offerWii = [&](int id, const char* name) { wiiTypes[wiiN] = id; wiiNames[wiiN++] = name; };
    // Auto: as Gamepad_Type (input/pad_hle.cpp): a Wii game's is a Wii Remote unless its
    // recipe says players use a GameCube controller
    bool autoGc = UiGameCube() || (UiWii() && UiGame() && UiGame()->gameCubeController);
    offerGc(0, UiGameCube() ? "Auto (GameCube controller)" : autoGc ? "Auto (the game's choice)" : "Auto (not used: the game plays with the Wii Remote)");
    offerGc(1, "GameCube controller");
    offerGc(5, "GameCube Adapter for Wii U");
    if (UiGameCube()) offerGc(6, "GBA (TCP)");
#ifdef RECOMP_HAS_MGBA
    if (UiGameCube()) offerGc(7, "GBA (Integrated)");
#endif
    offerGc(4, "None");
    offerWii(0, autoGc ? "Auto (GameCube controller)" : "Auto (Wii Remote + Nunchuk)");
    offerWii(2, "Wii Remote + Nunchuk (emulated)");
    offerWii(3, "Real Wii Remote");
    offerWii(4, "None");
    std::string gcHelp = "This player's GameCube controller port. GameCube: the game's GameCube controller controls. "
                         "GameCube Adapter for Wii U: the real GameCube controller in this port of the adapter, as it is "
                         "(Auto uses it too when one is plugged in).";
    if (UiGameCube())
        gcHelp += " GBA (TCP): a Game Boy Advance on a link cable, played in another emulator that connects to this "
                  "computer (mGBA: File > Connect to Dolphin; VBA-M: link type GameCube). GBA (Integrated): a GBA emulated "
                  "here (mGBA), shown under the game; its BIOS and cartridge are set in Options > Controllers.";
    else
        gcHelp += " A Wii Remote chosen for the player comes first.";
    gcHelp += " None: no GameCube controller in this port.";
    std::string wiiHelp = "This player's Wii Remote. Wii Remote (emulated): a Wii Remote with Nunchuk made from this "
                          "controller, motion from the sticks. Real Wii Remote: an actual remote, connected in Options > "
                          "Controllers, paired in the system's Bluetooth settings or through a DolphinBar. None: no Wii "
                          "Remote (the GameCube controller, where the game plays with one).";
    bool anyReal = false;
    for (int i = 0; i < 4; i++)
    {
        ImGui::PushID(100 + i);
        if (gcPad)
        {
            std::string label = std::format("Player {} {}", i + 1, wiiRemote ? "GameCube controller" : "controller");
            if (Combo(host, label.c_str(), c.controllerType[i], gcTypes, gcNames, gcN, false, gcHelp.c_str()))
                Changed(host, false);
        }
        if (wiiRemote)
        {
            std::string label = std::format("Player {} Wii Remote", i + 1);
            if (Combo(host, label.c_str(), c.wiimoteType[i], wiiTypes, wiiNames, wiiN, false, wiiHelp.c_str()))
                Changed(host, false);
            anyReal |= c.wiimoteType[i] == 3;
        }
        ImGui::PopID();
    }
    if (anyReal)
        ImGui::TextDisabled("Real Wii Remotes connected: %d. Connect them in Options > Controllers (Pair Up / Refresh), "
                            "pair them in the system's Bluetooth settings, or use a DolphinBar in mode 4.", WiimoteReal_Count());
    // a game's own controller profiles (Dolphin's per-game profiles): only with a game's
    // settings (Properties, in game), not the global ones
    if (Config_Layered() || host == SettingsHost::InGame)
    {
        ImGui::SeparatorText(g_uiConsole ? "Controller profiles for this console" : "Controller profiles for this game");
        ImGui::TextDisabled(g_uiConsole ? "A profile saved in Options > Controllers that its games use instead of the port's own mapping."
                                        : "A profile saved in Options > Controllers that this game uses instead of the port's own mapping.");
        for (int i = 0; i < 4; i++)
        {
            ImGui::PushID(200 + i);
            if (gcPad) ProfileCombo(host, std::format("Player {} GameCube controller", i + 1).c_str(), GcPad_Kind(), i, c.padProfile[i]);
            if (wiiRemote) ProfileCombo(host, std::format("Player {} Wii Remote", i + 1).c_str(), Wiimote_Kind(), i, c.wiimoteProfile[i]);
            ImGui::PopID();
        }
    }
    if (!BindingsAsGameCube())
        ImGui::TextDisabled(ps ? "On PlayStation pads, the PS button (or Create and Options together) gives the Wii HOME button."
                               : "On other pads, View and Start together give the Wii HOME button.");

    ImGui::SeparatorText("Button bindings");
    ImGui::TextDisabled(BindingsAsGameCube() ? "Names for player 1's GameCube controller; rows the GameCube controller doesn't have are hidden."
                                             : "Names for player 1's Wii Remote and Nunchuk; rows that do nothing in this game are hidden.");
    // what config.ini stores for a button (the names input/gamepad.cpp reads; NONE: unbound),
    // and how each is shown for an Xbox-style and a PlayStation controller, in the same order
    static const std::string kButtonValues[17] = { "A",    "B",  "X",    "Y",    "LB",   "RB",    "LT",   "RT",  "START",
                                                   "BACK", "LS", "RS",   "UP",   "DOWN", "LEFT",  "RIGHT", "NONE" };
    static const char* const kXboxNames[17] = { "A button", "B button", "X button", "Y button",
                                                "Left bumper", "Right bumper", "Left trigger", "Right trigger",
                                                "Menu (Start)", "View (Back)", "Left stick press", "Right stick press",
                                                "D-pad up", "D-pad down", "D-pad left", "D-pad right", "(unbound)" };
    static const char* const kPsNames[17] = { "Cross", "Circle", "Square", "Triangle",
                                              "L1", "R1", "L2", "R2",
                                              "Options", "Create (Share)", "L3 (left stick press)", "R3 (right stick press)",
                                              "D-pad up", "D-pad down", "D-pad left", "D-pad right", "(unbound)" };
    for (int i = 0; i < 12; i++)
    {
        const char* label = ActionLabel(i);
        if (!*label) continue;   // does nothing for this controller type / game
        // (config.ini may hold the name in any case: matched upper-cased)
        std::transform(c.bind[i].begin(), c.bind[i].end(), c.bind[i].begin(), [](unsigned char ch) { return (char)toupper(ch); });
        ImGui::PushID(i);
        if (Combo(host, label, c.bind[i], kButtonValues, ps ? kPsNames : kXboxNames, 17, false,
                  "The controller button that does this."))
            Changed(host, false);
        ImGui::PopID();
    }
    if (ImGui::Button("Reset buttons to defaults"))
    {
        static const Config kDefaults;
        for (int i = 0; i < 12; i++) c.bind[i] = kDefaults.bind[i];
        Changed(host, false);
    }

    ImGui::SeparatorText("Keyboard and mouse");
    // A row of the keys table is listening for a new key; Esc aborts. First every key and button must be
    // up (including the mouse click that started the listening); then the first key or mouse button
    // pressed is assigned.
    if (s_keyWait >= 0)
    {
        if (ImGui::IsKeyPressed(ImGuiKey_Escape, false))
            s_keyWait = -1;
        else if (int held = Gamepad_HeldKey(); !s_keysReleased)
            s_keysReleased = held == 0;
        else if (held)
        {
            std::string name = Gamepad_KeyName(held);
            std::string& keys = c.keys[s_keyWait];
            if (s_keyAdd && !keys.empty() && keys != "NONE")
            {
                // added to the row's keys, unless it is one of them already
                std::vector<int> have = Gamepad_ParseKeys(keys);
                if (std::find(have.begin(), have.end(), held) == have.end()) keys += ", " + name;
            }
            else
                keys = name;
            s_keyWait = -1;
            Changed(host, false);
        }
    }
    if (ImGui::BeginTable("keys", 2, ImGuiTableFlags_SizingStretchProp))
    {
        for (int i = 0; i < 21; i++)
        {
            const char* label = KeyActionLabel(i);
            if (!*label) continue;   // does nothing for this controller type / game
            ImGui::PushID(1000 + i);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(label);
            ImGui::TableNextColumn();
            if (s_keyWait == i)
                ImGui::TextColored(ImGui::GetStyleColorVec4(ImGuiCol_CheckMark), "Waiting for a key or mouse button... (Esc cancels)");
            else
            {
                // Set replaces the row's keys, + adds one more, Clear unbinds it
                auto listen = [&](bool add) {
                    s_keyWait = i;
                    s_keyAdd = add;
                    s_keysReleased = false;
                };
                if (ImGui::SmallButton("Set")) listen(false);
                Help("Click, then press the key or mouse button to use instead.");
                ImGui::SameLine();
                if (ImGui::SmallButton("+")) listen(true);
                Help("Binds an extra input to this action while keeping the ones it has. Click, then press the key or mouse button.");
                ImGui::SameLine();
                if (ImGui::SmallButton("Clear"))
                {
                    c.keys[i] = "NONE";
                    Changed(host, false);
                }
                ImGui::SameLine();
                ImGui::TextUnformatted(c.keys[i].c_str());
                GameMarkStr(host, &c.keys[i]);   // (a game's own key binding)
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    if (ImGui::Button("Reset keys to defaults"))
    {
        static const Config kDefaults;
        for (int i = 0; i < 21; i++) c.keys[i] = kDefaults.keys[i];
        s_keyWait = -1;
        Changed(host, false);
    }
    ImGui::TextDisabled(!BindingsAsGameCube() ? "Fullscreen, pause and screenshot keys are in Options > Hotkey Settings. The mouse moves the Wii Remote's pointer."
                                : "Fullscreen, pause and screenshot keys are in Options > Hotkey Settings.");
}

// The Audio tab of an Xbox 360 or Xbox game: the volume (the hub's own, the same as the System
// tab's for other games: the host applies it to the family's sound), then its family's rows
void DrawFamilySoundPane(SettingsHost host)
{
    Config& c = g_config;
    ImGui::SeparatorText("Sound");
    const int vols[] = { 0, 10, 20, 30, 40, 50, 60, 70, 80, 90, 100 };
    const char* volNames[] = { "Muted", "10%", "20%", "30%", "40%", "50%", "60%", "70%", "80%", "90%", "100%" };
    if (Combo(host, "Volume", c.volume, vols, volNames, 11, false,
              "The game's sound volume (the Volume Up / Down / Mute hotkeys change it too)."))
        Changed(host, false);
    FamilyPage(host, "audio");
}

// The System tab of an Xbox 360 or Xbox game: its family's rows (the console's language...)
void DrawFamilySystemPane(SettingsHost host)
{
    ImGui::SeparatorText("System");
    if (!FamilyHasPage("system")) ImGui::TextDisabled("Nothing to set for this console here.");
    FamilyPage(host, "system");
    ImGui::Spacing();
    ImGui::TextDisabled("Settings are kept in %s", Config_Path().c_str());
}

// The Audio tab (Wii games): the Wii Remote's own speaker
void DrawSoundPane(SettingsHost host)
{
    if (!UiWii()) return;
    Config& c = g_config;
    ImGui::SeparatorText("Wii Remote speaker");
    // only meaningful for a game with Wii Remote speaker sounds and an emulated remote
    bool emulatedRemote = false;
    for (int i = 0; i < 4; i++) emulatedRemote |= PlayerType(i) == PadType::WiiRemote;
    if ((!ShownGameKnown() || GameAddr(GA::WPADSendStreamData)) && emulatedRemote)
        Check(host, "Emulated Wii Remote speaker audio", c.remoteSpeaker, false,
              "Audio a game sends to the controller's speaker comes out of the computer's sound output instead.");
    else
        ImGui::TextDisabled("Nothing to set: no player uses an emulated Wii Remote with a speaker.");
}

#ifdef __LIBUSB__
// Dolphin's Whitelisted USB Passthrough Devices (WiiPane) and its device picker
// (USBDevicePicker): real USB devices handed to Wii games, kept in config.h
// usbPassthroughDevices; the game takes up the list while playing (ios/usb/usb_scanner.h)
static void UsbPassthroughSettings(SettingsHost host, Config& c)
{
    ImGui::SeparatorText("USB passthrough");
    ImGui::TextWrapped("Real USB devices given to Wii games (guitars, drums, microphones, cameras...): while a game "
                       "runs, the computer can't use them.");
    // device names, looked up once each (finding one can open the device)
    static std::map<USBUtils::DeviceInfo, std::string> names;
    auto name = [&](const USBUtils::DeviceInfo& d) -> const std::string& {
        auto it = names.find(d);
        if (it == names.end()) it = names.emplace(d, d.ToDisplayString()).first;
        return it->second;
    };
    auto whitelist = DolphinConfig::LoadUSBWhitelistFromString(c.usbPassthroughDevices);
    auto save = [&] {
        c.usbPassthroughDevices = DolphinConfig::SaveUSBWhitelistToString(whitelist);
        Changed(host, false);
    };
    if (whitelist.empty()) ImGui::TextDisabled("No devices.");
    for (const USBUtils::DeviceInfo& d : whitelist)
    {
        ImGui::PushID(d.ToString().c_str());
        if (ImGui::SmallButton("Remove"))
        {
            whitelist.erase(d);
            save();
            ImGui::PopID();
            break;
        }
        ImGui::SameLine();
        ImGui::TextUnformatted(name(d).c_str());
        ImGui::PopID();
    }

    // the devices plugged in now and their names, found on a thread (it can take a moment)
    static std::mutex lock;
    static std::vector<std::pair<USBUtils::DeviceInfo, std::string>> plugged;
    static std::atomic<bool> listing{false};
    auto refresh = [] {
        if (listing.exchange(true)) return;
        std::thread([] {
            std::vector<std::pair<USBUtils::DeviceInfo, std::string>> found;
            for (const auto& d : USBUtils::ListDevices([](const USBUtils::DeviceInfo&) { return true; }))
                found.emplace_back(d, d.ToDisplayString());
            std::lock_guard g(lock);
            plugged = std::move(found);
            listing = false;
        }).detach();
    };
    // test aid: RECOMP_UI_USBPICK=1 opens the device picker once (UI screenshots)
    static bool testPick = getenv("RECOMP_UI_USBPICK") != nullptr;
    if (ImGui::Button("Add a device...") || testPick)
    {
        testPick = false;
        refresh();
        ImGui::OpenPopup("Add New USB Device");
    }
    if (ImGui::BeginPopup("Add New USB Device"))
    {
        std::vector<std::pair<USBUtils::DeviceInfo, std::string>> list;
        {
            std::lock_guard g(lock);
            list = plugged;
        }
        ImGui::TextDisabled(listing ? "Looking for devices..." : "Devices plugged in:");
        bool any = false;
        for (const auto& [d, label] : list)
        {
            names.emplace(d, label);
            if (whitelist.contains(d)) continue;   // (Dolphin's picker leaves out the ones added)
            any = true;
            if (ImGui::Selectable(label.c_str()))
            {
                whitelist.insert(d);
                save();
                ImGui::CloseCurrentPopup();
            }
        }
        if (!any && !listing) ImGui::TextDisabled("(none to add)");
        if (ImGui::Button("Refresh")) refresh();
        // one that isn't plugged in yet, by its IDs (Dolphin's "Device VID" / "Device PID")
        ImGui::Separator();
        static char vid[5], pid[5];
        const ImGuiInputTextFlags hex = ImGuiInputTextFlags_CharsHexadecimal;
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 4);
        ImGui::InputTextWithHint("##vid", "VID", vid, sizeof(vid), hex);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 4);
        ImGui::InputTextWithHint("##pid", "PID", pid, sizeof(pid), hex);
        ImGui::SameLine();
        const auto typed = USBUtils::DeviceInfo::FromString(std::string(vid) + ":" + pid);
        ImGui::BeginDisabled(!vid[0] || !pid[0] || !typed);
        if (ImGui::Button("Add") && typed)
        {
            whitelist.insert(*typed);
            save();
            vid[0] = pid[0] = 0;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndDisabled();
        ImGui::EndPopup();
    }
    Check(host, "Disguise PlayStation instruments as Wii", c.usbDisguisePlayStation, false,
          "PlayStation 3 Rock Band guitars, drums and keyboards are shown to the game as their Wii versions, so Wii "
          "games accept them. A change applies the next time the device is plugged in.");
}
#endif

// The System tab: language, running in the background, speed, volume and console devices
void DrawSystemPane(SettingsHost host)
{
    Config& c = g_config;
    const int vols[] = { 0, 10, 20, 30, 40, 50, 60, 70, 80, 90, 100 };
    const char* volNames[] = { "Muted", "10%", "20%", "30%", "40%", "50%", "60%", "70%", "80%", "90%", "100%" };
    auto volume = [&] {
        if (Combo(host, "Volume", c.volume, vols, volNames, 11, false,
                  "The game's sound volume (the Volume Up / Down / Mute hotkeys change it too)."))
            Changed(host, false);
    };
    auto pauseBehind = [&] {
        Check(host, "Pause in the background", c.pauseOnFocusLoss, false,
              "When this window loses focus, the game is suspended; it carries on again as soon as focus comes back.");
    };
    ImGui::SeparatorText("System");
    if (g_uiAllConsoles)
    {
        // (what every console's games share; the rest is on the consoles' pages)
        pauseBehind();
        volume();
        ImGui::Spacing();
        ImGui::TextDisabled("Settings are kept in %s", Config_Path().c_str());
        return;
    }
    // (the Wii's language numbers: 0 is Japanese)
    const int languageValues[] = { 1, 2, 3, 4, 5, 6, 0 };
    const char* languageLabels[] = { "English", "German", "French", "Spanish", "Italian", "Dutch", "Japanese" };
    if (Combo(host, "Language", c.language, languageValues, languageLabels, 7, true,
              UiWii() && !UiGameCube() ? "The language of in-game text and menus; this is the Wii's system language option."
                                       : "The language of in-game text and menus, for games that ship several; this is the console's language option."))
        Changed(host, true);
    pauseBehind();
    Check(host, "Fully native (experimental)", c.fullyNative, true,
              "The game's code runs only as recompiled PC code, never in the slower interpreter. Building the "
              "game checks that none of its code is left out. If the game still reaches code the build doesn't "
              "have, it is noted, the game stops with a report, and the next build of the game includes it. "
              "Cheat codes and code mods still run in the interpreter. Rebuild the game after turning this on.");
    {
        // (Dolphin's Emulation Speed, its alternate speed for the fast-forward hotkey, and Volume;
        // all at once while playing: Hotkeys_ApplySettings)
        const int speeds[] = { 25, 50, 75, 100, 150, 200, 300, 500, 1000 };
        const char* speedNames[] = { "25%", "50%", "75%", "100% (normal)", "150%", "200%", "300%", "500%", "1000%" };
        if (Combo(host, "Emulation speed", c.emulationSpeed, speeds, speedNames, 9, false,
                  "How fast the game runs compared with the console. VSync is only used at 100%. A faster "
                  "speed needs a computer fast enough for it; the sound skips when the game runs faster."))
            Changed(host, false);
        if (Combo(host, "Fast forward speed", c.fastForwardSpeed, speeds, speedNames, 9, false,
                  "The speed the Toggle Fast Forward hotkey (Tab by default) switches to, and back."))
            Changed(host, false);
        volume();
    }
    if (UiGameCube())
    {
        // (Dolphin's Config > GameCube > Device Settings, Slot A / Slot B, with the devices
        // RecompArch has: hw/exi.cpp)
        ImGui::SeparatorText("GameCube slots");
        const int devs[] = { 0, 1, 2 };
        const char* devNames[] = { "Nothing", "Memory Card", "Microphone" };
        if (Combo(host, "Slot A", c.gcSlotA, devs, devNames, 3, true,
                  "What is plugged into the GameCube's first memory card slot. Games that use the GameCube "
                  "Microphone (Mario Party 6 and 7) want it in slot A, with the memory card in slot B."))
            Changed(host, true);
        if (Combo(host, "Slot B", c.gcSlotB, devs, devNames, 3, true,
                  "What is plugged into the second slot. A memory card here on its own keeps using the saves of "
                  "the card in slot A (Card A); with cards in both slots, this one's saves are kept in Card B. "
                  "The microphone records from the computer's default microphone; its button is the GameCube "
                  "controller's Microphone button (Controllers > the controller of this slot's number)."))
            Changed(host, true);
    }
    if (UiWii())
    {
        // (Dolphin's Emulated USB Devices: Wii Speak and Logitech USB Microphones, ios/usb/; at once
        // while playing)
        ImGui::SeparatorText("USB microphones");
        auto mic = [&](const char* name, bool& on, bool& muted, int& volume, const char* help) {
            ImGui::PushID(name);
            Check(host, name, on, false, help);
            if (on)
            {
                ImGui::SameLine();
                Check(host, "Muted", muted, false, "The game hears silence.");
                ImGui::SameLine();
                ImGui::SetNextItemWidth(ImGui::GetFontSize() * 8);
                if (ImGui::SliderInt("Volume", &volume, -50, 50, "%+d dB")) Changed(host, false);
            }
            ImGui::PopID();
        };
        mic("Emulate Wii Speak", c.usbWiiSpeak, c.wiiSpeakMuted, c.wiiSpeakVolume,
            "A Wii Speak plugged in (Animal Crossing: City Folk, Monster Hunter Tri...): it records from this computer's "
            "microphone.");
        for (int i = 0; i < 4; i++)
            mic(std::format("Emulate Logitech USB Microphone {}", i + 1).c_str(), c.usbLogitechMic[i], c.logitechMicMuted[i],
                c.logitechMicVolume[i],
                "A Logitech USB Microphone plugged in (SingStar, Rock Band, Guitar Hero...): it records from this computer's "
                "microphone.");
#ifdef __LIBUSB__
        UsbPassthroughSettings(host, c);
#endif
    }
    ImGui::Spacing();
    ImGui::TextDisabled("Settings are kept in %s", Config_Path().c_str());
}

// Game options (gecko.h): the game's own patches the build compiled in, each on or off at
// once while playing, under its group's heading; the help line says what it does and who
// made it. An option that follows a setting (Video > Widescreen) is switched there.
void OptionsTab(SettingsHost host)
{
    (void)host;   // options switch at the next frame in game, and apply from the start otherwise
    SettingsUI_DrawVersionPicker();
    AchievementsUI_ModsNote();
    static std::string help;   // the hovered option's text (s_hoverHelp points here)
    const char* lastGroup = nullptr;
    for (uint32_t i = 0; i < GameOptions_Count(); i++)
    {
        const PPCGameOption& o = GameOptions_Get(i);
        if (*o.setting) continue;
        if (!lastGroup || strcmp(lastGroup, o.group) != 0)
        {
            ImGui::SeparatorText(*o.group ? o.group : "Options");
            lastGroup = o.group;
        }
        bool on = GameOptions_IsOn(i);
        ImGui::PushID((int)i);
        if (ImGui::Checkbox(o.name, &on)) GameOptions_Set(i, on);
        ImGui::PopID();
        if (ImGui::IsItemHovered() || FocusedByNavigation())
        {
            help = std::string(o.about) + (*o.credit ? std::string(" (by ") + o.credit + ")" : "");
            s_hoverHelp = help.c_str();
        }
    }
}

// The Mods page (mods_ui.h): a change there is saved and needs the game started again
void ModsPage(SettingsHost host)
{
    const char* help = nullptr;
    if (ModsUI_Draw(host, help)) Changed(host, true);
    if (help) s_hoverHelp = help;
}
}   // namespace

void SettingsUI_SetRelease(const std::string& gameId, const std::string& dataDir)
{
    ModsUI_SetRelease(gameId, dataDir);
}

void SettingsUI_DrawVersionPicker()
{
    uint32_t n = GameOptions_PresetCount();
    if (!n) return;
    int cur = GameOptions_CurrentPreset();
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14);
    if (ImGui::BeginCombo("Version", cur >= 0 ? GameOptions_GetPreset(cur).name : "Custom"))
    {
        for (uint32_t p = 0; p < n; p++)
        {
            const PPCGamePreset& pr = GameOptions_GetPreset(p);
            if (ImGui::Selectable(pr.name, (int)p == cur) && (int)p != cur) GameOptions_ApplyPreset(p);
            if (ImGui::IsItemHovered() || FocusedByNavigation()) s_hoverHelp = pr.about;
        }
        ImGui::EndCombo();
    }
    ImGui::PushTextWrapPos(0);
    if (cur >= 0) ImGui::TextDisabled("%s", GameOptions_GetPreset(cur).about);
    else ImGui::TextDisabled("Your own choice of patches (Settings > Game options). Pick a version to start from it.");
    ImGui::PopTextWrapPos();
}

std::vector<std::string> SettingsUI_ActiveMods()
{
    return ModsUI_ActiveMods();
}

namespace
{
// Room kept under the page for the help text: three lines
float HelpAreaHeight()
{
    return ImGui::GetTextLineHeightWithSpacing() * 3 + ImGui::GetStyle().ItemSpacing.y;
}

// A page in a scrolling region above the help area. Its controls share the tab bar's
// navigation, so Down from the tabs lands on the first setting.
void Page(SettingsHost host, void (*draw)(SettingsHost))
{
    const float height = std::max(ImGui::GetFrameHeight(), ImGui::GetContentRegionAvail().y - HelpAreaHeight());
    if (ImGui::BeginChild("page", ImVec2(0, height), ImGuiChildFlags_NavFlattened))
    {
        draw(host);
        // test aid: RECOMP_UI_SHOT_BOTTOM=<pixels> scrolls to that far above the page's end
        static const char* bottom = getenv("RECOMP_UI_SHOT_BOTTOM");
        if (bottom) ImGui::SetScrollY(std::max(0.0f, ImGui::GetScrollMaxY() - (float)atof(bottom)));
    }
    ImGui::EndChild();
}

// Drawn under each settings page: the help text of the hovered item and, after a change that needs
// it, a prompt offering to restart now.
void Footer()
{
    ImGui::Separator();
    ImGui::PushTextWrapPos(0);
    ImGui::TextUnformatted(s_hoverHelp ? s_hoverHelp : "");
    ImGui::PopTextWrapPos();
    const char* kAsk = "Restart the game?";
    if (s_openRestartPrompt)
    {
        s_openRestartPrompt = false;
        ImGui::OpenPopup(kAsk);
    }
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(vp->Pos.x + vp->Size.x * 0.5f, vp->Pos.y + vp->Size.y * 0.5f), ImGuiCond_Appearing,
                            ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal(kAsk, nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings))
    {
        ImGui::TextUnformatted("This change only takes effect once the game starts again.");
        ImGui::TextUnformatted("Restart it now? Anything the game hasn't saved yet is lost.");
        ImGui::Spacing();
        if (ImGui::Button("Restart now"))
        {
            s_restartConfirmed = true;
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Later")) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
}
}   // namespace

void SettingsUI_Draw(SettingsHost host)
{
    s_hoverHelp = nullptr;
    // a tab: its name and what draws its page
    struct Tab
    {
        const char* name;
        void (*draw)(SettingsHost);
    };
    if (ImGui::BeginTabBar("settings"))
    {
        // another core's game (Xbox 360, Xbox): the shared settings that apply to it and its
        // console family's rows (Audio: volume + its rows; System: its rows). Otherwise Audio
        // has the Wii Remote speaker (Wii games)
        std::vector<Tab> tabs = { { "Display", DrawDisplayPane }, { "Input", DrawControlsPane } };
        if (ExternalGame())
        {
            tabs.push_back({ "Audio", DrawFamilySoundPane });
            tabs.push_back({ "System", DrawFamilySystemPane });
        }
        else
        {
            if (UiWii() && !g_uiAllConsoles) tabs.push_back({ "Audio", DrawSoundPane });
            tabs.push_back({ "System", DrawSystemPane });
            // (a game's own options: not in the global settings)
            if (!g_uiAllConsoles && !g_uiConsole && GameOptions_Count()) tabs.push_back({ "Game options", OptionsTab });
        }
        // Test aid for UI screenshots: RECOMP_UI_SHOT_SUBTAB=<tab name> selects that settings tab at the start.
        static const char* captureTabName = getenv("RECOMP_UI_SHOT_SUBTAB");
        static int tabShotFrameCount = 0;
        int shotPick = -1;
        if (captureTabName && tabShotFrameCount < 2)
        {
            tabShotFrameCount++;
            for (size_t i = 0; i < tabs.size(); i++)
                if (!_stricmp(tabs[i].name, captureTabName)) shotPick = (int)i;
        }
        static int selected = 0;   // the tab open last frame (for the controller's L2 / R2)
        if (selected >= (int)tabs.size()) selected = 0;
        int pick = SettingsUI_PadTab(selected, (int)tabs.size(), false);
        for (int i = 0; i < (int)tabs.size(); i++)
            if (SettingsUI_TabItem(tabs[i].name, i, pick, i == shotPick))
            {
                selected = i;
                Page(host, tabs[i].draw);
                ImGui::EndTabItem();
            }
        ImGui::EndTabBar();
    }
    Footer();
}

namespace
{
// An ordinary row of the table of settings (settings_table.h), for the file in use: saved as soon as it changes
const char kTableRow = 0;
void TableRow(SettingsHost host, const SettingRow& row, const SettingLine& line, const char* help)
{
    const std::string key = line.keys.substr(0, line.keys.find(' '));
    const std::string value = Config_Line(g_config, line.section, key);
    const std::string label = Tagged(row.name.c_str(), host, row.restart);
    std::string next = value;
    ImGui::PushID(row.id.c_str());
    switch (row.kind)
    {
    case SettingKind::Switch:
        if (bool on = value == "true"; ImGui::Checkbox(label.c_str(), &on)) next = on ? "true" : "false";
        break;
    case SettingKind::Choice:
    {
        const auto choices = Setting_Choices(line);
        // (a value set by hand that isn't in the list is shown as it stands)
        std::string shown = value + " (set by hand)";
        for (const auto& [v, name] : choices)
            if (v == value) shown = name;
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14);
        if (ImGui::BeginCombo(label.c_str(), shown.c_str()))
        {
            for (const auto& [v, name] : choices)
            {
                if (ImGui::Selectable(name.c_str(), v == value)) next = v;
                if (v == value) ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
        }
        break;
    }
    case SettingKind::Number:
    {
        int v = std::atoi(value.c_str());
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14);
        if (ImGui::SliderInt(label.c_str(), &v, (int)line.low, (int)line.high, "%d%%", ImGuiSliderFlags_AlwaysClamp)) next = std::to_string(v);
        break;
    }
    case SettingKind::Text:
    case SettingKind::Special: break;
    }
    Help(help);
    if (next != value && Config_SetLine(line.section, key, next)) Changed(host, row.restart);
    if (LayerMark(&kTableRow, Config_LineIsOwn(line.section, key), Config_LineBelowIsConsoles(line.section, key)))
    {
        Config_ResetLine(line.section, key);
        Changed(host, row.restart);
    }
    ImGui::PopID();
}

// "GameCube and Wii": the consoles of a line this program has
std::string ConsolesOf(const SettingLine& line)
{
    std::vector<std::string> names;
    for (size_t i = 0; i < Consoles_Count(); i++)
        if ((" " + line.consoles + " ").find(std::string(" ") + Consoles_At(i).id + " ") != std::string::npos) names.push_back(Consoles_At(i).name);
    std::string out;
    for (size_t i = 0; i < names.size(); i++) out += (i == 0 ? "" : i + 1 == names.size() ? " and " : ", ") + names[i];
    return out;
}

// A row of a general page. One several consoles have sets the general value here, which a console's page or
// a game can replace.
void GeneralRow(SettingsHost host, const SettingRow& row)
{
    const SettingLine& line = row.lines.front();
    std::string help = row.help;
    if (row.page == SettingsPage::Shared)
    {
        help += "\nFor " + ConsolesOf(line) + ".";
        for (size_t i = 1; i < row.lines.size(); i++)
            if (const std::string other = ConsolesOf(row.lines[i]); !other.empty()) help += " " + other + " has its own, on its page.";
    }
    if (row.id == "window_size") WindowSizeRow(host);
    else if (row.id == "aspect_ratio") AspectRows(host);
    else if (row.id == "cut_edges") CropRows(host);
    else if (row.id == "post_processing") PostEffect(host);
    else if (row.id == "graphics_api") BackendCombo(host);
#ifndef _WIN32
    else if (row.id == "render_to_main")
    {
        ImGui::BeginDisabled();
        bool own = false;
        ImGui::Checkbox(row.name.c_str(), &own);
        ImGui::EndDisabled();
        Help("Not on Linux yet: the game opens a window of its own.");
    }
#endif
    else
    {
        const bool off = row.id == "rumble_strength" && !g_config.rumble;
        ImGui::BeginDisabled(off);
        TableRow(host, row, line, help.c_str());
        ImGui::EndDisabled();
    }
}

SettingsPage s_generalPage = SettingsPage::Window;
const std::function<void()>* s_generalMore = nullptr;

void DrawGeneralPage(SettingsHost host)
{
    std::string heading;
    for (const SettingRow& row : Settings_Rows())
    {
        // (motion from other programs is set where its servers are: Controllers)
        if (row.page != s_generalPage || row.advanced) continue;
        if (row.page == SettingsPage::Shared && ConsolesOf(row.lines.front()).empty()) continue;   // (a program without these consoles)
        if (row.heading != heading) ImGui::SeparatorText(row.heading.c_str());
        heading = row.heading;
        GeneralRow(host, row);
    }
    ImGui::Spacing();
    if (*s_generalMore) (*s_generalMore)();
}
}   // namespace

void SettingsUI_DrawGeneral(SettingsHost host, SettingsPage page, const std::function<void()>& more)
{
    s_hoverHelp = nullptr;
    s_generalPage = page;
    s_generalMore = &more;
    Page(host, DrawGeneralPage);
    s_generalMore = nullptr;
    Footer();
}

void SettingsUI_DrawMods(SettingsHost host)
{
    s_hoverHelp = nullptr;
    Page(host, ModsPage);
    Footer();
}

int SettingsUI_PadTab(int selected, int count, bool outer)
{
    // nothing to switch, or a pop-up has the controller
    if (count <= 0 || ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel)) return -1;
    // shoulder buttons step the outer tabs, triggers the inner ones; held buttons don't repeat
    const ImGuiKey back = outer ? ImGuiKey_GamepadL1 : ImGuiKey_GamepadL2;
    const ImGuiKey ahead = outer ? ImGuiKey_GamepadR1 : ImGuiKey_GamepadR2;
    int step = ImGui::IsKeyPressed(back, false) ? -1 : ImGui::IsKeyPressed(ahead, false) ? 1 : 0;
    if (!step) return -1;
    return ((selected + step) % count + count) % count;   // wraps around at both ends
}

bool SettingsUI_TabItem(const char* name, int index, int pick, bool select)
{
    // a tab the keyboard or controller cursor rested on last frame while it was closed: it
    // opens now, so moving along the tabs shows each page
    static ImGuiID s_openNext = 0;
    const ImGuiID key = ImGui::GetID(name);
    const bool cursorHere = key == s_openNext;
    if (cursorHere) s_openNext = 0;
    const bool selectNow = index == pick || select || cursorHere;
    const bool open = ImGui::BeginTabItem(name, nullptr, selectNow ? ImGuiTabItemFlags_SetSelected : 0);
    // (the tab is the last item here, whether it opened or not)
    if (index == pick)
        ImGui::SetKeyboardFocusHere(-1);   // a tab picked with the controller takes the cursor
    else if (!open && ImGui::IsItemFocused() && ImGui::GetIO().NavVisible)
        s_openNext = key;
    return open;
}

void SettingsUI_SetLiveHook(void (*hook)())
{
    s_liveHook = hook;
}

bool SettingsUI_TakeRestartRequest()
{
    bool asked = s_restartConfirmed;
    s_restartConfirmed = false;
    return asked;
}

void SettingsUI_DrawVersion()
{
    // right-aligned in what is left of the line
    ImGui::SameLine();
    const float width = ImGui::CalcTextSize(g_version).x;
    const float room = ImGui::GetContentRegionAvail().x;
    if (room > width) ImGui::SetCursorPosX(ImGui::GetCursorPosX() + room - width);
    ImGui::TextDisabled("%s", g_version);
}

void SettingsUI_AddFallbackFonts()
{
    ImGuiIO& io = ImGui::GetIO();
    if (io.Fonts->Fonts.empty()) io.Fonts->AddFontDefault();
    // glyphs the first font lacks (Chinese, Japanese, Korean mod names) come from these
    for (const std::string& path : Platform_UiFallbackFonts())
    {
        ImFontConfig merge;
        merge.MergeMode = true;
        io.Fonts->AddFontFromFileTTF(path.c_str(), 18.0f, &merge);
    }
}

void SettingsUI_ApplyStyle()
{
    ImGui::StyleColorsDark();
    ImGuiStyle& st = ImGui::GetStyle();
    // small parts first (tabs, slider grabs, gaps between items), working outward to frames and windows
    st.TabRounding = 4.0f;
    st.GrabRounding = 4.0f;
    st.ItemSpacing = ImVec2(10.0f, 8.0f);
    st.FrameRounding = 4.0f;
    st.FramePadding = ImVec2(10.0f, 6.0f);
    st.WindowRounding = 6.0f;
    st.WindowPadding = ImVec2(14.0f, 12.0f);
    // near-black blue-grey surfaces, one saturated blue for everything active or chosen
    const ImVec4 accent(0.20f, 0.52f, 0.96f, 1.00f);
    const ImVec4 accentHover(0.32f, 0.62f, 1.00f, 1.00f);
    const ImVec4 accentDim(0.20f, 0.52f, 0.96f, 0.45f);
    ImVec4* col = st.Colors;
    col[ImGuiCol_Text] = ImVec4(0.92f, 0.94f, 0.97f, 1.00f);
    col[ImGuiCol_TextDisabled] = ImVec4(0.52f, 0.55f, 0.60f, 1.00f);
    col[ImGuiCol_WindowBg] = ImVec4(0.075f, 0.085f, 0.105f, 1.00f);
    col[ImGuiCol_ChildBg] = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
    col[ImGuiCol_PopupBg] = ImVec4(0.095f, 0.105f, 0.13f, 0.98f);
    col[ImGuiCol_Border] = ImVec4(0.20f, 0.23f, 0.28f, 0.70f);
    col[ImGuiCol_FrameBg] = ImVec4(0.14f, 0.16f, 0.20f, 1.00f);
    col[ImGuiCol_FrameBgHovered] = ImVec4(0.19f, 0.22f, 0.28f, 1.00f);
    col[ImGuiCol_FrameBgActive] = ImVec4(0.22f, 0.26f, 0.33f, 1.00f);
    col[ImGuiCol_TitleBg] = ImVec4(0.06f, 0.07f, 0.09f, 1.00f);
    col[ImGuiCol_TitleBgActive] = ImVec4(0.10f, 0.12f, 0.16f, 1.00f);
    col[ImGuiCol_MenuBarBg] = ImVec4(0.09f, 0.10f, 0.13f, 1.00f);
    col[ImGuiCol_ScrollbarBg] = ImVec4(0.06f, 0.07f, 0.09f, 0.60f);
    col[ImGuiCol_CheckMark] = accent;
    col[ImGuiCol_SliderGrab] = accent;
    col[ImGuiCol_SliderGrabActive] = accentHover;
    col[ImGuiCol_Button] = ImVec4(0.16f, 0.19f, 0.24f, 1.00f);
    col[ImGuiCol_ButtonHovered] = accent;
    col[ImGuiCol_ButtonActive] = accentHover;
    col[ImGuiCol_Header] = accentDim;
    col[ImGuiCol_HeaderHovered] = accent;
    col[ImGuiCol_HeaderActive] = accentHover;
    col[ImGuiCol_Separator] = ImVec4(0.20f, 0.23f, 0.28f, 1.00f);
    col[ImGuiCol_Tab] = ImVec4(0.12f, 0.14f, 0.18f, 1.00f);
    col[ImGuiCol_TabHovered] = accentHover;
    col[ImGuiCol_TabSelected] = accent;
    col[ImGuiCol_TabSelectedOverline] = accentHover;
    col[ImGuiCol_TabDimmed] = ImVec4(0.10f, 0.11f, 0.14f, 1.00f);
    col[ImGuiCol_TabDimmedSelected] = accentDim;
    col[ImGuiCol_NavCursor] = accent;
    col[ImGuiCol_PlotHistogram] = accent;
    col[ImGuiCol_PlotHistogramHovered] = accentHover;
    col[ImGuiCol_TextSelectedBg] = accentDim;
}
