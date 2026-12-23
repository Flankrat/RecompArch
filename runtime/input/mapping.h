// SPDX-License-Identifier: GPL-3.0-or-later
// Controller mappings, as Dolphin's emulated controller configurations: for each port of a
// kind of controller (GameCube controller, Wii Remote, ...), which device inputs (devices.h)
// drive each of its controls. The kinds are described by tables (gc_mapping.cpp,
// wii_mapping.cpp); this file keeps, loads and saves mappings and reads them.
//
// Bindings work as Dolphin's expressions, in a simple form: a control has one or more
// alternatives (any of them drives it); an alternative is one input or several joined with
// " & " (all held: a combination); an input is "Input" on the mapping's device or
// "Device:Input" on another one ("A", "Left X+", "Keyboard:SPACE", "LB & A").
// Kept in <hub>/controllers/<Kind><N>.ini; named profiles in <hub>/profiles/<Kind>/<name>.ini.
#pragma once

#include "press_mode.h"

#include <map>
#include <memory>
#include <string>
#include <vector>

struct Mapping;

// One control: its name in the window, its key in the file, its group ("Buttons", "D-Pad",
// "Main Stick", ...). A group whose controls are Up / Down / Left / Right is a stick.
struct MapControl { const char* name; const char* key; const char* group; };
// One number setting (a stick's dead zone, ...), shown in its group as a slider; with choices
// ("A\0B\0C\0\0", the value is the index) a drop-down instead. Group "": the window's top.
struct MapSetting
{
    const char* key; const char* label; int def, min, max; const char* group; const char* format;
    const char* choices = nullptr;
};

struct ControllerKind
{
    const char* id;                      // file names: "GCPad", "Wiimote"
    const char* title;                   // window titles: "GameCube Controller", "Wii Remote"
    std::vector<MapControl> controls;
    std::vector<MapSetting> settings;
    // the mapping window's columns, each a list of groups
    std::vector<std::vector<const char*>> columns;
    // fills the bindings of a new mapping for its device (m.device): the "Default" button
    void (*defaults)(Mapping& m, int port);
    bool alwaysUsed = false;               // no "use this mapping" switch: always in use (hotkeys)
    const char* defaultDevice = nullptr;   // a new mapping's device (nullptr: "Pad <port+1>")
    int ports = 4;                         // how many there are (hotkeys: one)
};

struct Mapping
{
    bool custom = false;                          // this port uses this mapping
    std::string device;                           // the controller's device ("Pad 1", "Keyboard")
    std::vector<std::vector<std::string>> bind;   // per control: its alternatives
    std::map<std::string, int> setting;           // by MapSetting key
    std::map<int, PressMode> press;               // by control, only those that aren't Normal ("<key>.press" in the file)
    // what those controls are doing now; shared by the copies Mapping_InUse hands out
    std::shared_ptr<std::map<int, PressState>> pressed = std::make_shared<std::map<int, PressState>>();
};

// A port's mapping (port 0-3), loaded from its file the first time
Mapping& Mapping_Port(const ControllerKind& k, int port);
bool Mapping_Save(const ControllerKind& k, int port);
// A new mapping for a device ("": the port's own controller, "Pad <port+1>"), with the
// kind's defaults for that device
Mapping Mapping_Default(const ControllerKind& k, int port, const std::string& device = "");

// Profiles: saved copies of a mapping, by name
std::vector<std::string> Mapping_Profiles(const ControllerKind& k);
bool Mapping_SaveProfile(const ControllerKind& k, int port, const std::string& name);
bool Mapping_LoadProfile(const ControllerKind& k, int port, const std::string& name);

// The mapping a game reads for a port: the profile the game's settings name for it
// (config.h padProfile / wiimoteProfile; a Classic Controller follows its Wii Remote's
// profile name, from profiles/Classic/), else the port's own mapping (Mapping_Port). A
// profile counts as "use this mapping" on. Changes to the setting apply at once. A copy, made
// under the lock, so the mappings may be reloaded meanwhile (Mapping_ReloadAll).
Mapping Mapping_InUse(const ControllerKind& k, int port);
// Reads every loaded mapping and profile from its file again: a running game takes over what
// the hub's Controllers window changed (hub_link.h)
void Mapping_ReloadAll();
// Called after every Mapping_Save (the hub tells a running game to reload)
void Mapping_SetSavedHook(void (*hook)());
// The profile the game's settings name for a port ("" none): what Mapping_InUse uses
std::string Mapping_GameProfile(const ControllerKind& k, int port);
// Sets it (the settings UI; under the lock the game threads read it with)
void Mapping_SetGameProfile(const ControllerKind& k, int port, const std::string& name);

// A control's index by its file key (-1: none)
int Mapping_Control(const ControllerKind& k, const char* key);
// The live value of a control (0..1), by index or by key
float Mapping_Value(const Mapping& m, int control);
float Mapping_Value(const ControllerKind& k, const Mapping& m, const char* key);
// A setting's value (its default when the file doesn't have it)
int Mapping_Setting(const ControllerKind& k, const Mapping& m, const char* key);
// A stick group (its Up/Down/Left/Right controls) as -1..1 axes, with a round dead zone in
// percent (as Dolphin's: what is past it is stretched back to the full range)
void Mapping_Stick(const ControllerKind& k, const Mapping& m, const char* group, int deadZone, float& x, float& y);

// Whether the game reads mapped controllers now: not while input is scripted (TAS, input
// scripts keep the built-in controls, reproducible)
bool Mapping_InputActive();
