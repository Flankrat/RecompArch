// SPDX-License-Identifier: GPL-3.0-or-later
// Every setting the program has, once: its name, what it does, where the Settings window shows it, for
// which consoles, and the line of config.ini it is kept in for each of them. Plain data, without the
// window, so the hub's window, the Android app and the tests all go by the same table.
//
// A setting several consoles have is one row, also where they keep it under different names (the internal
// resolution is [Video] internal_scale for GameCube and Wii, [Video] xbox_scale for Xbox 360). A row says
// nothing about its value: values are read, kept in layers and written by config.h as before.
//
// tools/config_test compares it with Config_Text: every line of a settings file belongs to exactly one
// row here, or is named in Settings_WithoutRow. A setting of a console family (family/family_settings.h)
// that no row names gets one by itself, on its console's page.
#pragma once

#include <string>
#include <utility>
#include <vector>

// The pages, in the window's order. Shared: one row for all consoles that can do it, each with its own
// value. Console: only on the pages of the consoles that have it.
enum class SettingsPage { Window, Sound, Shared, Playing, Controllers, Games, Program, Console };
constexpr int kSettingsPages = 8;
const char* SettingsPage_Name(SettingsPage page);

enum class SettingKind { Switch, Choice, Number, Text, Special };   // Special: drawn by code of its own (bindings, a list of devices)

// Where a row's value is kept for some consoles
struct SettingLine
{
    std::string consoles;    // their ids ("gc wii"); "": every console
    std::string section;     // "[Video]"
    std::string keys;        // "internal_scale"; several, with a space between, when they are set together.
                             // "#" stands for 1 to 4 (a player, a port): "wiimote#"
    // a running game of these consoles takes it only when it starts again (a family's: from its table)
    bool restart = false;
    // Choice: what can be picked, as "value=name|value=name" with the values as the file has them. (A
    // family's own rows: from its table.) The first isn't always the value a new file starts with: a
    // "Default" button asks a new Config for that (config.h Config_Line).
    std::string choices;
    double low = 0, high = 0;   // Number
};

struct SettingRow
{
    std::string id;          // stays the same for good ("internal_resolution")
    std::string name;        // in everyday words
    std::string help;        // what it does, with the technical word where the name leaves it out
    std::string search;      // other words it is found by
    SettingsPage page;
    std::string heading;     // the group on its page
    bool advanced;           // rarely needed: folded away under "Advanced"
    SettingKind kind;
    std::vector<SettingLine> lines;
};

// All rows, in the order they are shown in
const std::vector<SettingRow>& Settings_Rows();
const SettingRow* Settings_Find(const std::string& id);

// The line a row's value is kept in for a console (its id; "": the first), or nullptr: it hasn't got it
const SettingLine* Setting_LineFor(const SettingRow& row, const std::string& console);

// The row a line of a settings file belongs to ("[Video]", "internal_scale"), or nullptr
const SettingRow* Settings_RowOfLine(const std::string& section, const std::string& key);

// Lines no row is for, on purpose, and why; "": it isn't one of them
std::string Settings_WithoutRow(const std::string& section, const std::string& key);

// The keys of a line, "#" written out as 1 to 4
std::vector<std::string> Setting_Keys(const SettingLine& line);

// Whether a search finds a row, with this line's choices: every word is part of its name, help, other
// words, heading or choices, in any case. inName: the first word is part of its name (shown first)
bool Setting_Matches(const SettingRow& row, const SettingLine& line, const std::string& words, bool* inName = nullptr);

// A Choice line's values and their names
std::vector<std::pair<std::string, std::string>> Setting_Choices(const SettingLine& line);
