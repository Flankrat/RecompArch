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
#include "figures_ui.h"
#include "camera_ui.h"
#include "hub_game.h"
#include "ui_console.h"
#include "../game_folder.h"
#include "../settings_table.h"
#include "../version.h"
#include "../platform/input.h"
#include "../ios/usb/usb_utils.h"

#include <imgui.h>
#include <imgui_internal.h>   // (ImGui::RenderArrow)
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
#include <utility>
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
bool s_linesStale = true, s_consolesStale = true;   // a value has changed: read them again (InUse, LinesOf)
bool s_ownStart = false;             // the row being drawn has no general value: its console's goes back to a start value
std::string s_notSaved;              // the settings file the last change couldn't be written to ("": it was)
std::string s_openConsole;           // a console's page was asked for (SettingsUI_TakeConsole)
const char* s_hoverHelp = nullptr;   // what the setting under the mouse or keyboard cursor does

void (*s_liveHook)() = nullptr;   // the hub: a playing game takes the saved settings over

// Called after a setting was changed: saves the settings. In the hub, a running game takes the saved
// values (hub_link.h applies the ones that may change during play). A setting that needs a restart
// brings up the restart question. For host InGame, the edited settings belong to the running game.
void Changed(SettingsHost shownIn, bool relaunchRequired)
{
    SettingsUI_Save();
    s_linesStale = s_consolesStale = true;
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
bool s_enterPage = false;   // (SettingsUI_EnterPage: the first control that comes by here takes the cursor)
void Help(const char* text)
{
    static std::string kept;
    if (s_enterPage && ImGui::GetItemID() && !(ImGui::GetItemFlags() & ImGuiItemFlags_Disabled))
    {
        s_enterPage = false;
        ImGui::SetFocusID(ImGui::GetItemID(), ImGui::GetCurrentWindow());
        ImGui::SetNavCursorVisibleAfterMove();
        ImGui::ScrollToItem();
    }
    if (!text || !(ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) || FocusedByNavigation())) return;
    kept = text;
    s_hoverHelp = kept.c_str();
}

// How wide a row's list or slider is (the labels stand in line after them), less in a narrow window
float RowWidth() { return std::min(ImGui::GetFontSize() * 14, ImGui::GetContentRegionAvail().x * 0.48f); }

// What comes next goes beside the last item when it fits there, else under it
void SameLineIfRoom(float width)
{
    if (ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x + width <= ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x)
        ImGui::SameLine();
}

// A greyed note, on as many lines as it needs
void Note(const char* text)
{
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TextWrapped("%s", text);
    ImGui::PopStyleColor();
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
        SameLineIfRoom(ImGui::CalcTextSize(("(from " + ConsoleOfGame() + ")").c_str()).x);
        ImGui::TextDisabled("(from %s)", ConsoleOfGame().c_str());
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Set for every %s game in Options > Settings. A change here is for this game only.", ConsoleOfGame().c_str());
        return false;
    }
    const bool console = Config_EditsConsole();
    const char* mark = console ? "(this console)" : "(this game)";
    // (what only consoles have, a game gets from its console, changed there or not)
    const std::string label = belowIsConsoles || (s_ownStart && !console) ? "Use " + ConsoleOfGame() + "'s" : s_ownStart ? "Default" : "Use general";
    SameLineIfRoom(ImGui::CalcTextSize(mark).x + ImGui::CalcTextSize(label.c_str()).x + ImGui::GetFontSize());
    ImGui::TextColored(ImGui::GetStyleColorVec4(ImGuiCol_CheckMark), "%s", mark);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip(console ? "Set for every game of this console; a game can still have its own in its Properties > Settings."
                                  : "Set for this game only. What is set for its console or for all games is in Options > Settings.");
    ImGui::SameLine();
    ImGui::PushID(id);
    const bool back = ImGui::SmallButton((label + "###back").c_str());
    ImGui::PopID();
    return back;
}

// The settings a new file starts with
const Config& FreshConfig()
{
    static const Config fresh;
    return fresh;
}

bool GameMark(SettingsHost host, void* member, size_t size, bool needsRestart)
{
    if (!LayerMark(member, Config_IsGameOverride(member, size), Config_BelowIsConsoles(member, size))) return false;
    Config_ResetToGlobal(member, size);
    if (s_ownStart && Config_EditsConsole())   // ("Default": StartValue)
        std::memcpy(member, reinterpret_cast<const char*>(&FreshConfig()) + (static_cast<char*>(member) - reinterpret_cast<char*>(&g_config)), size);
    Changed(host, needsRestart);
    return true;
}

