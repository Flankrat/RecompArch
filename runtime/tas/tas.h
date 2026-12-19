// SPDX-License-Identifier: GPL-3.0-or-later
// Scripted input runs (--tas): the script player's entry points.
// Include this before cpu/ppc_context.h, which turns g_tasProbe into a macro.
#pragma once
#include <cstdint>
#include <filesystem>
#include <string>

struct GamepadState;

// Values the recompiled code stores at hooked instructions (0 = nothing stored yet).
extern "C" uint32_t g_tasProbe[16];

// Reads a script (and what it includes); a broken script stops the program.
void Tas_Load(const char* scriptPath);
// CSV file for per-frame telemetry rows.
void Tas_SetTelemetry(const char* csvPath);
// Folder that receives shots/ and dumps/.
void Tas_SetOutDir(const char* folder);
// True once a script has been loaded.
bool Tas_Active();
// Fills `state` for controller `index` and returns true while a script runs.
bool Tas_Poll(int index, GamepadState& state);
// Number of controllers the script declares (1 or 2).
int Tas_Players();
// Called after each presented frame; `saveShot` writes that frame as a BMP at a path.
// The path is handed over as a path (wide on Windows), never as narrow text, so a folder name
// outside the code page still works.
void Tas_OnPresent(void (*saveShot)(const std::filesystem::path& path));
// Called when a disc read begins at the start of a file.
void Tas_OnFileRead(const std::string& hostPath);
