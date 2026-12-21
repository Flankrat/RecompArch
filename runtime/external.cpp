// SPDX-License-Identifier: GPL-3.0-or-later
// Starting the program of another core's game (external.h)
#include "external.h"
#include "config.h"
#include "game.h"
#include "log.h"
#include "input/devices.h"
#include "input/gamepad.h"
#include "input/hotkeys.h"
#include "input/mapping.h"
#include "input/xbox_mapping.h"
#include "install/releases.h"
#include "platform/embed.h"
#include "platform/platform.h"
#define RA_BRIDGE_DATA_ONLY   // (only the block's layout: this side writes it)
#include "../cores/bridge/recomparch_pad_bridge.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <vector>

namespace fs = std::filesystem;

extern bool g_audioMute;   // --mute, --hidden or RECOMP_MUTE=1 (platform/*/audio_out.cpp)

fs::path External_ProgramPath(const GameInfo& game)
{
    fs::path p = Platform_ExeDir() / fs::path(std::u8string((const char8_t*)game.program));
#ifdef _WIN32
    p += ".exe";
#endif
    return p.make_preferred();
}

bool External_ProgramBuilt(const GameInfo& game)
{
    std::error_code ec;
    if (!Game_IsExternal(&game)) return false;
    // (an Xbox or Xbox 360 game plays from its console family's library when that is there)
    return fs::is_regular_file(External_ProgramPath(game), ec) ||
           (External_FamilyWanted(game) && fs::is_regular_file(External_FamilyPath(game), ec));
}

std::vector<std::string> External_Args(const GameInfo& game, const fs::path& data, bool bridged)
{
    std::vector<std::string> a;
    auto b = [](bool v) { return v ? "true" : "false"; };
    std::u8string d = fs::absolute(data).u8string();
    std::string dataDir(d.begin(), d.end());
    if (strcmp(game.core, "core_x360") == 0)
    {
        // ReXGlue settings (its docs: reference/cvars.md); the command line outranks the
        // program's own config file, so the launcher's choice wins on every start, while
        // settings the launcher doesn't have stay as set in the game's own overlay (F4)
        const Config& c = g_config;
        a.push_back("--title.game_root=" + dataDir);
        a.push_back(std::string("--ui.fullscreen=") + b(c.fullscreen));
        a.push_back(std::string("--gpu.vsync=") + b(c.vsync));
        a.push_back("--ui.window_width=" + std::to_string(c.windowWidth));
        a.push_back("--ui.window_height=" + std::to_string(c.windowHeight));
        int scale = std::clamp(c.xboxScale, 1, 4);
        a.push_back("--gpu.resolution_scale_x=" + std::to_string(scale));
        a.push_back("--gpu.resolution_scale_y=" + std::to_string(scale));
        a.push_back(std::string("--hid.vibration=") + b(c.rumble));
        // what the game itself needs (recipe.json "program_settings", e.g. Free Riders'
        // gpu.xenos.allow_invalid_fetch_constants=true, as Xenia runs it)
        for (const char* s = game.programSettings; s && *s;)
        {
            const char* e = strchr(s, '\n');
            size_t n = e ? (size_t)(e - s) : strlen(s);
            if (n) a.push_back("--" + std::string(s, n));
            s = e ? e + 1 : s + n;
        }
        // controllers from this program's pad bridge (cores/x360/host/pad_bridge_driver.h)
        // instead of ReXGlue's own SDL3 driver, which would see the same controllers twice
        // ReXGlue 0.14+ reads pads as neutral while its window doesn't have focus unless
        // hid.background_input is on; the bridge already decides what reaches the game (this
        // program's mappings, the hub's focus rules), so the game takes what the bridge sends
        if (bridged)
        {
            a.push_back("--hid.drivers=recomparch");
            a.push_back("--hid.background_input=true");
        }
        // a muted hub (--mute, --hidden or RECOMP_MUTE=1): the program is silent through
        // RECOMP_MUTE=1, which External_Run sets and its own start-up turns into RecompArch's
        // audio meter driver (no audio device; the "audio out ... peak" lines,
        // cores/x360/host/audio_meter_driver.h). No apu.mute here: it zeroes the mix before the
        // meter reads it (every muted run would show peak 0). Never apu.driver=none either:
        // without a driver the program's APU refuses to start (error dialog).
        // saves, logs and its config next to this program's own files when those aren't next
        // to the exe (Linux AppImage: the exe's folder is read-only)
        fs::path user = Platform_UserDir(), exeDir = Platform_ExeDir();
        if (fs::weakly_canonical(user) != fs::weakly_canonical(exeDir))
        {
            std::u8string r = (user / "cores" / External_ProgramPath(game).parent_path().filename()).u8string();
            a.push_back("--app.root=" + std::string(r.begin(), r.end()));
        }
    }
    else
    {
        // core_xbox (cores/xbox/host/main.c): the game's folder; the xboxrecomp runtime has
        // no settings on its command line
        a.push_back("--game");
        a.push_back(dataDir);
        if (g_audioMute) a.push_back("--mute");   // (the same as RECOMP_MUTE=1 there)
    }
    return a;
}