// The same for a text setting (a button or key binding)
bool GameMarkStr(SettingsHost host, std::string* member)
{
    if (!LayerMark(member, Config_IsGameOverride(member), Config_BelowIsConsoles(member))) return false;
    Config_ResetToGlobal(member);
    if (s_ownStart && Config_EditsConsole())
        *member = *reinterpret_cast<const std::string*>(reinterpret_cast<const char*>(&FreshConfig()) + (reinterpret_cast<char*>(member) - reinterpret_cast<char*>(&g_config)));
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
    ImGui::SetNextItemWidth(RowWidth());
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

// a game of another console family (Xbox 360, Xbox, Game Boy) is chosen: its family plays it;
// its pages are the settings every console shares that apply to it, and its family's own rows.
// Never in a build without such games (ui_console.h).
bool ExternalGame() { return UiOtherFamily(); }

// the settings are shown for a game whose code is loaded, so what it uses can be asked (GameAddr);
// not on a console's page or in the global settings, whatever game is chosen in the list
bool ShownGameKnown() { return !g_uiAllConsoles && !g_uiConsole && g_gameAddrs; }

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
    ImGui::SetNextItemWidth(RowWidth());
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
    ImGui::SetNextItemWidth(RowWidth());   // (all value controls line up)
    bool changed = ImGui::SliderFloat(label, &v, lo, hi, format, ImGuiSliderFlags_AlwaysClamp);
    Help(help);
    if (changed) Changed(host, false);
    changed |= GameMark(host, &v, sizeof(v), false);
    return changed;
}

