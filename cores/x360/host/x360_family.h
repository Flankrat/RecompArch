// SPDX-License-Identifier: MIT (cores/x360/LICENSE)
// The Xbox 360 as a console family of RecompArch (runtime/family/family.h, MIT): the game's
// library recomparch_x360.dll, which RecompArch's hub child loads and runs in its own process
// (batch 7 of the Xbox cores plan, Dec 2026; the only way players play since batch 8). The
// parts every game shares are in x360_family.cpp; each game's library adds only its title app
// (templates/family.cpp.in: ReXGlue's TitleApp with the game's recompiled code), which calls
// the functions below from its hooks.
#pragma once

#include <rex/app/app.h>
#include <rex/cli.h>
#include <rex/module.h>
#include <rex/platform/process.h>
#include <rex/settings_registry.h>

#include <cstdint>
#include <vector>

#include "family.h"

namespace recomparch::x360 {

// What the game's library knows about its game (from the recipe, at build time)
struct GameDescription {
  const char* app_name;                 // the program's name (RecompArch_FreeRiders): ReXGlue's app
                                        // name, so the config file and log keep the program's names
  const char* title;                    // for logs
  const char* const* program_settings;  // the recipe's "program_settings" ("scope.name=value"), null-ended
  const char* const* old_app_names;     // the recipe's "old_app_names", null-ended
};

// Builds the game's title app, runs it (Init, LaunchTitle, Run, Shutdown) on the calling thread
// with these arguments and returns its exit code. (templates/family.cpp.in)
using RunTitle = int (*)(const rex::CLIArgList& args);

// The family table for ra_family_get (null for another family interface version)
const RaFamily* Family(uint32_t host_abi, const GameDescription& game, RunTitle run);

// ---- for the title app's hooks (templates/family.cpp.in)
// OnRegisterModules: the drivers that talk to the host (controllers, sound, a window that isn't one)
void RegisterModules(std::vector<rex::IModule*>& modules);
// OnInit, after ReXGlue's modules started and before the title launches: the frame export's sink
void OnInit();
// OnConfigure, before ReXGlue reads its config file: the hub's settings (its [x360] rows,
// x360_settings.h, and the shared internal resolution and rumble) into ReXGlue's registry
void OnConfigure(rex::SettingsRegistry& settings);
// OnTitleExit: the game ended by itself (the hub child then ends too)
void OnTitleExit(int reason);
// GetCrashOptions: never a dialog (RecompArch's crash handler writes the report)
rex::platform::CrashReporterOptions CrashOptions();

}  // namespace recomparch::x360