namespace
{
// RECOMP_BRIDGE_TEST="<buttons hex>:<lx>:<ly>:<lt>": port 1 holds this instead of what the
// controllers do, the other ports are empty, and the rumble the game sends back is logged
// (tools: the cores' self-tests read it back). Not for players.
// RECOMP_BRIDGE_SCRIPT=<file>: port 1 follows a timeline instead, for driving a game through
// its menus in a test run: each line "<ms> <buttons hex> [<lx> <ly> <lt>]" sets port 1 from
// that many milliseconds after the bridge started until the next line ("0 0" releases all;
// blank lines and "#" comments are skipped). XInput button bits: 0x10 Start, 0x1000 A, 0x2000 B.
struct ScriptStep { long long ms; unsigned buttons; int lx, ly, lt; };
bool ScriptPad(int port, XboxPadState& s)
{
    static const char* path = getenv("RECOMP_BRIDGE_SCRIPT");
    if (!path) return false;
    static std::vector<ScriptStep> steps = [] {
        std::vector<ScriptStep> v;
        if (FILE* f = fopen(path, "r"))
        {
            char line[256];
            while (fgets(line, sizeof(line), f))
            {
                ScriptStep st{};
                if (line[0] == '#') continue;
                if (sscanf(line, "%lld %x %d %d %d", &st.ms, &st.buttons, &st.lx, &st.ly, &st.lt) >= 2) v.push_back(st);
            }
            fclose(f);
        }
        LOG_INFO("pad bridge test script {}: {} steps", path, v.size());
        return v;
    }();
    static const auto start = std::chrono::steady_clock::now();
    s = XboxPadState{};
    if (port != 0) return true;
    long long now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
    s.connected = true;
    for (const ScriptStep& st : steps)
    {
        if (st.ms > now) break;
        s.buttons = (uint16_t)st.buttons;
        s.lx = (int16_t)st.lx;
        s.ly = (int16_t)st.ly;
        s.lt = (uint8_t)st.lt;
    }
    return true;
}

bool TestPad(int port, XboxPadState& s)
{
    if (ScriptPad(port, s)) return true;
    const char* t = getenv("RECOMP_BRIDGE_TEST");
    if (!t) return false;
    s = XboxPadState{};
    if (port == 0)
    {
        unsigned buttons = 0;
        int lx = 0, ly = 0, lt = 0;
        sscanf(t, "%x:%d:%d:%d", &buttons, &lx, &ly, &lt);
        s.connected = true;
        s.buttons = (uint16_t)buttons;
        s.lx = (int16_t)lx;
        s.ly = (int16_t)ly;
        s.lt = (uint8_t)lt;
    }
    return true;
}

// The pad bridge (cores/bridge/recomparch_pad_bridge.h): starts the game's program next to this
// process and, while it runs, writes its four Xbox controllers from the controller mappings
// (input/xbox_mapping.h) about every 3 ms, passes its rumble to the controllers, and acts on the
// hotkeys and the hub's commands that apply to it. Ends this process with the program's exit
// code when it ends. Returns only when the program couldn't be started (error says why).
// embedded: the program was asked to draw inside the hub's window (RECOMP_EMBED, External_Run);
// the keyboard then counts while the hub gives the game area the keys, F11 is the hub's
// fullscreen, and a program that never makes the shared textures (an older build of it, or
// one whose Direct3D 11 failed: it then shows its own window) is given up on after a while,
// so the hub doesn't wait for its picture for ever.
bool RunBridged(const GameInfo& game, const fs::path& exe, const std::vector<std::string>& args, const fs::path& work,
                bool hubChild, bool embedded, std::string& error)
{
    std::string name;
    auto* b = (RaBridge*)Platform_SharedMemoryCreate(sizeof(RaBridge), name, error);
    if (!b) return false;
    b->magic = RA_BRIDGE_MAGIC;
    b->version = RA_BRIDGE_VERSION;
    bool test = getenv("RECOMP_BRIDGE_TEST") != nullptr;
    PlatformChild* child = Platform_StartProgram(exe, args, work, RA_BRIDGE_ENV, name, test, error);
    if (!child) return false;
    LOG_INFO("{}: reading its controllers for it (Options > Controllers > Xbox Controllers){}", game.title,
             test ? " [test pad]" : "");
    if (hubChild) Platform_ParentSend("@@hub state running");

    const ControllerKind& hk = Hotkeys_Kind();
    bool held[8] = {};
    std::set<std::string> told;   // hotkeys that don't apply here, said once each
    XboxPadState last[RA_BRIDGE_PORTS];
    uint32_t packet[RA_BRIDGE_PORTS] = {};
    uint16_t rumble[RA_BRIDGE_PORTS][2] = {};
    std::chrono::steady_clock::time_point closeAsked{};
    auto command = [&](uint32_t cmd) {
        b->command = cmd;
        std::atomic_thread_fence(std::memory_order_seq_cst);
        b->command_seq = b->command_seq + 1;
    };
    auto close = [&] {
        LOG_INFO("{}: asking it to close", game.title);
        Platform_ChildClose(child);
        if (closeAsked == std::chrono::steady_clock::time_point{}) closeAsked = std::chrono::steady_clock::now();
    };

    // inside the hub's window: F11 makes the hub's window fullscreen (the hub says which it is,
    // "fullscreen-is"), as a GameCube/Wii game's does (platform/win32/window.cpp)
    bool hubFullscreen = g_config.fullscreen, embedSeen = false;
    auto fullscreen = [&] {
        if (embedded && Embed_Active())
            Platform_ParentSend(!hubFullscreen ? "@@hub fullscreen 1" : "@@hub fullscreen 0");
        else
            command(RA_CMD_FULLSCREEN);
    };
    const auto started = std::chrono::steady_clock::now();

    PlatformEvent wake;
    Platform_TimerThreadSetup();   // (waits of a few ms that are kept, also while minimized)
    for (;;)
    {
        int code = 0;
        if (Platform_ChildDone(child, code))
        {
            Gamepad_StopRumble();
            LOG_INFO("{} ended (exit code {})", game.title, code);
            Platform_ExitProcess(code);
        }
        // inside the hub's window: the program made its shared textures (said once), or, after
        // 20 s without them, it isn't going to: the hub is told it plays in a window of its own
        if (embedded && Embed_Active())
        {
            if (Embed_Block()->generation != 0)
            {
                if (!embedSeen) LOG_INFO("{}: drawing inside the hub's window", game.title);
                embedSeen = true;
            }
            else if (std::chrono::steady_clock::now() - started > std::chrono::seconds(20))
            {
                LOG_WARN("{}: its program didn't start drawing into the hub's window (an older build of it, "
                         "or Direct3D 11 failed there); it plays in a window of its own",
                         game.title);
                Embed_Leave();
            }
        }
        // the keyboard counts while the game has it: inside the hub's window, when the hub gives
        // the game area the keys; else while the game's window is in front (this process has none)
        Devices_SetOtherProgramFocused(embedded && Embed_Active() ? Embed_Block()->focused != 0
                                                                  : Platform_ChildInFront(child));

        for (int port = 0; port < RA_BRIDGE_PORTS; port++)
        {
            XboxPadState s;
            if (!TestPad(port, s)) s = XboxMapping_Read(port);
            const XboxPadState& o = last[port];
            if (s.connected != o.connected || s.buttons != o.buttons || s.lt != o.lt || s.rt != o.rt || s.lx != o.lx ||
                s.ly != o.ly || s.rx != o.rx || s.ry != o.ry)
                packet[port]++;
            last[port] = s;
            // the seqlock write: odd while the state changes, so a reader retries
            RaBridgePad& p = b->pad[port];
            p.seq = p.seq + 1;
            std::atomic_thread_fence(std::memory_order_seq_cst);
            p.state.connected = s.connected;
            p.state.packet = packet[port];
            p.state.buttons = s.buttons;
            p.state.lt = s.lt;
            p.state.rt = s.rt;
            p.state.lx = s.lx;
            p.state.ly = s.ly;
            p.state.rx = s.rx;
            p.state.ry = s.ry;
            std::atomic_thread_fence(std::memory_order_seq_cst);
            p.seq = p.seq + 1;
            // the game's rumble, when it changed
            uint16_t lo = p.rumble_low, hi = p.rumble_high;
            if (lo != rumble[port][0] || hi != rumble[port][1])
            {
                rumble[port][0] = lo;
                rumble[port][1] = hi;
                if (test) LOG_INFO("bridge test: port {} rumble {} {}", port + 1, lo, hi);
                else XboxMapping_Rumble(port, lo, hi);
            }
        }
        b->heartbeat = b->heartbeat + 1;

        // the hotkeys that apply to these games (as hotkeys.cpp's, which needs our renderer)
        if (!test && !Gamepad_Scripted())
        {
            const Mapping m = Mapping_InUse(hk, 0);
            for (size_t i = 0; i < hk.controls.size() && i < 8; i++)
            {
                bool on = Mapping_Value(m, (int)i) > 0.5f;
                bool pressed = on && !held[i];
                held[i] = on;
                if (!pressed) continue;
                std::string key = hk.controls[i].key;
                if (key == "fullscreen") fullscreen();
                else if (key == "stop") close();
                else if (told.insert(key).second)
                    LOG_INFO("hotkey {}: not available in {} (its own program)", key, game.title);
            }
        }
        // the hub's commands (hub_link.h) that apply to these games
        if (hubChild)
            for (const std::string& cmd : Platform_ParentLines())
            {
                LOG_INFO("hub: {}", cmd);
                if (cmd == "stop") close();
                else if (cmd == "fullscreen") fullscreen();
                else if (cmd.rfind("fullscreen-is ", 0) == 0) hubFullscreen = cmd.back() == '1';
                else if (cmd == "reload-controllers") Mapping_ReloadAll();
                else if (cmd == "reload-config")
                {
                    Config n;
                    if (Config_ReadInUse(n))
                    {
                        g_config.rumble = n.rumble;
                        for (int i = 0; i < 4; i++)
                        {
                            g_config.controllerType[i] = n.controllerType[i];
                            g_config.wiimoteType[i] = n.wiimoteType[i];
                            Mapping_SetGameProfile(XboxPad_Kind(), i, n.xboxProfile[i]);
                        }
                    }
                }
            }
        // a game that doesn't close when asked is stopped after 5 s (as the hub stops ours)
        if (closeAsked != std::chrono::steady_clock::time_point{} &&
            std::chrono::steady_clock::now() - closeAsked > std::chrono::seconds(5))
        {
            LOG_INFO("{}: didn't close, stopping it", game.title);
            Platform_ChildStop(child);
            closeAsked = std::chrono::steady_clock::now() + std::chrono::hours(24);   // (once)
        }
        Platform_TimerWait(wake, 30000);   // 3 ms (100 ns units)
    }
}
}   // namespace

