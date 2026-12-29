// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_hub_game_test: how the hub ends the game it plays (runtime/ui/hub_game.cpp), with a
// made-up game process and a clock of the test's own, so that nothing here takes or needs real time:
// the hub never waits for the game, gives it the time to save, ends by force one that hangs, and
// starts what was pressed meanwhile. Exit status: 0 when every check passed.
#include "ui/hub_game.h"
#include "ui/figures_ui.h"
#include "input/pad_ports.h"
#include "input/wiimote_real.h"
#include "platform/platform.h"
#include "../test_harness/test_harness.h"

#include <functional>
#include <utility>
#include <string>
#include <vector>

// ---- the made-up process
struct PlatformChild
{
    std::string data;
};
static uint64_t s_now = 1000;          // the clock, in ms
static int s_started = 0, s_stops = 0, s_forced = 0;
static bool s_startFails = false, s_diesByForce = true;
static bool s_gone = false;            // the process is over
static int s_code = 0;
static std::vector<std::string> s_said, s_heard;
static std::vector<std::string> s_lastWords;   // what it said after the hub had read s_said
static std::string s_data, s_embedArg, s_padPorts;

uint64_t Platform_TickMs() { return s_now; }
void Platform_SleepMs(uint32_t) { CHECK(!"the hub waits"); }
std::filesystem::path Platform_ExePath() { return "hub"; }
std::filesystem::path Platform_ExeDir() { return "."; }
PlatformChild* Platform_StartChildPiped(const std::filesystem::path&, const std::vector<std::string>& args, const std::filesystem::path&,
                                        std::string& error)
{
    if (s_startFails) { error = "made up"; return nullptr; }
    s_started++;
    s_gone = false;
    s_code = 0;
    s_heard.clear();
    s_said.clear();
    s_data = args.at(2);
    s_embedArg = s_padPorts = "";
    for (size_t i = 3; i + 1 < args.size(); i += 2) (args[i] == "--embed" ? s_embedArg : s_padPorts) = args[i + 1];
    CHECK(args.size() % 2 == 1 && (s_padPorts.empty() || std::find(args.begin(), args.end(), "--pad-ports") != args.end()));
    return new PlatformChild;
}
bool Platform_ChildSend(PlatformChild*, const std::string& line)
{
    s_heard.push_back(line);
    s_stops += line == "stop";
    return true;
}
std::vector<std::string> Platform_ChildLines(PlatformChild*) { return std::exchange(s_said, {}); }
bool Platform_ChildDone(PlatformChild* child, int& code, std::vector<std::string>* rest)
{
    if (!s_gone) return false;
    code = s_code;
    if (rest) *rest = std::exchange(s_lastWords, {});
    delete child;
    return true;
}
void Platform_ChildStop(PlatformChild*, bool atOnce)
{
    CHECK(atOnce);
    s_forced++;
    if (s_diesByForce) s_gone = true, s_code = 1;
}
void FiguresUI_Reported(const std::string&) {}
void FiguresUI_GameEnded() {}
void WiimoteReal_HubRelease(bool) {}
void WiimoteReal_SetReported(int, int, int) {}

// ---- the hub's loop for that long, 50 ms a round; `game`: what the process does in each
static void Hub(uint32_t ms, const std::function<void()>& game = {})
{
    for (uint32_t t = 0; t < ms; t += 50)
    {
        s_now += 50;
        if (game) game();
        HubGame_Poll();
    }
}
static void SaysEnding() { if (s_now % 500 == 0) s_said.push_back("@@hub state ending"); }
static void Start(const char* data = "games/a", const char* embed = "")
{
    std::string error;
    CHECK(HubGame_Start(data, error, embed));
    s_stops = s_forced = 0;
    s_diesByForce = true;
}
static void End(int code = 0)
{
    s_gone = true;
    s_code = code;
    HubGame_Poll();
}

