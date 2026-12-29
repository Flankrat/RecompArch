// SPDX-License-Identifier: MIT (cores/x360/LICENSE)
// recomparch_x360_check: shows that the Xbox 360 core builds (Clang, the ReXGlue SDK and its
// runtime libraries) without any game. Prints the SDK version, checks that RecompArch's driver
// modules for the games' programs offer their drivers, checks which controller port is which player
// (host/pad_players.h), and exits.
//
// (Until batch 8 it also read controllers through the pad bridge when the bridge started it in a
// game's place; the bridge is retired: games get their controllers from the hub child's host,
// host/x360_family.cpp, which recomparch_x360_family_compile builds.)
#include <rex/version.h>

#include <cstdio>
#include <string>
#include <vector>

#include "audio_meter_driver.h"
#include "headless_ui_driver.h"
#include "pad_players.h"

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

// Which port each player has after each step ("12--": player 1 port 1, player 2 port 2); how many are wrong
int CheckPlayers()
{
    struct Step { uint64_t ms; const char* there; const char* used; const char* want; };   // (ports by number)
    struct Case { const char* name; std::vector<Step> steps; };
    const Case cases[] = {
        { "both from the start", { { 0, "12", "", "12--" }, { 9, "12", "2", "12--" }, { 20, "12", "1", "12--" } } },
        { "1 unplugged and back", { { 0, "12", "1", "12--" }, { 9, "2", "", "-2--" }, { 14000, "2", "2", "-2--" }, { 14010, "12", "", "12--" } } },
        { "both unplugged, 2 back first", { { 0, "12", "1", "12--" }, { 9, "1", "", "1---" }, { 20, "", "", "----" }, { 30, "2", "2", "-2--" }, { 40, "12", "", "12--" } } },
        { "2 alone from the start", { { 0, "2", "", "2---" }, { 9, "2", "2", "2---" }, { 20, "", "", "----" }, { 30, "2", "", "2---" } } },
        { "2 alone, then 1 comes and is used", { { 0, "2", "2", "2---" }, { 9, "12", "2", "2---" }, { 20, "12", "12", "12--" }, { 30, "12", "2", "12--" } } },
        { "2 a little before 1 at the start", { { 0, "2", "", "2---" }, { 9, "12", "", "12--" } } },
        { "moved from 1 to 2", { { 0, "1", "1", "1---" }, { 9, "", "", "----" }, { 20, "2", "", "2---" }, { 30, "2", "2", "2---" }, { 40, "", "", "----" }, { 50, "1", "", "1---" } } },
        { "moved from 1 to 2 between two looks", { { 0, "1", "1", "1---" }, { 9, "2", "", "2---" } } },
        { "moved from 1 to 3 beside 2", { { 0, "12", "12", "12--" }, { 9, "2", "", "-2--" }, { 20, "23", "", "32--" } } },
        { "1 never used, then gone", { { 0, "12", "2", "12--" }, { 9, "2", "", "2---" } } },
        { "1 away for long", { { 0, "12", "1", "12--" }, { 9, "2", "", "-2--" }, { 15008, "2", "2", "-2--" }, { 15009, "2", "", "-2--" }, { 15010, "2", "2", "2---" },
                               { 15020, "12", "2", "2---" }, { 15030, "12", "1", "12--" } } },
        { "the keyboard on 1, the controller on 2", { { 0, "12", "", "12--" }, { 9, "12", "2", "12--" }, { 99000, "12", "2", "12--" }, { 99010, "12", "1", "12--" } } },
        { "four", { { 0, "1234", "4", "1234" }, { 9, "134", "", "1-34" }, { 20, "1234", "", "1234" } } },
        { "nobody, then 2", { { 0, "", "", "----" }, { 9, "2", "", "2---" } } },
        { "2 and 3 without 1, then 1 is used", { { 0, "23", "", "23--" }, { 9, "23", "23", "23--" }, { 20, "123", "", "23--" }, { 30, "123", "1", "132-" }, { 40, "123", "2", "132-" } } },
        { "2 and 3, 3 never used, then 1 is used", { { 0, "23", "2", "23--" }, { 9, "123", "1", "123-" } } },
        { "3 is used, then 2 comes", { { 0, "3", "3", "3---" }, { 9, "23", "2", "32--" } } },
        { "3 isn't used, then 2 comes", { { 0, "3", "", "3---" }, { 9, "23", "", "23--" } } },
        { "2, 3 and 4, and 3 away for a moment", { { 0, "234", "234", "234-" }, { 9, "24", "", "2-4-" }, { 20, "234", "", "234-" } } },
        { "2 and 3, 2 away for a moment", { { 0, "23", "23", "23--" }, { 9, "3", "3", "-3--" }, { 20, "23", "", "23--" } } },
        { "2 and 3, 3 moved to 4", { { 0, "23", "23", "23--" }, { 9, "2", "", "2---" }, { 20, "24", "4", "24--" }, { 30, "234", "", "243-" } } },
        { "2 and 3, 3 away for long", { { 0, "23", "23", "23--" }, { 9, "2", "", "2---" }, { 15010, "2", "", "2---" }, { 15020, "234", "", "234-" } } },
    };
    int bad = 0;
    for (const Case& c : cases)
    {
        recomparch::PadPlayers players;
        const auto bits = [](const char* ports) { unsigned m = 0; for (; *ports; ports++) m |= 1u << (*ports - '1'); return m; };
        for (size_t i = 0; i < c.steps.size(); i++)
        {
            const Step& s = c.steps[i];
            players.Update(bits(s.there), bits(s.used), s.ms);
            std::string got;
            unsigned mask = 0;
            for (int p = 0; p < 4; p++)
            {
                const int port = players.PortOf(p);
                got += port < 0 ? '-' : char('1' + port);
                if (port >= 0) mask |= 1u << p;
            }
            if (got == s.want && mask == players.Players()) continue;
            std::printf("players: %s, step %d: %s, not %s\n", c.name, int(i + 1), got.c_str(), s.want);
            bad++;
        }
    }
    std::printf("players: %d cases, %d steps wrong\n", int(std::size(cases)), bad);
    return bad;
}
}  // namespace

int main()
{
    std::printf("RecompArch Xbox 360 core: ReXGlue SDK %s\n", REXGLUE_VERSION_STRING);
    const int modules = CheckModules(), players = CheckPlayers();
    return modules ? 4 : players ? 5 : 0;
}