bool External_TestPad(int port, XboxPadState& state) { return TestPad(port, state); }

fs::path External_FamilyPath(const GameInfo& game)
{
    // <program's folder>/<program's name>/recomparch_xbox.dll (original Xbox) or
    // recomparch_x360.dll (Xbox 360): the program's name keeps one game's library apart from
    // another's (each holds its own game's code: cores/xbox/host/family.c,
    // cores/x360/host/x360_family.cpp)
    const fs::path program = External_ProgramPath(game);
    const bool x360 = game.core && strcmp(game.core, "core_x360") == 0;
    fs::path p = program.parent_path() / program.stem() / (x360 ? "recomparch_x360" : "recomparch_xbox");
#ifdef _WIN32
    p += ".dll";
#else
    p += ".so";
#endif
    return p.make_preferred();
}

bool External_FamilyWanted(const GameInfo& game)
{
    // the switch of each console: RECOMP_XBOX_FAMILY (batch 6), RECOMP_X360_FAMILY (batch 7);
    // on unless set to 0
    const char* e = nullptr;
    if (game.core && strcmp(game.core, "core_xbox") == 0) e = getenv("RECOMP_XBOX_FAMILY");
    else if (game.core && strcmp(game.core, "core_x360") == 0) e = getenv("RECOMP_X360_FAMILY");
    else return false;
    return !(e && e[0] == '0');
}

