// SPDX-License-Identifier: MIT (cores/x360/LICENSE)
// recomparch_x360_check: shows that the Xbox 360 core builds (Clang, the ReXGlue SDK and its
// runtime libraries) without any game. Prints the SDK version, checks that RecompArch's driver
// modules for the games' programs offer their drivers, and exits.
//
// (Until batch 8 it also read controllers through the pad bridge when the bridge started it in a
// game's place; the bridge is retired: games get their controllers from the hub child's host,
// host/x360_family.cpp, which recomparch_x360_family_compile builds.)
#include <rex/version.h>

#include <cstdio>

#include "audio_meter_driver.h"
#include "headless_ui_driver.h"

namespace
{
// Every module RecompArch adds to a game's program (templates/main.cpp.in) builds against this
// SDK and offers the driver the program selects by name; 0 when all do
int CheckModules()
{
    struct Want { rex::IDriverModule* module; std::string_view name; rex::DriverType type; const char* driver; };
    const Want wants[] = {
        { &recomparch::RecompArchAudioModule(), recomparch::RecompArchAudioModule().GetName(), rex::DriverType::kAudio, "recomparch" },
        { &recomparch::RecompArchHeadlessUIModule(), recomparch::RecompArchHeadlessUIModule().GetName(), rex::DriverType::kUI, "recomparch-headless" },
    };
    int bad = 0;
    for (const Want& w : wants)
    {
        bool found = false;
        for (const rex::DriverRegistration& d : w.module->GetDrivers())
            if (d.type == w.type && d.name == std::string_view(w.driver) && d.create && d.create()) found = true;
        std::printf("module %.*s: driver %s %s\n", int(w.name.size()), w.name.data(), w.driver, found ? "ok" : "MISSING");
        if (!found) bad++;
    }
    return bad;
}
}  // namespace

int main()
{
    std::printf("RecompArch Xbox 360 core: ReXGlue SDK %s\n", REXGLUE_VERSION_STRING);
    return CheckModules() != 0 ? 4 : 0;
}