int main()
{
    std::printf("a game that ends at once\n");
    Start();
    CHECK(HubGame_Running() && !HubGame_Ending());
    HubGame_Stop();
    CHECK(s_stops == 1 && HubGame_Running() && HubGame_Ending());
    End();
    CHECK(!HubGame_Running() && !HubGame_Ending() && s_forced == 0 && HubGame_LastEnd() == "stopped");

    std::printf("one that saves for 6 s and says so (Saturn, Dreamcast, Wii U)\n");
    Start();
    HubGame_Stop();
    HubGame_Stop();   // (pressed twice: asked once)
    Hub(6000, SaysEnding);
    CHECK(s_stops == 1 && s_forced == 0 && HubGame_Ending());
    End();
    CHECK(HubGame_LastEnd() == "stopped");

    std::printf("saving, and a full computer doesn't let the process run: silent for less than 15 s\n");
    Start();
    HubGame_Stop();
    Hub(3000, SaysEnding);
    Hub(14000);
    CHECK(s_forced == 0);
    Hub(3000, SaysEnding);   // (it is heard again)
    Hub(9000);
    CHECK(s_forced == 0 && HubGame_Ending());
    End();

    std::printf("saved and ended, and the process is slow to go: no fault of the game\n");
    LogClear();
    Start();
    HubGame_Stop();
    Hub(5000, SaysEnding);
    s_said.push_back("@@hub state ended");
    Hub(4900);
    CHECK(s_forced == 0);
    Hub(200);
    CHECK(s_forced == 1 && !HubGame_Running() && HubGame_LastEnd() == "stopped" && HubGame_Forced().empty());
    CHECK(LogContains("has saved and ended") && !LogContains("didn't end"));

    std::printf("one that hangs and says nothing\n");
    Start();
    HubGame_Stop();
    Hub(14900);
    CHECK(s_forced == 0);
    Hub(200);
    CHECK(s_forced == 1 && LogContains("didn't end"));
    CHECK(!HubGame_Running() && HubGame_LastEnd() == "stopped" && !HubGame_WontEnd());
    CHECK(HubGame_Forced() == "games/a");   // (the player is told)
    Start("games/b");
    CHECK(HubGame_Forced() == "games/a");   // (still, while the next one plays)
    HubGame_ForcedSeen();
    CHECK(HubGame_Forced().empty());
    HubGame_Reset();
    Hub(15100);
    CHECK(HubGame_Forced() == "games/b" && HubGame_Running());   // (hung at a Reset: it plays again, and that is told)
    HubGame_Stop();
    End();
    CHECK(HubGame_Forced() == "games/b");   // (it ended by itself this time: what was lost before is still told, until OK)
    Start("games/c");
    s_said.push_back("@@hub refused made-up reason");
    Hub(50);
    End(1);
    CHECK(HubGame_Forced() == "games/b");   // (nor does one that is refused at once take it away)
    Start("games/a");
    HubGame_Stop();
    Hub(15100);
    Start("games/b");
    HubGame_Stop();
    Hub(15100);
    CHECK(HubGame_Forced() == "games/b");   // (two games hung, one of them twice: each is told once, one after the other)
    HubGame_ForcedSeen();
    CHECK(HubGame_Forced() == "games/a");
    HubGame_ForcedSeen();
    CHECK(HubGame_Forced().empty());
    HubGame_ForcedSeen();   // (nothing left: nothing happens)

    std::printf("one that crashes after a hung one isn't told as hung\n");
    Start();
    HubGame_Stop();
    Hub(15100);
    CHECK(s_forced == 1 && HubGame_Forced() == "games/a");
    HubGame_ForcedSeen();
    Start("games/b");
    End(3);
    CHECK(HubGame_Forced().empty() && HubGame_LastEnd() == "ended with code 3");

    std::printf("one whose console hangs in its end: the process gives up by itself, and the player is told\n");
    Start();
    HubGame_Stop();
    Hub(6000, SaysEnding);
    s_lastWords.push_back("@@hub state gave-up");
    End();
    CHECK(s_forced == 0 && HubGame_LastEnd() == "stopped" && HubGame_Forced() == "games/a");
    HubGame_ForcedSeen();
    LogClear();
    Start();   // (the same, and the process is slow to go)
    HubGame_Stop();
    s_said.push_back("@@hub state gave-up");
    Hub(5100);
    CHECK(s_forced == 1 && HubGame_Forced() == "games/a" && !LogContains("has saved and ended"));
    HubGame_ForcedSeen();
    Start();   // (the next one just ends)
    HubGame_Stop();
    End();
    CHECK(HubGame_Forced().empty());

    std::printf("one that says it is ending for ever, and doesn't even end by force\n");
    Start();
    s_diesByForce = false;
    HubGame_Stop();
    Hub(29900, SaysEnding);
    CHECK(s_forced == 0);
    Hub(200, SaysEnding);
    CHECK(s_forced == 1 && HubGame_Running() && !HubGame_WontEnd());
    Hub(6000, SaysEnding);
    CHECK(s_forced == 1 && HubGame_WontEnd());   // (a hub that wants to close may go)
    End(1);

    std::printf("the hub itself held up (a driver, the computer asleep): not the game's time\n");
    Start();
    HubGame_Stop();
    s_now += 3'600'000;
    HubGame_Poll();
    CHECK(s_forced == 0);
    Hub(4000);
    CHECK(s_forced == 0);
    End();

    std::printf("a game that plays is never ended, however quiet\n");
    Start();
    Hub(60'000);
    CHECK(s_forced == 0 && HubGame_Running() && !HubGame_Ending());

    std::printf("the game ends itself (its Stop hotkey, its window closed)\n");
    s_said.push_back("@@hub state ending");
    HubGame_Poll();
    CHECK(HubGame_Ending() && s_stops == 0);
    Hub(5000, SaysEnding);
    CHECK(s_forced == 0);
    End();
    CHECK(HubGame_LastEnd() == "stopped");

    std::printf("Reset: the same game once more, when the old one is gone\n");
    Start("games/b", "block");
    int started = s_started;
    HubGame_Reset();
    CHECK(s_stops == 1 && HubGame_StartsAgain());
    Hub(3000, SaysEnding);
    CHECK(s_started == started);
    End();
    CHECK(s_started == started + 1 && s_data == "games/b" && s_embedArg == "block");
    CHECK(HubGame_Running() && !HubGame_Ending() && !HubGame_StartsAgain());

    std::printf("Reset after Stop, and Stop after Reset\n");
    started = s_started;
    HubGame_Stop();
    HubGame_Reset();
    End();
    CHECK(s_started == started + 1 && HubGame_Running());
    HubGame_Reset();
    HubGame_Stop();
    End();
    CHECK(s_started == started + 1 && !HubGame_Running());

    std::printf("Reset of a game that can do it in place, but is ending\n");
    Start();
    started = s_started;
    s_said.push_back("@@hub reset-in-place 1");
    HubGame_Poll();
    HubGame_Reset();
    CHECK(s_heard.back() == "reset" && s_stops == 0);
    HubGame_Stop();
    HubGame_Reset();
    CHECK(s_heard.back() == "stop" && HubGame_StartsAgain());
    End();
    CHECK(s_started == started + 1);

    std::printf("a reset in place that failed\n");
    started = s_started;
    s_said.push_back("@@hub reset-failed");
    HubGame_Poll();
    CHECK(s_heard.back() == "stop");
    End();
    CHECK(s_started == started + 1);

    std::printf("a game that the player has ended in the game itself, and that resets at that moment: it stays ended\n");
    started = s_started;
    s_said.push_back("@@hub state ending");
    s_said.push_back("@@hub reset-failed");
    HubGame_Poll();
    CHECK(HubGame_Ending() && !HubGame_StartsAgain());
    End();
    CHECK(s_started == started && !HubGame_Running());
    Start();

    std::printf("a reset in place that fails after Stop: the game stays ended, and a hub that closes can go\n");
    s_said.push_back("@@hub reset-in-place 1");
    HubGame_Poll();
    HubGame_Reset();
    HubGame_Stop();
    started = s_started;
    s_said.push_back("@@hub reset-failed");
    HubGame_Poll();
    CHECK(HubGame_Ending() && !HubGame_StartsAgain());
    End();
    CHECK(s_started == started && !HubGame_Running());
    Start();   // (the same, said together with the end)
    HubGame_Reset();
    HubGame_Stop();
    started = s_started;
    s_said.push_back("@@hub reset-failed");
    End();
    HubGame_Poll();
    CHECK(s_started == started && !HubGame_Running());

    std::printf("Play while the last game saves\n");
    CHECK(HubGame_Play("games/a", true) == HubPlay::Start);
    Start();
    CHECK(HubGame_Play("games/a", true) == HubPlay::Drop);   // (it plays)
    HubGame_Stop();
    CHECK(HubGame_Play("games/b", true) == HubPlay::Wait);
    Hub(3000, SaysEnding);
    CHECK(HubGame_Play("games/b", true) == HubPlay::Wait);
    End();
    CHECK(HubGame_Play("games/b", true) == HubPlay::Start);
    CHECK(HubGame_ClosesHub(true, false, false) && !HubGame_ClosesHub(true, false, true));   // (a hub started by --play stays for it)
    CHECK(!HubGame_ClosesHub(true, true, false) && !HubGame_ClosesHub(false, false, false));

    std::printf("... and meanwhile a build of its code began, or another game was chosen\n");
    Start();
    HubGame_Stop();
    CHECK(HubGame_Play("games/b", true) == HubPlay::Wait);
    End();
    CHECK(HubGame_Play("games/b", false) == HubPlay::Drop && LogContains("can't be started any more"));
    CHECK(HubGame_Play("games/b", false) == HubPlay::Start);   // (not a waiting one: the button asked already)
    Start();
    HubGame_Stop();
    CHECK(HubGame_Play("games/b", true) == HubPlay::Wait && HubGame_Play("games/c", true) == HubPlay::Drop);
    CHECK(HubGame_Play("games/c", true) == HubPlay::Wait);
    HubGame_DropPlay();
    End();
    CHECK(HubGame_Play("games/c", false) == HubPlay::Start);

    std::printf("Stop, another game, Play while a game still opens, and that is refused: the refused one isn't started again\n");
    Start("games/a");
    HubGame_Stop();
    CHECK(!HubGame_PlayWaits() && HubGame_Play("games/b", true) == HubPlay::Wait && HubGame_PlayWaits());
    s_said.push_back("@@hub refused made-up reason");
    End(1);
    CHECK(HubGame_PlayWaits() && HubGame_Refused() == "made-up reason");   // (the hub leaves games/b chosen then)
    CHECK(HubGame_Play("games/b", true) == HubPlay::Start && !HubGame_PlayWaits());
    Start("games/a");
    HubGame_Stop();
    CHECK(HubGame_Play("games/b", true) == HubPlay::Wait);
    End();
    CHECK(HubGame_Play("games/a", true) == HubPlay::Drop && !HubGame_PlayWaits());   // (chosen all the same: not started unasked)

    std::printf("Reset, then Play for another game: that one starts, not both\n");
    Start("games/a");
    HubGame_Reset();
    CHECK(HubGame_Play("games/a", true) == HubPlay::Drop && HubGame_StartsAgain());   // (it starts again anyway)
    started = s_started;
    CHECK(HubGame_Play("games/b", true) == HubPlay::Wait && !HubGame_StartsAgain());
    End();
    CHECK(s_started == started && HubGame_Play("games/b", true) == HubPlay::Start);

    std::printf("the game can't be started again\n");
    Start();
    HubGame_Reset();
    s_startFails = true;
    End();
    CHECK(!HubGame_Running() && LogContains("cannot start the game again: made up"));
    s_startFails = false;

    std::printf("a game that says it ends and goes with a code: ended, no error\n");
    Start();
    s_said.push_back("@@hub state ending");
    HubGame_Poll();
    End(5);
    CHECK(HubGame_LastEnd() == "stopped" && LogContains("the game stopped (exit code 5)"));

    std::printf("a crash is still told\n");
    Start();
    End(3);
    CHECK(HubGame_LastEnd() == "ended with code 3");

    std::printf("a game its console refuses: at once, and in its last moment\n");
    Start();
    s_said.push_back("@@hub refused made-up reason");
    End(1);
    CHECK(HubGame_LastEnd() == "didn't start" && HubGame_Refused() == "made-up reason");
    Start();
    CHECK(HubGame_Refused().empty());
    s_lastWords.push_back("@@hub refused at the last moment");
    End(1);
    CHECK(HubGame_LastEnd() == "didn't start" && HubGame_Refused() == "at the last moment");

    std::printf("the hub's controller numbers go to the game, also when it starts again\n");
    Start();
    CHECK(s_padPorts.empty());                  // (none yet)
    End();
    const std::string one = "Pad, one\n12\nusb/1", two = "Pad two\n\n\xC3\xA9 2", remote = "Wii Remote\n\nbt";
    CHECK(g_padPorts.Arrive(one) == 0 && g_padPorts.Arrive(two) == 1 && g_remotePorts.Arrive(remote, 0b1000) == 3);
    g_padPorts.Leave(one);
    for (const char* embed : { "", "block" })
    {
        Start("games/a", embed);
        CHECK(s_embedArg == embed && !s_padPorts.empty() && s_padPorts.find_first_not_of("0123456789abcdef,/") == std::string::npos);
        End();
    }
    // the numbers of the game are the hub's, and the next game's
    Start();
    CHECK(s_padPorts == PadPorts_HandOver());
    PadPorts game;
    const std::string three = "Pad three\n\nusb/3";
    game.Take(s_padPorts.substr(0, s_padPorts.find('/')));
    CHECK(!game.Settled() && game.Arrive(three) == 0 && game.Arrive(two) == 1 && game.Settled());
    game.Leave(two);
    CHECK(g_padPorts.Arrive("Pad four\n\nusb/4") == 0);     // (what the hub saw first)
    const std::string whole = g_padPorts.Text(), four = "Pad four\n\nusb/4";
    for (const std::string& half : { game.Text().substr(0, 9), game.Text().substr(0, game.Text().size() - 1), std::string(), std::string("1zz,,,") })
    {
        s_said.push_back("@@hub pads " + half);             // (a game that crashed: half a line)
        HubGame_Poll();
        CHECK(g_padPorts.Text() == whole && g_padPorts.PortOf(four) == 0);
    }
    s_said.push_back("@@hub pads " + game.Text());
    s_said.push_back("@@hub remotes ,,1" + g_remotePorts.Text().substr(4) + ",");
    HubGame_Poll();
    CHECK(g_padPorts.PortOf("Pad four\n\nusb/4") >= 1 && g_padPorts.Arrive(three) == 0);
    CHECK(g_remotePorts.PortOf(remote) == 2);
    const std::string now = PadPorts_HandOver();
    End();
    Start();
    CHECK(s_padPorts == now);
    End();
    // the game starts itself again (Platform_Restart): with the numbers as they are now, once
    std::vector<std::string> args = { "program", "--hub-child", "--pad-ports", "111,,,/", "--data", "d" };
    PadPorts_IntoArgs(args);
    CHECK((args == std::vector<std::string>{ "program", "--hub-child", "--data", "d", "--pad-ports", now }));
    std::vector<std::wstring> wide = { L"program", L"--pad-ports" };
    PadPorts_IntoArgs(wide);
    CHECK((wide == std::vector<std::wstring>{ L"program", L"--pad-ports", std::wstring(now.begin(), now.end()) }));
    for (const std::string& id : { std::string("Pad four\n\nusb/4"), three, two }) g_padPorts.Leave(id);
    PadPorts_TakeOver("");
    CHECK(g_padPorts.Arrive(one) == 0 && g_padPorts.Arrive(two) == 1);
    g_padPorts.Leave(one), g_remotePorts.Leave(remote);
    PadPorts_TakeOver("");
    CHECK(g_remotePorts.Arrive(remote, 0b1000) == 3);
    Start();
    End();
    g_padPorts.Leave(two), g_remotePorts.Leave(remote);
    PadPorts_TakeOver("");
    CHECK(PadPorts_HandOver().empty() && g_padPorts.Arrive(two) == 0);      // a game without a hub: from 1
    g_padPorts.Leave(two);
    PadPorts_TakeOver(s_padPorts);                                          // the game's side
    CHECK(g_padPorts.Arrive(two) == 1 && g_remotePorts.Arrive(remote) == 3 && g_padPorts.PortOf(one) < 0);
    CHECK(g_padPorts.Arrive("Pad, one\n12\nusb/7") == 0);                   // plugged in somewhere else: its number tells
    for (const char* broken : { "/", ",", "zz", "4", "41,4", "4,41,,,,,,/////", "-1/-1" }) PadPorts_TakeOver(broken);
    return TestSummary();
}