bool External_Run(const GameRelease& release, const fs::path& data, bool hubChild, std::string& error)
{
    const GameInfo& game = *release.gameInfo;
    fs::path exe = External_ProgramPath(game);
    if (const char* t = getenv("RECOMP_BRIDGE_TEST_PROGRAM")) exe = t;   // (tests: another program in its place)
    else if (!External_ProgramBuilt(game))
    {
        error = std::string(game.title) + " runs in its own program, which is not built: " + exe.string() +
                " is missing (see docs/adding-a-game.md, " + (strcmp(game.core, "core_x360") == 0 ? "cores/x360" : "cores/xbox") +
                ").";
        return false;
    }
    // the pad bridge where it exists (Windows: the Xbox programs are Windows programs);
    // RECOMP_NO_PAD_BRIDGE=1: the program reads the controllers itself, as before
#ifdef _WIN32
    bool bridged = !getenv("RECOMP_NO_PAD_BRIDGE");
#else
    bool bridged = false;
#endif
    // the program inherits the environment: a muted hub makes RECOMP_MUTE=1 certain for it too
    // (a program started by the hub with --mute has no such variable otherwise)
    if (g_audioMute)
    {
#ifdef _WIN32
        _putenv_s("RECOMP_MUTE", "1");
#else
        setenv("RECOMP_MUTE", "1", 1);
#endif
    }
    // the original Xbox program shows its picture only in xboxrecomp's framebuffer window
    // (src/video/fb_present.c), which opens only with RECOMP_FB_WINDOW set: without it the game
    // ran with no window at all (it played, but nothing of it could be seen, and Stop could only
    // end it by force: "asking it to close" goes to its windows, and it had none)
    if (strcmp(game.core, "core_xbox") == 0 && !getenv("RECOMP_FB_WINDOW"))
    {
#ifdef _WIN32
        _putenv_s("RECOMP_FB_WINDOW", "1");
#else
        setenv("RECOMP_FB_WINDOW", "1", 1);
#endif
    }
    // Display > Render to the main window: the hub started this process with --embed and shows
    // "Starting the game..." in its game area until a frame comes through the shared textures
    // (platform/embed.h).
    // - An original Xbox game draws there itself: its program gets the block's name
    //   (RECOMP_EMBED, cores/bridge/recomparch_embed.h), makes the shared textures and puts each
    //   frame of its software renderer into them, with its own window hidden
    //   (cores/xbox/host/embed_present.c). RunBridged watches that it does.
    // - An Xbox 360 game can't yet (its renderer presents to a window of its own; the design's
    //   batch 3), and neither can a program without the bridge (this process is replaced by it
    //   below and can't speak for it to the hub): the hub is told now (Embed_Leave: "@@hub embed
    //   0"); it lets go of its side and says the game plays in its own window, instead of
    //   waiting for a picture that never comes.
    bool embedded = false;
    if (Embed_Active())
    {
        if (strcmp(game.core, "core_xbox") == 0 && bridged)
        {
            embedded = true;
#ifdef _WIN32
            _putenv_s("RECOMP_EMBED", Embed_Name().c_str());
#endif
        }
        else
        {
            LOG_INFO("{}: its program draws in a window of its own, not inside the hub's", game.title);
            Embed_Leave();
        }
    }
    std::vector<std::string> args = External_Args(game, data, bridged);
    std::string line;
    for (auto& s : args) line += " " + s;
    LOG_INFO("starting {} ({} {}):{}", exe.string(), game.title, release.name, line);
    fs::path work = strcmp(game.core, "core_xbox") == 0 ? data : exe.parent_path();
    if (bridged)
    {
        if (RunBridged(game, exe, args, work, hubChild, embedded, error)) return true;   // (never: it ends the process)
        LOG_WARN("{}: no pad bridge ({}); the game reads its controllers itself", game.title, error);
        args = External_Args(game, data, false);
    }
    // (replaced by the program: it draws in its own window, see above)
    if (embedded)
    {
#ifdef _WIN32
        _putenv_s("RECOMP_EMBED", "");
#endif
        LOG_INFO("{}: its program draws in a window of its own, not inside the hub's", game.title);
        Embed_Leave();
    }
    return Platform_ExecProgram(exe, args, work, error);
}
