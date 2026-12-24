// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The settings rows of the console families besides GameCube/Wii's (Xbox 360, original Xbox, Game Boy, Genesis;
// family.h "Settings"), for the hub's settings pages and config.ini (batch 8 of the Xbox cores
// plan, Dec 2026).
//
// Each family publishes its rows in its RaFamily table, but the hub must draw them without
// loading a game's library (the Xbox 360 one pulls in ReXGlue and a whole game). So the rows
// live in a small MIT header next to each family's code (cores/x360/host/x360_settings.h,
// cores/xbox/host/xbox_settings.h); the family's table points at the same array, and this
// file includes the headers too. One list, two readers.
//
// Values are kept as text in config.ini, one section per family named after its id ([x360],
// [xbox]), and in memory as "<id>.<key>" -> text (config.h Config::familySettings). A row
// that isn't stored has its default. A choice row's choices are "value=Label" pairs separated
// by '|' (just "value" when the label is the value): the value is stored, the label shown.
#include "family/family.h"

#include <cstddef>
#include <map>
#include <string>
#include <utility>
#include <vector>

struct FamilySettingsTable
{
    const char* id;        // the family's id and config.ini section: "x360", "xbox"
    const char* console;   // the recipes' console folder of its games: "x360", "xbox"
    const char* name;      // for headings: "Xbox 360"
    const RaSetting* rows;
    uint32_t count;
};

// Every table (the order the pages show them)
const FamilySettingsTable* FamilySettings_Tables(size_t& count);
// The table of a family id ("x360"), or of the console its games are from; nullptr: none
const FamilySettingsTable* FamilySettings_ForId(const std::string& id);
const FamilySettingsTable* FamilySettings_ForConsole(const char* console);
// The row of "<id>.<key>"; nullptr: no such row
const RaSetting* FamilySettings_Row(const std::string& fullKey);
// A choice row's (value, label) pairs, in order
std::vector<std::pair<std::string, std::string>> FamilySettings_Choices(const RaSetting& row);
// Whether `value` is one the row can hold; true/false/on/off/yes/no become 1/0 for a yes/no
// row and a number is clamped into min..max (written back into value)
bool FamilySettings_Normalise(const RaSetting& row, std::string& value);
// The value in use for "<id>.<key>": the stored one when the row can hold it, else the row's
// default. A key with no row: what is stored, or "".
std::string FamilySettings_Value(const std::map<std::string, std::string>& stored, const std::string& fullKey);
