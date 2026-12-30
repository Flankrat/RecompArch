// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_family_test: drives the host's family plumbing (runtime/family/family_core.cpp)
// with a made-up console family and a made-up host, the same calls main.cpp and hub_link.cpp
// make for the real GameCube/Wii family: the table checks, picking the family for a game, the
// launch order (open, the host's services, start), and the hub's pause / resume / stop /
// reload-config commands reaching the family that plays (and the fallback before one does).
// No window, no game. Exit code 0: every check passed.
#include "family/family_core.h"
#include "../../cores/x360/host/x360_settings.h"
#include "../../cores/xbox/host/xbox_settings.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <thread>
#include <vector>

int Screens_Test();   // screens_test.cpp: how many of its checks failed

namespace
{
int s_failures = 0;
void Check(bool ok, const char* what)
{
    if (!ok)
    {
        std::printf("FAIL: %s\n", what);
        s_failures++;
    }
}

// ---- a made-up family that writes down what it was asked
std::vector<std::string> s_calls;
int s_paused = 0;
bool s_openFails = false;
struct FakeGame { int id; };
FakeGame s_game{ 7 };

int Probe(const RaHost*, const RaGameInfo* g) { return g && std::strcmp(g->console, "fake") == 0 ? 1 : 0; }
int ProbeNever(const RaHost*, const RaGameInfo*) { return 0; }
RaGame* Open(const RaHost* host, const RaGameInfo* g, char* err, size_t n)
{
    s_calls.push_back(std::string("open ") + g->game_id + (host ? " host" : " nohost"));
    if (s_openFails)
    {
        std::snprintf(err, n, "no disc in %s", g->install_dir);
        return nullptr;
    }
    return reinterpret_cast<RaGame*>(&s_game);
}
int Start(RaGame* g)
{
    s_calls.push_back(std::string("start ") + (g == reinterpret_cast<RaGame*>(&s_game) ? "game" : "other"));
    return RA_OK;
}
int Pause(RaGame* g, int p)
{
    s_calls.push_back(std::string(g ? "pause " : "pause(nogame) ") + std::to_string(p));
    s_paused = p;
    return RA_OK;
}
RaRunState State(RaGame*) { return s_paused ? RA_STATE_PAUSED : RA_STATE_RUNNING; }
int Stop(RaGame*) { s_calls.push_back("stop"); return RA_OK; }
int Apply(RaGame*) { s_calls.push_back("apply"); return RA_OK; }
int Reset(RaGame*) { s_calls.push_back("reset"); return RA_OK; }

const RaSetting kRows[] = {
    { "scale", "Internal resolution", "How sharp the picture is", "graphics", RA_SETTING_INT, "2", nullptr, 1, 4, 1 },
    { "filter", "Texture filter", "", "graphics", RA_SETTING_CHOICE, "Bilinear", "Off|Bilinear|Nearest", 0, 0, 1 },
    { "kinect", "Kinect", "", "controllers", RA_SETTING_BOOL, "0", nullptr, 0, 0, 0 },
    { "gamma", "Gamma", "", "graphics", RA_SETTING_FLOAT, "2.2", nullptr, 1.0, 3.0, 1 },
    { "server", "Server", "", "system", RA_SETTING_TEXT, "", nullptr, 0, 0, 0 },
};

RaFamily Fake()
{
    RaFamily f = {};
    f.struct_size = sizeof(f);
    f.abi = RA_FAMILY_ABI;
    f.id = "fake";
    f.name = "Fake console";
    f.settings = kRows;
    f.setting_count = sizeof(kRows) / sizeof(kRows[0]);
    f.probe = Probe;
    f.open = Open;
    f.start = Start;
    f.pause = Pause;
    f.state = State;
    f.apply_settings = Apply;
    f.stop = Stop;
    return f;
}

// A family whose only settings row is `row`: the check's answer
std::string RowProblem(const RaSetting& row)
{
    RaFamily f = Fake();
    f.settings = &row;
    f.setting_count = 1;
    return Family_CheckSettings(&f);
}

int s_servicesStarted = 0;
void Services(void* ctx)
{
    s_calls.push_back("services");
    s_servicesStarted += *static_cast<int*>(ctx);
}

void TestChecks()
{
    RaFamily f = Fake();
    Check(Family_Check(&f).empty(), "a complete family passes the check");
    Check(!Family_Check(nullptr).empty(), "no table is refused");

    RaFamily old = Fake();
    old.abi = RA_FAMILY_ABI + 1;
    Check(Family_Check(&old).find("version") != std::string::npos, "another interface version is refused, saying so");

    RaFamily small = Fake();
    small.struct_size = 16;
    Check(Family_Check(&small).find("too small") != std::string::npos, "a too-small table is refused");

    RaFamily noStop = Fake();
    noStop.stop = nullptr;
    Check(Family_Check(&noStop).find("lacks") != std::string::npos, "a family without stop is refused");

    RaFamily noName = Fake();
    noName.name = "";
    Check(!Family_Check(&noName).empty(), "a family without a name is refused");

    RaFamily optional = Fake();
    optional.apply_settings = nullptr;   // (reset, status, audio_pull, on_crash are NULL already)
    Check(Family_Check(&optional).empty(), "the optional functions may be missing");

    RaFamily rowsMissing = Fake();
    rowsMissing.settings = nullptr;
    Check(!Family_Check(&rowsMissing).empty(), "a row count without rows is refused");

    Check(RowProblem({ "bad key", "L", "", "graphics", RA_SETTING_BOOL, "0", nullptr, 0, 0, 0 }).find("key") != std::string::npos,
          "a key with a space is refused");
    Check(RowProblem({ "k", "L", "", "video", RA_SETTING_BOOL, "0", nullptr, 0, 0, 0 }).find("page") != std::string::npos,
          "an unknown page is refused");
    Check(RowProblem({ "k", "L", "", "audio", RA_SETTING_BOOL, "yes", nullptr, 0, 0, 0 }).find("0 or 1") != std::string::npos,
          "a yes/no default other than 0/1 is refused");
    Check(RowProblem({ "k", "L", "", "audio", RA_SETTING_INT, "9", nullptr, 1, 4, 0 }).find("between") != std::string::npos,
          "a number default out of range is refused");
    Check(RowProblem({ "k", "L", "", "audio", RA_SETTING_INT, "2.5", nullptr, 1, 4, 0 }).find("fraction") != std::string::npos,
          "a whole-number default with a fraction is refused");
    Check(RowProblem({ "k", "L", "", "audio", RA_SETTING_INT, "2", nullptr, 4, 1, 0 }).find("min") != std::string::npos,
          "min above max is refused");
    Check(RowProblem({ "k", "L", "", "audio", RA_SETTING_CHOICE, "Trilinear", "Off|Bilinear", 0, 0, 0 }).find("choices") != std::string::npos,
          "a choice default outside the choices is refused");
    Check(RowProblem({ "k", "L", "", "audio", RA_SETTING_CHOICE, "Off", "Off|Bilinear", 0, 0, 0 }).empty(),
          "the first choice as the default is fine");
    Check(RowProblem({ "k", "L", "", "audio", RA_SETTING_CHOICE, "Bilinear", "Off|Bilinear", 0, 0, 0 }).empty(),
          "the last choice as the default is fine");
    Check(RowProblem({ "k", "L", "", "audio", RA_SETTING_CHOICE, "Bi", "Off|Bilinear", 0, 0, 0 }).find("choices") != std::string::npos,
          "part of a choice is not a choice");
    Check(RowProblem({ "k", "", "", "audio", RA_SETTING_TEXT, "", nullptr, 0, 0, 0 }).find("label") != std::string::npos,
          "a row without a label is refused");
    Check(RowProblem({ "k", "L", "", "audio", (RaSettingType)42, "", nullptr, 0, 0, 0 }).find("type") != std::string::npos,
          "an unknown type is refused");

    RaSetting twice[] = { kRows[0], kRows[0] };
    RaFamily dup = Fake();
    dup.settings = twice;
    dup.setting_count = 2;
    Check(Family_CheckSettings(&dup).find("twice") != std::string::npos, "a key used twice is refused");

    // "value=Label" choices (batch 8): the default is a value, never a label
    Check(RowProblem({ "k", "L", "", "graphics", RA_SETTING_CHOICE, "b", "a=Alpha|b=Beta", 0, 0, 0 }).empty(),
          "a value of value=Label choices as the default is fine");
    Check(RowProblem({ "k", "L", "", "graphics", RA_SETTING_CHOICE, "-1", "-1=As the game asks|0=Off", 0, 0, 0 }).empty(),
          "the first value of value=Label choices as the default is fine");
    Check(RowProblem({ "k", "L", "", "graphics", RA_SETTING_CHOICE, "Beta", "a=Alpha|b=Beta", 0, 0, 0 }).find("choices") != std::string::npos,
          "a label is not a value");

    // the Xbox families' real rows (cores/*/host/*_settings.h, which the hub's pages draw) pass
    RaFamily x360 = Fake();
    x360.settings = kRaX360Settings;
    x360.setting_count = RA_X360_SETTING_COUNT;
    const std::string x360Problem = Family_CheckSettings(&x360);
    Check(x360Problem.empty(), "the Xbox 360 family's rows pass the check");
    if (!x360Problem.empty()) std::printf("  %s\n", x360Problem.c_str());
    RaFamily xbox = Fake();
    xbox.settings = kRaXboxSettings;
    xbox.setting_count = RA_XBOX_SETTING_COUNT;
    const std::string xboxProblem = Family_CheckSettings(&xbox);
    Check(xboxProblem.empty(), "the Xbox family's rows pass the check");
    if (!xboxProblem.empty()) std::printf("  %s\n", xboxProblem.c_str());
}

void TestPick()
{
    RaFamily broken = Fake();
    broken.abi = 99;
    RaFamily other = Fake();
    other.id = "other";
    other.probe = ProbeNever;
    RaFamily mine = Fake();
    const RaFamily* list[] = { &broken, &other, &mine };

    RaGameInfo game = {};
    game.struct_size = sizeof(game);
    game.game_id = "FAKE01";
    game.console = "fake";
    game.core = "";
    game.install_dir = "C:/nowhere";
    std::string why;
    Check(Family_Pick(list, 3, nullptr, &game, &why) == &mine, "the family whose probe says yes is picked");
    Check(why.find("version 99") != std::string::npos, "a skipped family is reported with its reason");

    game.console = "gc";
    Check(Family_Pick(list, 3, nullptr, &game) == nullptr, "no family: none picked");
}

// The end the player asks for from inside the game (its window closed, the Stop hotkey)
std::atomic<int> s_ends{ 0 };
std::atomic<bool> s_stopped{ false }, s_stoppedFirst{ false }, s_toldStopped{ false }, s_letGo{ false };
void TestStopThenEnd()
{
    const auto wait = [](const std::function<bool()>& done) {   // (up to a minute: a busy computer)
        for (int i = 0; i < 6000 && !done(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        return done();
    };
    const auto end = [](bool stopped) { s_stoppedFirst = s_stopped.load(); s_toldStopped = stopped; s_ends++; };
    // a family that needs a while to save, and the caller's thread to go on meanwhile
    RaFamily slow = Fake();
    slow.stop = [](RaGame*) {
        while (!s_letGo) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        s_stopped = true;
        return RA_OK;
    };
    Family_SetActive(&slow, nullptr);
    Family_StopThenEnd(end, 600'000);
    Check(s_ends == 0, "the caller goes on while the family saves, and the program doesn't end yet");
    s_letGo = true;
    Check(wait([] { return s_ends == 1; }) && s_stoppedFirst && s_toldStopped, "the program ends once the family has stopped, and is told so");
    // a family that hangs in its stop
    s_letGo = s_stopped = false;
    Family_StopThenEnd(end, 50);
    Check(wait([] { return s_ends == 2; }) && !s_stoppedFirst && !s_toldStopped, "a family that hangs doesn't keep the program open, and the program is told that it hung");
    s_letGo = true;
    Check(wait([] { return s_stopped.load(); }), "(the hanging family is let go)");
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    Check(s_ends == 2, "the end comes once");
    // a family that answers that its console isn't through (the game's thread may still be saving): it gets the rest of the time,
    // and the program is told that it wasn't through
    static std::atomic<bool> answered{ false };
    RaFamily failing = Fake();
    failing.stop = [](RaGame*) { answered = true; return RA_ERR_FAILED; };
    Family_SetActive(&failing, nullptr);
    s_toldStopped = true;
    Check(!Family_Stop() && answered.exchange(false), "a stop that failed is passed on");
    const auto asked = std::chrono::steady_clock::now();
    Family_StopThenEnd(end, 1000);
    Check(wait([] { return s_ends == 3; }) && answered && !s_toldStopped, "a family that says it isn't through is not taken for one that is");
    Check(std::chrono::steady_clock::now() - asked >= std::chrono::milliseconds(1000), "and has all of the time to come to its end");
    Family_SetActive(nullptr, nullptr);
    Check(Family_Stop(), "without a family there is nothing to wait for");
}

// A family whose start() comes back as soon as its stop() is called, and which saves after that
// (a console's library that lets its game's thread end first): the program ends when the launch is
// over, so the launch has to wait for the save
void TestStopWhileStartReturns()
{
    static std::atomic<bool> playing{ false }, over{ false }, saved{ false };
    RaFamily late = Fake();
    late.start = [](RaGame*) {
        playing = true;
        while (!over) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        return RA_OK;
    };
    late.stop = [](RaGame*) {
        over = true;
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        saved = true;
        return RA_OK;
    };
    std::thread hub([] {
        while (!playing) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        Family_Stop();
    });
    RaGameInfo game = {};
    game.struct_size = sizeof(game);
    game.game_id = "FAKE01";
    game.install_dir = "C:/games/fake";
    RaHost host = {};
    host.struct_size = sizeof(host);
    host.abi = RA_FAMILY_ABI;
    std::string error;
    Check(Family_Launch(&late, &host, &game, nullptr, nullptr, error), "the launch succeeds");
    Check(saved, "the launch isn't over before the family's stop has saved");
    hub.join();
    Family_SetActive(nullptr, nullptr);
}

void TestLaunchAndCommands()
{
    RaFamily fallback = Fake();
    fallback.id = "fallback";
    RaFamily f = Fake();
    f.reset = Reset;

    // before a game opens: the fallback takes the commands, with no game
    Family_SetFallback(&fallback);
    Family_SetActive(nullptr, nullptr);
    s_calls.clear();
    Family_Pause(true);
    Check(Family_Paused(), "the fallback is asked whether it is paused");
    Family_TogglePause();
    Check(!Family_Paused(), "toggle-pause lets it go again");
    Check(s_calls.size() == 2 && s_calls[0] == "pause(nogame) 1" && s_calls[1] == "pause(nogame) 0",
          "the commands reach the fallback before a game is open");
    Check(!Family_Reset(), "the fallback without reset: reset is refused (the hub restarts the game)");

    RaGameInfo game = {};
    game.struct_size = sizeof(game);
    game.game_id = "FAKE01";
    game.console = "fake";
    game.core = "";
    game.install_dir = "C:/games/fake";

    // open fails: the error carries the family's words, nothing is started
    s_calls.clear();
    s_openFails = true;
    int services = 1;
    std::string error;
    RaHost host = {};
    host.struct_size = sizeof(host);
    host.abi = RA_FAMILY_ABI;
    std::string refusal;
    Check(!Family_Launch(&f, &host, &game, Services, &services, error, &refusal), "a failed open fails the launch");
    Check(refusal == "no disc in C:/games/fake", "what the family said, word for word, is the refusal");
    Check(error.find("Fake console could not open the game: no disc in C:/games/fake") != std::string::npos,
          "the open error says which family and why");
    Check(s_calls.size() == 1 && s_servicesStarted == 0, "after a failed open nothing else ran");
    Check(Family_Active() == nullptr, "a failed open leaves no family playing");

    // the launch order: open, the host's services, start
    s_calls.clear();
    s_openFails = false;
    error.clear();
    Check(Family_Launch(&f, &host, &game, Services, &services, error, &refusal), "the launch succeeds");
    Check(refusal.empty(), "no refusal left from the game before");
    Check(error.empty(), "no error");
    Check(s_calls.size() == 3 && s_calls[0] == "open FAKE01 host" && s_calls[1] == "services" && s_calls[2] == "start game",
          "open, then the host's services, then start, with the opened game");
    Check(s_servicesStarted == 1, "the services ran once with their context");
    Check(Family_Active() == &f && Family_ActiveGame() == reinterpret_cast<RaGame*>(&s_game),
          "the launched family plays the game");

    // the hub's commands now reach it, with its game
    s_calls.clear();
    Family_TogglePause();
    Check(Family_Paused(), "toggle-pause holds it");
    Family_Pause(false);
    Family_ApplySettings();
    Family_SetBeforeReset([] { return false; });
    Check(!Family_Reset() && s_calls.back() != "reset", "a save that isn't through: no reset (the hub restarts the game)");
    Family_SetBeforeReset([] { return true; });
    Check(Family_Reset(), "a family with reset is reset");
    Family_SetBeforeReset(nullptr);
    Family_Stop();
    const std::vector<std::string> want = { "pause 1", "pause 0", "apply", "reset", "stop" };
    Check(s_calls == want, "pause, resume, reload-config, reset and stop reach the playing family in order");

    // a family whose start fails
    RaFamily badStart = Fake();
    badStart.start = [](RaGame*) { return RA_ERR_FAILED; };
    error.clear();
    refusal = "old";
    Check(!Family_Launch(&badStart, &host, &game, nullptr, nullptr, error, &refusal), "a failed start fails the launch");
    Check(refusal.empty(), "a failed start is a fault, not a refusal");
    Check(error.find("could not start") != std::string::npos, "the start error says so");

    // a family that opens nothing and doesn't say why: still a refusal, with a sentence
    RaFamily silent = Fake();
    silent.open = [](const RaHost*, const RaGameInfo*, char*, size_t) -> RaGame* { return nullptr; };
    Check(!Family_Launch(&silent, &host, &game, nullptr, nullptr, error, &refusal), "a silent refusal fails the launch");
    Check(refusal == "Fake console could not open the game", "it gets a sentence all the same");

    // a sentence longer than its room: cut, but never inside a letter
    RaFamily talks = Fake();
    talks.open = [](const RaHost*, const RaGameInfo*, char* e, size_t size) -> RaGame* {
        e[0] = e[1] = 'x';
        for (size_t i = 2; i < size; i++) e[i] = i % 2 ? '\xA9' : '\xC3';   // then "e" with an accent: cut after its first half
        e[size - 1] = '\0';
        return nullptr;
    };
    Check(!Family_Launch(&talks, &host, &game, nullptr, nullptr, error, &refusal), "a long refusal fails the launch");
    Check(refusal.size() > 1000 && refusal.size() % 2 == 0 && refusal.back() == '\xA9', "it ends with a whole letter");

    // a table from another version is refused before open
    RaFamily wrong = Fake();
    wrong.abi = 0;
    s_calls.clear();
    error.clear();
    Check(!Family_Launch(&wrong, &host, &game, nullptr, nullptr, error, &refusal) && s_calls.empty(),
          "a table of another version is never opened");
    Check(refusal.empty(), "a table of another version is a fault, not a refusal");
    Family_SetActive(nullptr, nullptr);
}

void TestHeader()
{
    // RA_HAS_FIELD: a struct from an older/smaller build lacks the fields past its size
    RaFrame frame = {};
    frame.struct_size = (uint32_t)offsetof(RaFrame, pitch);   // (as if built before `pitch` existed)
    Check(RA_HAS_FIELD(RaFrame, &frame, pixels), "a field inside the given size is there");
    Check(!RA_HAS_FIELD(RaFrame, &frame, pitch), "a field past the given size is not");
    frame.struct_size = sizeof(frame);
    Check(RA_HAS_FIELD(RaFrame, &frame, done_us), "the full size has the last field");
    // batch 7b's fields come after batch 7's: a family built for batch 7 lacks them (a host then
    // takes its Direct3D 12 frames as before), and they sit at the very end
    frame.struct_size = (uint32_t)(offsetof(RaFrame, generation) + sizeof(frame.generation));
    Check(RA_HAS_FIELD(RaFrame, &frame, generation) && !RA_HAS_FIELD(RaFrame, &frame, handle_type),
          "a batch 7 family's frame has no handle_type");
    frame.struct_size = sizeof(frame);
    Check(RA_HAS_FIELD(RaFrame, &frame, driver_uuid) && offsetof(RaFrame, handle_type) > offsetof(RaFrame, generation),
          "batch 7b's frame fields are at the end");
    Check(RA_HANDLE_D3D_SHARED == 1 && RA_HANDLE_OPAQUE_WIN32 == 2 && RA_HANDLE_OPAQUE_FD == 3,
          "the handle kinds keep ReXGlue's frame export numbers (rex::gpu::FrameHandleType)");
    // revision 4 (batch 12): the host-made images; AHardwareBuffer is ReXGlue's kAHardwareBuffer
    // (patch 0040), 4 stays ReXGlue's kHostMemory (never a RaFrame handle kind)
    Check(RA_HANDLE_AHARDWAREBUFFER == 5, "AHardwareBuffer targets keep ReXGlue's number (kAHardwareBuffer = 5)");
    Check(RA_FAMILY_REVISION >= 4 && RA_FRAME_TARGETS_MAX == 4, "revision 4: up to 4 host-made images (ReXGlue's kMaxImages)");
    RaHost host = {};
    host.struct_size = (uint32_t)(offsetof(RaHost, motion_depth) + sizeof(host.motion_depth));   // (a revision 2/3 host)
    Check(RA_HAS_FIELD(RaHost, &host, motion_depth) && !RA_HAS_FIELD(RaHost, &host, frame_targets),
          "a host from before revision 4 has no frame_targets (the family then makes its own images)");
    host.struct_size = sizeof(host);
    Check(RA_HAS_FIELD(RaHost, &host, frame_targets) && offsetof(RaHost, frame_targets) > offsetof(RaHost, motion_depth),
          "revision 4's frame_targets is at the end of RaHost");
    RaFrameTargets targets = {};
    targets.struct_size = sizeof(targets);
    Check(offsetof(RaFrameTargets, images) % sizeof(void*) == 0 && sizeof(targets.images) / sizeof(targets.images[0]) == RA_FRAME_TARGETS_MAX,
          "RaFrameTargets: the image pointers aligned, RA_FRAME_TARGETS_MAX of them");

    // revision 6: two screens and touch, again at the end
    host.struct_size = (uint32_t)(offsetof(RaHost, frame_targets) + sizeof(host.frame_targets));   // (a revision 4/5 host)
    Check(RA_HAS_FIELD(RaHost, &host, frame_targets) && !RA_HAS_FIELD(RaHost, &host, set_screens) &&
              !RA_HAS_FIELD(RaHost, &host, touch), "a host from before revision 6 has no screens or touch");
    host.struct_size = sizeof(host);
    Check(RA_FAMILY_REVISION >= 6 && RA_HAS_FIELD(RaHost, &host, touch) && offsetof(RaHost, set_screens) > offsetof(RaHost, frame_targets) &&
              offsetof(RaHost, present_screens) > offsetof(RaHost, set_screens) && offsetof(RaHost, touch) > offsetof(RaHost, present_screens),
          "revision 6's functions are at the end of RaHost, in their order");
    Check(RA_SCREEN_NEW == 0 && RA_SCREENS_MAX == 4, "a zeroed RaScreenFrame carries a new picture; up to 4 screens");

    // ... and may grow: lists of pointers, so one side's longer struct doesn't move the other's second entry
    struct Longer { RaTouch now; uint64_t later; } fingers[2] = {};
    RaTouch* list[2] = { &fingers[0].now, &fingers[1].now };
    int (*const older)(const RaHost*, uint32_t, RaTouch* const*, uint32_t) = [](const RaHost*, uint32_t, RaTouch* const* out, uint32_t max) {
        for (uint32_t i = 0; i < max; i++) out[i]->id = i + 1;
        return (int)max;
    };
    host.touch = older;
    Check(host.touch(&host, 1, list, 2) == 2 && fingers[0].now.id == 1 && fingers[1].now.id == 2 && !fingers[0].later,
          "touch: a family with a longer RaTouch gets its second finger where it looks for it");
    Check(sizeof(RaScreenFrame::frame) == sizeof(void*), "RaScreenFrame points to its picture, so both can grow");

    // the codes callers compare with
    Check(RA_OK == 0 && RA_ERR_UNSUPPORTED < 0 && RA_ERR_FAILED < 0 && RA_ERR_ARGS < 0, "result codes: 0 ok, below 0 not");
    Check(std::strcmp(RA_FAMILY_GET_NAME, "ra_family_get") == 0, "the DLL entry's name");
}

// Where a point of the game area is on the picture (the mouse, a finger): the picture as the compositor places it
void TestPicturePoint()
{
    float x = 9, y = 9;
    const auto at = [&](float wantX, float wantY) { return x - wantX < 1e-4f && wantX - x < 1e-4f && y - wantY < 1e-4f && wantY - y < 1e-4f; };
    // a DS's two screens (256x384) in a wide area: 1280x720 shows them 480x720 in the middle, from 400 to 880
    const float ds = 256.0f / 384.0f;
    Check(Family_PicturePoint(0.5f, 0.75f, 1280, 720, ds, x, y) && at(0.5f, 0.75f), "the middle of the lower screen");
    Check(Family_PicturePoint(400.0f / 1280, 0, 1280, 720, ds, x, y) && at(0, 0), "the picture's upper left corner");
    Check(Family_PicturePoint(880.0f / 1280, 1, 1280, 720, ds, x, y) && at(1, 1), "its lower right corner");
    Check(!Family_PicturePoint(399.0f / 1280, 0.5f, 1280, 720, ds, x, y) && !Family_PicturePoint(881.0f / 1280, 0.5f, 1280, 720, ds, x, y),
          "the black beside it is not on it");
    // a 16:9 picture in a tall area: 600x337.5, bars above and below
    Check(Family_PicturePoint(0.25f, 0.5f, 600, 800, 16.0f / 9, x, y) && at(0.25f, 0.5f), "bars above and below: the middle row");
    Check(!Family_PicturePoint(0.5f, 0.28f, 600, 800, 16.0f / 9, x, y) && Family_PicturePoint(0.5f, 0.30f, 600, 800, 16.0f / 9, x, y),
          "the picture starts at 231 of 800 lines");
    Check(!Family_PicturePoint(0.5f, 0.5f, 0, 720, ds, x, y) && !Family_PicturePoint(0.5f, 0.5f, 1280, 720, 0, x, y),
          "no area, or no picture yet: no point");
}
}  // namespace

int main()
{
    TestPicturePoint();
    TestChecks();
    TestPick();
    TestStopThenEnd();
    TestStopWhileStartReturns();
    TestLaunchAndCommands();
    TestHeader();
    s_failures += Screens_Test();
    if (s_failures)
    {
        std::printf("recomparch_family_test: %d check(s) failed\n", s_failures);
        return 1;
    }
    std::printf("recomparch_family_test: all checks passed\n");
    return 0;
}