// A whole number setting on a slider, kept within lo..hi
bool IntSlider(SettingsHost host, const char* label, int& v, int lo, int hi, const char* format, const char* help)
{
    ImGui::SetNextItemWidth(RowWidth());   // (all value controls line up)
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
              "crt_lottes_fast and crt_pi look like a CRT TV, others change the colors), or your own "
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
            ImGui::SetNextItemWidth(RowWidth());   // (all value controls line up)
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
                    ImGui::SetNextItemWidth(RowWidth());   // (all value controls line up)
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
              "Converts the game's colors from the TV standard it was made for to your screen's (sRGB), "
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
    std::string autoName = "Automatic";
    for (const GfxBackend* b : list)
    {
        bool ok = false;
        if (!Gfx_BackendKnown(b, ok))
        {
            autoName = "Automatic (checking...)";
            break;
        }
        if (ok)
        {
            autoName = std::string("Automatic (") + b->name + ")";
            break;
        }
    }
    const GfxBackend* cur = Gfx_FindBackend(c.gfxBackend);
    std::string curName = cur ? cur->name : autoName;
    if (bool ok; cur && Gfx_BackendKnown(cur, ok) && !ok) curName += " (can't be used here)";
    bool changed = false;
    ImGui::SetNextItemWidth(RowWidth());
    if (ImGui::BeginCombo(Tagged("Graphics API", host, true).c_str(), curName.c_str()))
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
    Help("The graphics API that draws the game, as Dolphin's Backend. Automatic takes the first one this computer can "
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
    const char* aspectNames[] = { "Automatic", "16:9", "4:3", "Stretch to fill", "Own shape" };
    if (Combo(host, "Aspect ratio", c.aspectRatio, aspects, aspectNames, 5, false,
              "The picture's shape on screen. Automatic: 16:9 for a console set to widescreen, else 4:3. Stretch fills the window. "
              "Own shape: the width : height below (e.g. 21 : 9 for an ultrawide monitor)."))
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
    Check(host, "Cut the edges", c.cropCustom, false,
          "Cuts the edges off the picture (crop): black borders some games draw, or the overscan a TV would hide. In the game's own pixels.");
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

// (Dolphin's Free Look Settings: Enable, Camera Control, Configure Controller)
void FreeLookRows(SettingsHost host)
{
    Config& c = g_config;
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
    ImGui::SetNextItemWidth(RowWidth());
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
// Which controller each player has, and the saved mapping it uses
void PlayersRows(SettingsHost host)
{
    Config& c = g_config;
    if (ExternalGame())
    {
        // (its console family reads four Xbox controllers from this program's mappings:
        // family/family_host.cpp RaHost.pad, input/xbox_mapping.h)
        ImGui::Spacing();
        const RomConsole* rom = UiRom();
        if (rom)
        {
            // (what the buttons are stands in the console's row: install/rom_games.h RomConsole::buttons)
            const bool several = rom->pads > 1;
            Note(std::format("{} PC controller: {} This console's games share the Xbox games' controller mappings: for another mapping (or the keyboard), set {} in Options > Controllers > Xbox Controllers.",
                             several ? "Each player's" : "The", *rom->buttons ? rom->buttons : "its buttons are the console's.",
                             several ? "that player's port" : "port 1").c_str());
        }
        else Note("Each player's PC controller is that player's Xbox controller, as it is. A port can have its own mapping (any controller, the keyboard) in Options > Controllers > Xbox Controllers.");
        if (Config_Layered() || host == SettingsHost::InGame)
        {
            ImGui::SeparatorText(g_uiConsole ? "Controller profiles for this console" : "Controller profiles for this game");
            Note(g_uiConsole ? "A profile saved in Options > Controllers that its games use instead of the port's own mapping."
                                            : "A profile saved in Options > Controllers that this game uses instead of the port's own mapping.");
            for (int i = 0, pads = rom ? rom->pads : 4; i < pads; i++)
            {
                ImGui::PushID(300 + i);
                // (a small console's player has no Xbox controller of their own: only the mapping is shared)
                const std::string label = rom ? std::format("Player {} controller", i + 1) : std::format("Player {} Xbox controller", i + 1);
                ProfileCombo(host, label.c_str(), XboxPad_Kind(), i, c.xboxProfile[i]);
                ImGui::PopID();
            }
        }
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
        Note(g_uiConsole ? "A profile saved in Options > Controllers that its games use instead of the port's own mapping."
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
        Note(ps ? "On PlayStation pads, the PS button (or Create and Options together) gives the Wii HOME button."
                               : "On other pads, View and Start together give the Wii HOME button.");
}

void ButtonRows(SettingsHost host)
{
    Config& c = g_config;
    const bool ps = Pad_PlayStation(0);
    Note(BindingsAsGameCube() ? "Names for player 1's GameCube controller; rows the GameCube controller doesn't have are hidden."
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

}

void KeyRows(SettingsHost host)
{
    Config& c = g_config;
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
    Note(!BindingsAsGameCube() ? "Fullscreen, pause and screenshot keys are in Options > Hotkey Settings. The mouse moves the Wii Remote's pointer."
                                : "Fullscreen, pause and screenshot keys are in Options > Hotkey Settings.");
}

// What plays the body of a Kinect game
void KinectRows(SettingsHost host)
{
    Config& c = g_config;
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
            Note("A webcam or a Kinect is chosen in each game's own settings (Properties > Settings); off unless picked there.");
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
                ImGui::SetNextItemWidth(RowWidth());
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
                Note("Pictures stay on this PC: none is saved or sent.");
            }
        }
        ImGui::SeparatorText("Kinect actions (no sensor needed)");
        Note("This game is played with Kinect. Without a sensor these Xbox controls make the motions; map");
        Note(c.bodyInput == "webcam" ? "them to any keys or controller like any Xbox control (they take over from the webcam while used)."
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
    else if (g_uiConsole)
    {
        Note("Kinect games: a webcam or a Kinect is chosen in each game's own settings, and is off until then.");
    }
}

#ifdef __LIBUSB__
// Dolphin's Whitelisted USB Passthrough Devices (WiiPane) and its device picker
// (USBDevicePicker): real USB devices handed to Wii games, kept in config.h
// usbPassthroughDevices; the game takes up the list while playing (ios/usb/usb_scanner.h)
void UsbDeviceRows(SettingsHost host)
{
    Config& c = g_config;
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
        // (a real portal or base takes the emulated one's place)
        if (RealPortal::InUse(RealPortal::Toy::Skylanders, c.usbPassthroughDevices)) c.usbSkylanderPortal = false;
        if (RealPortal::InUse(RealPortal::Toy::Infinity, c.usbPassthroughDevices)) c.usbInfinityBase = false;
        Changed(host, false);
    };
    for (const auto toy : { RealPortal::Toy::Skylanders, RealPortal::Toy::Infinity })
        if (FiguresUI_RealRow(toy))
        {
            Changed(host, false);
            whitelist = DolphinConfig::LoadUSBWhitelistFromString(c.usbPassthroughDevices);
        }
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
#else
void UsbDeviceRows(SettingsHost) {}
#endif

// (Dolphin's Emulated USB Devices: Wii Speak and Logitech USB Microphones, ios/usb/; at once while playing)
void UsbMicRows(SettingsHost host)
{
    Config& c = g_config;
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
}

// (Dolphin's Tools > Emulated USB Devices: the figures themselves are in figures_ui.cpp)
void ToyRows(SettingsHost host)
{
    // (the emulated one takes a real one's place: ios/usb/real_portal.h)
    auto toy = [&](RealPortal::Toy t, const char* label, bool& on, const char* help) {
        if (!Check(host, label, on, false, help) || !on || !RealPortal::InUse(t, g_config.usbPassthroughDevices)) return;
        RealPortal::SetEmulated(t, true, g_config.usbPassthroughDevices, on);
        Changed(host, false);
    };
    toy(RealPortal::Toy::Skylanders, "Skylanders Portal", g_config.usbSkylanderPortal, "A Skylanders Portal is plugged in. The figures are placed on it in Tools > Skylanders Portal.");
    toy(RealPortal::Toy::Infinity, "Infinity Base", g_config.usbInfinityBase, "A Disney Infinity Base is plugged in. The figures are placed on it in Tools > Infinity Base.");
}

void GbaRow(SettingsHost)
{
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TextWrapped("Game Boy Advance on a controller port: chosen below for a player; its BIOS and cartridges are in Options > Controllers.");
    ImGui::PopStyleColor();
}

#ifndef _WIN32
void NoMainWindowRow(SettingsHost)
{
    ImGui::BeginDisabled();
    bool own = false;
    ImGui::Checkbox("Render to the main window", &own);
    ImGui::EndDisabled();
    Help("Not on Linux yet: the game opens a window of its own.");
}
#endif

// Game options (gecko.h): the game's own patches the build compiled in, each on or off at
// once while playing, under its group's heading; the help line says what it does and who
// made it. An option that follows a setting (Video > Widescreen) is switched there.
// words: only those whose name, group or text has them. False: none.
bool GameOptionRows(SettingsHost host, const std::string& words)
{
    (void)host;   // options switch at the next frame in game, and apply from the start otherwise
    std::vector<uint32_t> shown;
    for (uint32_t i = 0; i < GameOptions_Count(); i++)
    {
        const PPCGameOption& o = GameOptions_Get(i);
        const SettingRow row{ "", o.name, o.about, o.group, SettingsPage::Console, "", false, SettingKind::Switch, {} };
        if (!*o.setting && Setting_Matches(row, {}, words)) shown.push_back(i);
    }
    if (shown.empty() && (!words.empty() || !GameOptions_PresetCount())) return false;
    ImGui::SeparatorText("Made for this game");
    if (words.empty())
    {
        SettingsUI_DrawVersionPicker();
        AchievementsUI_ModsNote();
    }
    static std::string help;   // the hovered option's text (s_hoverHelp points here)
    const char* lastGroup = nullptr;
    for (const uint32_t i : shown)
    {
        const PPCGameOption& o = GameOptions_Get(i);
        if (!lastGroup || strcmp(lastGroup, o.group) != 0)
        {
            if (*o.group) ImGui::TextDisabled("%s", o.group);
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
    return true;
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
    ImGui::SetNextItemWidth(RowWidth());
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
    else ImGui::TextDisabled("Your own choice of patches (below). Pick a version to start from it.");
    ImGui::PopTextWrapPos();
}

std::vector<std::string> SettingsUI_ActiveMods()
{
    return ModsUI_ActiveMods();
}

namespace
{
// Room kept under the page for the help text: three lines. In a low window (a phone held sideways) there is
// none to spare: there the text shows beside the setting instead
bool s_low = false;
std::string NotSavedText() { return "Not saved: " + s_notSaved + " can't be written. Is it read-only, or the disk full?"; }
float HelpAreaHeight()
{
    s_low = ImGui::GetContentRegionAvail().y < ImGui::GetFontSize() * 18;
    float height = s_low ? 0 : ImGui::GetTextLineHeightWithSpacing() * 3 + ImGui::GetStyle().ItemSpacing.y;
    // (and for the line that says a change wasn't saved, on as many lines as the path makes it)
    if (!s_notSaved.empty())
        height += ImGui::CalcTextSize(NotSavedText().c_str(), nullptr, false, ImGui::GetContentRegionAvail().x).y + ImGui::GetStyle().ItemSpacing.y;
    return height;
}

// A page in a scrolling region above the help area. Its controls share the tab bar's
// navigation, so Down from the tabs lands on the first setting.
void Page(const std::function<void()>& draw)
{
    const float height = std::max(ImGui::GetFrameHeight(), ImGui::GetContentRegionAvail().y - HelpAreaHeight());
    if (ImGui::BeginChild("page", ImVec2(0, height), ImGuiChildFlags_NavFlattened))
    {
        draw();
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
    s_enterPage = false;   // (a page without a setting: the cursor stays where it is)
    if (!s_notSaved.empty())
    {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.95f, 0.5f, 0.4f, 1));
        ImGui::TextWrapped("%s", NotSavedText().c_str());
        ImGui::PopStyleColor();
    }
    if (!s_low)
    {
        ImGui::Separator();
        ImGui::PushTextWrapPos(0);
        ImGui::TextUnformatted(s_hoverHelp ? s_hoverHelp : "");
        ImGui::PopTextWrapPos();
    }
    else if (s_hoverHelp && *s_hoverHelp && ImGui::BeginTooltip())
    {
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 22);
        ImGui::TextUnformatted(s_hoverHelp);
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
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

namespace
{
// ---- the values the pages show, read once for all rows of a frame, and again after a change
std::string Small(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char ch) { return (char)std::tolower(ch); });
    return s;
}

ConfigLine ValueIn(const ConfigLines& all, const std::string& section, const std::string& key)
{
    const auto it = all.find({ Small(section), Small(key) });
    return it == all.end() ? ConfigLine{} : it->second;
}

bool OwnIn(const ConfigLines& all, const SettingLine& line)
{
    for (const std::string& key : Setting_Keys(line))
        if (ValueIn(all, line.section, key).own) return true;
    return false;
}

const ConfigLines& InUse()
{
    static ConfigLines lines;
    static int frame = -1;
    if (s_linesStale || frame != ImGui::GetFrameCount()) lines = Config_Lines();
    frame = ImGui::GetFrameCount();
    s_linesStale = false;
    return lines;
}

std::string GlobalFile() { return (Platform_UserDir() / "config.ini").string(); }

// What a console's games get, whatever file is in use (its file is read again after a change here, and
// every few seconds for one made elsewhere)
const ConfigLines& LinesOf(const ConsoleInfo& c)
{
    struct Kept
    {
        ConfigLines lines;
        double readAt = -1;
    };
    static std::map<std::string, Kept> kept;
    if (s_consolesStale)
        for (auto& [id, k] : kept) k.readAt = -1;
    s_consolesStale = false;
    Kept& k = kept[c.id];
    if (k.readAt < 0 || ImGui::GetTime() - k.readAt > 5)
    {
        const auto file = GameFolder_ConsoleSettings(c.id);
        k.lines = file.empty() ? ConfigLines{} : Config_ConsolesLines(GlobalFile(), file.string());
        k.readAt = ImGui::GetTime();
    }
    return k.lines;
}

// A value as the player reads it, short: "2x", "on"
std::string ValueName(const SettingRow& row, const SettingLine& line, const std::string& value)
{
    for (const auto& [v, name] : Setting_Choices(line))
        if (v == value) return name.substr(0, name.find(" ("));
    if (value == "true") return "on";
    if (value == "false") return "off";
    if (row.id == "graphics_api")
    {
        const GfxBackend* b = Gfx_FindBackend(value);
        return b ? b->name : "Automatic";
    }
    return value.empty() ? "off" : value;
}

// test aid: RECOMP_UI_SHOT_OPEN=<row ids, "advanced"> starts with these parts opened (UI screenshots)
bool ShotOpens(const std::string& id)
{
    static const std::string open = std::string(" ") + (getenv("RECOMP_UI_SHOT_OPEN") ? getenv("RECOMP_UI_SHOT_OPEN") : "") + " ";
    return open.find(" " + id + " ") != std::string::npos;
}

bool Fold(const char* label, const std::string& id)
{
    ImGui::SetNextItemOpen(ShotOpens(id), ImGuiCond_Appearing);
    return ImGui::TreeNodeEx(std::format("{}###{}", label, id).c_str(), ImGuiTreeNodeFlags_SpanAvailWidth);
}

// ---- rows
// The control for a value kept as text, with what its line can hold. False: it needs rows of its own
bool EditValue(const SettingRow& row, const SettingLine& line, const std::string& label, const std::string& value, std::string& next)
{
    if (const auto choices = Setting_Choices(line); !choices.empty())
    {
        // (a value set by hand that isn't in the list is shown as it stands)
        std::string shown = value + " (set by hand)";
        for (const auto& [v, name] : choices)
            if (v == value) shown = name;
        ImGui::SetNextItemWidth(RowWidth());
        if (ImGui::BeginCombo(label.c_str(), shown.c_str()))
        {
            for (const auto& [v, name] : choices)
            {
                if (ImGui::Selectable(name.c_str(), v == value)) next = v;
                if (v == value) ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
        }
        return true;
    }
    if (row.kind == SettingKind::Switch)
    {
        bool on = value == "true";
        if (ImGui::Checkbox(label.c_str(), &on)) next = on ? "true" : "false";
        return true;
    }
    if (row.kind == SettingKind::Number)
    {
        // (a family's numbers are counts, the program's own percentages)
        int v = std::atoi(value.c_str());
        ImGui::SetNextItemWidth(RowWidth());
        if (ImGui::SliderInt(label.c_str(), &v, (int)line.low, (int)line.high, line.section[1] == 'x' ? "%d" : "%d%%", ImGuiSliderFlags_AlwaysClamp))
            next = std::to_string(v);
        return true;
    }
    return false;
}

// Whether a row has no general value for the console this line is for: only consoles have it, or this console
// keeps a value of its own (the Xbox 360's resolution)
bool OwnStart(const SettingRow& row, const SettingLine& line)
{
    return row.page == SettingsPage::Console || (row.page == SettingsPage::Shared && &line != &row.lines.front());
}

// The value a line has in a new settings file. "Default" goes back to it. (Taking the console's value out isn't
// always enough: v0.1.54 kept the consoles' settings in the general file, which would count again)
std::string StartValue(const SettingLine& line, const std::string& key)
{
    return Config_Line(FreshConfig(), line.section, key);
}

// An ordinary row of the table of settings (settings_table.h), for the file in use: saved as soon as it changes
const char kTableRow = 0;
void TableRow(SettingsHost host, const SettingRow& row, const SettingLine& line)
{
    const std::string key = Setting_Keys(line).front();
    const ConfigLine now = ValueIn(InUse(), line.section, key);
    std::string next = now.value;
    ImGui::PushID(row.id.c_str());
    if (EditValue(row, line, Tagged(row.name.c_str(), host, line.restart), now.value, next)) Help(row.help.c_str());
    if (LayerMark(&kTableRow, now.own, now.consoles))
    {
        Config_ResetLine(line.section, key);
        if (const std::string start = StartValue(line, key); s_ownStart && Config_EditsConsole() && Config_Line(g_config, line.section, key) != start)
            Config_SetLine(line.section, key, start);
        Changed(host, line.restart);
    }
    else if (next != now.value && Config_SetLine(line.section, key, next)) Changed(host, line.restart);
    ImGui::PopID();
}

// Rows with parts of their own, for the file in use. False: an ordinary one
bool SpecialRow(SettingsHost host, const SettingRow& row, const SettingLine& line)
{
    static const std::map<std::string, void (*)(SettingsHost)> kRows = {
        { "window_size", WindowSizeRow }, { "aspect_ratio", AspectRows }, { "cut_edges", CropRows }, { "post_processing", PostEffect },
        { "colour_correction", ColourCorrection }, { "stereo_3d", Stereoscopy }, { "free_look", FreeLookRows }, { "gba", GbaRow },
        { "toys", ToyRows }, { "usb_microphones", UsbMicRows }, { "usb_devices", UsbDeviceRows }, { "kinect", KinectRows },
        { "players", PlayersRows }, { "buttons", ButtonRows }, { "keys", KeyRows },
#ifndef _WIN32
        { "render_to_main", NoMainWindowRow },
#endif
    };
    if (row.id == "graphics_api" && line.section == "[Video]") BackendCombo(host);   // (the families' have a list of their own)
    else if (const auto it = kRows.find(row.id); it != kRows.end()) it->second(host);
    else return false;
    return true;
}

void AnyRow(SettingsHost host, const SettingRow& row, const SettingLine& line)
{
    s_ownStart = OwnStart(row, line);
    const bool off = row.id == "rumble_strength" && !g_config.rumble;
    ImGui::BeginDisabled(off);
    if (!SpecialRow(host, row, line)) TableRow(host, row, line);
    ImGui::EndDisabled();
    s_ownStart = false;
}

// A row's value for one console, changed in that console's file while another one is in use
void ConsoleValue(const SettingRow& row, const SettingLine& line, const ConsoleInfo& c, const std::string& label)
{
    const std::string key = Setting_Keys(line).front();
    const ConfigLine now = ValueIn(LinesOf(c), line.section, key);
    std::string next = now.value;
    bool back = false;
    // (a running game of that console may not take it: said here, as nothing asks for a new start)
    const std::string help = row.help + (line.restart ? " Counts from the next start of a game." : "");
    ImGui::PushID(c.id);
    ImGui::PushID(row.id.c_str());
    if (EditValue(row, line, label, now.value, next)) Help(help.c_str());
    else
    {
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted((label + (row.page == SettingsPage::Shared ? ": " + ValueName(row, line, now.value) : "")).c_str());
        Help(help.c_str());
        ImGui::SameLine();
        if (ImGui::TextLink("On its page")) s_openConsole = c.id;
        Help(help.c_str());
    }
    if (OwnIn(LinesOf(c), line))
    {
        const char* text = OwnStart(row, line) ? "Default" : "Use general";
        SameLineIfRoom(ImGui::CalcTextSize("(this console)").x + ImGui::CalcTextSize(text).x + ImGui::GetFontSize());
        ImGui::TextColored(ImGui::GetStyleColorVec4(ImGuiCol_CheckMark), "(this console)");
        if (now.own)
        {
            ImGui::SameLine();
            back = ImGui::SmallButton(text);
        }
    }
    ImGui::PopID();
    ImGui::PopID();
    if (!back && next == now.value) return;
    const std::string file = GameFolder_ConsoleSettings(c.id).string();
    bool saved = Config_SetConsolesLine(GlobalFile(), file, line.section, key, back ? nullptr : &next);
    if (const std::string start = StartValue(line, key); saved && back && OwnStart(row, line) && Config_ConsolesLine(GlobalFile(), file, line.section, key) != start)
        saved = Config_SetConsolesLine(GlobalFile(), file, line.section, key, &start);
    s_notSaved = saved || g_hiddenRun ? "" : file;   // (then the row shows the old value again)
    s_linesStale = s_consolesStale = true;
    if (s_liveHook) s_liveHook();   // (a game of that console may be playing)
}

// After a shared row: how many consoles have it, a click away with their values, and those that differ
void ConsolesOfRow(const SettingRow& row)
{
    std::vector<std::pair<const ConsoleInfo*, const SettingLine*>> has;
    for (size_t i = 0; i < Consoles_Count(); i++)
        if (const SettingLine* l = Setting_LineFor(row, Consoles_At(i).id)) has.emplace_back(&Consoles_At(i), l);
    if (has.empty()) return;
    static std::set<std::string> opened, asked;
    if (asked.insert(row.id).second && ShotOpens(row.id)) opened.insert(row.id);
    const bool open = opened.count(row.id) != 0;
    const float em = ImGui::GetFontSize();
    ImGui::PushID(row.id.c_str());
    const std::string count = std::format("{} console{}", has.size(), has.size() == 1 ? "" : "s");
    SameLineIfRoom(ImGui::CalcTextSize(count.c_str()).x + em);
    ImGui::AlignTextToFramePadding();
    const ImVec2 at = ImGui::GetCursorScreenPos();
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + em);
    if (ImGui::TextLink((count + "###consoles").c_str()))
    {
        if (open) opened.erase(row.id);
        else opened.insert(row.id);
    }
    Help("Shows the value of each console, to change it there.");
    ImGui::RenderArrow(ImGui::GetWindowDrawList(), ImVec2(at.x, ImGui::GetItemRectMin().y + (ImGui::GetItemRectSize().y - em) * 0.5f + em * 0.18f),   // (a smaller arrow is drawn higher)
                       ImGui::GetColorU32(ImGuiCol_TextLink), open ? ImGuiDir_Down : ImGuiDir_Right, 0.75f);
    // (one with a value line of its own differs when it reads differently, own or not)
    const SettingLine& general = row.lines.front();
    const std::string usual = ValueName(row, general, ValueIn(InUse(), general.section, Setting_Keys(general).front()).value);
    bool first = true;
    for (const auto& [c, l] : has)
    {
        const std::string value = ValueName(row, *l, ValueIn(LinesOf(*c), l->section, Setting_Keys(*l).front()).value);
        if (value == usual) continue;
        const std::string text = std::string(c->name) + ": " + value;
        if (first)
        {
            SameLineIfRoom(ImGui::CalcTextSize(("Different: " + text).c_str()).x + em);
            ImGui::TextDisabled("Different:");
        }
        first = false;
        SameLineIfRoom(ImGui::CalcTextSize(text.c_str()).x);
        if (ImGui::TextLink(text.c_str())) s_openConsole = c->id;
        Help("Opens this console's page.");
    }
    if (open)
    {
        ImGui::Indent(em * 1.5f);
        for (const auto& [c, l] : has) ConsoleValue(row, *l, *c, c->name);
        ImGui::Unindent(em * 1.5f);
        ImGui::Spacing();
    }
    ImGui::PopID();
}

// Whether a row makes sense for the game shown: only games with a frame rate patch have that choice
// (game_addrs.txt FrameRateTarget), and not every Wii game uses the remote's speaker
bool Applies(const SettingRow& row)
{
#ifndef __LIBUSB__
    if (row.id == "usb_devices") return false;
#endif
    if (row.id == "motion_servers") return false;   // (set where its servers are: Controllers)
    if (!ShownGameKnown()) return true;
    if (row.id == "frame_rate") return GameAddr(GA::FrameRateTarget) != 0;
    if (row.id == "remote_speaker") return GameAddr(GA::WPADSendStreamData) != 0;
    return true;
}

// The first pages of the Settings window
void GeneralRows(SettingsHost host, SettingsPage page, const std::string& words)
{
    std::string heading;
    for (const SettingRow& row : Settings_Rows())
    {
        if (row.page != page || !Applies(row)) continue;
        // (the general value is the first console's line; a program without that console has the next one's)
        const SettingLine* line = page == SettingsPage::Shared ? nullptr : &row.lines.front();
        for (size_t i = 0; !line && i < Consoles_Count(); i++)
            if (Setting_LineFor(row, Consoles_At(i).id) == &row.lines.front()) line = &row.lines.front();
        if (!line || (!words.empty() && !Setting_Matches(row, *line, words))) continue;
        const std::string title = words.empty() ? row.heading : SettingsPage_Name(page);
        // (not the page's own name again under it)
        if (title != heading && (!words.empty() || title != SettingsPage_Name(page))) ImGui::SeparatorText(title.c_str());
        heading = title;
        AnyRow(host, row, *line);
        if (page == SettingsPage::Shared) ConsolesOfRow(row);
    }
}

// A console's page, or a game's settings: what only it has, what consoles share, its controllers, then the
// general settings changed for it. words, differs: only the rows found, only those that are its own
void PageRows(SettingsHost host, const std::string& console, bool game, const std::string& words, bool differs)
{
    const bool all = words.empty() && !differs, layered = Config_Layered();
    using Rows = std::vector<std::pair<const SettingRow*, const SettingLine*>>;
    Rows only, advanced, shared, controls, general, hidden;
    // (general settings the player asked for with "Change another one...", until the program ends)
    static std::set<std::string> added;
    for (const SettingRow& row : Settings_Rows())
    {
        const SettingLine* line = Setting_LineFor(row, console);
        if (!line || !Applies(row) || row.page == SettingsPage::Games || row.page == SettingsPage::Program) continue;
        const bool own = OwnIn(InUse(), *line);
        if ((!words.empty() && !Setting_Matches(row, *line, words)) || (differs && !own)) continue;
        if (row.page == SettingsPage::Shared) shared.emplace_back(&row, line);
        else if (row.page != SettingsPage::Console)
            (all && layered && !own && !added.count(Config_Path() + row.id) ? hidden : general).emplace_back(&row, line);
        else (row.heading == "Controllers" ? controls : row.advanced ? advanced : only).emplace_back(&row, line);
    }
    bool any = false;
    if (game && !differs) any |= GameOptionRows(host, words);
    auto draw = [&](const Rows& rows) {
        for (const auto& [row, line] : rows) AnyRow(host, *row, *line);
        any |= !rows.empty();
    };
    if (!only.empty() || !advanced.empty()) ImGui::SeparatorText(game ? (Console_Name(console.c_str()) + " only").c_str() : "Only on this console");
    // (long lists of their own: folded until asked for, and saying so when something in them is changed)
    auto folded = [&](const std::pair<const SettingRow*, const SettingLine*>& entry) {
        static const std::set<std::string> kLong = { "usb_microphones", "usb_devices", "buttons", "keys" };
        const auto& [row, line] = entry;
        if (!all || !kLong.count(row->id)) return draw({ entry });
        any = true;
        if (!Fold((row->name + (OwnIn(InUse(), *line) ? " (changed)" : "")).c_str(), row->id)) return;
        draw({ entry });
        ImGui::TreePop();
    };
    for (const auto& entry : only) folded(entry);
    if (!all) draw(advanced);
    else if (!advanced.empty() && Fold(std::format("Advanced ({})", advanced.size()).c_str(), "advanced"))
    {
        draw(advanced);
        ImGui::TreePop();
    }
    std::string heading;
    for (const auto& entry : shared)
    {
        if (entry.first->heading != heading) ImGui::SeparatorText(entry.first->heading.c_str());
        heading = entry.first->heading;
        draw({ entry });
    }
    if (!controls.empty()) ImGui::SeparatorText("Controllers");
    for (const auto& entry : controls) folded(entry);
    if (layered && (!general.empty() || !hidden.empty()))
        ImGui::SeparatorText(game ? "General settings changed for this game" : "General settings changed for this console");
    heading.clear();
    for (const auto& entry : general)
    {
        if (!layered && entry.first->heading != heading) ImGui::SeparatorText(entry.first->heading.c_str());
        heading = entry.first->heading;
        draw({ entry });
    }
    if (!hidden.empty())
    {
        ImGui::SetNextItemWidth(std::max(RowWidth(), ImGui::CalcTextSize("Change another one...").x + ImGui::GetFrameHeight() * 1.6f));
        if (ImGui::BeginCombo("##another", "Change another one...", ImGuiComboFlags_HeightLarge))
        {
            for (const auto& [row, line] : hidden)
                if (ImGui::Selectable(row->name.c_str())) added.insert(Config_Path() + row->id);
            ImGui::EndCombo();
        }
        Help("The settings every game shares (window, sound, rumble and so on), with a value of their own here.");
        any = true;
    }
    ImGui::Spacing();
    if (!any) ImGui::TextDisabled(differs ? "Nothing here differs from the general settings." : "No setting found.");
    if (all) Note(("Settings are kept in " + Config_Path()).c_str());
}

// Every setting the words are found in, to change it right there: the general ones, then each console's
void SearchRows(SettingsHost host, const std::string& words)
{
    const float before = ImGui::GetCursorPosY();
    for (int p = 0; p < (int)SettingsPage::Console; p++) GeneralRows(host, (SettingsPage)p, words);
    for (size_t i = 0; i < Consoles_Count(); i++)
    {
        const ConsoleInfo& c = Consoles_At(i);
        // (those with the words in their name first)
        bool titled = false;
        for (const bool named : { true, false })
            for (const SettingRow& row : Settings_Rows())
            {
                const SettingLine* line = row.page == SettingsPage::Console && Applies(row) ? Setting_LineFor(row, c.id) : nullptr;
                bool inName = false;
                if (!line || !Setting_Matches(row, *line, words, &inName) || inName != named) continue;
                if (!titled) ImGui::SeparatorText(c.name);
                titled = true;
                ConsoleValue(row, *line, c, row.name);
                if (row.advanced)
                {
                    SameLineIfRoom(ImGui::CalcTextSize("Advanced").x);
                    ImGui::TextDisabled("Advanced");
                }
            }
    }
    if (ImGui::GetCursorPosY() == before) ImGui::TextDisabled("No setting found. Try another word, such as \"sharp\" or \"memory card\".");
}

bool OnlyWhatDiffers(bool& on)
{
    // (test aid: RECOMP_UI_SHOT_DIFFERS=1 starts with it on)
    static const bool shot = getenv("RECOMP_UI_SHOT_DIFFERS") != nullptr;
    static bool taken = false;
    if (shot && !taken) on = taken = true;
    return ImGui::Checkbox("Only what differs", &on);
}
}   // namespace

void SettingsUI_DrawGeneral(SettingsHost host, SettingsPage page, const std::function<void()>& more)
{
    s_hoverHelp = nullptr;
    Page([&] {
        GeneralRows(host, page, "");
        ImGui::Spacing();
        more();
    });
    Footer();
}

void SettingsUI_DrawConsole(SettingsHost host)
{
    s_hoverHelp = nullptr;
    static bool differs = false;
    OnlyWhatDiffers(differs);
    Page([&] { PageRows(host, g_uiConsole, false, "", differs); });
    Footer();
}

void SettingsUI_DrawSearch(SettingsHost host, const char* words)
{
    s_hoverHelp = nullptr;
    Page([&] { SearchRows(host, words); });
    Footer();
}

void SettingsUI_DrawGame(SettingsHost host)
{
    s_hoverHelp = nullptr;
    // (the console of the settings in use: the game itself isn't known yet when its code isn't built)
    std::string console = GameFolder_SettingsConsole();
    if (console.empty() && UiGame() && UiGame()->console) console = UiGame()->console;
    g_uiGameConsole = console.c_str();
    static char words[64] = "";
    static bool differs = false;
    if (static bool asked = false; !asked && getenv("RECOMP_UI_SHOT_SEARCH")) std::snprintf(words, sizeof(words), "%s", getenv("RECOMP_UI_SHOT_SEARCH")), asked = true;
    ImGui::SetNextItemWidth(std::min(ImGui::GetFontSize() * 17, ImGui::GetContentRegionAvail().x));
    ImGui::InputTextWithHint("##find", "Search this game's settings", words, sizeof(words));
    if (Config_Layered())
    {
        const std::string every = "Settings of every " + Console_Name(console.c_str()) + " game";
        SameLineIfRoom(ImGui::CalcTextSize("Only what differs").x + ImGui::GetFrameHeight() * 1.5f);
        OnlyWhatDiffers(differs);
        SameLineIfRoom(ImGui::CalcTextSize(every.c_str()).x + ImGui::GetStyle().FramePadding.x * 2);
        if (ImGui::Button(every.c_str())) s_openConsole = console;
    }
    Page([&] { PageRows(host, console, true, words, differs && Config_Layered()); });
    Footer();
    g_uiGameConsole = nullptr;
}

bool SettingsUI_Save()
{
    const bool saved = Config_Save();
    // (a hidden run saves nothing on purpose)
    s_notSaved = saved || g_hiddenRun ? "" : Config_Path();
    return saved;
}

const std::string& SettingsUI_NotSaved() { return s_notSaved; }

std::string SettingsUI_TakeConsole() { return std::exchange(s_openConsole, {}); }

void SettingsUI_EnterPage() { s_enterPage = true; }

bool SettingsUI_ConsoleDiffers(const ConsoleInfo& c)
{
    const ConfigLines& all = LinesOf(c);
    return std::any_of(all.begin(), all.end(), [](const auto& line) { return line.second.own; });
}

void SettingsUI_DrawMods(SettingsHost host)
{
    s_hoverHelp = nullptr;
    Page([&] { ModsPage(host); });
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
