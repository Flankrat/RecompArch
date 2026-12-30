// SPDX-License-Identifier: GPL-3.0-or-later
// The launcher: the window that opens on every start, before any game is running. It covers:
// - for a single game: whether its data is present and undamaged, installing or repairing it from an
//   image file, a complete hash check, the settings, and the Play button
// - in the hub build: a library of games, each with its own Properties view
// - Device: the D3D11 device and the window belong to this file only, and are released before a game's window is created
#include "achievements_ui.h"
#include "settings_ui.h"
#include "app_info.h"
#include "game.h"
#include "ui_image.h"
#ifndef RECOMP_UI_SDL
#include "ui_shot.h"
#endif
#include "ui_console.h"
#include "../config.h"
#include "../consoles.h"
#include "../credits.h"
#include "found_games.h"
#include "../external.h"
#include "../gecko/gecko.h"
#include "../install/folder_games.h"
#include "../install/install.h"
#include "../install/local_games.h"
#include "../install/verify.h"
#include "../install/key_setup.h"
#include "../install/player_bios.h"
#include "../disc/disc_image.h"
#include "../ps1/ps1_boot.h"
#include "../install/wii_key.h"
#include "../install/xex_plain.h"
#include "../log.h"
#include "../platform/library_check.h"
#include "../platform/platform.h"
#include "../platform/ui.h"
#include "../region.h"
#include "../cpu/build_queue.h"
#include "../cpu/game_build.h"
#include "../cpu/game_dll.h"
#include "../cpu/rom_build.h"
#include "../game_folder.h"
#include "../report_send.h"
#include "../save_import.h"
#include "../save_export.h"
#include "../gx/graphics_mods.h"
#include "mods_ui.h"
#include "game_list.h"
#include "library.h"
#include "../kernel/crash.h"
#include "controllers_ui.h"
#include "figures_ui.h"
#include "hub_game.h"
#include "camera_ui.h"
#include "embed_view.h"
#include "updater.h"
#include "../version.h"
#include "../steam_shortcuts.h"
#include "covers.h"
#include "../input/mapping.h"
#include "../input/wiimote_real.h"
#include "../input/xbox_mapping.h"

#include <imgui.h>
#include <imgui_internal.h>   // (ImGui::GetFocusID: where the keyboard's cursor is)
#include <atomic>
#include <cfloat>
#include "ui_gfx.h"
#ifdef RECOMP_UI_SDL   // (macOS: no Direct3D, ui_gfx.h; these two only as names for a pointer)
using HWND = void*;
using HANDLE = void*;
#else
#include <imgui_impl_dx11.h>
#include <d3d11.h>
#include <dxgi.h>
#ifdef _WIN32
#include <dxgi1_3.h>   // (IDXGISwapChain2: the frame latency wait)
#include <dxgi1_5.h>   // (IDXGIFactory5: whether presenting without VSync may tear)
#endif
// the swap chains of ImGui's windows of their own: its DX11 backend defines this but leaves
// it out of the header for now (its comment asks for the declaration to be copied)
void ImGui_ImplDX11_SetSwapChainDescs(const DXGI_SWAP_CHAIN_DESC* desc_templates, int desc_templates_count);
#endif
#include <algorithm>
#include <map>
#include <memory>
#include <set>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <format>
#include <thread>
#include <utility>

// What the hub says about the time a GameCube or Wii game's build takes: Melee takes under a minute on a fast PC,
// Call of Duty 2: Big Red One 40 minutes and more.
#define HOW_LONG "most games take a few minutes, the largest can take an hour"

namespace fs = std::filesystem;

bool InstallUI_RunEx(const fs::path& dest, const std::string& discCandidate, const std::string& damage, fs::path& installedTo,
                     bool newInstall, fs::path* needsKey, const fs::path& useImage, PlayerKey* whichKey = nullptr);

namespace
{
// Whether this program has a console whose games may need the player's key file: the key prompt, the first start's
// key-files step and Settings > Program > "Key files..." are drawn only then. A new console with a key says so in its row
// (consoles.cpp, or its own library's: needsKey, key), and every key screen picks it up.
bool KeyConsoles()
{
    if (AppInfo::kHasWii || AppInfo::kHasXbox360) return true;
    for (size_t i = 0; i < Consoles_Count(); i++)
        if (Consoles_At(i).needsKey) return true;
    return false;
}

// Test aid for UI screenshots (only with RECOMP_UI_SHOT): presses the keys listed in
// RECOMP_UI_SHOT_KEYS, comma-separated, starting RECOMP_UI_SHOT_KEYS_DELAY seconds (default 1)
// after the first frame. "Click@x:y" is a left click at that spot, "Type@words" types them; anything else is the name
// ImGui gives a key (ImGui::GetKeyName: "Enter", "GamepadR1", ...). Each is held 50 ms, the
// next one follows 150 ms after the release. Called once per frame, after the backends'
// NewFrame.
void PressShotKeys()
{
    if (!getenv("RECOMP_UI_SHOT")) return;
    struct Press
    {
        ImGuiKey key = ImGuiKey_None;
        bool click = false;
        float x = 0, y = 0;
        std::string text = {};
    };
    static std::vector<Press> presses;
    static size_t next = 0;
    static bool held = false;
    static uint64_t due = 0;
    static bool parsed = false;
    if (!parsed)
    {
        parsed = true;
        const char* delay = getenv("RECOMP_UI_SHOT_KEYS_DELAY");
        due = Platform_TickMs() + (uint64_t)((delay ? atof(delay) : 1.0) * 1000);
        std::string list = getenv("RECOMP_UI_SHOT_KEYS") ? getenv("RECOMP_UI_SHOT_KEYS") : "";
        for (size_t at = 0; at < list.size();)
        {
            size_t end = list.find(',', at);
            if (end == std::string::npos) end = list.size();
            std::string item = list.substr(at, end - at);
            at = end + 1;
            Press p;
            if (item.rfind("Click@", 0) == 0)
            {
                p.click = true;
                sscanf(item.c_str() + 6, "%f:%f", &p.x, &p.y);
            }
            else if (item.rfind("Type@", 0) == 0) p.text = item.substr(5);
            else
                for (int k = ImGuiKey_NamedKey_BEGIN; k < ImGuiKey_NamedKey_END; k++)
                    if (item == ImGui::GetKeyName((ImGuiKey)k)) p.key = (ImGuiKey)k;
            if (p.click || !p.text.empty() || p.key != ImGuiKey_None) presses.push_back(p);
            else LOG_WARN("ui shot: no key is called \"{}\"", item);
        }
    }
    if (next >= presses.size() || Platform_TickMs() < due) return;
    ImGuiIO& io = ImGui::GetIO();
    io.BackendFlags |= ImGuiBackendFlags_HasGamepad;   // (so gamepad keys drive the navigation)
    const Press& p = presses[next];
    if (p.click) io.AddMousePosEvent(p.x, p.y);
    if (!held)
    {
        // press it, and let go 50 ms later
        if (p.click) io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        else if (!p.text.empty()) io.AddInputCharactersUTF8(p.text.c_str());
        else io.AddKeyEvent(p.key, true);
        held = true;
        due = Platform_TickMs() + 50;
    }
    else
    {
        // let go, and the next one 150 ms later
        if (p.click) io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        else if (p.text.empty()) io.AddKeyEvent(p.key, false);
        held = false;
        next++;
        due = Platform_TickMs() + 150;
    }
}

#ifdef RECOMP_UI_SDL
UiDevice* s_graphicsDevice = nullptr;   // the launcher's own renderer (ui_gfx.h)
#else
// the launcher's own Direct3D 11 device, its immediate context and the window's swap chain
ID3D11Device* s_graphicsDevice = nullptr;
ID3D11DeviceContext* s_deviceContext = nullptr;
IDXGISwapChain* s_windowSwapChain = nullptr;
// Windows: signalled when the swap chain can take another frame (a frame latency waitable swap
// chain, as Dolphin's D3D11 one): the hub waits on it with a limit before drawing, instead of
// Present blocking with nobody answering the window (below)
HANDLE s_frameWait = nullptr;
UINT s_swapFlags = 0;
// presenting without VSync may tear (DXGI_PRESENT_ALLOW_TEARING): a game drawn in this window
// with VSync off is shown at once (ui/embed_view.h), as its own swap chain did
bool s_tearing = false;
ID3D11RenderTargetView* s_backBufferRTV = nullptr;   // the back buffer, as a render target
#endif
bool s_quit = false;                       // leave the launcher's loop
bool s_quitAtStart = false;   // (test aid: RECOMP_UI_UPDATE=install, after the update)

// Waits up to ms for the handle (or just the time, with none), and on Windows also wakes for
// the window's messages: Windows calls a window "Not responding" when its thread stays in
// waits that ignore its message queue while no input comes (tabbed away from it, nothing
// arrives for 5 s), even if the thread looks at the queue between them. A wait that watches
// the queue (MsgWaitForMultipleObjectsEx, QS_ALLINPUT) is the thread "waiting for input",
// which Windows never counts as hung. True: the handle was signalled.
bool UiWait(HANDLE handle, uint32_t ms)
{
#ifdef _WIN32
    DWORD r = MsgWaitForMultipleObjectsEx(handle ? 1 : 0, handle ? &handle : nullptr, ms, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
    return handle && r == WAIT_OBJECT_0;
#else
    (void)handle;
    Platform_SleepMs(ms);
    return false;
#endif
}

#ifndef RECOMP_UI_SDL
// The render target view of the swap chain's back buffer (again after each resize)
void MakeTargetView()
{
    ID3D11Texture2D* back = nullptr;
    if (FAILED(s_windowSwapChain->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&back)) || !back) return;
    s_graphicsDevice->CreateRenderTargetView(back, nullptr, &s_backBufferRTV);
    back->Release();   // (the view holds on to it)
}
#endif

// Everything the launcher shows and remembers between frames
struct State
{
    fs::path gameDir;               // where new installs go
    std::vector<fs::path> installs; // every installed game (Release_FindInstalls)
    std::vector<std::string> installIds;   // their release IDs (Rescan; read once, not every frame)
    std::vector<GameListEntry> list;       // what the hub's game list shows of them (game_list.h)
    std::vector<LibraryImage> images;      // the disc images in the game folders (library.h)
    fs::path chosenImage;                  // a game not installed chosen in the list: its image
    bool foldersOpen = false;              // the "Game folders" window is to be opened
    bool welcomeOpen = false;              // the hub's first start: the welcome window is to be opened
    // the key files window (KEYS-UI.md): on the first start before the welcome window, or from
    // Settings > Program > "Key files..."
    bool keyFilesOpen = false;             // ... is to be opened
    bool keyFilesFirst = false;            // ... as the first start's step 1 (Skip/Next, then the welcome window)
    bool updateOpen = false;               // the update window is to be opened (Help > Check for updates)
    bool updateManual = false;             // ... because the player asked (it then also says "up to date")
    std::string updateError;               // RecompArch-Updater couldn't be started
    bool propsOpen = false;                // the chosen game's Properties window is open (the hub)
    bool reportsOpen = false;              // the Reports window is open (the hub: Help > Reports)
    bool creditsOpen = false;              // Help > Credits is open
    // Tools > Build all games (cpu/build_queue.h): the games that need building, found on a
    // worker thread, each with a checkbox until the queue starts
    bool buildAllOpen = false;
    bool achievementsOpen = false;   // Tools > RetroAchievements (achievements_ui.h)
    bool skylandersOpen = false;     // Tools > Skylanders Portal (figures_ui.h)
    bool infinityOpen = false;       // Tools > Infinity Base (figures_ui.h)
    std::thread buildAllFind;
    std::atomic<bool> buildAllFinding{ false };
    std::vector<BuildQueueItem> buildAllFound;
    std::vector<char> buildAllPick;
    std::vector<std::string> buildAllConsoles;   // each found game's console (as in the list)
    std::string buildAllConsole;           // only this console's games are shown and built ("": all)
    // the games found in a folder just added (DrawFoundGames, found_games.h)
    std::vector<fs::path> foundFolders;    // the added folders ("Games found" is open while there are any)
    std::vector<FoundGame> found;
    bool foundReady = false;               // the scan that reads them has finished
    bool foundCursor = false;              // the keyboard's cursor goes to its first row
    bool buildAllAuto = false;   // opened by itself after an update: closes again if no game needs building
    // after an update, the games built by the older version are first checked for whether
    // their code changed at all (GameBuildMode::Check): checking now, and done for this window
    bool buildAllChecking = false, buildAllChecked = false;
    std::map<std::string, int> buildAllChangedFiles;   // their checks: release ID -> code files that changed
    int buildAllPart = 0;                  // what its window showed last: 0 the games to pick, 1 the queue, 2 its result
    std::string buildAllError;
    // Options > Settings, one window: open on a general page (the global settings), or on a console's
    bool configOpen = false;
    SettingsPage settingsPage = SettingsPage::Window;   // ... on this one
    bool consolesOpen = false;             // (its settings) ...
    bool settingsCursor = false;          // the keyboard's and controller's cursor goes to the page shown, in the list
    unsigned settingsLeft = 0;             // the setting Left was pressed on in the last frame
    int settingsRow = -1;                  // the list's row that cursor was on in the last frame (0: the search above it; -1: neither)
    char settingsSearch[64] = {};          // the words typed there ("": the page is shown)
    std::string consolePage;               // ... at this console (its id; "": the first)
    bool controllersOpen = false;          // Options > Controllers is open
    GameListView view = GameListView::List;
    char filter[64] = {};                  // the list's search box
    std::string console;                   // only this console's games are listed (the list beside them); "": all
    bool toConsoles = false;               // the cursor goes to that list (Left from the games)
    ImGuiID leftFrom = 0;                  // the game Left was pressed on in the last frame
    int showTab = -1;                      // a tab of the chosen game to open next frame (0 Play, 1 Settings, 2 Mods)
    fs::path data;                  // the chosen one (gameDir itself while nothing is installed)
    DataStatus status = DataStatus::Missing;   // what the quick check found there
    std::string problem;            // what is wrong with it, when something is
    std::string release;            // the installed release, e.g. "USA (RENE8P)"
    std::string unplayableReason;       // why that release can't be played (yet), if so
    std::map<fs::path, std::string> refused;   // games that didn't start when played, and why (HubGame_Refused)
    bool promptInstall = false;   // true when nothing usable is installed: the disc image picker opens once the window shows
    // a console key the player has to supply, asked for when a game needs it (DrawKeyPrompt)
    PlayerKey keyWhich = PlayerKey::Wii;   // which one
    fs::path keyImage;              // the disc image waiting for the key (none: an installed game)
    bool keyNewInstall = false;     // ... and how it was being installed (RunInstall)
    bool keyThenPlay = false;       // an installed game: play it once the key is there
    bool keyNoGame = false;         // given from the console's page, for no game in particular
    bool keyOpen = false;           // the prompt is to be opened
    // the key as typed (its own memory, not this struct's: a crash report's minidump holds the stacks)
    std::vector<char> keyText = std::vector<char>(96);
    std::string keyMsg;             // why the last key given wasn't taken
    // Play on a PlayStation disc without a BIOS file (DrawBiosPrompt)
    bool biosOpen = false;          // the question is to be opened
    bool biosAsked = false;         // it was answered: the Play that follows doesn't ask again
    bool biosNoMore = false;        // its tick
    std::string biosMsg;            // why the last file wasn't taken
    bool biosCard = false;          // it is the TurboGrafx-16's System Card that is asked for, for a CD game: none starts without
    std::string biosTest;           // the scripted hub's answer ("skip", "never" or a file)
    // Tools > Save Manager (DrawSaveManager, save_import.h): whether it's open, the installed
    // games with how many saves each has, Dolphin's saves of them (GameCube, Wii), and what
    // the last import did. Looked up as it opens and after each import.
    bool saveMgrOpen = false;
    std::vector<SaveImportGame> saveMgrGames;
    std::vector<int> saveMgrCounts;
    std::vector<std::pair<size_t, fs::path>> saveMgrDolphin[2];
    std::string saveMgrResult;
    // the full file check (StartVerify): its thread, how far it is, whether it runs, what it found
    std::thread fullCheckThread;
    VerifyProgress verifyProgress;
    std::atomic_bool verifying = false;
    std::string fileCheckOutcome;
    // the check's answer for status/problem, which only the UI thread changes: the thread
    // fills these, then clears verifying; DrawHome takes them over (two threads writing one
    // std::string at once can corrupt the heap)
    bool verifyApply = false;
    DataStatus verifyStatus = DataStatus::Ok;
    std::string verifyProblem;
    // the program holds no game code: it builds the game's code from the installed disc
    // (runtime/cpu/game_build.cpp) when it is missing, outdated or lacks this release
    bool canBuild = false;
    bool interpreted = false;       // a small console's game that plays without a build (cpu/rom_build.h RomBuild_Wanted)
    bool outdated = false;          // it plays, but was made from older scripts (GameDll_Outdated)
    bool damaged = false;           // an Xbox / Xbox 360 or a small console's game: its library is there, but not whole
    bool moduleDump = false;        // it plays, but ran code it loads while running in the interpreter
    GameBuildState build;
    std::string buildResult;        // why the last build failed
    std::string setupResult;        // how the last mod release setup (Project+) went
    bool setupOk = false;
    // what the last build kept for quick rebuilds (a published program's folder only)
    const GameInfo* cacheGame = nullptr;
    uint64_t cacheBytes = 0;
    // a report the player may send (report_send.h): the newest crash report not sent or
    // declined yet, or one "Report this game" just made
    bool reportsRead = false;
    std::vector<PendingReport> reports;
    char reportNote[1024] = {};
    std::thread sendThread;
    std::atomic<bool> sending{ false };
    bool sentOk = false;
    std::string sendResult;   // (the UI thread's only)
    // the send thread's answer: it fills these, then clears sending; DrawReports takes them
    // over and removes the report it sent by its folder (another may have been put first
    // meanwhile: a game that just stopped, OfferGameReport)
    bool sendDone = false;
    // when a sent report's "Report sent" leaves the status bar (PollReportSend)
    std::chrono::steady_clock::time_point sentNoticeUntil{};
    std::string sentId;   // that report's short ID, for the player to name it by (report_send.h)
    std::string sendOutcome;
    fs::path sentDir;               // the report folder the send thread sends
};

// Looks at the chosen install again: whether it is there and intact, which release it is and
// whether this program can play it
void Check(State& st)
{
    st.status = Install_QuickCheck(st.data, st.problem);
    st.release.clear();
    st.unplayableReason.clear();
    st.canBuild = false;
    st.interpreted = false;
    st.outdated = false;
    st.damaged = false;
    st.moduleDump = false;
    st.cacheGame = nullptr;
    st.cacheBytes = 0;
    if (st.status == DataStatus::Ok)
    {
        const std::string id = Release_InstalledId(st.data);
        const GameRelease* r = Release_Find(id);
        if (r) st.release = std::string(r->name) + " (" + id + ")";
        // the hub: the settings tab shows and changes this game's own settings
        if (r && r->gameInfo) GameFolder_UseSettings(*r->gameInfo);
        if (r && Game_IsExternal(r->gameInfo))
        {
            // another core's game: its code is its console family's library (external.h), built
            // from the player's disc by the build kit next to this program (Build, as a
            // GameCube/Wii game's code: tools/build_game_code.py hands it to
            // tools/build_xbox_code.py; batch 10) or by a developer's build of its core; no mods here
            Game_SetCurrent(r->gameInfo);
            if (!External_Built(*r->gameInfo))
            {
                st.unplayableReason = "Its game library is not built yet: " + External_BuiltPath(*r->gameInfo).string() + " is missing.";
                st.canBuild = !External_DevProgram(*r->gameInfo);
            }
            // there, but not whole: said here, with the button that helps. (The hub never loads
            // these games' libraries, so only the game itself would find out.)
            else if (!External_DevProgram(*r->gameInfo))
                if (const std::string problem = LibraryFile_Problem(External_BuiltPath(*r->gameInfo)); !problem.empty())
                {
                    st.unplayableReason = "Its game library is damaged: " + problem + " (" + External_BuiltPath(*r->gameInfo).string() + ").";
                    st.canBuild = st.damaged = true;
                }
            // built with another build kit than this program's (an update changed the cores)
            st.outdated = st.unplayableReason.empty() && External_Outdated(*r->gameInfo);
        }
        else if (r && RomConsole_Of(r->gameInfo))
        {
            // a small console's game: its family loads the code itself when it plays (cpu/rom_build.h)
            Game_SetCurrent(r->gameInfo);
            const RomBuildState built = RomBuild_State(*r->gameInfo);
            if (built == RomBuildState::NotBuilt) st.unplayableReason = "Its code is not built yet.";
            st.damaged = built == RomBuildState::Damaged;
            if (st.damaged) st.unplayableReason = "Its code is damaged: " + LibraryFile_Problem(GameDll_Path(*r->gameInfo)) + ".";
            st.canBuild = built == RomBuildState::NotBuilt || st.damaged;
            st.interpreted = !RomBuild_Wanted(*r->gameInfo);     // (then its code is neither NotBuilt nor Damaged: RomBuild_State)
            st.outdated = built == RomBuildState::Outdated;
            st.moduleDump = built == RomBuildState::MoreCode;
        }
        else
        {
            // load its code (why not, into the release error) and point the settings and mods at it
            Region_Select(id, st.unplayableReason);
            SettingsUI_SetRelease(id, st.data.string());
            // a known release this program can't play yet: building the game's code fixes it
            st.canBuild = r && !st.unplayableReason.empty();
            // it plays, but this program was made from newer scripts, recipes or headers
            // (an experimental game: its recipe was made by an older SDK search, which a build
            // remakes, GameBuild_RecipeOutdated)
            st.outdated = r && st.unplayableReason.empty() &&
                          (GameDll_Outdated(*r->gameInfo) || GameBuild_RecipeOutdated(*r->gameInfo));
            // it played code it loads while running that isn't built in yet: the program kept
            // what a build needs (cpu.cpp SaveModuleDump); building again includes it
            std::error_code ec;
            st.moduleDump = r && st.unplayableReason.empty() &&
                            fs::exists(Platform_UserDir() / "module_dump" / id / "pending.txt", ec);
            st.cacheGame = r ? r->gameInfo : nullptr;
            st.cacheBytes = r ? GameBuild_CacheSize(*r->gameInfo) : 0;
        }
    }
    // the game list's line for it: what loading it found (built for another program
    // version, damaged files, ...), which the list itself doesn't check for every game
    for (GameListEntry& e : st.list)
        if (e.data == st.data)
        {
            if (st.status == DataStatus::Corrupt) { e.status = "Damaged"; e.ready = false; }
            else if (st.status == DataStatus::OtherVersion) { e.status = "Unsupported version"; e.ready = false; }
            else if (st.canBuild) { e.status = st.damaged || (e.ready && !UiRom()) || e.status == "Rebuild needed" ? "Rebuild needed" : "Not built yet"; e.ready = false; }
            else if (!st.unplayableReason.empty()) { e.status = "Can't play"; e.ready = false; }
            else if (st.outdated) e.status = "Update available";
            else if (st.status == DataStatus::Ok && Release_Find(Release_InstalledId(st.data)) &&
                     !Game_IsExternal(Release_Find(Release_InstalledId(st.data))->gameInfo))
            {
                // none of those (any more): the list's usual line again (game_list.cpp). Before,
                // a game rebuilt after "Update available" or "Rebuild needed" kept that line
                // (and stayed marked not ready) until the list was scanned again.
                e.ready = true;
                e.status = "Ready";
            }
        }
    LOG_INFO("launcher: game data at {} is {}", st.data.string(),
             st.status == DataStatus::Ok             ? std::string("fine")
             : st.status == DataStatus::Missing      ? std::string("not there (nothing installed)")
             : st.status == DataStatus::OtherVersion ? "an unsupported version: " + st.problem
                                                     : "damaged: " + st.problem);
}

// Re-reads the installed games; keeps the chosen one if it is still there.
void Rescan(State& st)
{
    st.installs = GameFolder_FindInstalls(st.gameDir);
    st.refused.clear();   // (installed, built or looked at again: Play tells)
    st.installIds.clear();
    for (const fs::path& p : st.installs) st.installIds.push_back(Release_InstalledId(p));
    st.list = GameList_Build(st.installs, st.images);
    GameList_AddMadeUp(st.list);
    if (std::find(st.installs.begin(), st.installs.end(), st.data) == st.installs.end())
        st.data = st.installs.empty() ? st.gameDir : st.installs[0];
    Check(st);
}

// Installs a game from a disc image (newInstall) or replaces the chosen one, then shows it.
void RunInstall(State& st, const std::string& isoPath, bool newInstall, const fs::path& useImage = {})
{
    fs::path installed, needsKey;
    PlayerKey which = PlayerKey::Wii;
    if (InstallUI_RunEx(newInstall ? st.gameDir : st.data, isoPath, st.status == DataStatus::Corrupt ? st.problem : "",
                        installed, newInstall, &needsKey, useImage, &which))
    {
        st.data = installed;
        st.chosenImage.clear();   // (a game folder's image: it is installed now)
    }
    else if (!needsKey.empty())
    {
        // a disc that needs a console key not given yet: asked for (DrawKeyPrompt), then installed
        st.keyNoGame = false;
        st.keyWhich = which;
        st.keyImage = needsKey;
        st.keyNewInstall = newInstall;
        st.keyOpen = true;
        st.keyMsg.clear();
    }
    Rescan(st);
}

bool Building(const State& st);
static std::string PathUtf8(const fs::path& p);
// FolderGame_Find on a thread of its own, so that the window goes on answering, and the player can stop it: a folder can have thousands of
// images in it, or lie on a drive that doesn't answer. Stopped, it is left to itself; it ends once the drive answers, and nobody asks any more.
// Closing the hub stops it too: false then, and nothing is installed.
bool FindGiven(const std::vector<fs::path>& given, fs::path& game, std::string& why)
{
    struct Search
    {
        FolderSearch watch;
        std::atomic<bool> done{ false };
        bool found = false;
        fs::path game;
        std::string why;
    };
    const auto s = std::make_shared<Search>();
    std::thread([s, given] {
        s->found = FolderGame_Find(given, s->game, s->why, &s->watch);
        s->done = true;
    }).detach();
    std::unique_ptr<ProgressDialog> dialog;   // (only when it takes a moment)
    for (const uint64_t from = Platform_TickMs(); !s->done;)
    {
        UiWindow_KeepResponding();
        Platform_SleepMs(10);
        if (!dialog && Platform_TickMs() - from > 500) dialog = std::make_unique<ProgressDialog>(AppInfo::kTitle, "Looking for the game in this folder...", PathUtf8(given.front()));
        const bool stopped = dialog && dialog->Update(std::min(s->watch.looked.load(), kFolderGameMostLooked), kFolderGameMostLooked);
        const bool closed = UiWindow_CloseAsked();
        if (stopped || closed)
        {
            s->watch.cancel = true;
            LOG_INFO("hub: the search for a game in {} was stopped{}", PathUtf8(given.front()), closed ? " (the hub closes)" : "");
            // (the program ends now: the search gets a moment to end first, unless a drive holds it up)
            for (int i = 0; closed && !s->done && i < 100; i++) Platform_SleepMs(10);
            return false;
        }
    }
    if (UiWindow_CloseAsked()) return false;   // (in the last moment)
    game = s->game, why = s->why;
    return s->found;
}
// Installs the game in what the player picked or dropped: a file, or a folder with its files (folder_games.h)
// (box: off for the hub test's drop step, which reads the log instead)
void InstallGiven(State& st, const std::string& isoPath, const std::vector<fs::path>& given, bool box = true)
{
    fs::path game;
    std::string why;
    if (given.empty()) return;
    if (st.verifying || Building(st))
        why = "RecompArch is building or checking a game right now. Install this one when that is done.";
    else if (FindGiven(given, game, why))
    {
        LOG_INFO("hub: installing from what was given: {}", PathUtf8(game));
        return RunInstall(st, isoPath, true, game);
    }
    if (why.empty()) return;   // (the player stopped it)
    LOG_WARN("hub: nothing to install in {}: {}", PathUtf8(given.front()), why);
    if (box) Platform_MessageBox(AppInfo::kTitle, PathUtf8(given.front().has_filename() ? given.front().filename() : given.front()) + "\n\n" + why, MsgButtons::Ok, MsgIcon::Info);
}
void PickGameFolder(State& st, const std::string& isoPath)
{
    fs::path folder;
    if (Dialog_PickFolder(folder, "Pick the game's folder")) InstallGiven(st, isoPath, { folder });
}

// Starts the Game menu's "Verify game files": hashes every installed file on a background thread.
// That thread writes the verify* fields and sets verifying to false as its very last step;
// the UI thread reads the fields only after it has seen that.
void StartVerify(State& st)
{
    if (st.verifying) return;
    if (st.fullCheckThread.joinable()) st.fullCheckThread.join();   // (the last check's, finished)
    st.verifyProgress.cancel = false;
    st.verifyProgress.done = 0;
    st.verifyProgress.total = 0;
    st.verifying = true;
    st.fileCheckOutcome.clear();
    const fs::path data = st.data;
    st.fullCheckThread = std::thread([&st, data] {
        std::string problem;
        DataStatus found = Install_FullCheck(data, st.verifyProgress, problem);
        // a cancelled check only says so, whatever it found before it stopped: the status, the
        // problem and verifyApply stay as they were
        if (st.verifyProgress.cancel)
            st.fileCheckOutcome = "The check was cancelled.";
        else if (found == DataStatus::Ok)
            st.fileCheckOutcome = "Every file is intact.";
        else
        {
            st.fileCheckOutcome = found == DataStatus::OtherVersion ? "Different disc revision: " + problem
                                                                : "Damaged files: " + problem;
            // the status and problem shown are the UI thread's: it takes these over (DrawHome)
            st.verifyStatus = found;
            st.verifyProblem = problem;
            st.verifyApply = true;
        }
        st.verifying = false;
    });
}

// Remembers the chosen install for the next start (the launcher still offers the others):
// when it is played, and before the launcher starts again after building its code, so it
// comes back on the same release (Project+ just built, not the USA disc)
void RememberChosen(const fs::path& data)
{
    std::string dataDir = data.string();
    if (GameFolder_PerGame())
        GameFolder_RememberLast(dataDir);   // the hub's own config.ini (not the game's)
    else if (g_config.dataDir != dataDir)
    {
        g_config.dataDir = dataDir;
        Config_Save();
    }
}

// the game's code is being built (nothing else may change the install meanwhile)
bool Building(const State& st) { return st.build.running; }
// Building the game shown in the details (its own Build button), not Build all games, which
// builds the games one after another in the background: only then must the details stay on
// that game (picking another, or writing a report, waits). Build all ran with every game but
// the first one picked locked out of the details, and "Report a problem" greyed out.
bool BuildingShown(const State& st) { return Building(st) && !BuildQueue_Active(); }

// A report the hub just wrote (a failed build, a version's details): first in the Reports
// section, with Send, and the hub's Reports window opens on it (one click to send). openWindow
// false: the window that shows what went wrong offers it itself (DrawBuildAll)
void OfferReport(State& st, const fs::path& dir, bool openWindow = true)
{
    if (dir.empty()) return;
    if (!st.reportsRead) st.reports = ReportSend_Pending();   // (it is among them already)
    else st.reports.insert(st.reports.begin(), ReportSend_Read(dir));
    st.reportsRead = true;
    st.sendResult.clear();
    if (openWindow) st.reportsOpen = true;
}

// A game the hub played (a process of its own, ui/hub_game.h) has ended. If it crashed, hung
// or stopped with an error, the report it wrote is in crash_reports/ now, but the hub had read
// the waiting reports when it started, so it was only offered at the next start (a player
// whose game stopped with an error found nothing to send). The list is read again, and the
// Reports window opens on a report written while this game ran.
void OfferGameReport(State& st, std::chrono::system_clock::time_point started)
{
    st.reports = ReportSend_Pending();
    st.reportsRead = true;
    if (st.reports.empty()) return;
    std::error_code ec;
    auto written = fs::last_write_time(st.reports.front().dir / "report.txt", ec);
    if (ec) return;
#ifdef __APPLE__   // (its C++ library has no clock_cast yet; the file clock converts by itself)
    auto when = decltype(written)::clock::to_sys(written);
#else
    auto when = std::chrono::clock_cast<std::chrono::system_clock>(written);
#endif
    if (when + std::chrono::seconds(2) >= started)
    {
        LOG_INFO("hub: the game wrote a report ({}): offered", st.reports.front().dir.filename().string());
        st.sendResult.clear();
        st.reportsOpen = true;
    }
}

// The game that was just played didn't start, and said why (HubGame_Refused): nothing is wrong with
// the program, so there is no report to offer. The game's page opens with the sentence.
void ShowRefused(State& st)
{
    st.refused[HubGame_Data()] = HubGame_Refused();
    // (Stop, another game, Play while this one was still opening: that game starts now, and this one's page keeps the reason)
    if (st.data != HubGame_Data() && HubGame_PlayWaits()) return;
    // (no switching while a check or build of the chosen game runs, as in the list: its result would
    // land on this one. The status bar says it didn't start.)
    if (st.data != HubGame_Data() && (st.verifying || BuildingShown(st))) return;
    st.data = HubGame_Data();
    st.chosenImage.clear();
    st.configOpen = st.consolesOpen = false;   // (one set of settings is edited at a time)
    Check(st);   // (also for the same game: with one of those open, every game's settings were in use)
    st.propsOpen = true;
    st.showTab = 0;
}

// A path as UTF-8 (Steam's files are UTF-8; path::string() is the ANSI code page on Windows)
static std::string PathUtf8(const fs::path& p)
{
    std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}

// Game > Add to Steam: the chosen game as a non-Steam game in every Steam account's library
// (steam_shortcuts.h), starting this program with --data <its install> --play: the hub plays it
// at once and closes with it. Its picture in the list is the icon made with its build, its cover
// in the library the hub's box art (when there is one).
// (boxes: off for the hub test's add-to-steam step, which reads the log instead)
void AddToSteam(const State& st, bool boxes = true)
{
    const GameRelease* r = Release_Find(Release_InstalledId(st.data));
    if (!r || !r->gameInfo) return;
    const GameInfo& g = *r->gameInfo;
    if (steam::SteamRunning())
    {
        LOG_INFO("hub: Add to Steam: Steam is running; asked to close it first");
        if (!boxes) return;
        // (Steam keeps the library in memory and writes its copy back when it exits: a game
        // added to the file now would be gone again)
        Platform_MessageBox(AppInfo::kTitle,
                            "Close Steam first (Steam > Exit), then choose Add to Steam again.\n\n"
                            "Steam keeps its own copy of your library while it runs and writes it back when it exits, "
                            "so a game added now would be lost.",
                            MsgButtons::Ok, MsgIcon::Info);
        return;
    }
    std::vector<fs::path> dirs = steam::UserConfigDirs();
    steam::Shortcut s;
    s.name = g.title;
    // the program Steam starts (an AppImage: the AppImage itself, not where it is mounted now)
    fs::path exe = Platform_ExePath();
    if (const char* appimage = getenv("APPIMAGE")) exe = appimage;
    s.exe = PathUtf8(exe);
    s.startDir = PathUtf8(exe.parent_path());
    std::error_code ec;
    s.launchOptions = "--data \"" + PathUtf8(fs::absolute(st.data, ec)) + "\" --play";
    fs::path icon = Game_IsExternal(&g) ? External_IconPath(g) : fs::path(GameDll_Path(g)).replace_extension(".png");
    if (fs::exists(icon, ec)) s.icon = PathUtf8(icon);
    // the box art the hub shows for it (a custom cover first, as the list does)
    fs::path cover;
    for (const GameListEntry& e : st.list)
        if (e.data == st.data)
        {
            if (!e.customCover.empty() && fs::exists(e.customCover, ec)) cover = e.customCover;
            else if (std::string url = Covers_Url(e.coverId); url.rfind("file:", 0) == 0)
                cover = fs::path(std::u8string(url.begin() + 5, url.end()));   // ("file:" + UTF-8)
        }
    steam::AddResult res = steam::AddToAll(s, dirs, cover);
    LOG_INFO("hub: Add to Steam: {} ({} accounts, {} added, {} updated, app id {}){}", s.name, res.users, res.added,
             res.updated, res.appId, res.error.empty() ? "" : ": " + res.error);
    if (!boxes) return;
    if (res.users == 0)
    {
        Platform_MessageBox(AppInfo::kTitle, "Couldn't add " + s.name + " to Steam: " + res.error, MsgButtons::Ok, MsgIcon::Error);
        return;
    }
    std::string text = s.name + (res.added ? " is now in your Steam library" : " was already in your Steam library (brought up to date)");
    if (res.users > 1) text += std::format(" ({} Steam accounts)", res.users);
    text += ".\n\nIt starts this program, which plays the game and closes with it. Start Steam to see it";
    text += cover.empty() ? "." : ", with its box art.";
    if (!res.error.empty()) text += "\n\nNot for every account: " + res.error;
    Platform_MessageBox(AppInfo::kTitle, text, MsgButtons::Ok, MsgIcon::Info);
}

// After games were built (or installed and built): the hub reads its games again and goes on;
// it plays each game in a program of its own (hub_game.h), which loads the new code itself, so
// it needn't start again (it did, after every build: the user). A one-game program plays in
// its own process, which loads the code at its start: that one starts again.
void AfterBuilds(State& st)
{
    if (kGameCount > 1)
    {
        LOG_INFO("launcher: games built; reading the games again");
        // the hub had loaded the old builds to look at them (Region_Select): it kept using
        // them, so a game just built still said "built by an older version of this program"
        GameDll_ForgetLoaded();
        LocalGames_Rescan();   // (an experimental game's recipe and icon come with its build)
        Rescan(st);
        return;
    }
    RememberChosen(st.data);
    Platform_Restart(false, false);
}

// The running build, every frame whichever tab is showing. When it has worked the new code is
// there for the next start of the game (AfterBuilds).
void PollBuild(State& st)
{
    // Build all: the queue takes each build's end and starts the next game; when it is over the
    // launcher starts again (the new builds load), unless something failed (the window says what)
    if (BuildQueue_Active())
    {
        GameBuildState b;
        BuildQueueState q = BuildQueue_Poll(&b);
        st.build = b;
        if (q.finished)
        {
            // games whose build failed: a report each (with its build's log), offered under
            // Reports as for one game's build (PollBuild below). "Build all" offered none, so a
            // player whose experimental games all failed after v0.1.36 sent a general report
            // without the reason (Sentry RECOMPARCH-H). At most 3: one cause usually fails them
            // all, and the program writes only a few reports per session anyway (crash_report.cpp)
            int offered = 0;
            for (const BuildQueueItem& it : q.items)
                if (it.state == BuildQueueItem::State::Failed && offered < 3)
                    if (const GameRelease* rel = Release_Find(it.releaseId))
                    {
                        // (the Build all window says why each one failed: the Reports window, which
                        // opens in the middle too, would cover just that. It has a button for them)
                        OfferReport(st, ReportSend_MakeBuildReport(*rel, it.data.string(), it.message), !st.buildAllOpen);
                        offered++;
                    }
            if (kGameCount > 1 && (q.built > 0 || q.installed > 0))
                AfterBuilds(st);   // (the hub: at once, failures or not; the window still shows them)
            else if (q.built > 0 && q.failed == 0)
            {
                LOG_INFO("launcher: build all done ({} built); starting again to load them", q.built);
                AfterBuilds(st);
            }
            Check(st);
        }
        return;
    }
    GameBuildState b = GameBuild_Poll();
    if (b.finished && b.kind == GameBuildState::Kind::ModSetup)
    {
        // a mod release was set up (Project+): show it, so its "Build the game's code" is next
        st.setupOk = b.ok;
        st.setupResult = b.message;
        st.installs = GameFolder_FindInstalls(st.gameDir);
        std::error_code ec;
        for (const fs::path& p : st.installs)
            if (b.ok && fs::equivalent(p, b.installed, ec))
            {
                st.data = p;   // (the path as the list spells it, so Rescan keeps it)
                st.fileCheckOutcome.clear();
            }
        Rescan(st);
    }
    else if (b.finished && b.kind == GameBuildState::Kind::Layout)
    {
        // "Send the details of my version" noted its layout (or tried): the report, with Send
        if (const GameRelease* rel = Release_Find(Release_InstalledId(st.data)))
            OfferReport(st, ReportSend_MakeVersionReport(*rel, st.data.string(), st.problem));
    }
    else if (b.finished)
    {
        if (b.ok)
        {
            LOG_INFO("launcher: {}", b.message);
            AfterBuilds(st);
        }
        // (only a failure: "The build didn't work: <why>". It was set after a build that
        // worked too, which showed "The build didn't work: Built the game's code in 188 s"
        // once the hub stopped starting again after a build)
        st.buildResult = b.ok ? std::string() : b.message;
        // a build that failed (not one the player canceled): a report about it, offered with
        // Send under Reports, so nobody has to find the build's log to tell us
        if (!b.ok && b.message != "Canceled.")
            if (const GameRelease* rel = Release_Find(Release_InstalledId(st.data)))
                OfferReport(st, ReportSend_MakeBuildReport(*rel, st.data.string(), b.message));
    }
    st.build = b;
}

void OpenBuildAll(State& st, const std::string& console = {}, const std::vector<fs::path>* only = nullptr);
bool AskForMissingKey(State& st, const std::string& error, bool thenPlay);

// The game's code isn't built on this PC (or not for this release, or for another version of
// the program): build it here from the installed disc, with a progress bar.
void DrawBuild(State& st)
{
    const ImVec4 amber(0.95f, 0.75f, 0.30f, 1), red(0.90f, 0.40f, 0.30f, 1);
    const GameBuildState& b = st.build;
    const GameRelease* rel = Release_Find(Release_InstalledId(st.data));
    float width = ImGui::GetFontSize() * 24;
    // (a mod release being set up shows its progress in its own section, DrawModSetup)
    bool building = b.running && b.kind == GameBuildState::Kind::Code;
    ImGui::PushTextWrapPos(0);
    if (BuildQueue_Active())
    {
        // (Build all is going: its window shows which game and how far)
        ImGui::TextColored(amber, "Build all games is running.");
        if (ImGui::Button("Show it")) OpenBuildAll(st);
        ImGui::PopTextWrapPos();
        return;
    }
    if (building)
    {
        std::string label = std::format("Step {} of {}: {}", b.step, b.steps, b.text);
        if (b.total) label += std::format(" ({} / {})", b.done, b.total);
        ImGui::TextUnformatted(label.c_str());
        // no count while it reads the game: a moving bar shows it is working
        float frac = b.total ? (float)b.done / b.total : -1.0f * (float)ImGui::GetTime();
        ImGui::ProgressBar(frac, ImVec2(width, 0), b.total ? nullptr : "");
        ImGui::SameLine();
        if (ImGui::Button("Cancel")) GameBuild_Cancel();
        ImGui::TextDisabled("Most games take a few minutes, the largest can take an hour. The game can be played as soon as it is done.");
    }
    else if (st.moduleDump && !st.outdated)
    {
        // it plays as it is; part of its code ran in the slower interpreter
        ImGui::TextColored(amber, "Some of this game's code isn't built yet, so parts of it may run slower.");
        ImGui::TextWrapped("The game loads that code while it runs. What's needed was kept from your last session: "
                           "building again adds it (usually a few minutes; nothing is downloaded).");
    }
    else if (st.outdated)
    {
        // it plays as it is; the newer build has this version's fixes to the game's code
        ImGui::TextColored(amber, "The game's code was built by an older version of this program.");
        ImGui::TextWrapped("The game still plays, but building its code again gives you this version's fixes "
                           "(" HOW_LONG "). It uses your "
                           "installed disc; nothing is downloaded.");
    }
    else if (const RomConsole* rom = rel ? RomConsole_Of(rel->gameInfo) : nullptr)
    {
        ImGui::TextColored(amber, st.damaged ? "The game's code is damaged and has to be built again."
                                             : "The game's code needs to be built on this PC first.");
        if (*rom->compiledSetting)
            ImGui::TextWrapped("You have chosen this game's compiled code. For a big game building it takes long, up to half an "
                               "hour, and it isn't faster yet. To play right away instead, switch off \"Use the game's compiled "
                               "code\" in its settings.");
        ImGui::TextWrapped("It is made from your own game file%s; nothing is downloaded. %s "
                           "games are new in RecompArch (experimental): if something goes wrong, the report helps us "
                           "fix it.", *rom->compiledSetting ? "" : ", usually in under a minute", rom->name);
    }
    else if (rel && rel->gameInfo->experimental && GameList_TestedFunctional(rel->gameId))
    {
        // a disc without a recipe here that we have tested (functional): the build makes one first
        ImGui::TextColored(ImVec4(0.45f, 0.80f, 0.40f, 1), "Functional: this game works in our tests.");
        if (const TestedGame* t = TestedGames_Find(rel->gameId); t && *t->note) ImGui::TextWrapped("%s", t->note);
        ImGui::TextWrapped("Building works out the game's code from your installed disc, on this PC (" HOW_LONG "; "
                           "nothing is downloaded). If anything goes wrong while you play, the crash "
                           "report it makes helps us fix it.");
        ImGui::TextDisabled("(%s)", st.unplayableReason.c_str());
    }
    else if (int revision = 0; rel && rel->gameInfo->experimental && LocalGames_VariantBase(*rel->gameInfo, &revision))
    {
        // another revision of a supported game's disc (install/local_games.h "variant"): built
        // like an experimental game, with what the supported release's recipe knows carried over
        const GameRelease* base = LocalGames_VariantBase(*rel->gameInfo);
        ImGui::TextColored(amber, "Another version of %s: revision %d of the disc.", base->gameInfo->title, revision);
        ImGui::TextWrapped("RecompArch was made for another revision of this game, so this one is built like a game "
                           "that isn't supported yet: its code is worked out from your disc on this PC, and what we "
                           "know about the supported version is used wherever the code is the same (" HOW_LONG "; "
                           "nothing is downloaded). It may not build or may not run right; if so, the report it makes "
                           "helps us add this version properly.");
        ImGui::TextDisabled("(%s)", st.unplayableReason.c_str());
    }
    else if (const TestedGame* tested = rel && rel->gameInfo->experimental ? TestedGames_Find(rel->gameId) : nullptr)
    {
        // a disc without a recipe that we tried and haven't played further, or found a problem
        // with (the tested-games list, install/tested_games.h): what we saw, before the player builds it
        bool problem = tested->status == TestedStatus::Problem;
        ImGui::TextColored(amber, problem ? "This game isn't supported yet, and it had a problem in our tests."
                                          : "This game isn't supported yet, but it started in our tests.");
        ImGui::TextWrapped("%s", TestedGames_Text(*tested).c_str());
        ImGui::TextWrapped("Building works out the game's code from your installed disc, on this PC (" HOW_LONG "; "
                           "nothing is downloaded). If anything goes wrong, the crash report it makes "
                           "helps us fix it.");
        ImGui::TextDisabled("(%s)", st.unplayableReason.c_str());
    }
    else if (rel && rel->gameInfo->experimental)
    {
        // a disc without a recipe here (install/local_games.h): the build makes one first
        ImGui::TextColored(amber, "This game isn't supported yet: you can try it (experimental).");
        ImGui::TextWrapped("Building works out the game's code from your installed disc, on this PC, with nobody "
                           "having checked it (" HOW_LONG "; nothing is downloaded). It may not build, may not "
                           "start, or may crash or look wrong while playing. If it does, the crash report it makes "
                           "helps us add the game properly.");
        ImGui::TextDisabled("(%s)", st.unplayableReason.c_str());
    }
    else if (rel && Game_IsExternal(rel->gameInfo))
    {
        // an Xbox / Xbox 360 game: its console family's library, built from the installed disc by
        // the build kit (tools/build_game_code.py -> tools/build_xbox_code.py; batch 10)
        ImGui::TextColored(amber, st.damaged  ? "The game's library is damaged and has to be built again."
                                  : st.outdated ? "This program's update changed how the game's library is built."
                                              : "The game's library needs to be built on this PC first.");
#ifdef _WIN32
        // (everything the build needs comes with this program: tools/build_xbox_code.py builds for
        // x86_64-w64-mingw32 with the kit's clang, MinGW-w64, libc++, CMake and Ninja)
        ImGui::TextWrapped("Build step on this machine turns your own disc data into PC code (10 to 30 minutes for an "
                           "Xbox 360 game, a few for an Xbox one; nothing is downloaded or installed: the tools come "
                           "with this program).");
#else
        // (Linux: they use the system's C++ library, CMake and Ninja)
        ImGui::TextWrapped("Build step on this machine turns your own disc data into PC code (10 to 30 minutes for an "
                           "Xbox 360 game, a few for an Xbox one; nothing is downloaded). It uses your system's C++ library, CMake and Ninja: on "
                           "Debian or Ubuntu, sudo apt install g++ cmake ninja-build.");
#endif
        if (!st.unplayableReason.empty()) ImGui::TextDisabled("(%s)", st.unplayableReason.c_str());
    }
    else
    {
        ImGui::TextColored(amber, "The game's code needs to be built on this PC first.");
        ImGui::TextWrapped("Build step on this machine turns your own disc data into PC code. "
                           "This happens once: " HOW_LONG ". Nothing is downloaded. "
                           "It is redone only when the program is updated or another game release replaces the installed one.");
        ImGui::TextDisabled("(%s)", st.unplayableReason.c_str());
    }
    if (!building)
    {
        std::string why;
        bool can = rel && GameBuild_Available(why);
        ImGui::BeginDisabled(!can || st.verifying || b.running);
        // test aid: RECOMP_UI_BUILD=1 starts the build as if the button was clicked (once)
        static bool autoBuild = getenv("RECOMP_UI_BUILD") != nullptr;
        bool start = can && autoBuild && !b.running;
        if (start) autoBuild = false;
        const char* label = st.outdated || st.moduleDump || st.damaged ? "Build it again"
                            : rel && rel->gameInfo->experimental && !RomConsole_Of(rel->gameInfo) ? "Try building it (experimental)"
                                                                 : "Build the game's code";
        if (ImGui::Button(label, ImVec2(width * 0.6f, ImGui::GetFontSize() * 2.0f)) || start)
        {
            std::string error;
            // with the code mods that are on, so a build never drops them; built by an older
            // version: first whether its code changed at all (a game this version's scripts
            // make the same code for is then up to date as it is, nothing compiled)
            if (GameBuild_Start(*rel->gameInfo, error, ModsUI_CodeMods(),
                                st.outdated ? GameBuildMode::IfChanged : GameBuildMode::Build))
                st.buildResult.clear();
            else if (!AskForMissingKey(st, error, false)) st.buildResult = error;
        }
        ImGui::EndDisabled();
        if (!can && !why.empty()) ImGui::TextColored(red, "It can't be built here: %s.", why.c_str());
        if (!st.buildResult.empty())
        {
            ImGui::TextColored(red, "The build didn't work: %s", st.buildResult.c_str());
            if (rel) ImGui::TextDisabled("Its log: %s", GameBuild_Log(*rel->gameInfo).string().c_str());
        }
    }
    ImGui::PopTextWrapPos();
}

// Mod releases made from the chosen install's disc (Project+ from the USA Brawl disc): set
// one up from the zip the player downloaded from the mod's own site, or update it with a newer
// zip while it is the one chosen (tools/mod_release.py). Nothing is downloaded by the program.
void DrawModSetup(State& st)
{
    if (st.status != DataStatus::Ok) return;
    const ImVec4 green(0.45f, 0.80f, 0.40f, 1), red(0.90f, 0.40f, 0.30f, 1);
    const std::string id = Release_InstalledId(st.data);
    const GameBuildState& b = st.build;
    bool setting = b.running && b.kind == GameBuildState::Kind::ModSetup;
    for (size_t i = 0; i < kModReleaseCount; i++)
    {
        const ModRelease& mod = kModReleases[i];
        bool isMod = id == mod.gameId, onBase = id == mod.base;
        if (!isMod && !onBase) continue;
        // is it set up already (another install of it)?
        bool installed = isMod;
        for (const std::string& other : st.installIds)
            if (other == mod.gameId) installed = true;
        // the base disc's install: the chosen one, or (updating) the base release's own
        fs::path baseDir = st.data;
        if (isMod)
        {
            baseDir.clear();
            for (size_t k = 0; k < st.installs.size(); k++)
                if (st.installIds[k] == mod.base) baseDir = st.installs[k];
        }
        ImGui::Spacing();
        ImGui::SeparatorText(mod.name);
        ImGui::PushTextWrapPos(0);
        if (onBase && !installed)
            ImGui::TextWrapped("%s is a mod of this game. To play it: download its Wii version (a .zip) from its "
                               "site, then choose that file here. It is set up next to this install, sharing the "
                               "disc's files (no second copy), and its code is built like the game's.",
                               mod.name);
        else if (onBase)
            ImGui::TextDisabled("%s is set up: pick it in the Game list above.", mod.name);
        else
            ImGui::TextDisabled("To update %s, download its newer Wii version (a .zip) and choose it here; your "
                                "saves stay.", mod.name);
        // test aid: RECOMP_UI_SETUP_ZIP=<zip> sets it up as if that file was chosen (once, from
        // the base install while the mod isn't set up)
        static const char* autoZip = getenv("RECOMP_UI_SETUP_ZIP");
        fs::path zip;
        bool start = autoZip && onBase && !installed && !b.running;
        if (start)
        {
            zip = autoZip;
            autoZip = nullptr;
        }
        if (setting)
        {
            float frac = b.total ? (float)b.done / b.total : -1.0f * (float)ImGui::GetTime();
            ImGui::ProgressBar(frac, ImVec2(ImGui::GetFontSize() * 24, 0), b.total ? nullptr : "");
            ImGui::TextDisabled("%s", b.text.c_str());
        }
        else if (!(onBase && installed))
        {
            ImGui::BeginDisabled(b.running || st.verifying || (isMod && baseDir.empty()));
            if (mod.site[0] && ImGui::Button(std::format("Get {} (its site)...", mod.name).c_str()))
                Shell_OpenUrl(mod.site);
            if (mod.site[0]) ImGui::SameLine();
            std::string pick = (isMod ? "Choose a newer " : "Choose the ") + std::string(mod.name) + " .zip...";
            if (ImGui::Button(pick.c_str()))
                start = Dialog_PickZip(zip, std::format("Select {}'s Wii download (.zip)", mod.name));
            ImGui::EndDisabled();
            if (isMod && baseDir.empty())
                ImGui::TextColored(red, "Its disc (%s) isn't installed anymore: install it first.", mod.base);
        }
        if (start)
        {
            std::string error;
            if (GameBuild_SetUpMod(mod, baseDir, st.gameDir, zip, error)) st.setupResult.clear();
            else st.setupOk = false, st.setupResult = error;
        }
        if (!setting && !st.setupResult.empty() && (isMod || onBase))
        {
            if (st.setupOk) ImGui::TextColored(green, "%s", st.setupResult.c_str());
            else ImGui::TextColored(red, "It couldn't be set up: %s", st.setupResult.c_str());
        }
        ImGui::PopTextWrapPos();
    }
}

// A console key, asked for only when a disc being installed needs it (install/player_key.h): Wii
// discs and the programs on Xbox 360 discs are encrypted, and RecompArch ships no console keys.
// Once a right key is given it is kept (keys/ in the program's folder) and never asked for again.
// The prompt only says which key the game needs, not where it comes from.
void DrawKeyPrompt(State& st, bool& play, const std::string& isoPath)
{
    const ImVec4 red(0.90f, 0.40f, 0.30f, 1);
    const PlayerKeyInfo& key = PlayerKey_Info(st.keyWhich);
    const size_t size = PlayerKey_Size(st.keyWhich);
    const std::string title = std::string(key.name) + "###playerkey";
    if (st.keyOpen)
    {
        ImGui::OpenPopup(title.c_str());
        st.keyOpen = false;
    }
    ImGui::SetNextWindowSize(ImVec2(ImGui::GetFontSize() * 34, 0));
    if (!ImGui::BeginPopupModal(title.c_str(), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
    ImGui::PushTextWrapPos(ImGui::GetFontSize() * 33);
    // (a named key file or one with several values can only be chosen as a file: PlayerKey_FileOnly)
    const std::string how = PlayerKey_FileOnly(st.keyWhich) ? "Choose a key file." : std::format("Choose a key file, or type the key ({} hex digits).", size * 2);
    if (st.keyNoGame)
        ImGui::TextWrapped("%s games that are encrypted need the %s to decrypt them. %s It is only asked for once.", key.console, key.name,
                           how.c_str());
    else
        ImGui::TextWrapped("This is %s %s %s. %s games need the %s to decrypt them. %s It is only asked for once.",
                           key.console[0] == 'X' ? "an" : "a", key.console, st.keyImage.empty() ? "game" : "disc", key.console, key.name,
                           how.c_str());
    if (st.keyImage.empty() && !st.keyNoGame)
        // (only an Xbox 360 game from before the installer stored its program decrypted)
        ImGui::TextWrapped("An older version of this program installed the game. Its program file has to be stored "
                           "decrypted once now; without the key the game can't be built or played.");
    bool done = false;
    auto take = [&](bool parsed, const KeyBytes& bytes, const fs::path& file = {}) {
        std::string error;
        if (!parsed)
        {
            // a file: why not, from the file (a named key file: which line is wrong); typed: the digits it needs
            st.keyMsg = file.empty() ? "" : PlayerKey_ParseMessage(st.keyWhich, file);
            if (st.keyMsg.empty())
                st.keyMsg = key.count > 1 ? "That file doesn't hold these keys."
                                          : std::format("That isn't a key: a key file holds {} bytes, or type {} hex digits.", size, size * 2);
        }
        else if (!(st.keyWhich == PlayerKey::Wii ? WiiKey_Save(bytes, error) : PlayerKey_Save(st.keyWhich, bytes, error)))
            st.keyMsg = error;
        else done = true;
    };
    if (ImGui::Button("Choose key file..."))
    {
        fs::path file;
        KeyBytes bytes;
        if (Dialog_PickKeyFile(file, std::string("Select the ") + key.name + " file")) take(PlayerKey_ParseFile(st.keyWhich, file, bytes), bytes, file);
        PlayerKey_Wipe(bytes.data(), bytes.size());
    }
    if (!PlayerKey_FileOnly(st.keyWhich))   // (several values or a named key file: only as a file)
    {
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 18);
        bool enter = ImGui::InputTextWithHint("##playerkeytext", "or type the key", st.keyText.data(), st.keyText.size(),
                                              ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::SameLine();
        ImGui::BeginDisabled(!st.keyText[0]);
        if (ImGui::Button("OK") || (enter && st.keyText[0]))
        {
            KeyBytes bytes;
            std::string typed(st.keyText.data());
            take(PlayerKey_Parse(st.keyWhich, typed, bytes), bytes);
            PlayerKey_Wipe(typed.data(), typed.size());
            PlayerKey_Wipe(bytes.data(), bytes.size());
        }
        ImGui::EndDisabled();
    }
    if (!st.keyMsg.empty()) ImGui::TextColored(red, "%s", st.keyMsg.c_str());
    bool cancel = ImGui::Button("Cancel");
    ImGui::PopTextWrapPos();
    if (done || cancel)
    {
        ImGui::CloseCurrentPopup();
        PlayerKey_Wipe(st.keyText.data(), st.keyText.size());
        st.keyMsg.clear();
    }
    ImGui::EndPopup();
    if (done)
    {
        // the key is kept: go on with what needed it
        fs::path image = st.keyImage;
        st.keyImage.clear();
        if (!image.empty()) RunInstall(st, isoPath, st.keyNewInstall, image);
        else if (st.keyThenPlay && !st.keyNoGame) play = true;
        // the game folders' games that waited for it: looked at again, also in an open "Games found"
        if (kGameCount > 1)
        {
            Library_StartScan();
            st.foundReady = false;
        }
    }
    else if (cancel)
        st.keyImage.clear();
}

// The letters of the chosen game's disc, if it is a PlayStation one with the console maker's licence text (ps1/ps1_boot.h); ""
// for everything else, homebrew too
std::string BoughtPs1Disc(const State& st)
{
    const RomConsole* rom = UiRom();
    if (!rom || std::strcmp(rom->console, "ps1")) return {};
    const fs::path image = Rom_MainFile(st.data);
    if (image.lexically_normal() == (st.data / kRetroGameFile).lexically_normal()) return {};   // (a program by itself)
    std::string why;
    const std::shared_ptr<DiscSource> disc = DiscImage_Open(image, &why);
    return disc ? ps1_boot::RegionOf(*disc) : std::string();
}
// Whether Play has to wait for the question about a BIOS file; it is opened then
bool AskForBios(State& st)
{
    if (std::exchange(st.biosAsked, false)) return false;
    const GameRelease* rel = Release_Find(Release_InstalledId(st.data));
    const Config c = rel && rel->gameInfo ? GameFolder_SettingsOf(*rel->gameInfo) : g_config;
    st.biosCard = UiRom() && !std::strcmp(UiRom()->console, "pce") &&
                  Rom_MainFile(st.data).lexically_normal() != (st.data / kRetroGameFile).lexically_normal();   // (else a card by itself)
    if (st.biosCard)
    {
        if (SystemCard_Have()) return false;
        LOG_INFO("launcher: a CD game needs the player's System Card file, and there is none: asking for one");
        st.biosOpen = true;
        st.biosMsg.clear();
        return true;
    }
    if (!UiRom() || std::strcmp(UiRom()->console, "ps1") ||
        !PlayerBios_Ask(BoughtPs1Disc(st), !PlayerBios_Have().empty(), Config_Family(c, "ps1.bios"), Config_Family(c, "ps1.ask_bios"))) return false;
    LOG_INFO("launcher: this disc needs a PlayStation BIOS file more likely than not, and there is none: asking for one");
    st.biosOpen = true;
    st.biosNoMore = false;
    st.biosMsg.clear();
    return true;
}
// Play on a PlayStation disc and no BIOS file is there (install/player_bios.h): asks for one, then the game starts. The file is
// checked and kept as from the key files' window; a wrong one says why, and the question stays
void DrawBiosPrompt(State& st, bool& play)
{
    if (st.biosOpen)
    {
        ImGui::OpenPopup(st.biosCard ? "System Card file###ps1biosask" : "PlayStation BIOS file###ps1biosask");
        st.biosOpen = false;
    }
    ImGui::SetNextWindowSize(ImVec2(ImGui::GetFontSize() * 34, 0));
    if (!ImGui::BeginPopupModal(st.biosCard ? "System Card file###ps1biosask" : "PlayStation BIOS file###ps1biosask", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
    ImGui::PushTextWrapPos(ImGui::GetFontSize() * 33);
    ImGui::TextWrapped("%s", st.biosCard ? "CD games need a TurboGrafx-16 or PC Engine System Card file, and you haven't added one yet. Choose the file (256 KB; version 3 "
                                           "plays the most games); it is only asked for once."
                                         : "Most PlayStation games don't start without a PlayStation BIOS file, and you haven't added one yet. Choose the file (512 KB); it is only "
                                           "asked for once.");
    if (!st.biosMsg.empty()) ImGui::TextColored(ImVec4(0.90f, 0.40f, 0.30f, 1), "%s", st.biosMsg.c_str());
    bool go = false;
    const std::string test = std::exchange(st.biosTest, {});
    const bool testSkips = test == "skip" || test == "never";
    st.biosNoMore |= test == "never";
    if (ImGui::Button(st.biosCard ? "Choose System Card file..." : "Choose BIOS file...") || (!test.empty() && !testSkips))
    {
        st.biosMsg.clear();
        fs::path file = fs::path(std::u8string(test.begin(), test.end()));
        if (!test.empty() || Dialog_PickKeyFile(file, st.biosCard ? "Select your System Card file" : "Select your PlayStation BIOS file"))
            go = st.biosCard ? SystemCard_Add(file, st.biosMsg) : PlayerBios_Add(file, st.biosMsg);
        LOG_INFO("launcher: BIOS file: {}", st.biosMsg);
    }
    ImGui::SetItemDefaultFocus();
    ImGui::SameLine();
    if (!st.biosCard && (ImGui::Button("Play without it") || testSkips))
    {
        go = true;
        // (a row of the PlayStation's settings, so it can be turned on again there; the chosen game's settings are in use)
        if (st.biosNoMore && Config_SetFamily("ps1.ask_bios", "0")) Config_Save();
    }
    if (!st.biosCard) ImGui::SameLine();
    const bool cancel = ImGui::Button("Cancel") || (st.biosCard && testSkips);
    if (!st.biosCard) ImGui::Checkbox("Don't ask again for this game", &st.biosNoMore);
    ImGui::PopTextWrapPos();
    if (go || cancel) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
    if (go) st.biosAsked = play = true;
}

// Asks for the key an installed game's build or start said is missing (an Xbox 360 game that an
// older version installed: install/xex_plain.h Xex_PrepareInstall). False: that isn't why.
bool AskForMissingKey(State& st, const std::string& error, bool thenPlay)
{
    if (!PlayerKey_IsMissingError(error, &st.keyWhich)) return false;
    st.keyImage.clear();
    st.keyNoGame = false;
    st.keyThenPlay = thenPlay;
    st.keyOpen = true;
    st.keyMsg.clear();
    return true;
}

// The installed GameCube and Wii games saves can go to (save_import.h SaveImport_Games): each
// with its title and its saves folder, <its game folder>/nand as main.cpp's
std::vector<SaveImportGame> InstalledSaveGames(State& st)
{
    return SaveImport_Games(
        st.installs,
        [](const std::string& id) -> std::string {
            const GameRelease* r = Release_Find(id);
            return r && r->gameInfo ? r->gameInfo->title : "";
        },
        [](const fs::path& install) -> fs::path {
            const GameRelease* r = Release_Find(Release_InstalledId(install));
            return (r && r->gameInfo ? GameFolder_Of(*r->gameInfo) : install.parent_path().parent_path()) / "nand";
        });
}

// Tools > Save Manager: the installed games' saves and Dolphin's on this computer, looked
// up again (after an import, the counts change)
void RefreshSaveManager(State& st)
{
    st.saveMgrGames = InstalledSaveGames(st);
    st.saveMgrCounts.clear();
    for (const SaveImportGame& g : st.saveMgrGames) st.saveMgrCounts.push_back(SaveImport_SaveCount(g));
    st.saveMgrDolphin[0] = SaveImport_DolphinFound(st.saveMgrGames, false);
    st.saveMgrDolphin[1] = SaveImport_DolphinFound(st.saveMgrGames, true);
}

void OpenSaveManager(State& st)
{
    st.saveMgrResult.clear();
    RefreshSaveManager(st);
    st.saveMgrOpen = true;
}

// One console's tab of the Save Manager. Importing is as Dolphin's Tools > Import Wii Save and
// Memory Card Manager: not for one game, every save goes to the installed game it's of.
// (A console added later gets a tab of its own, with what its saves are and where they come
// from.)
void SaveManagerConsole(State& st, bool wii)
{
    const ImVec4 red(0.90f, 0.40f, 0.30f, 1);
    auto u8 = [](const fs::path& p) {   // (paths as UTF-8 for ImGui: string() throws on some names on Windows)
        std::u8string s = p.u8string();
        return std::string(s.begin(), s.end());
    };
    // what an import did, shown at the bottom; the counts read again
    auto show = [&](const SaveImportResult& r) {
        st.saveMgrResult = r.error;
        for (const std::string& l : r.lines) st.saveMgrResult += (st.saveMgrResult.empty() ? "" : "\n") + l;
        RefreshSaveManager(st);
    };
    // what an export did (save_export.h), likewise
    auto showExport = [&](const SaveExportResult& r, const std::string& where) {
        st.saveMgrResult = r.error.empty() ? std::format("Exported {} {} to {}", r.exported,
                                                         wii ? (r.exported == 1 ? "file" : "files") : (r.exported == 1 ? "save" : "saves"),
                                                         where)
                                           : r.error;
        for (const std::string& l : r.lines) st.saveMgrResult += "\n" + l;
        RefreshSaveManager(st);
    };
    const fs::path dolphinUser = Platform_DolphinUserDir();
    std::error_code dolphinEc;
    const bool haveDolphin = !dolphinUser.empty() && fs::is_directory(dolphinUser, dolphinEc);
    // the installed games of this console and their saves
    ImGui::SeparatorText("Installed games");
    bool any = false;
    if (ImGui::BeginTable("games", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingFixedFit))
    {
        ImGui::TableSetupColumn("Game", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("ID");
        ImGui::TableSetupColumn("Saves");
        ImGui::TableSetupColumn("");
        ImGui::TableHeadersRow();
        for (size_t i = 0; i < st.saveMgrGames.size(); i++)
        {
            const SaveImportGame& g = st.saveMgrGames[i];
            if (g.wii != wii) continue;
            any = true;
            ImGui::PushID((int)i);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(g.title.c_str());
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(g.id.c_str());
            ImGui::TableNextColumn();
            int n = i < st.saveMgrCounts.size() ? st.saveMgrCounts[i] : 0;
            // (GameCube: memory card saves; Wii: the files of the game's save)
            if (n == 0) ImGui::TextDisabled("none");
            else if (wii) ImGui::Text("%d %s", n, n == 1 ? "file" : "files");
            else ImGui::Text("%d", n);
            ImGui::TableNextColumn();
            // (Dolphin's "Open GameCube / Wii Save Folder")
            if (ImGui::SmallButton("Open folder"))
            {
                std::error_code ec;
                fs::path dir = SaveImport_SaveFolder(g);
                fs::create_directories(dir, ec);
                Shell_OpenFolder(dir);
            }
            // export (save_export.h): to a folder laid out as Dolphin's user folder, or straight
            // into Dolphin's on this computer
            ImGui::SameLine();
            ImGui::BeginDisabled(n == 0);
            fs::path to;
            if (ImGui::SmallButton("Export...") && Dialog_PickFolder(to, "Export the saves to a folder"))
                showExport(SaveExport_Game(g, to), u8(to));
            if (haveDolphin)
            {
                ImGui::SameLine();
                if (ImGui::SmallButton("To Dolphin"))
                    showExport(SaveExport_ToDolphin(g), "Dolphin (" + u8(dolphinUser) + ")");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip(wii ? "Into Dolphin's Wii save folder for this game. Close Dolphin first."
                                          : "Onto Dolphin's memory card file (MemoryCardA), and its GCI folder if it has one. "
                                            "The saves already on the card stay. Close Dolphin first.");
            }
            ImGui::EndDisabled();
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    if (!any) ImGui::TextDisabled("No %s game is installed.", wii ? "Wii" : "GameCube");
    // a running game writes its own saves back over imported ones (gci_folder.h Sync)
    bool running = HubGame_Running();
    ImGui::SeparatorText("Import");
    if (wii)
        ImGui::TextWrapped("Wii saves from Dolphin: a game's save folder (Wii/title/00010000/<the game's ID in hex>/data "
                           "in Dolphin's user folder), or a folder above it with the saves of several games. The save a "
                           "game had is kept aside, not deleted. (A data.bin copied off a Wii's SD card can't be read: "
                           "it's encrypted with a key of the console that this program doesn't ship.)");
    else
        ImGui::TextWrapped(".gci, .gcs (GameShark, Action Replay) or .sav (MaxDrive) files, a folder of them, or a memory "
                           "card file (.raw, .gcp, .mci). A save with the same name as one there replaces it; the old one "
                           "is kept aside.");
    ImGui::TextDisabled("Each save goes to the installed game it's of; one of a game that isn't installed is kept and "
                        "goes into its saves when it is installed and first started.");
    if (running) ImGui::TextColored(red, "Stop the game first.");
    // (also with no game of this console installed: the saves wait for their games)
    ImGui::BeginDisabled(running);
    fs::path picked;
    if (wii)
    {
        if (ImGui::Button("Choose a save folder...") && Dialog_PickFolder(picked, "Select a save folder from Dolphin"))
            show(SaveImport_All(picked, st.saveMgrGames, true, SaveImport_WaitingDir()));
    }
    else
    {
        if (ImGui::Button("Choose a save or memory card file...") &&
            Dialog_PickSaveFile(picked, "Select a GameCube save or memory card file"))
            show(SaveImport_All(picked, st.saveMgrGames, false, SaveImport_WaitingDir()));
        ImGui::SameLine();
        if (ImGui::Button("Choose a folder of saves...") && Dialog_PickFolder(picked, "Select a folder of .gci files"))
            show(SaveImport_All(picked, st.saveMgrGames, false, SaveImport_WaitingDir()));
    }
    // a whole Dolphin user folder (any copy of one: a portable Dolphin, another PC's, a backup):
    // every save of this console in it, each to its game (save_import.cpp DolphinGameCubeSources,
    // WiiDataFolder)
    ImGui::SameLine();
    if (ImGui::Button("Choose a Dolphin folder...") &&
        Dialog_PickFolder(picked, "Select Dolphin's user folder (the one with GC and Wii folders inside)"))
        show(SaveImport_All(picked, st.saveMgrGames, wii, SaveImport_WaitingDir()));
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Dolphin's whole user folder (e.g. Documents\\Dolphin Emulator, or a portable Dolphin's User "
                          "folder): all of its %s saves are imported, each into its game.",
                          wii ? "Wii" : "GameCube");
    ImGui::SeparatorText("Export");
    ImGui::TextWrapped(wii ? "Every Wii game's saves into a folder laid out as Dolphin's user folder "
                             "(Wii/title/00010000/<the game's ID in hex>/data): copy its Wii folder into Dolphin's. A file "
                             "already there is kept aside, not overwritten."
                           : "Every GameCube game's saves into a folder laid out as Dolphin's user folder: .gci files in "
                             "GC/<region>/Card A (for Dolphin's GCI folder, or to import with its Memory Card Manager), and a "
                             "memory card file holding them all, GC/MemoryCardA.<region>.raw (Dolphin's slot A card). A file "
                             "already there is kept aside, not overwritten.");
    {
        fs::path to;
        ImGui::BeginDisabled(!any);
        if (ImGui::Button("Export all to a folder...") && Dialog_PickFolder(to, "Export every game's saves to a folder"))
            showExport(SaveExport_All(st.saveMgrGames, wii, to), u8(to));
        ImGui::EndDisabled();
    }
    ImGui::SeparatorText("From Dolphin on this computer");
    const auto& found = st.saveMgrDolphin[wii ? 1 : 0];
    if (found.empty())
        ImGui::TextDisabled("Dolphin has no saves of these games (its user folder: %s).", u8(Platform_DolphinUserDir()).c_str());
    for (const auto& [gi, p] : found)
    {
        const SaveImportGame& g = st.saveMgrGames[gi];
        // (by game and path: several GameCube games can find their saves in the same Dolphin
        // memory card or GCI folder, and three "Import" buttons with one ID made Dear ImGui
        // show its "conflicting ID" error box)
        ImGui::PushID((int)gi);
        ImGui::PushID(u8(p).c_str());
        if (ImGui::Button("Import")) show(wii ? SaveImport_Wii(p, g.id, g.nand) : SaveImport_GameCube(p, g.id, g.nand));
        ImGui::SameLine();
        ImGui::Text("%s: %s", g.title.c_str(), u8(p).c_str());
        ImGui::PopID();
        ImGui::PopID();
    }
    ImGui::EndDisabled();
}

void DrawSaveManager(State& st)
{
    if (!st.saveMgrOpen) return;
    const float em = ImGui::GetFontSize();
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(vp->Pos.x + vp->Size.x * 0.5f, vp->Pos.y + vp->Size.y * 0.5f), ImGuiCond_Appearing,
                            ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(em * 40, em * 30), ImGuiCond_Appearing);
    ImGui::SetNextWindowBgAlpha(1.0f);
    if (ImGui::Begin("Save Manager", &st.saveMgrOpen, ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoCollapse))
    {
        // a tab per console with saves here (test aid RECOMP_UI_SAVEMGR=wii selects the Wii's)
        static const char* pick = getenv("RECOMP_UI_SAVEMGR");
        if (ImGui::BeginTabBar("consoles"))
        {
            struct Console { const char* name; bool wii; };
            for (const Console& c : { Console{ "GameCube", false }, Console{ "Wii", true } })
            {
                bool select = pick && !strcmp(pick, c.wii ? "wii" : "gc");
                if (ImGui::BeginTabItem(c.name, nullptr, select ? ImGuiTabItemFlags_SetSelected : 0))
                {
                    if (ImGui::IsItemActivated()) st.saveMgrResult.clear();
                    // (TextWrapped wraps at the window's edge; a wrap position pushed here would
                    // also squeeze the table's fixed columns to a letter per line)
                    SaveManagerConsole(st, c.wii);
                    if (!st.saveMgrResult.empty())
                    {
                        ImGui::Separator();
                        ImGui::TextWrapped("%s", st.saveMgrResult.c_str());
                    }
                    ImGui::EndTabItem();
                }
            }
            pick = nullptr;
            ImGui::EndTabBar();
        }
    }
    ImGui::End();
}

// Reports for the developers (report_send.h): the newest crash report not sent or declined
// yet, with what is in it and Send / Don't send; and "Report this game" for the game picked.
// Nothing is sent unless the player presses Send.
// A report's sending, every frame whichever window is open: once it has been sent it is
// dismissed by itself, taken off the list (and so off the status bar's "A report is ready to
// send"), and the Reports window closes when no other report waits; the status bar says
// "Report sent" and its ID for half a minute. One that couldn't be sent stays, with why.
void PollReportSend(State& st)
{
    if (!st.sending && st.sendThread.joinable()) st.sendThread.join();
    if (st.sending || !st.sendDone) return;
    st.sendDone = false;
    st.sendResult = st.sendOutcome;
    if (!st.sentOk) return;
    st.sentOk = false;
    std::erase_if(st.reports, [&](const PendingReport& r) { return r.dir == st.sentDir; });
    st.reportNote[0] = 0;
    // (report_send's words: "Sent. Thank you! (report ID 1a2b3c4d)". The ID is random, made for this one
    // report; its whole length is in the report folder's sent.txt)
    const size_t id = st.sendOutcome.rfind("ID "), end = st.sendOutcome.rfind(')');
    st.sentId = id != std::string::npos && end != std::string::npos && end > id ? st.sendOutcome.substr(id + 3, end - id - 3) : "";
    st.sentNoticeUntil = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    if (st.reports.empty())
    {
        st.reportsOpen = false;
        st.sendResult.clear();   // (shown in the status bar instead)
    }
}

// Whether a waiting report is about this game: its report.txt's "Game: Title (ID region,
// ...)" names the release ID
bool ReportIsFor(const PendingReport& r, const std::string& id)
{
    return !id.empty() && r.game.find("(" + id) != std::string::npos;
}

// The report the hub's game details offer: the newest one about the picked game (the reports
// are newest first). An Angry Birds crash report was shown in Mad World's details as if Mad
// World had the problem. -1: none. The one-game program's reports are all its game's.
int ReportForPicked(const State& st)
{
    if (kGameCount <= 1) return st.reports.empty() ? -1 : 0;
    // the picked game's release ID: st.release is "Name (ID)" (Check, no file read per frame)
    size_t open = st.release.rfind('(');
    if (st.status != DataStatus::Ok || open == std::string::npos || !st.release.ends_with(")")) return -1;
    std::string id = st.release.substr(open + 1, st.release.size() - open - 2);
    for (size_t i = 0; i < st.reports.size(); i++)
        if (ReportIsFor(st.reports[i], id)) return (int)i;
    return -1;
}

// The reports panel: in Help > Reports every waiting report (the newest shown), in a game's
// details only the reports about that game (picked). What a report holds and where it goes are
// shown before anything is sent, and nothing is sent unless the player presses Send.
void DrawReports(State& st, bool picked)
{
    const ImVec4 amber(0.95f, 0.75f, 0.30f, 1), red(0.90f, 0.40f, 0.30f, 1), green(0.45f, 0.80f, 0.40f, 1);
    if (!st.reportsRead)
    {
        st.reports = ReportSend_Pending();
        st.reportsRead = true;
    }
    PollReportSend(st);
    // the chosen game, when it is installed and one this program plays itself
    const GameRelease* rel = st.status == DataStatus::Ok ? Release_Find(Release_InstalledId(st.data)) : nullptr;
    const bool ownGame = rel && rel->gameInfo && !Game_IsExternal(rel->gameInfo);
    const int shown = picked ? ReportForPicked(st) : (st.reports.empty() ? -1 : 0);
    ImGui::SeparatorText("Reports");
    ImGui::PushTextWrapPos(0);
    std::string whyNot;
    const bool canSend = ReportSend_Available(whyNot);
    if (shown >= 0)
    {
        // (a copy: Don't send takes it off the list below)
        const PendingReport r = st.reports[shown];
        // 1. what happened, and when
        const char* headline = r.kind == "crash"     ? "The program crashed"
                               : r.kind == "fatal"   ? "The game stopped with an error"
                               : r.kind == "hang"    ? "The game stopped responding"
                               : r.kind == "build"   ? "Building the game's code failed"
                               : r.kind == "version" ? "The details of your game version are ready to send"
                               : r.kind == "report"  ? "Your report about this game is ready to send"
                                                     : "The last session didn't end normally";
        ImGui::TextColored(amber, "%s%s", headline, r.when.empty() ? "" : (" on " + r.when).c_str());
        // 2. which game, and what the report says went wrong
        if (!r.game.empty()) ImGui::Text("Game: %s", r.game.c_str());
        if (r.kind != "report" && !r.what.empty()) ImGui::Text("What happened: %s", r.what.c_str());
        // 3. why it is worth sending, and what goes with it
        // (an experimental game's report names its recipe: "recipe x")
        const bool experimental = r.game.find("recipe x") != std::string::npos;
        const char* purpose = r.kind == "version" ? "Sending it lets the developers add support for your version of the game."
                              : experimental      ? "Sending it helps the developers fix this and support the game properly."
                                                  : "Sending it helps the developers fix this.";
        ImGui::Text("%s It includes:", purpose);
        for (const std::string& f : r.files) ImGui::BulletText("%s", f.c_str());
        // 4. what is (not) in it, and where it goes
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
        ImGui::TextWrapped("None of the game's files are sent, only facts about them (sizes, checksums, code addresses). "
                           "Paths inside your user folder appear as ~, and your user name is blanked in a minidump "
                           "too (only a cut-off piece of it could remain there). The report goes to the project's "
                           "crash reporting service, Sentry.");
        ImGui::PopStyleColor();
        // 5. the player's own words, if any
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 24);
        ImGui::InputTextWithHint("##reportnote", "What were you doing? (optional)", st.reportNote, sizeof(st.reportNote));
        // 6. send it, drop it, or look at it first
        ImGui::BeginDisabled(st.sending || !canSend);
        if (ImGui::Button(st.sending ? "Sending..." : "Send"))
        {
            if (st.sendThread.joinable()) st.sendThread.join();
            st.sentDir = r.dir;
            st.sendResult.clear();
            st.sendDone = false;
            st.sending = true;
            const fs::path dir = r.dir;
            const std::string note = st.reportNote;
            st.sendThread = std::thread([&st, dir, note] {
                std::string outcome;
                const bool ok = ReportSend_Send(dir, note, outcome);
                st.sentOk = ok;
                st.sendOutcome = outcome;
                st.sendDone = true;
                st.sending = false;   // last: PollReportSend reads the fields above once it sees this
            });
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(st.sending);
        if (ImGui::Button("Don't send"))
        {
            ReportSend_Decline(r.dir);
            std::erase_if(st.reports, [&](const PendingReport& x) { return x.dir == r.dir; });
            st.reportNote[0] = 0;
            st.sendResult.clear();
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Open the folder")) Shell_OpenFolder(r.dir);
        if (!canSend) ImGui::TextColored(red, "Reports can't be sent from here: %s", whyNot.c_str());
        if (!picked && st.reports.size() > 1)
            ImGui::TextDisabled("%d older report%s waiting as well (in crash_reports/).", (int)st.reports.size() - 1,
                                st.reports.size() == 2 ? " is" : "s are");
    }
    else if (!picked)
        ImGui::TextDisabled("No reports are waiting to be sent.");
    // 7. how the last send went (report_send's words)
    if (!st.sendResult.empty())
        ImGui::TextColored(st.sendResult.starts_with("Sent") ? green : red, "%s", st.sendResult.c_str());
    // 8. a report of the chosen game, written now. (Which report is shown is looked up again:
    // Don't send above may have taken it, or the last one, off the list.)
    const int still = picked ? ReportForPicked(st) : (st.reports.empty() ? -1 : 0);
    if (ownGame && (still < 0 || st.reports[still].kind != "report"))
    {
        ImGui::BeginDisabled(st.sending || Building(st));
        if (ImGui::Button("Report a problem with this game..."))
        {
            fs::path dir = ReportSend_MakeGameReport(*rel, st.data.string());
            if (dir.empty())
                st.sendResult = "The report couldn't be written.";
            else
            {
                st.reports.insert(st.reports.begin(), ReportSend_Read(dir));
                st.sendResult.clear();
            }
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::TextDisabled(rel->gameInfo->experimental ? "(tells the developers how this experimental game went for you)"
                                                        : "(you see everything it holds before anything is sent)");
    }
    // 9. who carries the reports
    ImGui::TextDisabled("Crash reporting by Sentry");
    ImGui::SameLine();
    if (ImGui::SmallButton("sentry.io")) Shell_OpenUrl("https://sentry.io");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Sentry sponsors this project's crash reporting.");
    ImGui::PopTextWrapPos();
}

// The hub's Info tab starts with what Dolphin's Info tab shows: the game's facts in two
// columns (title, ID, region, console, where it is installed and from which image)
void DrawGameFacts(State& st)
{
    const GameListEntry* e = nullptr;
    for (const GameListEntry& x : st.list)
        if (!x.data.empty() && x.data == st.data) e = &x;
    if (!e || !ImGui::BeginTable("facts", 2, ImGuiTableFlags_SizingFixedFit)) return;
    // the names fit their text; the values take the rest of the width. A fit-to-content
    // column can't hold wrapped text: wrapped text is as wide as its column, so the column
    // shrank to nothing and the values came out one letter per line.
    ImGui::TableSetupColumn("name", ImGuiTableColumnFlags_WidthFixed);
    ImGui::TableSetupColumn("value", ImGuiTableColumnFlags_WidthStretch);
    auto row = [](const char* name, const std::string& value) {
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TextDisabled("%s", name);
        ImGui::TableNextColumn();
        ImGui::TextWrapped("%s", value.c_str());
    };
    row("Name", e->title);
    // (the disc header's own name, when it differs: "AnimalCrossing" for Animal Crossing)
    if (!e->internalName.empty() && e->internalName != e->title) row("Internal name", e->internalName);
    row("Game ID", e->id);
    row("Region", e->region.empty() ? "?" : e->region);
    row("Console", e->console);
    row("Status", e->status);
    if (!e->compat.empty())
    {
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TextDisabled("Compatibility");
        ImGui::TableNextColumn();
        ImGui::TextColored(GameList_CompatColor(e->compat), "%s", e->compat.c_str());
    }
    row("Installed in", e->data.string());
    fs::path image = Install_SourceImage(e->data);
    row("Installed from", image.empty() ? "(not recorded)" : image.string());
    ImGui::EndTable();
    if (ImGui::SmallButton("Open the install folder")) Shell_OpenFolder(e->data);
    ImGui::Spacing();
}

// The chosen game's first tab (Play in a one-game program, Info in the hub): its state, what
// can be done about it, the game data tools and its reports
void DrawHome(State& st, bool& play, const std::string& isoPath)
{
    const ImVec4 green(0.45f, 0.80f, 0.40f, 1), amber(0.95f, 0.75f, 0.30f, 1), red(0.90f, 0.40f, 0.30f, 1);
    const float em = ImGui::GetFontSize();
    // 1. a full check that has finished: its findings become the status shown
    if (st.verifyApply && !st.verifying)
    {
        st.verifyApply = false;
        st.status = st.verifyStatus;
        st.problem = st.verifyProblem;
    }
    const bool hub = kGameCount > 1;
    const bool external = UiOtherFamily();
    const RomConsole* rom = UiRom();
    const bool missing = st.status == DataStatus::Missing;
    const bool busy = st.verifying || Building(st);
    const GameRelease* rel = missing ? nullptr : Release_Find(Release_InstalledId(st.data));
    // 2. the hub: the game's facts first, and a pointer to a waiting report about it
    if (hub)
    {
        DrawGameFacts(st);
        if (int r = st.reportsRead ? ReportForPicked(st) : -1; r >= 0 && st.reports[r].kind != "report")
            ImGui::TextColored(amber, "Something went wrong with this game last time: see Reports below.");
    }
    ImGui::PushTextWrapPos(0);
    // 3. what state the game data is in
    switch (st.status)
    {
    case DataStatus::Ok: ImGui::TextColored(green, "Installed: %s", st.release.c_str()); break;
    case DataStatus::Missing: ImGui::TextColored(red, "Not installed yet."); break;
    case DataStatus::Corrupt: ImGui::TextColored(red, "The installed data is damaged: %s", st.problem.c_str()); break;
    case DataStatus::OtherVersion:
    {
        ImGui::TextColored(red, "Unrecognised game copy: %s", st.problem.c_str());
        ImGui::TextWrapped("Its code isn't the same as the supported version's, so it can't be built yet. Sending its "
                           "details helps get it added: they are worked out here on your PC and hold only code "
                           "addresses and checksums.");
        if (st.build.running && st.build.kind == GameBuildState::Kind::Layout)
        {
            // no count while it works: a moving bar
            ImGui::ProgressBar(-1.0f * (float)ImGui::GetTime(), ImVec2(em * 24, 0), "");
            ImGui::TextDisabled("Working out the details (about a minute)...");
        }
        else
        {
            std::string why;
            const bool can = GameBuild_Available(why);
            ImGui::BeginDisabled(!rel || !rel->gameInfo || Building(st) || st.sending || !can);
            if (ImGui::Button("Send the details of my version..."))
            {
                std::string error;
                if (!GameBuild_StartLayout(*rel->gameInfo, error))
                {
                    // the layout couldn't be worked out: a report without it
                    LOG_WARN("launcher: version details not worked out ({}); offering the report without them", error);
                    OfferReport(st, ReportSend_MakeVersionReport(*rel, st.data.string(), st.problem));
                }
            }
            ImGui::EndDisabled();
            ImGui::TextDisabled("You see what the report holds before it is sent.");
        }
        break;
    }
    }
    // (played, and its console wouldn't: what it said, until it is played, built or installed again)
    if (const auto it = st.refused.find(st.data); it != st.refused.end())
    {
        ImGui::TextColored(amber, "The game didn't start:");
        ImGui::TextWrapped("%s", it->second.c_str());
    }
    // 4. building the game's code, when it can or has to be done; else why it can't play
    const bool codeBuildShown = BuildingShown(st) && st.build.kind == GameBuildState::Kind::Code;
    const bool buildPrompt = st.canBuild || st.outdated || st.moduleDump || codeBuildShown;
    if (buildPrompt) DrawBuild(st);
    else if (!st.unplayableReason.empty()) ImGui::TextColored(red, "%s", st.unplayableReason.c_str());
    else if (st.interpreted && st.status == DataStatus::Ok)
        ImGui::TextWrapped("This game plays as it is: there is nothing to build. (\"Use the game's compiled code\" in its settings "
                           "builds its code first. For a big game that takes long, and it isn't faster yet.)");
    // 5. files a build kept for quicker rebuilds, when they take a lot of room
    static std::string cacheError;
    if (st.cacheGame && st.cacheBytes >= (256ull << 20) && !st.build.running)
    {
        ImGui::TextDisabled("Kept for quicker rebuilds: %.1f GB of build files.", st.cacheBytes / (1024.0 * 1024.0 * 1024.0));
        ImGui::SameLine();
        if (ImGui::SmallButton("Remove them"))
        {
            if (GameBuild_ClearCache(*st.cacheGame, cacheError))
            {
                st.cacheBytes = 0;
                cacheError.clear();
            }
        }
    }
    if (!cacheError.empty()) ImGui::TextColored(red, "The build files couldn't be removed: %s", cacheError.c_str());
    // 6. where the data is (the hub shows it in the facts)
    if (!hub) ImGui::TextDisabled("Game data: %s", PathUtf8(st.data).c_str());
    // 7. what it plays with
    if (st.status == DataStatus::Ok && external)
        ImGui::TextWrapped("Its settings are on the Settings tab (graphics, controllers, sound and the console's own "
                           "options); its saves are in its game folder's saves folder.");
    else if (st.status == DataStatus::Ok)
    {
        std::vector<std::string> mods = SettingsUI_ActiveMods();
        if (mods.empty())
            ImGui::TextDisabled("Mods: none (the Mods tab adds them)");
        else
        {
            ImGui::Text("Mods switched on: %d", (int)mods.size());
            for (const std::string& m : mods) ImGui::BulletText("%s", m.c_str());
        }
        if (st.unplayableReason.empty() && GameOptions_PresetCount()) SettingsUI_DrawVersionPicker();
    }
    // 8. a one-game program's Play button (it has the keyboard when the window opens)
    if (!hub)
    {
        const bool ready = st.status == DataStatus::Ok && st.unplayableReason.empty() && !busy;
        ImGui::Spacing();
        ImGui::BeginDisabled(!ready);
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        if (ImGui::Button("Play", ImVec2(em * 10, em * 2.4f))) play = true;
        ImGui::EndDisabled();
    }
    // 9. mod releases made from this disc
    if (!external) DrawModSetup(st);
    // 10. installing, checking and rebuilding
    ImGui::SeparatorText("Game data");
    ImGui::BeginDisabled(busy);
    if (ImGui::Button(missing ? "Install from a disc image..." : rom ? "Reinstall from the game file..." : "Reinstall from a disc image...")) RunInstall(st, isoPath, missing);
    ImGui::SameLine();
    ImGui::BeginDisabled(missing);
    if (ImGui::Button("Verify game files")) StartVerify(st);
    ImGui::EndDisabled();
    // (an Xbox / Xbox 360 game's library too, from the player's own build kit, but not while the
    // developer option plays its own program instead)
    if (st.status == DataStatus::Ok && rel && rel->gameInfo && !External_DevProgram(*rel->gameInfo) &&
        !buildPrompt && !st.interpreted)
    {
        std::string why;
        const bool available = GameBuild_Available(why);
        const bool can = available && !BuildQueue_Active();
        ImGui::SameLine();
        ImGui::BeginDisabled(!can);
        if (ImGui::Button("Build the code again"))
        {
            std::string error;
            if (GameBuild_Start(*rel->gameInfo, error, ModsUI_CodeMods())) st.buildResult.clear();
            else if (!AskForMissingKey(st, error, false)) st.buildResult = error;
        }
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        {
            if (can) ImGui::SetTooltip("Builds the game's code again from the installed disc; nothing is downloaded.\nMost games take a few minutes, the largest can take an hour.");
            else if (!available) ImGui::SetTooltip("It can't be built here: %s", why.c_str());
            else ImGui::SetTooltip("Build all games is running.");
        }
    }
    ImGui::EndDisabled();
    if (!buildPrompt && !st.buildResult.empty()) ImGui::TextColored(red, "The build failed: %s", st.buildResult.c_str());
    if (st.verifying)
    {
        // how far the check is, in MB, and a way to stop it
        const uint64_t done = st.verifyProgress.done, total = st.verifyProgress.total;
        std::string label = std::format("{} / {} MB", done >> 20, total >> 20);
        ImGui::ProgressBar(total ? (float)done / (float)total : 0.0f, ImVec2(em * 24, 0), label.c_str());
        ImGui::SameLine();
        if (ImGui::Button("Cancel##check")) st.verifyProgress.cancel = true;
    }
    else if (!st.fileCheckOutcome.empty())
        ImGui::Text("%s", st.fileCheckOutcome.c_str());
    // 11. what it installs from, and what the checks cover
    {
        std::string formats = AppInfo::kHasWii ? "ISO, WBFS, RVZ, WIA" : AppInfo::kHasGameCube ? "ISO, RVZ, WIA" : "ISO";
        if (AppInfo::kHasXbox360 || AppInfo::kHasXbox)
            formats += std::string(", or the folder of an extracted Xbox disc (its ") +
                       (AppInfo::kHasXbox360 && AppInfo::kHasXbox ? "default.xex or default.xbe"
                        : AppInfo::kHasXbox360                    ? "default.xex"
                                                                  : "default.xbe") +
                       ")";
        std::string text = "Disc images it installs from: " + formats + ". The image isn't needed once the game is installed.";
        if (rom) text = "The game file isn't needed once the game is installed: the hub keeps a copy.";
        if (!external) text += " The file checks cover only the installed game files; mods are layered over them while the game runs, so they are not checked.";
        ImGui::TextDisabled("%s", text.c_str());
    }
    // 12. a console key, asked for when a disc needs it (the hub asks from its own window)
    if (KeyConsoles())
        if (!hub) DrawKeyPrompt(st, play, isoPath);
    // 13. reports about this game
    DrawReports(st, true);
    // 14. how it is played
    ImGui::SeparatorText("Controls");
    if (rom)
        ImGui::TextDisabled("The D-pad or the left stick moves; A or B is the console's A, X or Y its B, Start is Start and "
                            "Back is Select. This console's games share the Xbox games' controller mappings: for another one, "
                            "set port 1 in Options > Controllers > Xbox Controllers.");
    else if (external)
        ImGui::TextDisabled("Your controllers work as Xbox controllers in this game; a port can have its own mapping "
                            "in Options > Controllers > Xbox Controllers.");
    else if (UiWii())
        ImGui::TextDisabled("The game plays in a window of its own; this one stays open for its settings. "
                            "On an Xbox-style controller, holding View and Start together gives the Wii Remote's HOME button.");
    else
        ImGui::TextDisabled("The game plays in a window of its own; this one stays open for its settings.");
    ImGui::PopTextWrapPos();
}
void OpenConfiguration(State& st);   // (Options > Settings, further down)
void OpenConsoles(State& st, const std::string& console);   // (Options > Settings, further down)

// Fullscreen for the game: inside this window, this window goes fullscreen (the game is told,
// so its own F11 toggles from there); in its own window, that one does
void ToggleGameFullscreen()
{
    if (HubGame_Embedded())
    {
        bool on = !UiWindow_Fullscreen();
        UiWindow_SetFullscreen(on);
        HubGame_Send(on ? "fullscreen-is 1" : "fullscreen-is 0");
    }
    else
        HubGame_Send("fullscreen");
}

// For a game shown inside the hub's window through shared textures (ui/embed_view.h).
// s_gameKeys: whether that game gets the keyboard. Clicking the game's picture hands it over, clicking
// elsewhere in the hub takes it back; it starts out true when the game starts.
// s_gameHadKeys: the value of the previous frame. While the game holds the keyboard, ImGui's keyboard
// navigation in the hub is switched off: this window has the OS keyboard focus, so Space or Enter
// would otherwise press hub buttons.
bool s_gameKeys = true;
bool s_gameHadKeys = false;
ImVec2 s_gameAt, s_gameSize;   // where the game's picture is (screen pixels; the hub test's "cursor:" step)

// The game's newest frame where the game area is, and what the game needs to know about it: its
// size (the game renders at exactly that size, letterboxed and cropped itself), the keyboard
// focus and the cursor over it; Display > Mouse cursor and Alt+Enter, which its own window did
void DrawSharedGame(ImVec2 at, ImVec2 size, HWND hwnd)
{
    ImGuiIO& io = ImGui::GetIO();
    s_gameAt = at;
    s_gameSize = size;
    int w = 0, h = 0;
    auto* frame = EmbedView_Frame(w, h);
    ImGui::SetCursorScreenPos(at);
    if (frame) ImGui::Image((ImTextureID)(intptr_t)frame, size);
    else
    {
        // (the game starting: no frame yet)
        ImGui::InvisibleButton("##gamestarting", ImVec2(std::max(1.0f, size.x), std::max(1.0f, size.y)));
        ImGui::GetWindowDrawList()->AddRectFilled(at, ImVec2(at.x + size.x, at.y + size.y), IM_COL32(0, 0, 0, 255));
        const char* text = "Starting the game...";
        ImVec2 ts = ImGui::CalcTextSize(text);
        ImGui::GetWindowDrawList()->AddText(ImVec2(at.x + (size.x - ts.x) / 2, at.y + (size.y - ts.y) / 2), IM_COL32(200, 200, 200, 255), text);
    }
    bool hovered = ImGui::IsItemHovered();
    // no new frame for a while and not paused: say so over the last one (the game is busy or
    // stuck; the hub itself goes on, and Stop ends it)
    if (frame && (HubGame_Ending() || (!HubGame_Paused() && EmbedView_SecondsSinceFrame() > 3)))
    {
        const char* text = HubGame_Ending() ? "Waiting for the game to save and end..."
                                            : "The game hasn't drawn anything for a while (busy or stuck). Stop ends it.";
        ImVec2 ts = ImGui::CalcTextSize(text);
        ImVec2 p0(at.x + (size.x - ts.x) / 2 - 12, at.y + 16), p1(p0.x + ts.x + 24, p0.y + ts.y + 12);
        ImGui::GetWindowDrawList()->AddRectFilled(p0, p1, IM_COL32(0, 0, 0, 200), 6);
        ImGui::GetWindowDrawList()->AddText(ImVec2(p0.x + 12, p0.y + 6), IM_COL32(240, 200, 80, 255), text);
    }
    // the game has a webcam open: a small badge in the picture's top-right corner, always; one
    // click turns the camera off at once (camera_ui.h; Ctrl+Shift+C too)
    bool badgeClicked = false;
    if (HubGame_CameraOn())
    {
        const char* text = "  Camera on  (click: off)";
        const ImVec2 ts = ImGui::CalcTextSize(text);
        const ImVec2 p1(at.x + size.x - 10, at.y + 10), p0(p1.x - ts.x - 12, p1.y + ts.y + 8);
        const ImVec2 lo(p0.x, p1.y), hi(p1.x, p0.y);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(lo, hi, IM_COL32(0, 0, 0, 190), 5);
        dl->AddCircleFilled(ImVec2(lo.x + 9, lo.y + (hi.y - lo.y) / 2), 4.0f, IM_COL32(235, 70, 60, 255));
        dl->AddText(ImVec2(lo.x + 6, lo.y + 4), IM_COL32(245, 245, 245, 255), text);
        const ImVec2 mouse = io.MousePos;
        const bool over = mouse.x >= lo.x && mouse.x <= hi.x && mouse.y >= lo.y && mouse.y <= hi.y;
        if (over) ImGui::SetTooltip("The webcam (%s) plays player 1. Click to turn it off; the controls play on.", HubGame_CameraName().c_str());
        if (over && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
        {
            HubGame_Send("camera-off");
            badgeClicked = true;
        }
    }
    if (badgeClicked) {}   // (the click was the badge's, not the game's)
    else if (hovered && (ImGui::IsMouseClicked(ImGuiMouseButton_Left) || ImGui::IsMouseClicked(ImGuiMouseButton_Right)))
        s_gameKeys = true;
    else if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) || ImGui::IsMouseClicked(ImGuiMouseButton_Right))
        s_gameKeys = false;
    bool foreground = true;
#ifdef _WIN32
    foreground = GetForegroundWindow() == hwnd;
#else
    (void)hwnd;
#endif
    // (not while a menu, pop-up or text field of the hub's is open)
    bool popup = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
    bool focused = s_gameKeys && foreground && !popup && !io.WantTextInput;
    s_gameHadKeys = focused;
    ImVec2 m = io.MousePos;
    float u = size.x > 0 ? (m.x - at.x) / size.x : 0, v = size.y > 0 ? (m.y - at.y) / size.y : 0;
    EmbedView_Update((int)size.x, (int)size.y, focused, hovered, u, v, (int)m.x, (int)m.y);
    // Display > Mouse cursor over the picture (on movement: hidden after 3 s still; always;
    // never), as the game's own window does, as Dolphin's render widget
    if (hovered)
    {
        static ImVec2 last(-1, -1);
        static uint64_t moved = 0;
        if (m.x != last.x || m.y != last.y)
        {
            last = m;
            moved = Platform_TickMs();
        }
        int mode = g_config.mouseCursor;
        bool show = mode == 1 || (mode == 0 && Platform_TickMs() - moved < 3000);
        if (!show) ImGui::SetMouseCursor(ImGuiMouseCursor_None);
    }
    // Alt+Enter: fullscreen, as in the game's own window (its F11 is the game's hotkey: it reads
    // the keyboard itself while it has it, and asks the hub)
    if (focused && io.KeyAlt && ImGui::IsKeyPressed(ImGuiKey_Enter, false)) ToggleGameFullscreen();
}

// The menu bar (File, Game, Options, View, Help), as in Dolphin's main window
// Where each menu of the menu bar is, on the screen (the hub test's "menu:<name>" step clicks it)
// The consoles that have games in the list, with how many (kConsoleListFrom, consoles.h: from how many
// of them on the list beside the games is shown)
std::map<std::string, int> ConsolesWithGames(const State& st)
{
    std::map<std::string, int> consoles;
    for (const GameListEntry& e : st.list)
        if (!e.console.empty()) consoles[e.console]++;
    return consoles;
}

std::map<std::string, ImVec2> s_menuAt;

// ImGui::BeginMenu, remembering where the menu's title is
bool Menu(const char* name)
{
    bool open = ImGui::BeginMenu(name);
    ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
    s_menuAt[name] = ImVec2((a.x + b.x) / 2, (a.y + b.y) / 2);
    return open;
}

void DrawMenuBar(State& st, bool& play, const std::string& isoPath, bool hub)
{
    if (!ImGui::BeginMenuBar()) return;
    bool busy = st.verifying || Building(st);
    if (Menu("File"))
    {
        if (ImGui::MenuItem(hub ? "Install a game..." : st.status == DataStatus::Missing ? "Install from a disc image..." : "Reinstall from a disc image...", nullptr, false, !busy))
            RunInstall(st, isoPath, hub || st.status == DataStatus::Missing);
        if (hub && ImGui::MenuItem("Install a game's folder...", nullptr, false, !busy)) PickGameFolder(st, isoPath);
        if (hub && ImGui::MenuItem("Game folders...")) st.foldersOpen = true;
        if (hub && ImGui::MenuItem("Refresh game list", "F5", false, !busy))
        {
            Rescan(st);
            Library_StartScan();
        }
        if (ImGui::MenuItem("Open the program's folder")) Shell_OpenFolder(Platform_UserDir());
        ImGui::Separator();
        if (ImGui::MenuItem("Quit")) s_quit = true;
        ImGui::EndMenu();
    }
    if (Menu("Game"))
    {
        // the chosen game's Properties window (the hub), at one of its tabs
        bool chosen = st.status != DataStatus::Missing || !st.chosenImage.empty();
        if (hub && ImGui::MenuItem("Properties", nullptr, false, chosen)) { st.propsOpen = true; st.showTab = 0; }
        if (ImGui::MenuItem("Settings", nullptr, false, st.status == DataStatus::Ok && st.chosenImage.empty()))
        {
            st.showTab = 1;
            st.propsOpen = hub;
        }
        bool hasMods = UiGcWii() && !UiExternal();
        if (ImGui::MenuItem("Mods", nullptr, false, st.status == DataStatus::Ok && hasMods && st.chosenImage.empty()))
        {
            st.showTab = 2;
            st.propsOpen = hub;
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Reinstall from a disc image...", nullptr, false, !busy && st.status != DataStatus::Missing))
            RunInstall(st, isoPath, false);
        if (ImGui::MenuItem("Verify game files", nullptr, false, !busy && st.status != DataStatus::Missing)) StartVerify(st);
        if (ImGui::MenuItem("Open game folder", nullptr, false, st.status != DataStatus::Missing)) Shell_OpenFolder(st.data);
        // (Dolphin's game menu "Open GameCube Save Folder" / "Open Wii Save Folder"; every
        // game's saves and importing are in Tools > Save Manager)
        if (hub && !UiOtherFamily() && ImGui::MenuItem("Open save folder", nullptr, false, st.status == DataStatus::Ok && UiGcWii()))
        {
            std::vector<SaveImportGame> games = SaveImport_Games(
                { st.data }, nullptr, [](const fs::path& install) -> fs::path {
                    const GameRelease* r = Release_Find(Release_InstalledId(install));
                    return (r && r->gameInfo ? GameFolder_Of(*r->gameInfo) : install.parent_path().parent_path()) / "nand";
                });
            if (!games.empty())
            {
                std::error_code ec;
                fs::path dir = SaveImport_SaveFolder(games[0]);
                fs::create_directories(dir, ec);   // (a game not played yet has no saves folder)
                Shell_OpenFolder(dir);
            }
        }
        // an Xbox or Xbox 360 game's saves: its console family keeps them in games\<Name>\saves
        // (family/family.h RA_PATH_SAVES)
        if (hub && UiOtherFamily() && ImGui::MenuItem("Open save folder##xbox", nullptr, false, st.status == DataStatus::Ok))
        {
            if (const GameRelease* r = Release_Find(Release_InstalledId(st.data)); r && r->gameInfo)
            {
                std::error_code ec;
                const fs::path dir = GameFolder_Of(*r->gameInfo) / "saves";
                fs::create_directories(dir, ec);   // (a game not played yet has no saves folder)
                Shell_OpenFolder(dir);
            }
        }
        // (not in Dolphin; Steam ROM Manager and the Heroic and Lutris launchers do the same)
        if (hub && ImGui::MenuItem("Add to Steam", nullptr, false, st.status == DataStatus::Ok && st.unplayableReason.empty()))
            AddToSteam(st);
        ImGui::EndMenu();
    }
    // (no Emulation menu: the toolbar's Play / Pause / Stop / Reset / Fullscreen / Screenshot
    // buttons and the hotkeys do all of it)
    (void)play;
    if (hub && Menu("Options"))
    {
        // the global settings and each console's (a game's Properties > Settings changes it alone)
        if (ImGui::MenuItem("Settings...")) OpenConfiguration(st);
        if (ImGui::MenuItem("Controllers...")) st.controllersOpen = true;
        if (ImGui::MenuItem("Hotkey Settings...")) ControllersUI_OpenHotkeys();
        // (Dolphin's Options > Free Look Settings: the camera's controls; on / off and its
        // type are in the graphics settings)
        if (ImGui::MenuItem("Free Look Settings...")) ControllersUI_OpenFreeLook();
        ImGui::EndMenu();
    }
    if (hub && Menu("Tools"))
    {
        if (ImGui::MenuItem("Build all games...", nullptr, false, !st.verifying)) OpenBuildAll(st);
        if (ImGui::MenuItem("RetroAchievements...")) st.achievementsOpen = true;
        // every installed game's saves, a tab per console, and importing them (Dolphin's
        // Tools > Import Wii Save and Memory Card Manager in one place)
        if (ImGui::MenuItem("Save Manager...")) OpenSaveManager(st);
        // the emulated USB toys of Wii games (Dolphin's Tools > Emulated USB Devices)
        if (ImGui::MenuItem("Skylanders Portal...")) st.skylandersOpen = true;
        if (ImGui::MenuItem("Infinity Base...")) st.infinityOpen = true;
        // the game being played: its command stream and RAM saved for playback without it
        // (gx/fifo_record.h; RecompArch --fifo-play <file> plays one)
        if (ImGui::MenuItem("Start/Stop FIFO Recording", nullptr, false, HubGame_Running())) HubGame_Send("fifo-record");
        ImGui::EndMenu();
    }
    if (hub && Menu("View"))
    {
        if (ImGui::MenuItem("List", nullptr, st.view == GameListView::List)) st.view = GameListView::List;
        if (ImGui::MenuItem("Grid", nullptr, st.view == GameListView::Grid)) st.view = GameListView::Grid;
        // the consoles beside the games, once there are enough of them (DrawConsoleList)
        const bool enough = ConsolesWithGames(st).size() >= kConsoleListFrom;
        if (ImGui::MenuItem("Console list", nullptr, g_config.consoleList && enough, enough))
            Config_ChangeGlobal([on = !g_config.consoleList](Config& c) { c.consoleList = on; });
        if (!enough && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("Shown once you have games of %d consoles or more; with fewer, sort by the Console column.",
                              (int)kConsoleListFrom);
        ImGui::Separator();
        // (Dolphin's "Download Game Covers from GameTDB.com"; ui/covers.h)
        if (ImGui::MenuItem("Box art", nullptr, g_config.gameCovers))
        {
            Config_ChangeGlobal([on = !g_config.gameCovers](Config& c) { c.gameCovers = on; });
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Shows each GameCube and Wii game's case cover in the list and grid, downloaded once "
                              "from art.gametdb.com (as Dolphin does). Off: the disc's own banner.");
        ImGui::EndMenu();
    }
    if (Menu("Help"))
    {
        if (ImGui::MenuItem("Project page")) Shell_OpenUrl("https://github.com/Flankrat/RecompArch");
        if (hub && ImGui::MenuItem("Reports...")) st.reportsOpen = true;
        if (hub && ImGui::MenuItem("Credits...")) st.creditsOpen = true;
#ifndef __ANDROID__
        if (hub)
        {
            // updates from the project's releases (updater.h)
            ImGui::Separator();
            UpdateState us = Updater_State();
            bool working = us == UpdateState::Checking || us == UpdateState::Downloading || us == UpdateState::Preparing;
            if (ImGui::MenuItem("Check for updates...", nullptr, false, !working))
            {
                if (us != UpdateState::Available && us != UpdateState::Ready) Updater_StartCheck(true);
                st.updateOpen = st.updateManual = true;
            }
            if (ImGui::MenuItem("Check for updates at start", nullptr, g_config.checkUpdates))
            {
                Config_ChangeGlobal([on = !g_config.checkUpdates](Config& c) { c.checkUpdates = on; });
            }
        }
#endif
        if (ImGui::MenuItem("Crash reports powered by Sentry")) Shell_OpenUrl("https://sentry.io");
        ImGui::EndMenu();
    }
    ImGui::EndMenuBar();
}

// The hub's toolbar: Play, install, refresh, list/grid, search
void DrawToolbar(State& st, bool& play, const std::string& isoPath)
{
    // the next one beside the last, or on a new line where the window is too narrow for it
    auto beside = [](float w) {
        if (ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x + w <= ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x)
            ImGui::SameLine();
    };
    auto besideButton = [&](const char* label) { beside(ImGui::CalcTextSize(label).x + ImGui::GetStyle().FramePadding.x * 2); };
    bool busy = st.verifying || Building(st);
    bool ready = st.status == DataStatus::Ok && st.unplayableReason.empty() && !busy;
    if (!st.chosenImage.empty())
    {
        // a game folder's game that isn't installed yet: the first button installs it (not an
        // Xbox disc no recipe knows: GameListEntry::unplayable)
        bool unplayable = std::any_of(st.list.begin(), st.list.end(), [&](const GameListEntry& x)
                                      { return x.data.empty() && x.image == st.chosenImage && x.unplayable; });
        ImGui::BeginDisabled(busy || unplayable);
        if (ImGui::Button("Install")) RunInstall(st, st.chosenImage.string(), true, st.chosenImage);
        ImGui::EndDisabled();
    }
    else
    {
        // Dolphin's toolbar: Play, or while a game plays Pause / Stop / Reset / Fullscreen /
        // Screenshot (the hub has no Emulation menu: these are it)
        if (HubGame_Ending())
        {
            // (it saves and ends, which can take a few seconds: Play pressed now starts when it is gone)
            const bool next = play || (HubGame_StartsAgain() && st.data == HubGame_Data());
            ImGui::BeginDisabled(next || !ready);
            if (ImGui::Button("Play")) play = true;
            ImGui::EndDisabled();
            ImGui::SameLine();
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(next ? "Waiting for the game to save and end; then it starts." : "Waiting for the game to save and end...");
        }
        else if (HubGame_Running())
        {
            if (ImGui::Button(HubGame_Paused() ? "Resume" : "Pause")) HubGame_Send(HubGame_Paused() ? "resume" : "pause");
            ImGui::SameLine();
            if (ImGui::Button("Stop")) HubGame_Stop();
            besideButton("Reset");
            if (ImGui::Button("Reset")) HubGame_Reset();
            besideButton("Fullscreen");
            if (ImGui::Button("Fullscreen")) ToggleGameFullscreen();
            besideButton("Screenshot");
            if (ImGui::Button("Screenshot")) HubGame_Send("screenshot");
        }
        else
        {
            ImGui::BeginDisabled(!ready);
            if (ImGui::Button("Play")) play = true;
            ImGui::EndDisabled();
        }
    }
    besideButton("Install a game...");
    ImGui::BeginDisabled(busy);
    if (ImGui::Button("Install a game...")) RunInstall(st, isoPath, true);
    besideButton("Refresh");
    if (ImGui::Button("Refresh") || (ImGui::IsKeyPressed(ImGuiKey_F5, false) && !ImGui::GetIO().WantTextInput))
    {
        Rescan(st);
        Library_StartScan();
    }
    besideButton("Game folders...");
    if (ImGui::Button("Game folders...")) st.foldersOpen = true;
    ImGui::EndDisabled();
    besideButton("Grid view");
    if (ImGui::Button(st.view == GameListView::List ? "Grid view" : "List view"))
        st.view = st.view == GameListView::List ? GameListView::Grid : GameListView::List;
    beside(ImGui::GetFontSize() * 14);
    ImGui::SetNextItemWidth(std::min(ImGui::GetFontSize() * 14, ImGui::GetContentRegionAvail().x));
    ImGui::InputTextWithHint("##search", "Search titles or IDs", st.filter, sizeof(st.filter));
}

// The consoles beside the game list: all games, or one console's. Only consoles with games in the
// list, with how many. Picking one only narrows the list; the chosen game stays chosen.
void DrawConsoleList(State& st, const std::map<std::string, int>& consoles)
{
    ImGui::BeginGroup();
    ImGui::BeginChild("consoles", ImVec2(ImGui::GetFontSize() * 11.5f, -ImGui::GetFrameHeightWithSpacing()), ImGuiChildFlags_Borders | ImGuiChildFlags_NavFlattened);
    auto row = [&](const std::string& console, const char* label, int games) {
        ImGui::PushID(label);
        const bool on = st.console == console;
        if (ImGui::Selectable("##console", on)) st.console = console;
        if (on && st.toConsoles)
        {
            // (at once, not with SetKeyboardFocusHere: that is a request for the next frame, and ImGui drops it
            // when what has the cursor now, the list of games as a whole, is drawn after this)
            ImGui::SetFocusID(ImGui::GetItemID(), ImGui::GetCurrentWindow());
            ImGui::SetNavCursorVisibleAfterMove();
            ImGui::ScrollToItem();
            st.toConsoles = false;
        }
        const bool lit = ImGui::IsItemHovered() || ImGui::IsItemFocused();   // (grey on the bright highlight can't be read)
        // (right click: the console's page)
        if (const ConsoleInfo* c = Console_ByName(console); c && ImGui::BeginPopupContextItem())
        {
            if (ImGui::MenuItem("Settings of this console...")) OpenConsoles(st, c->id);
            if (ImGui::MenuItem("Build all its games...", nullptr, false, !st.verifying)) OpenBuildAll(st, console);
            ImGui::EndPopup();
        }
        // the number at the right, the name cut before it
        const std::string n = std::to_string(games);
        const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
        const float nw = ImGui::CalcTextSize(n.c_str()).x, y = (a.y + b.y - ImGui::GetTextLineHeight()) * 0.5f;
        const float pad = ImGui::GetStyle().ItemSpacing.x * 0.5f;
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->PushClipRect(a, ImVec2(b.x - nw - 2 * pad, b.y), true);
        dl->AddText(ImVec2(a.x + pad, y), ImGui::GetColorU32(ImGuiCol_Text), label);
        dl->PopClipRect();
        dl->AddText(ImVec2(b.x - pad - nw, y), ImGui::GetColorU32(lit ? ImGuiCol_Text : ImGuiCol_TextDisabled), n.c_str());
        ImGui::PopID();
    };
    row("", "All games", (int)st.list.size());
    ImGui::Separator();
    for (const auto& [name, games] : consoles) row(name, name.c_str(), games);   // (a map: by name)
    ImGui::EndChild();
    if (ImGui::Button("Console settings...", ImVec2(ImGui::GetFontSize() * 11.5f, 0)))
    {
        const ConsoleInfo* c = Console_ByName(st.console);
        OpenConsoles(st, c ? c->id : "");
    }
    ImGui::EndGroup();
}

// The same choice in a narrow window (a handheld, half a screen): a drop-down above the games, so they
// keep the width
void DrawConsoleChoice(State& st, const std::map<std::string, int>& consoles)
{
    const float button = ImGui::CalcTextSize("Console settings...").x + ImGui::GetStyle().FramePadding.x * 2 + ImGui::GetStyle().ItemSpacing.x;
    ImGui::SetNextItemWidth(std::min(ImGui::GetFontSize() * 18, ImGui::GetContentRegionAvail().x - button));
    auto label = [](const std::string& name, int games) { return std::format("{} ({})", name, games); };
    const std::string all = label("All games", (int)st.list.size());
    if (ImGui::BeginCombo("##consoles", (st.console.empty() ? all : label(st.console, consoles.at(st.console))).c_str(), ImGuiComboFlags_HeightLarge))
    {
        if (ImGui::Selectable(all.c_str(), st.console.empty())) st.console.clear();
        for (const auto& [name, games] : consoles)
            if (ImGui::Selectable(label(name, games).c_str(), st.console == name)) st.console = name;
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    if (ImGui::Button("Console settings..."))
    {
        const ConsoleInfo* c = Console_ByName(st.console);
        OpenConsoles(st, c ? c->id : "");
    }
}

// The hub's game list; picking a game shows it in the details (Check)
void DrawLibrary(State& st, bool& play)
{
    if (st.list.empty())
    {
        ImGui::TextDisabled(Library_Scanning() ? "Looking through your game folders..." : "No games yet.");
        // (the Xbox hint only in a build with those cores)
        ImGui::TextWrapped("Add the folder your disc images are in with \"Game folders...\": every game in it shows up "
                           "here, and you install one by picking it. Or install a single disc image with \"Install a "
                           "game...\"%s",
                           AppInfo::kHasXbox360 || AppInfo::kHasXbox ? " (Xbox games: the game's folder)." : ".");
        return;
    }
    // the chosen game: the installed one shown in the details, or a game folder's image
    int current = -1;
    for (int i = 0; i < (int)st.list.size(); i++)
        if (st.chosenImage.empty() ? (!st.list[i].data.empty() && st.list[i].data == st.data) : st.list[i].image == st.chosenImage)
            current = i;
    // the consoles beside it; a search looks through every console's games
    const std::map<std::string, int> consoles = ConsolesWithGames(st);
    const bool side = g_config.consoleList && consoles.size() >= kConsoleListFrom;
    if (!side || !consoles.count(st.console)) st.console.clear();   // (its last game is gone, or the list is hidden)
    const bool beside = side && ImGui::GetContentRegionAvail().x >= ImGui::GetFontSize() * 40;
    if (side && !beside)
        DrawConsoleChoice(st, consoles);
    else if (beside)
    {
        DrawConsoleList(st, consoles);
        ImGui::SameLine();
    }
    GameListAction act = GameList_Draw(st.list, current, st.view, st.filter, *st.filter ? "" : st.console.c_str(), 0,
                                       ImGui::GetContentRegionAvail().y);
    // Left from the games goes to the consoles beside them, onto the one chosen. (By itself the cursor
    // finds only what lies beside the middle part of the games, and a list of 5 to 10 consoles ends
    // above it.) From a game only when Left has no other game to go to.
    const bool left = beside && (ImGui::IsKeyPressed(ImGuiKey_LeftArrow) || ImGui::IsKeyPressed(ImGuiKey_GamepadDpadLeft));
    st.toConsoles = beside && ((left && act.framed) || (st.leftFrom && act.inside && ImGui::GetFocusID() == st.leftFrom));
    st.leftFrom = left && act.inside ? ImGui::GetFocusID() : 0;
    bool busy = st.verifying || BuildingShown(st);
    // (no switching while a check or build of the chosen game runs)
    int pick = act.selected >= 0 ? act.selected : act.activated >= 0 ? act.activated : act.properties >= 0 ? act.properties : -1;
    if (pick >= 0 && !busy)
    {
        const GameListEntry& e = st.list[pick];
        if (e.data.empty())
            st.chosenImage = e.image;   // not installed: the details offer to install it
        else
        {
            st.chosenImage.clear();
            if (e.data != st.data)
            {
                st.data = e.data;
                st.fileCheckOutcome.clear();
                Check(st);
            }
        }
    }
    if (act.openFolder >= 0)
    {
        const GameListEntry& e = st.list[act.openFolder];
        Shell_OpenFolder(e.data.empty() ? e.image.parent_path() : e.data);
    }
    // (installing or playing waits for every build, Build all's too)
    bool building = busy || Building(st);
    if (act.activated >= 0 && st.list[act.activated].data.empty() && !st.list[act.activated].unplayable && !building)
    {
        // a game folder's image: install it (it plays from the hub afterwards)
        fs::path image = st.list[act.activated].image;
        RunInstall(st, image.string(), true, image);
        return;
    }
    if (act.properties >= 0)
    {
        st.propsOpen = true;
        st.showTab = 0;
    }
    if (act.activated >= 0 && st.list[act.activated].data == st.data)
    {
        // plays if it can; otherwise its Properties say why (and offer the build)
        if (st.status == DataStatus::Ok && st.unplayableReason.empty() && !building) play = true;
        else
        {
            st.propsOpen = true;
            st.showTab = 0;
        }
    }
}

// Reads the game folders again; what is in the folders just added is then listed ("Games found")
void ShowFoundGames(State& st, const std::vector<fs::path>& added)
{
    st.foundFolders = added;
    st.found.clear();
    st.foundReady = false;
    Library_StartScan();
}

// "Games found": every game file in the folders just added, with what can be done with it
void DrawFoundGames(State& st)
{
    if (st.foundFolders.empty()) return;
    const float em = ImGui::GetFontSize();
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowSize(ImVec2(std::min(em * 46, vp->Size.x * 0.9f), std::min(em * 30, vp->Size.y * 0.8f)), ImGuiCond_Appearing);
    ImGui::SetNextWindowPos(ImVec2(vp->Pos.x + vp->Size.x * 0.5f, vp->Pos.y + vp->Size.y * 0.5f), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowBgAlpha(1.0f);
    bool open = true;
    if (ImGui::Begin("Games found###found", &open, ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoCollapse))
    {
        std::string where;
        for (const fs::path& f : st.foundFolders) where += (where.empty() ? "" : ", ") + PathUtf8(f);
        std::vector<fs::path> ready;
        for (const FoundGame& f : st.found)
            if (f.state == FoundGame::State::Ready) ready.push_back(f.file);
        if (!st.foundReady) ImGui::TextWrapped("Looking through %s...", where.c_str());
        else if (st.found.empty())
            ImGui::TextWrapped("No games were found in %s. RecompArch looks for disc images (ISO, GCM, RVZ, WBFS, WIA, CISO, GCZ) and for "
                               "an Xbox game's folder.", where.c_str());
        else
            ImGui::TextWrapped("%zu ready to install, in %s. Your files are only read, never changed.", ready.size(), where.c_str());
        if (!st.found.empty() &&
            ImGui::BeginTable("found", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_BordersOuter,
                              ImVec2(0, -ImGui::GetFrameHeightWithSpacing())))
        {
            ImGui::TableSetupScrollFreeze(0, 1);
            ImGui::TableSetupColumn("Game", ImGuiTableColumnFlags_WidthStretch, 3);
            ImGui::TableSetupColumn("Console", ImGuiTableColumnFlags_WidthStretch, 1);
            ImGui::TableSetupColumn("What can be done", ImGuiTableColumnFlags_WidthStretch, 1.5f);
            ImGui::TableHeadersRow();
            ImGuiListClipper rows;
            rows.Begin((int)st.found.size());
            while (rows.Step())
                for (int i = rows.DisplayStart; i < rows.DisplayEnd; i++)
                {
                    const FoundGame& f = st.found[i];
                    const std::string file = PathUtf8(f.file);
                    const char* why = f.why.empty() ? FoundGame_Why(f.state) : f.why.c_str();
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    // (the row can be picked only so that the keyboard and a controller get to it: that
                    // scrolls the list, and shows the file and the reason as pointing at it does)
                    ImGui::PushID(i);
                    ImGui::Selectable("##row", false, ImGuiSelectableFlags_SpanAllColumns);
                    if (i == 0 && st.foundCursor)
                    {
                        ImGui::SetKeyboardFocusHere(-1);
                        st.foundCursor = false;
                    }
                    const bool lit = ImGui::IsItemHovered();   // (the row the cursor is on, too)
                    if (lit) ImGui::SetTooltip("%s%s%s", file.c_str(), *why ? "\n" : "", why);
                    ImGui::SameLine(0, 0);
                    ImGui::TextUnformatted(f.title.empty() ? PathUtf8(f.file.filename()).c_str() : f.title.c_str());
                    ImGui::PopID();
                    ImGui::TableNextColumn();
                    ImGui::TextUnformatted(f.console.c_str());
                    ImGui::TableNextColumn();
                    if (f.state == FoundGame::State::Ready)
                        ImGui::TextColored(ImVec4(0.45f, 0.80f, 0.40f, 1), "%s", FoundGame_StateText(f).c_str());
                    else if (lit)
                        ImGui::TextUnformatted(FoundGame_StateText(f).c_str());   // (grey on the highlight can't be read)
                    else
                        ImGui::TextDisabled("%s", FoundGame_StateText(f).c_str());
                }
            ImGui::EndTable();
        }
        if (!ready.empty())
        {
            // (Build all games, with these ticked: the player still chooses and starts it there)
            // (nor while Build all works, also when it is only installing: it would show its running list)
            ImGui::BeginDisabled(st.verifying || Building(st) || BuildQueue_Active() || st.buildAllFinding);
            if (ImGui::Button("Install and build..."))
            {
                OpenBuildAll(st, {}, &ready);
                open = false;
            }
            ImGui::EndDisabled();
            ImGui::SameLine();
        }
        if (ImGui::Button("Close")) open = false;
    }
    ImGui::End();
    if (!open) st.foundFolders.clear();
}

// The key file rows for this program's consoles (key_setup.h): only consoles that need one, one row a key
std::vector<KeySetupRow> KeyFileRows()
{
    std::vector<KeySetupConsole> consoles;
    for (size_t i = 0; i < Consoles_Count(); i++)
        consoles.push_back({ Consoles_At(i).name, Consoles_At(i).needsKey, Consoles_At(i).key });
    return KeySetup_Rows(consoles);
}

// The row of the player's own PlayStation BIOS file (install/player_bios.h), in the key files' window and on the PlayStation's
// page: it says what needs one. The player picks the file; nothing here looks for one. inTable: as a row of the key files' table, so
// that its state and its button stand under theirs; DrawBiosNote, the text for both, comes below the table then
std::string s_biosSaid;   // what the last file that was picked came to
void DrawBiosNote()
{
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TextWrapped("%s", s_biosSaid.empty() ? "Not strictly required, but most bought PlayStation games need a PlayStation BIOS file to start. One for each region can be "
                                                  "added. Homebrew doesn't use it." : s_biosSaid.c_str());
    ImGui::PopStyleColor();
}
void DrawBiosRow(bool inTable)
{
    static std::vector<PlayerBiosInfo> have;
    static double lookedAt = -10;
    const auto next = [&] {
        if (inTable) ImGui::TableNextColumn();
        else ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
    };
    if (ImGui::GetTime() - lookedAt > 2)
    {
        have = PlayerBios_Have();
        lookedAt = ImGui::GetTime();
    }
    ImGui::PushID("ps1bios");
    if (inTable) ImGui::TableNextRow(), ImGui::TableNextColumn();
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("PlayStation BIOS");
    next();
    ImGui::TextColored(have.empty() ? ImVec4(0.92f, 0.36f, 0.30f, 1) : ImVec4(0.45f, 0.80f, 0.40f, 1), "%s", have.empty() ? "No BIOS file" : "Has BIOS file");
    if (!have.empty() && ImGui::IsItemHovered())
    {
        std::string names;
        for (const PlayerBiosInfo& b : have) names += (names.empty() ? "" : "\n") + b.name;
        ImGui::SetTooltip("%s", names.c_str());
    }
    next();
    if (ImGui::Button("Add BIOS file..."))
    {
        s_biosSaid.clear();
        if (fs::path file; Dialog_PickKeyFile(file, "Select your PlayStation BIOS file")) PlayerBios_Add(file, s_biosSaid);
        lookedAt = -10;
    }
    ImGui::PopID();
}

// The same for the player's System Card, which the TurboGrafx-16's CD games need
std::string s_cardSaid;
void DrawCardNote()
{
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TextWrapped("%s", s_cardSaid.empty() ? "TurboGrafx-16 and PC Engine CD games need a System Card file to start; version 3 plays the most games. Games on cards don't use it." : s_cardSaid.c_str());
    ImGui::PopStyleColor();
}
void DrawCardRow(bool inTable)
{
    static bool have = false;
    static double lookedAt = -10;
    const auto next = [&] {
        if (inTable) ImGui::TableNextColumn();
        else ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
    };
    if (ImGui::GetTime() - lookedAt > 2) have = SystemCard_Have(), lookedAt = ImGui::GetTime();
    ImGui::PushID("pcecard");
    if (inTable) ImGui::TableNextRow(), ImGui::TableNextColumn();
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("TurboGrafx-16 System Card");
    next();
    ImGui::TextColored(have ? ImVec4(0.45f, 0.80f, 0.40f, 1) : ImVec4(0.92f, 0.36f, 0.30f, 1), "%s", have ? "Has System Card" : "No System Card");
    next();
    if (ImGui::Button("Add System Card..."))
    {
        s_cardSaid.clear();
        if (fs::path file; Dialog_PickKeyFile(file, "Select your System Card file")) SystemCard_Add(file, s_cardSaid);
        lookedAt = -10;
    }
    ImGui::PopID();
}

// "Set up RecompArch - key files" (the first start's step 1, before the welcome window) and Settings >
// Program > "Key files..." (KEYS-UI.md): every key file this program's consoles need, red "Missing key
// file" / green "Has key file", a button per row that opens the one key prompt (DrawKeyPrompt, which
// checks and keeps the file). The player picks every file; nothing here looks for key files.
// Never shows anything of a key; only its name and has / missing.
void DrawKeyFiles(State& st, bool& play, const std::string& isoPath)
{
    const char* title = st.keyFilesFirst ? "Set up RecompArch - key files###keyfiles" : "Key files###keyfiles";
    if (st.keyFilesOpen)
    {
        ImGui::OpenPopup("###keyfiles");
        st.keyFilesOpen = false;
    }
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    // (as wide as the text wants, never wider than the main window)
    ImGui::SetNextWindowSize(ImVec2(std::min(ImGui::GetFontSize() * 36, vp->Size.x * 0.95f), 0), ImGuiCond_Always);
    ImGui::SetNextWindowSizeConstraints(ImVec2(0, 0), ImVec2(vp->Size.x * 0.95f, vp->Size.y * 0.95f));
    ImGui::SetNextWindowPos(ImVec2(vp->Pos.x + vp->Size.x * 0.5f, vp->Pos.y + vp->Size.y * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    if (!ImGui::BeginPopupModal(title, nullptr, ImGuiWindowFlags_NoSavedSettings)) return;
    // (looked up again once a second and after every change, not every frame)
    static std::vector<KeySetupRow> rows;
    static std::vector<char> have;
    static double lookedAt = -1;
    if (ImGui::GetTime() - lookedAt > 1 || rows.empty())
    {
        rows = KeyFileRows();
        have.clear();
        for (const KeySetupRow& r : rows) have.push_back(PlayerKey_Have(r.key));
        lookedAt = ImGui::GetTime();
    }
    // the text, rows and buttons scroll in their own part, so Skip / Next / Done under them stays in sight in a low
    // window (480x320: before, the window itself scrolled and the button was below its bottom edge)
    const ImGuiStyle& style = ImGui::GetStyle();
    const float footer = ImGui::GetFrameHeightWithSpacing() + style.ItemSpacing.y * 2 + 1;   // (separator + button)
    const float bodyMax = vp->Size.y * 0.95f - ImGui::GetFrameHeight() - style.WindowPadding.y * 2 - footer;
    ImGui::SetNextWindowSizeConstraints(ImVec2(0, 0), ImVec2(FLT_MAX, std::max(bodyMax, ImGui::GetFrameHeight())));
    ImGui::BeginChild("keybody", ImVec2(0, 0), ImGuiChildFlags_AutoResizeY);
    ImGui::PushTextWrapPos(0);
    ImGui::TextWrapped("Some games are encrypted. To install those, RecompArch needs the key file of their console, from "
                       "your own console. You only add each one once; RecompArch keeps a copy. Consoles that don't need "
                       "one aren't listed.");
    if (st.keyFilesFirst)
        ImGui::TextWrapped("You can skip this and add them later in Settings, or when a game asks for one.");
    ImGui::Spacing();
    if (ImGui::BeginTable("keyrows", 3, ImGuiTableFlags_SizingStretchProp))
    {
        for (size_t i = 0; i < rows.size(); i++)
        {
            const PlayerKeyInfo& key = PlayerKey_Info(rows[i].key);
            ImGui::PushID((int)i);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(rows[i].consoles.c_str());
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", key.name);
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            ImGui::TextColored(have[i] ? ImVec4(0.45f, 0.80f, 0.40f, 1) : ImVec4(0.92f, 0.36f, 0.30f, 1), "%s",
                               KeySetup_StatusText(have[i]));
            ImGui::TableNextColumn();
            if (ImGui::Button(KeySetup_ButtonText(have[i])))
            {
                st.keyWhich = rows[i].key;
                st.keyImage.clear();
                st.keyNoGame = true;
                st.keyMsg.clear();
                st.keyOpen = true;
                lookedAt = -1;   // (looked at again once the prompt is done)
            }
            ImGui::PopID();
        }
        if (AppInfo::kHasPlayStation) DrawBiosRow(true);
        if (LibraryConsole_Find("pce")) DrawCardRow(true);
        ImGui::EndTable();
    }
    if (AppInfo::kHasPlayStation) DrawBiosNote();
    if (LibraryConsole_Find("pce")) DrawCardNote();
    ImGui::Spacing();
    if (ImGui::Button("Open keys folder") && !rows.empty())
    {
        const fs::path dir = PlayerKey_Path(rows[0].key).parent_path();
        std::error_code ec;
        fs::create_directories(dir, ec);   // (it may not be there before the first key)
        Shell_OpenFolder(dir);
    }
    ImGui::PopTextWrapPos();
    ImGui::EndChild();
    ImGui::Separator();
    bool anyAdded = false;
    for (char h : have) anyAdded |= h != 0;
    bool close;
    if (st.keyFilesFirst)
    {
        // Skip until something is in place, then Next; either goes on to the welcome window
        close = ImGui::Button(anyAdded ? "Next" : "Skip");
    }
    else close = ImGui::Button("Done");
    // the one key prompt, opened from a row: inside this window, so this one stays open under it
    DrawKeyPrompt(st, play, isoPath);
    if (close)
    {
        ImGui::CloseCurrentPopup();
        if (st.keyFilesFirst) st.welcomeOpen = true;   // (step 2: the games folder)
        st.keyFilesFirst = false;
        rows.clear();
    }
    ImGui::EndPopup();
}

// The hub's first start: what it does and the two ways to get games into it (a folder of
// disc images, recommended, or one image), like Dolphin's empty game list asking for a folder
void DrawWelcome(State& st, const std::string& isoPath)
{
    if (st.welcomeOpen)
    {
        ImGui::OpenPopup("Welcome to RecompArch");
        st.welcomeOpen = false;
    }
    ImGui::SetNextWindowSize(ImVec2(ImGui::GetFontSize() * 36, 0), ImGuiCond_Appearing);
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(vp->Pos.x + vp->Size.x * 0.5f, vp->Pos.y + vp->Size.y * 0.5f), ImGuiCond_Appearing,
                            ImVec2(0.5f, 0.5f));
    if (!ImGui::BeginPopupModal("Welcome to RecompArch", nullptr,
                                ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize))
        return;
    ImGui::PushTextWrapPos(ImGui::GetFontSize() * 35);
    ImGui::TextWrapped("RecompArch runs the GameCube and Wii games you own, and some Xbox and Xbox 360 games. You "
                       "provide the disc images (GameCube and Wii: GCZ, CISO, WBFS, WIA, RVZ or ISO; Xbox and Xbox 360: "
                       "ISO); no games are included.");
    ImGui::Spacing();
    ImGui::TextWrapped("Choose the folder your disc images are in: every game in it (and in its subfolders) "
                       "shows up in the list, and you install one by picking it there. Your images are only "
                       "read, never changed. You can add more folders later with \"Game folders...\".");
    ImGui::Spacing();
    if (ImGui::Button("Choose your disc image folder..."))
    {
        fs::path dir;
        if (Dialog_PickFolder(dir, "Pick the folder with your disc images"))
        {
            Library_SetFolders({ dir }, true);
            ShowFoundGames(st, { dir });
            ImGui::CloseCurrentPopup();
        }
    }
    ImGui::Spacing();
    ImGui::TextDisabled("Or install a single game from one disc image:");
    if (ImGui::Button("Install one game..."))
    {
        ImGui::CloseCurrentPopup();
        RunInstall(st, isoPath, true);
    }
    ImGui::SameLine();
    if (ImGui::Button("Install a game's folder..."))
    {
        ImGui::CloseCurrentPopup();
        PickGameFolder(st, isoPath);
    }
    ImGui::SameLine();
    if (ImGui::Button("Not now")) ImGui::CloseCurrentPopup();
    ImGui::PopTextWrapPos();
    ImGui::EndPopup();
}

// The "Game folders" window: the folders of disc images the game list shows (library.h)
void DrawGameFolders(State& st)
{
    if (st.foldersOpen)
    {
        ImGui::OpenPopup("Game folders");
        st.foldersOpen = false;
    }
    ImGui::SetNextWindowSize(ImVec2(ImGui::GetFontSize() * 34, 0), ImGuiCond_Appearing);
    if (!ImGui::BeginPopupModal("Game folders", nullptr, ImGuiWindowFlags_NoSavedSettings)) return;
    static std::vector<fs::path> folders;
    static bool subfolders = true, loaded = false;
    if (!loaded)
    {
        folders = Library_Folders();
        subfolders = Library_Subfolders();
        loaded = true;
    }
    ImGui::TextWrapped("Every game in these folders shows in the list. Installing one copies its files into the hub; "
                       "your disc images are only read.");
    ImGui::Spacing();
    int remove = -1;
    for (int i = 0; i < (int)folders.size(); i++)
    {
        ImGui::PushID(i);
        if (ImGui::SmallButton("Remove")) remove = i;
        ImGui::SameLine();
        ImGui::TextUnformatted(folders[i].string().c_str());
        ImGui::PopID();
    }
    if (remove >= 0) folders.erase(folders.begin() + remove);
    if (folders.empty()) ImGui::TextDisabled("No folders yet.");
    ImGui::Spacing();
    if (ImGui::Button("Add a folder..."))
    {
        fs::path dir;
        if (Dialog_PickFolder(dir, "Pick a folder with your disc images") &&
            std::find(folders.begin(), folders.end(), dir) == folders.end())
            folders.push_back(dir);
    }
    ImGui::SameLine();
    ImGui::Checkbox("Search subfolders too", &subfolders);
    ImGui::Separator();
    if (ImGui::Button("OK", ImVec2(ImGui::GetFontSize() * 6, 0)))
    {
        const std::vector<fs::path> before = Library_Folders();
        std::vector<fs::path> added;
        for (const fs::path& f : folders)
            if (std::find(before.begin(), before.end(), f) == before.end()) added.push_back(f);
        Library_SetFolders(folders, subfolders);
        ShowFoundGames(st, added);
        loaded = false;
        ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancel", ImVec2(ImGui::GetFontSize() * 6, 0)))
    {
        loaded = false;
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
    (void)st;
}

// A game folder's image of a game that isn't installed: what it is, and Install
void DrawNotInstalled(State& st, const std::string& isoPath)
{
    const GameListEntry* e = nullptr;
    for (const GameListEntry& x : st.list)
        if (x.data.empty() && x.image == st.chosenImage) e = &x;
    if (!e) { st.chosenImage.clear(); return; }
    // the title, larger and in the accent colour
    ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 1.6f);
    ImGui::TextColored(ImGui::GetStyleColorVec4(ImGuiCol_CheckMark), "%s", e->title.c_str());
    ImGui::PopFont();
    ImGui::TextDisabled("%s  |  %s  |  %s", e->console.c_str(), e->region.empty() ? "?" : e->region.c_str(), e->id.c_str());
    if (!e->internalName.empty() && e->internalName != e->title) ImGui::TextDisabled("Internal name: %s", e->internalName.c_str());
    ImGui::Spacing();
    ImGui::TextWrapped("Not installed. Found in your game folders: %s", e->image.string().c_str());
    if (e->unplayable)
    {
        // An Xbox disc with no recipe: no program variant can run it, so installing would be pointless.
        // A notice listing the supported Xbox games (Game_XboxList()) is shown instead. Before, the Install
        // button failed on such a disc with an error that listed all supported games.
        std::string xbox = Game_XboxList();
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.95f, 0.75f, 0.30f, 1));
        ImGui::TextWrapped("RecompArch can't play this Xbox game: unlike GameCube and Wii games, an Xbox game can't be "
                           "tried without being added to RecompArch first.");
        ImGui::PopStyleColor();
        if (!xbox.empty()) ImGui::TextDisabled("The Xbox games it plays: %s", xbox.c_str());
        (void)isoPath;
        return;
    }
    if (!e->needsKey.empty())
    {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.95f, 0.75f, 0.30f, 1));
        ImGui::TextWrapped("%s", FoundGame_KeyWhy(e->needsKey).c_str());
        ImGui::PopStyleColor();
    }
    if (e->experimental)
    {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.95f, 0.75f, 0.30f, 1));
        if (Rom_IsId(e->id)) ImGui::TextWrapped("%s games are new in RecompArch (experimental).", e->console.c_str());
        else ImGui::TextWrapped("This game isn't supported yet: installing it lets you try it (experimental).");
        ImGui::PopStyleColor();
    }
    ImGui::Spacing();
    bool busy = st.verifying || Building(st);
    ImGui::BeginDisabled(busy);
    if (ImGui::Button("  Install  ", ImVec2(ImGui::GetFontSize() * 10, ImGui::GetFontSize() * 2.4f)))
        RunInstall(st, e->image.string(), true, e->image);
    ImGui::EndDisabled();
    ImGui::TextDisabled("Installing copies the game's files into the hub; the image is only read.");
    (void)isoPath;
}

// Which settings host: the playing game's settings (Configuration's global ones, or its own
// in its Properties) are passed to it as they change, and mark what needs a restart
SettingsHost HostFor(const State& st, bool global)
{
    if (!HubGame_Running()) return SettingsHost::Launcher;
    return global || st.data == HubGame_Data() ? SettingsHost::InGame : SettingsHost::Launcher;
}

// Properties > Graphics Mods (Dolphin's game Properties tab): the game's graphics mods
// (gx/graphics_mods.h: Dolphin's built-in ones for it, the player's own in the game's
// graphic_mods folder and Dolphin's Load/GraphicMods), each turned on or off for this game
void DrawGraphicsMods(State& st)
{
    // the game's ID and folder, from its install
    const GameRelease* r = Release_Find(Release_InstalledId(st.data));
    if (!r || !r->gameInfo)
    {
        ImGui::TextDisabled("Install the game first.");
        return;
    }
    const std::string gameId = r->gameId;
    const fs::path folder = GameFolder_Of(*r->gameInfo);
    // (the list read again when the tab opens, for another game, or after a change)
    static std::vector<GraphicsModInfo> s_list;
    static std::string s_listedFor;
    static bool s_dirty = true;
    if (s_dirty || s_listedFor != gameId || ImGui::IsWindowAppearing())
    {
        s_list = GraphicsMods_List(gameId, folder);
        s_listedFor = gameId;
        s_dirty = false;
    }
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TextWrapped("Dolphin's graphics mods for this game: fixes and changes to what it draws. A change applies "
                       "while the game plays.");
    ImGui::PopStyleColor();
    if (!g_config.graphicsMods)
        ImGui::TextColored(ImVec4(0.95f, 0.75f, 0.3f, 1),
                           "Graphics mods are off (Settings > Display > Graphics mods): none of these is used until "
                           "that's on.");
    if (ImGui::Button("Open the mods folder"))
    {
        std::error_code ec;
        fs::create_directories(GraphicsMods_UserDir(folder), ec);
        Shell_OpenFolder(GraphicsMods_UserDir(folder));
    }
    ImGui::SameLine();
    if (ImGui::Button("Refresh")) s_dirty = true;
    ImGui::SameLine();
    ImGui::TextDisabled("(your own, in Dolphin's format)");
    ImGui::Separator();
    if (s_list.empty()) ImGui::TextDisabled("No graphics mods for this game (%s).", gameId.c_str());
    for (size_t i = 0; i < s_list.size(); i++)
    {
        GraphicsModInfo& m = s_list[i];
        ImGui::PushID((int)i);
        bool on = m.enabled;
        ImGui::BeginDisabled(!m.unsupported.empty() && !on);
        if (ImGui::Checkbox("##on", &on))
        {
            if (GraphicsMods_SetEnabled(gameId, folder, m.source, m.path, on)) m.enabled = on;
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::TextUnformatted(m.title.c_str());
        ImGui::SameLine();
        // (where it's from: built in, the player's own, Dolphin's user folder)
        ImGui::TextDisabled("%s%s", m.author.empty() ? "" : ("by " + m.author + "  ").c_str(),
                            m.source == "system" ? "built in" : m.source == "user" ? "your own" : "from Dolphin");
        ImGui::Indent(ImGui::GetFrameHeightWithSpacing());
        if (!m.description.empty()) ImGui::TextWrapped("%s", m.description.c_str());
        if (!m.unsupported.empty()) ImGui::TextColored(ImVec4(0.90f, 0.40f, 0.30f, 1), "Needs %s.", m.unsupported.c_str());
        else if (m.nothingToDo)
        {
            // (wrapped: TextDisabled doesn't wrap)
            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
            ImGui::TextWrapped("Nothing to do in this game: it acts on what a game's own mod marks (bloom, depth of field, "
                               "the HUD), and no mod here marks any for this game.");
            ImGui::PopStyleColor();
        }
        ImGui::Unindent(ImGui::GetFrameHeightWithSpacing());
        ImGui::Spacing();
        ImGui::PopID();
    }
}

// The chosen game: its title, then the Play / Settings / Mods tabs
void DrawDetails(State& st, bool& play, const std::string& isoPath, const char* screenshotTabName, int frames)
{
    if (!st.chosenImage.empty())
    {
        DrawNotInstalled(st, isoPath);
        return;
    }
    // the chosen game's list entry (the hub): its title even when this program can't load it
    const GameListEntry* entry = nullptr;
    for (const GameListEntry& e : st.list)
        if (e.data == st.data) entry = &e;
    // the title, larger and in the accent colour: the list's name for it, else the game's own,
    // else the program's
    const char* title = entry ? entry->title.c_str() : Game_Current() ? Game_Current()->title : AppInfo::kTitle;
    ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 1.6f);
    ImGui::TextColored(ImGui::GetStyleColorVec4(ImGuiCol_CheckMark), "%s", title);
    ImGui::PopFont();
    if (entry && kGameCount > 1)
        ImGui::TextDisabled("%s  |  %s  |  %s", entry->console.c_str(), entry->region.c_str(), entry->id.c_str());
    else
        ImGui::TextDisabled("Recompiled to run natively on PC");
    static int selected = 0;   // the tab open last frame (for the controller's L1 / R1)
    if (ImGui::BeginTabBar("details"))
    {
        // mods: GameCube and Wii games only (another core's program has no mods yet)
        bool mods = UiGcWii() && !UiExternal();
        if (!mods && selected >= 2) selected = 0;
        int pick = SettingsUI_PadTab(selected, mods ? 4 : 2, true);
        // a tab asked for from the menu or the list (st.showTab)
        if (st.showTab >= 0 && (st.showTab < 2 || mods)) pick = st.showTab;
        st.showTab = -1;
        // (the hub's Properties window: its first tab is the game's info, not a place to play from)
        if (SettingsUI_TabItem(kGameCount > 1 ? "Info" : "Play", 0, pick))
        {
            selected = 0;
            DrawHome(st, play, isoPath);
            ImGui::EndTabItem();
        }
        // (test aid: RECOMP_UI_SHOT_TAB=settings opens this one in the first frames)
        if (SettingsUI_TabItem("Settings", 1, pick, frames < 2 && screenshotTabName && !strcmp(screenshotTabName, "settings")))
        {
            selected = 1;
            if (kGameCount > 1)
            {
                ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
                ImGui::TextWrapped("This game's settings: a change here is for this game only (marked \"this game\"). Settings "
                                   "for every game of its console, or for all games, are in Options > Settings.");
                ImGui::PopStyleColor();
            }
            SettingsUI_DrawGame(HostFor(st, false));
            ImGui::EndTabItem();
        }
        // (test aid: RECOMP_UI_SHOT_TAB=mods)
        if (mods && SettingsUI_TabItem("Mods", 2, pick, frames < 2 && screenshotTabName && !strcmp(screenshotTabName, "mods")))
        {
            selected = 2;
            SettingsUI_DrawMods(HostFor(st, false));
            ImGui::EndTabItem();
        }
        // (Dolphin's game Properties > Graphics Mods)
        if (mods && SettingsUI_TabItem("Graphics Mods", 3, pick, frames < 2 && screenshotTabName && !strcmp(screenshotTabName, "graphicsmods")))
        {
            selected = 3;
            DrawGraphicsMods(st);
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
}

// Options > Settings, a general page: the global settings, every game's unless its console's page or its Properties > Settings
// set something else for it (config.h Config_UseLayered). While it is open the settings in use
// are the global file itself; closing it goes back to the chosen game's (Check).
void OpenConfiguration(State& st)
{
    st.propsOpen = st.consolesOpen = false;   // (one set of settings is edited at a time)
    Config_Switch((Platform_UserDir() / "config.ini").string());
    st.configOpen = true;
}

void OpenConsoles(State& st, const std::string& console)
{
    st.propsOpen = st.configOpen = st.controllersOpen = false;   // (as above)
    st.consolePage = console;
    st.consolesOpen = true;
}

// A settings window's first size: that share of the hub's window, but nearly all of a small one
ImVec2 SettingsWindowSize(float shareX, float shareY)
{
    const ImVec2 all = ImGui::GetMainViewport()->Size;
    const float em = ImGui::GetFontSize();
    return ImVec2(std::max(all.x * shareX, std::min(all.x * 0.97f, em * 38)), std::max(all.y * shareY, std::min(all.y * 0.97f, em * 28)));
}

// The name of the page shown, large, above it
void PageTitle(const char* name)
{
    ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 1.6f);
    ImGui::TextColored(ImGui::GetStyleColorVec4(ImGuiCol_CheckMark), "%s", name);
    ImGui::PopFont();
}

// A console's page: what it has here, the key file it may need, and its settings, which lie between the
// global ones and a game's own (config.h Config_UseConsole)
void DrawConsolePage(State& st, const ConsoleInfo& c, bool& toControllers)
{
    int games = 0, ready = 0;
    for (const GameListEntry& e : st.list)
        if (e.console == c.name)
        {
            games++;
            ready += e.ready;
        }
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TextWrapped("%d game%s, %d ready to play. Installs from %s.", games, games == 1 ? "" : "s", ready, c.files);
    if (!std::strcmp(c.id, "ps2") || !std::strcmp(c.id, "ps3") || !std::strcmp(c.id, "wiiu") || !std::strcmp(c.id, "dc") || !std::strcmp(c.id, "n3ds") || !std::strcmp(c.id, "vita"))   // (they install more than they can play)
        ImGui::TextWrapped("Plays homebrew only so far. Your own games can be installed, but don't expect them to run yet.");
    if (!std::strcmp(c.id, "psp"))
        ImGui::TextWrapped("Plays homebrew only so far, programs and discs. Bought games are encrypted, on discs and from the PlayStation Store, and can't be installed.");
    ImGui::PopStyleColor();
    if (!std::strcmp(c.id, "ps1"))
    {
        // (instead of the line below: the row and its text say all of that already)
        DrawBiosRow(false);
        DrawBiosNote();
    }
    else if (!std::strcmp(c.id, "pce"))
    {
        DrawCardRow(false);
        DrawCardNote();
    }
    else if (c.noSystemFiles)
    {
        // (a console that needs none of the player's system files says so in green, in the form of the key row under it)
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(c.needsKey && PlayerKey_Supported() ? "BIOS and firmware" : "BIOS, firmware and keys");
        ImGui::SameLine();
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.45f, 0.80f, 0.40f, 1));
        ImGui::TextWrapped("%s", c.noSystemFiles);   // (goes on in the next line where the window is too narrow for it)
        ImGui::PopStyleColor();
    }
    if (c.needsKey && PlayerKey_Supported())
    {
        const PlayerKeyInfo& key = PlayerKey_Info(c.key);
        // (looked up when the page or the key changes, not every frame)
        static std::string keyOf;
        static bool have = false;
        static double lookedAt = -1;
        if (keyOf != c.id || ImGui::GetTime() - lookedAt > 1)
        {
            keyOf = c.id;
            have = PlayerKey_Have(c.key);
            lookedAt = ImGui::GetTime();
        }
        // the key file's row (KEYS-UI.md): green "Has key file" / red "Missing key file", and a button to add or replace it
        // through the one key prompt (DrawKeyPrompt), which checks the file and keeps a copy in keys/
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(key.name);
        ImGui::SameLine();
        ImGui::TextColored(have ? ImVec4(0.45f, 0.80f, 0.40f, 1) : ImVec4(0.92f, 0.36f, 0.30f, 1), "%s", KeySetup_StatusText(have));
        if (!have && ImGui::IsItemHovered())
            ImGui::SetTooltip("Only encrypted games need it. It is also asked for when you install one.");
        ImGui::SameLine();
        if (ImGui::Button(KeySetup_ButtonText(have)))
        {
            st.keyWhich = c.key;
            st.keyImage.clear();
            st.keyNoGame = true;
            st.keyMsg.clear();
            st.keyOpen = true;
            lookedAt = -1;   // (looked at again once the prompt is done)
        }
        // (under it where the window is too narrow for both)
        const float width = ImGui::CalcTextSize("Controllers...").x + ImGui::GetStyle().FramePadding.x * 2 + ImGui::GetStyle().ItemSpacing.x;
        if (ImGui::GetItemRectMax().x + width <= ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x) ImGui::SameLine();
    }
    if (ImGui::Button("Controllers...")) toControllers = true;
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TextWrapped("For every %s game, unless its own Properties > Settings say something else.", c.name);
    ImGui::PopStyleColor();
    g_uiConsole = c.id;
    SettingsUI_DrawConsole(HostFor(st, true));
    g_uiConsole = nullptr;
}

// The windows that belong to a general page, as buttons under its rows
void DrawPageButtons(State& st, bool& toControllers)
{
    switch (st.settingsPage)
    {
    case SettingsPage::Playing:
        if (ImGui::Button("RetroAchievements...")) st.achievementsOpen = true;
        if (ImGui::Button("Save Manager...")) OpenSaveManager(st);
        break;
    case SettingsPage::Controllers:
        if (ImGui::Button("Controllers...")) toControllers = true;
        if (ImGui::Button("Hotkeys...")) ControllersUI_OpenHotkeys();
        if (ImGui::Button("Free Look controls...")) ControllersUI_OpenFreeLook();
        break;
    case SettingsPage::Games:
        if (ImGui::Button("Game folders...")) st.foldersOpen = true;
        break;
    case SettingsPage::Program:
        // (only when some console of this program needs a key file and the build takes them)
        if (static const bool keys = !KeyFileRows().empty(); keys && ImGui::Button("Key files..."))
        {
            st.keyFilesFirst = false;
            st.keyFilesOpen = true;
        }
        if (ImGui::Button("Reports...")) st.reportsOpen = true;
        if (ImGui::Button("Credits...")) st.creditsOpen = true;
        break;
    default: break;
    }
}

// Options > Settings: on the left the general pages, then the consoles by name; on the right the page.
// The general pages edit the global file, a console's page its own. In a narrow window the list is a
// drop-down.
void DrawSettings(State& st)
{
    // (a row or a game's Properties asked for a console's page)
    if (const std::string console = SettingsUI_TakeConsole(); !console.empty())
    {
        st.settingsSearch[0] = 0;
        st.settingsCursor = true;   // (the link that was pressed goes with its page)
        OpenConsoles(st, console);
    }
    if (!st.configOpen && !st.consolesOpen) return;
    const bool searching = std::string(st.settingsSearch).find_first_not_of(' ') != std::string::npos;
    const ConsoleInfo* c = nullptr;   // the console whose page is shown (nullptr: a general page, or what is searched for)
    if (st.consolesOpen && Consoles_Count() && !searching)
    {
        c = Console_Find(st.consolePage);
        if (!c) c = &Consoles_At(0);
        st.consolePage = c->id;
    }
    // (every frame: picking a game in the list puts its settings in use)
    const std::string global = (Platform_UserDir() / "config.ini").string();
    if (c)
    {
        const fs::path file = GameFolder_ConsoleSettings(c->id);
        std::error_code ec;
        if (Config_Path() != file.string()) fs::create_directories(file.parent_path(), ec);
        Config_UseConsole(global, file.string());
    }
    else Config_Switch(global);

    const ImGuiViewport* vp = ImGui::GetMainViewport();
    // Size and place are set when the window appears, and again whenever the main window changes size: without
    // that, a window opened in a large main window kept its size when the main window was made smaller and was
    // cut off at its edges (its close button and half of each page out of reach). It never grows past the main window.
    static ImVec2 s_mainSize{};
    const bool mainResized = s_mainSize.x != vp->Size.x || s_mainSize.y != vp->Size.y;
    s_mainSize = vp->Size;
    const ImGuiCond when = mainResized ? ImGuiCond_Always : ImGuiCond_Appearing;
    ImGui::SetNextWindowSizeConstraints(ImVec2(0, 0), vp->Size);
    ImGui::SetNextWindowSize(SettingsWindowSize(0.76f, 0.88f), when);
    ImGui::SetNextWindowPos(ImVec2(vp->Pos.x + vp->Size.x * 0.5f, vp->Pos.y + vp->Size.y * 0.5f), when,
                            ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowBgAlpha(1.0f);
    bool open = true, toControllers = false;
    int toPage = -1;                        // picked in the list: shown from the next frame on
    const ConsoleInfo* toConsole = nullptr;
    if (ImGui::Begin("Settings###settings", &open, ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoCollapse))
    {
        const bool appearing = ImGui::IsWindowAppearing();
        if (appearing) st.settingsCursor = true;
        // Without this the first press would land on the page's first setting, and Enter would change it.
        // (set directly, as in DrawConsoleList, but not in the window's first frame: ImGui looks for a place of its
        // own then, the search field, and takes that in the next one. SetFocusID hides the highlight: it comes back
        // when it was there, after a key or the controller, and stays away for somebody who uses the mouse)
        auto cursorHere = [&](bool here) {
            if (!here || !st.settingsCursor || appearing) return;
            const bool seen = ImGui::GetCurrentContext()->NavCursorVisible;
            ImGui::SetFocusID(ImGui::GetItemID(), ImGui::GetCurrentWindow());
            if (seen) ImGui::SetNavCursorVisibleAfterMove();
            ImGui::ScrollToItem();
            st.settingsCursor = false;
        };
        const bool narrow = ImGui::GetContentRegionAvail().x < ImGui::GetFontSize() * 36;
        // Up and Down go from row to row of the list. ImGui takes whatever is nearest below, also across into the
        // page: from "Program" that was a setting there, never the first console.
        const int rowCount = (int)SettingsPage::Console + (int)Consoles_Count();
        int row = 0, goTo = 0;                  // the row being drawn, from 1 on; the one to go to
        const int from = std::exchange(st.settingsRow, -1);
        auto pressed = [](ImGuiKey key, ImGuiKey pad, ImGuiKey stick) {
            return ImGui::IsKeyPressed(key) || ImGui::IsKeyPressed(pad) || ImGui::IsKeyPressed(stick);
        };
        if (const ImGuiContext& g = *ImGui::GetCurrentContext(); from >= 0 && g.NavMoveSubmitted)
        {
            if (g.NavMoveDir == ImGuiDir_Down && pressed(ImGuiKey_DownArrow, ImGuiKey_GamepadDpadDown, ImGuiKey_GamepadLStickDown)) goTo = std::min(from + 1, rowCount);
            else if (g.NavMoveDir == ImGuiDir_Up && pressed(ImGuiKey_UpArrow, ImGuiKey_GamepadDpadUp, ImGuiKey_GamepadLStickUp)) goTo = std::max(from - 1, 0);
            // Right goes to the page's first setting. (ImGui wants one whose middle is level with the row's, and
            // did nothing from most of them)
            const bool enter = from > 0 && !narrow && g.NavMoveDir == ImGuiDir_Right && pressed(ImGuiKey_RightArrow, ImGuiKey_GamepadDpadRight, ImGuiKey_GamepadLStickRight);
            if (enter) SettingsUI_EnterPage();
            if (goTo || enter) ImGui::NavMoveRequestCancel();   // (goTo 0: from the first row up to the search, as ImGui does it)
        }
        // Left from the page goes to the shown page's row in the list, where no other setting was to the left
        bool intoList = false;   // ImGui took it to whatever is level with the setting there: any row, or the search
        {
            const ImGuiContext& g = *ImGui::GetCurrentContext();
            const bool here = g.NavWindow && g.NavWindow->RootWindowForNav == ImGui::GetCurrentWindow() && !g.ActiveId;
            const ImGuiID was = std::exchange(st.settingsLeft, 0);
            // (in the narrow window too while searching: there Left from a result goes back to the search field, which
            // cursorHere(searching) below takes; otherwise the narrow window has no list to go back to)
            if (here && was && was == g.NavId && (!narrow || searching)) st.settingsCursor = true;
            else if (here && !narrow && was) intoList = true;
            else if (here && from < 0 && g.NavMoveSubmitted && g.NavMoveDir == ImGuiDir_Left) st.settingsLeft = g.NavId;
        }
        auto rowDrawn = [&] {
            if (++row == goTo)
            {
                ImGui::ClearActiveID();   // (typing in the search ends)
                ImGui::SetFocusID(ImGui::GetItemID(), ImGui::GetCurrentWindow());
                ImGui::SetNavCursorVisibleAfterMove();
                ImGui::ScrollToItem();
            }
            if (ImGui::GetFocusID() != ImGui::GetItemID()) return;
            st.settingsRow = row;
            if (std::exchange(intoList, false)) st.settingsCursor = true;
        };
        auto rows = [&] {
            ImGui::TextDisabled("General");
            for (int i = 0; i < (int)SettingsPage::Console; i++)
            {
                const bool shown = !c && !searching && st.settingsPage == (SettingsPage)i;
                if (ImGui::Selectable(SettingsPage_Name((SettingsPage)i), shown)) toPage = i;
                cursorHere(shown);
                rowDrawn();
            }
            if (!Consoles_Count()) return;
            ImGui::Separator();
            ImGui::TextDisabled("Consoles");
            for (size_t i = 0; i < Consoles_Count(); i++)
            {
                if (ImGui::Selectable(Consoles_At(i).name, &Consoles_At(i) == c)) toConsole = &Consoles_At(i);
                cursorHere(&Consoles_At(i) == c);
                rowDrawn();
                // (a dot: it has settings of its own)
                if (!SettingsUI_ConsoleDiffers(Consoles_At(i))) continue;
                const ImVec2 lo = ImGui::GetItemRectMin(), hi = ImGui::GetItemRectMax();
                ImGui::GetWindowDrawList()->AddCircleFilled(ImVec2(hi.x - ImGui::GetFontSize() * 0.6f, (lo.y + hi.y) * 0.5f),
                                                            ImGui::GetFontSize() * 0.13f, ImGui::GetColorU32(ImGuiCol_Text));
            }
        };
        const char* title = searching ? "Search" : c ? c->name : SettingsPage_Name(st.settingsPage);
        const float listW = ImGui::GetFontSize() * 13;
        ImGui::BeginGroup();
        ImGui::SetNextItemWidth(narrow ? -1 : listW);
        ImGui::InputTextWithHint("##search", "Search all settings", st.settingsSearch, sizeof(st.settingsSearch));
        // (Left from what was found: no page is shown, so back to the search, in both layouts; the Left handler above
        // asks for it in the narrow window too while searching)
        cursorHere(searching);
        if (!narrow && ImGui::GetFocusID() == ImGui::GetItemID())
        {
            st.settingsRow = 0;
            if (std::exchange(intoList, false)) st.settingsCursor = true;
        }
        if (narrow)
        {
            ImGui::SetNextItemWidth(-1);
            const bool listOpen = ImGui::BeginCombo("##page", title, ImGuiComboFlags_HeightLargest);
            if (!listOpen) cursorHere(true);
            if (listOpen)
            {
                rows();
                ImGui::EndCombo();
            }
        }
        else
        {
            ImGui::BeginChild("list", ImVec2(listW, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_NavFlattened);
            rows();
            ImGui::EndChild();
        }
        ImGui::EndGroup();
        if (!narrow) ImGui::SameLine();
        // (a page of its own for each, so that none starts scrolled down where another was left)
        ImGui::BeginChild(c ? c->id : title, ImVec2(0, 0), ImGuiChildFlags_NavFlattened);
        PageTitle(title);
        if (c) DrawConsolePage(st, *c, toControllers);
        else
        {
            if (st.settingsPage == SettingsPage::Shared && !searching)
            {
                ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
                ImGui::TextWrapped("The value for every console that can do it. A console's page or a game can differ.");
                ImGui::PopStyleColor();
            }
            g_uiAllConsoles = true;
            if (searching) SettingsUI_DrawSearch(HostFor(st, true), st.settingsSearch);
            else SettingsUI_DrawGeneral(HostFor(st, true), st.settingsPage, [&] { DrawPageButtons(st, toControllers); });
            g_uiAllConsoles = false;
        }
        ImGui::EndChild();
    }
    ImGui::End();
    if (toControllers || !open || toConsole || toPage >= 0) st.settingsSearch[0] = 0;
    if (toControllers || !open)
    {
        st.configOpen = st.consolesOpen = false;
        if (toControllers) st.controllersOpen = true;
        // back to the chosen game's settings (its own on top of the others); not while Options >
        // Controllers, which edits the global ones too, is still open
        else if (!st.controllersOpen) Check(st);
    }
    else if (toConsole) OpenConsoles(st, toConsole->id);
    else if (toPage >= 0)
    {
        st.settingsPage = (SettingsPage)toPage;
        st.consolesOpen = false;
        st.configOpen = true;
    }
}

// The chosen game's Properties window (the hub), like Dolphin's: everything about it that the
// list's status line doesn't show (build, mods, its settings, file checks, reports)
void DrawProperties(State& st, bool& play, const std::string& isoPath, const char* screenshotTabName, int frames)
{
    if (!st.propsOpen) return;
    if (st.configOpen || st.consolesOpen)
    {
        // (one set of settings at a time: the game's again)
        st.configOpen = st.consolesOpen = false;
        Check(st);
    }
    if (st.controllersOpen)
    {
        st.controllersOpen = false;   // (the same: Options > Controllers edits the global ones)
        Check(st);
    }
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowSize(SettingsWindowSize(0.72f, 0.85f), ImGuiCond_Appearing);
    ImGui::SetNextWindowPos(ImVec2(vp->Pos.x + vp->Size.x * 0.5f, vp->Pos.y + vp->Size.y * 0.5f), ImGuiCond_Appearing,
                            ImVec2(0.5f, 0.5f));
    // (the "###" part keeps it one window whichever game it shows)
    std::string title = "Properties###props";
    for (const GameListEntry& e : st.list)
        if (st.chosenImage.empty() ? (!e.data.empty() && e.data == st.data) : e.image == st.chosenImage)
            title = e.title + " - Properties###props";
    ImGui::SetNextWindowBgAlpha(1.0f);   // (opaque: the list behind it doesn't show through)
    if (ImGui::Begin(title.c_str(), &st.propsOpen, ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoCollapse))
        DrawDetails(st, play, isoPath, screenshotTabName, frames);
    ImGui::End();
}

// The update window (Help > Check for updates, or the status bar's Update... button): what the
// updater found, and installing it
void DrawUpdate(State& st)
{
    const ImVec4 green(0.45f, 0.80f, 0.40f, 1), amber(0.95f, 0.75f, 0.30f, 1), red(0.90f, 0.40f, 0.30f, 1);
    const char* kId = "Update###update";
    if (st.updateOpen)
    {
        ImGui::OpenPopup(kId);
        st.updateOpen = false;
    }
    // 620 pixels wide, as tall as what it shows, in the middle of the window
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowSizeConstraints(ImVec2(620, 0), ImVec2(620, FLT_MAX));
    ImGui::SetNextWindowPos(ImVec2(vp->Pos.x + vp->Size.x * 0.5f, vp->Pos.y + vp->Size.y * 0.5f), ImGuiCond_Appearing,
                            ImVec2(0.5f, 0.5f));
    if (!ImGui::BeginPopupModal(kId, nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings)) return;
    const UpdateState us = Updater_State();
    const UpdateInfo u = Updater_Info();
    ImGui::PushTextWrapPos(0);
    switch (us)
    {
    case UpdateState::Idle:
    case UpdateState::Checking: ImGui::TextUnformatted("Looking for a newer release..."); break;
    case UpdateState::UpToDate: ImGui::TextColored(green, "You have the newest version (%s).", g_version); break;
    case UpdateState::Failed:
        ImGui::TextUnformatted(u.version.empty() ? "Couldn't find out whether there is a newer version." : "The update didn't work.");
        ImGui::TextColored(red, "%s", Updater_Error().c_str());
        break;
    default:
    {
        // what the release is
        if (u.sameVersion) ImGui::Text("Your version (%s) was built again with fixes.", g_version);
        else ImGui::Text("%s is out; you have %s.", u.version.c_str(), g_version);
        if (!u.title.empty() || !u.published.empty())
            ImGui::TextDisabled("%s%s%s", u.title.c_str(), u.published.empty() ? "" : ", released ", u.published.c_str());
        // its notes (Markdown, shown as it is written)
        if (ImGui::BeginChild("notes", ImVec2(0, 220), ImGuiChildFlags_Borders))
            ImGui::TextWrapped("%s", u.notes.empty() ? "(no notes)" : u.notes.c_str());
        ImGui::EndChild();
        // how it would be installed, and how far that is
        if (u.sources.empty())
            ImGui::TextColored(amber, "This release can only be downloaded from its page.");
        else if (us == UpdateState::Available)
            ImGui::TextDisabled("Only the files that changed are downloaded: %.1f MB at most.", u.zipSize / (1024.0 * 1024.0));
        else if (us == UpdateState::Downloading)
        {
            ImGui::Text("Downloading %d changed file%s (%.1f MB)", u.changedFiles, u.changedFiles == 1 ? "" : "s",
                        u.downloadBytes / (1024.0 * 1024.0));
            const float p = Updater_Progress();
            ImGui::ProgressBar(p < 0 ? -1.0f * (float)ImGui::GetTime() : p, ImVec2(-1, 0), p < 0 ? "" : nullptr);
        }
        else if (us == UpdateState::Preparing)
            ImGui::TextUnformatted("Comparing files...");
        else if (us == UpdateState::Ready)
            ImGui::TextColored(green, "Downloaded. Restart to finish updating.");
        break;
    }
    }
    ImGui::Spacing();
    // what can be done now
    if (us == UpdateState::Available)
    {
        const bool busy = HubGame_Running() || Building(st) || st.verifying;
        ImGui::BeginDisabled(busy || u.sources.empty());
        if (ImGui::Button("Download and install")) Updater_StartInstall();
        ImGui::EndDisabled();
        if (busy && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("Stop the game first, or wait until the build or file check is done.");
        ImGui::SameLine();
    }
    else if (us == UpdateState::Downloading)
    {
        if (ImGui::Button("Cancel")) Updater_Cancel();
        ImGui::SameLine();
    }
    else if (us == UpdateState::Ready)
    {
        ImGui::BeginDisabled(HubGame_Running());
        if (ImGui::Button("Restart now"))
        {
            LOG_INFO("launcher: restarting to finish the update");
            RememberChosen(st.data);
            std::string error;
            if (!Updater_FinishAndRestart(error)) st.updateError = error;
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
    }
    if (!u.pageUrl.empty() && us != UpdateState::UpToDate && us != UpdateState::Checking)
    {
        // (only a web page: nothing else is handed to the system to open)
        if (ImGui::Button("Release page") && u.pageUrl.rfind("https://", 0) == 0) Shell_OpenUrl(u.pageUrl);
        ImGui::SameLine();
    }
    if (us == UpdateState::Failed && !Updater_Unfinished().empty())
    {
        // an update that was cut off, and that finishing by itself didn't work for
        for (const bool install : { true, false })
        {
            if (!install && !Updater_CanPutBack()) continue;
            ImGui::BeginDisabled(HubGame_Running());
            if (ImGui::Button(install ? "Try again" : "Don't install it") && !Updater_Finish(install, st.updateError)) LOG_WARN("launcher: {}", st.updateError);
            ImGui::EndDisabled();
            ImGui::SameLine();
        }
    }
    else if (us == UpdateState::Failed && !u.version.empty())
    {
        if (ImGui::Button("Check again")) Updater_StartCheck(true);
        ImGui::SameLine();
    }
    ImGui::BeginDisabled(us == UpdateState::Downloading || us == UpdateState::Preparing);
    if (ImGui::Button(us == UpdateState::Available ? "Later" : "Close")) ImGui::CloseCurrentPopup();
    ImGui::EndDisabled();
    if (!st.updateError.empty()) ImGui::TextColored(red, "%s", st.updateError.c_str());
    ImGui::PopTextWrapPos();
    ImGui::EndPopup();
}

// Help > Reports (the hub): crash reports waiting to be sent, and "Report this game"
void DrawReportsWindow(State& st)
{
    if (!st.reportsOpen) return;
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowSize(ImVec2(vp->Size.x * 0.6f, vp->Size.y * 0.6f), ImGuiCond_Appearing);
    ImGui::SetNextWindowPos(ImVec2(vp->Pos.x + vp->Size.x * 0.5f, vp->Pos.y + vp->Size.y * 0.5f), ImGuiCond_Appearing,
                            ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowBgAlpha(1.0f);
    if (ImGui::Begin("Reports", &st.reportsOpen, ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoCollapse))
        DrawReports(st, false);
    ImGui::End();
}

// Help > Credits: who made what the program is built on, from CREDITS.md next to it (credits.h), each with
// a link to the project; the licence texts are in licenses/
void DrawCredits(State& st)
{
    if (!st.creditsOpen) return;
    static std::vector<CreditEntry> entries;
    static fs::path folder;   // where CREDITS.md is: the program's folder, or the source checkout of a development build
    static bool looked = false;
    if (!std::exchange(looked, true))
        for (const fs::path& dir : { Platform_ExeDir(), fs::path(AppInfo::kSourceDir) })
        {
            std::ifstream f(dir / "CREDITS.md", std::ios::binary);
            if (!f) continue;
            entries = Credits_Parse(std::string((std::istreambuf_iterator<char>(f)), {}));
            folder = dir;
            break;
        }
    const float em = ImGui::GetFontSize();
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowSize(ImVec2(std::min(em * 48, vp->Size.x * 0.9f), vp->Size.y * 0.85f), ImGuiCond_Appearing);
    ImGui::SetNextWindowPos(ImVec2(vp->Pos.x + vp->Size.x * 0.5f, vp->Pos.y + vp->Size.y * 0.5f), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowBgAlpha(1.0f);
    if (ImGui::Begin("Credits###credits", &st.creditsOpen, ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoCollapse))
    {
        ImGui::TextWrapped("RecompArch is free software under the GNU General Public License, version 3 or later. It is built on the "
                           "work of the people below. None of them is responsible for RecompArch.");
        if (entries.empty()) ImGui::TextWrapped("The list is in CREDITS.md, which is missing next to this program. It is also on the project page.");
        else if (ImGui::Button("Open the folder with the licence texts"))
        {
            std::error_code ec;
            Shell_OpenFolder(fs::exists(folder / "licenses", ec) ? folder / "licenses" : folder);
        }
        ImGui::BeginChild("entries", ImVec2(0, 0), ImGuiChildFlags_NavFlattened);
        const std::string* section = nullptr;
        for (size_t i = 0; i < entries.size(); i++)
        {
            const CreditEntry& e = entries[i];
            if (!section || *section != e.section) ImGui::SeparatorText(e.section.c_str());
            section = &e.section;
            ImGui::PushID((int)i);
            if (e.url.empty()) ImGui::TextUnformatted(e.name.c_str());
            else if (ImGui::TextLink(e.name.c_str())) Shell_OpenUrl(e.url);
            if (!e.url.empty() && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", e.url.c_str());
            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
            if (e.licence.empty()) ImGui::TextWrapped("%s", e.text.c_str());
            else ImGui::TextWrapped("%s (%s)", e.text.c_str(), e.licence.c_str());
            ImGui::PopStyleColor();
            ImGui::PopID();
        }
        ImGui::EndChild();
    }
    ImGui::End();
}

// Tools > Build all games: every installed game whose code isn't built, is built by an older
// version of the program, or isn't built with its code mods, built one after another
void DrawBuildAll(State& st)
{
    if (!st.buildAllOpen) return;
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowSize(ImVec2(vp->Size.x * 0.55f, vp->Size.y * 0.6f), ImGuiCond_Appearing);
    ImGui::SetNextWindowPos(ImVec2(vp->Pos.x + vp->Size.x * 0.5f, vp->Pos.y + vp->Size.y * 0.5f), ImGuiCond_Appearing,
                            ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowBgAlpha(1.0f);
    BuildQueueState q = BuildQueue_Peek();
    // opened after an update: the games the older version built are checked first, one after
    // another, for whether this version changes their code (each regenerates its code and
    // compares, compiling nothing). The ones whose code is the same are noted as up to date as
    // they are (game_build.h GameBuildMode); only the others are then offered for building.
    // Before, every game was offered after any update that touched the scripts, though most
    // came out exactly the same.
    if (st.buildAllAuto && !st.buildAllFinding && !st.buildAllChecked && !q.active)
    {
        std::vector<BuildQueueItem> checks;
        for (const BuildQueueItem& it : st.buildAllFound)
            if (it.image.empty() && it.mode == GameBuildMode::IfChanged)
            {
                BuildQueueItem c = it;
                c.mode = GameBuildMode::Check;
                checks.push_back(c);
            }
        st.buildAllChecked = true;
        if (!checks.empty() && BuildQueue_Start(checks, st.buildAllError))
        {
            st.buildAllChecking = true;
            LOG_INFO("launcher: after the update, checking whether {} games' code changed", checks.size());
            q = BuildQueue_Peek();
        }
    }
    // the checks are over: the list again, now without the games that need nothing
    if (st.buildAllChecking && !q.active)
    {
        st.buildAllChecking = false;
        LOG_INFO("launcher: after the update, {} of {} games' code is the same", q.unchanged, q.items.size());
        for (const BuildQueueItem& it : q.items)
            if (it.changedFiles >= 0) st.buildAllChangedFiles[it.releaseId] = it.changedFiles;
        BuildQueue_Clear();
        OpenBuildAll(st);   // (finds them again: still buildAllAuto, so it closes if none is left)
        return;
    }
    if (st.buildAllAuto && !st.buildAllFinding && !st.buildAllChecking)
    {
        st.buildAllAuto = false;
        bool need = std::any_of(st.buildAllFound.begin(), st.buildAllFound.end(), [](const BuildQueueItem& it) { return it.image.empty(); });
        LOG_INFO("launcher: after the update, {} installed games need building", need ? "some" : "no");
        if (!need)
        {
            st.buildAllOpen = false;
            return;
        }
    }
    // test aid: RECOMP_UI_BUILDALL=<release ID> ticks only that game and starts (several: comma
    // between them; an Xbox game's ID is its recipe release's, FREERIDERS_USA, installed or not;
    // "1" only opens the window)
    static const char* startTest = getenv("RECOMP_UI_BUILDALL");
    if (startTest && *startTest && strcmp(startTest, "1") != 0 && !st.buildAllFinding && !q.active && q.items.empty())
    {
        std::vector<BuildQueueItem> items;
        const std::string wanted = std::string(",") + startTest + ",";
        for (const BuildQueueItem& it : st.buildAllFound)
            if (!it.releaseId.empty() && wanted.find("," + it.releaseId + ",") != std::string::npos) items.push_back(it);
        LOG_INFO("launcher: build all test: {} ({} found)", startTest, items.size());
        if (!items.empty()) BuildQueue_Start(items, st.buildAllError);
        startTest = nullptr;
        q = BuildQueue_Peek();
    }
    bool open = true;
    if (ImGui::Begin("Build all games", &open, ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoCollapse))
    {
        const ImVec4 green(0.45f, 0.80f, 0.40f, 1), amber(0.95f, 0.75f, 0.30f, 1), red(0.90f, 0.40f, 0.30f, 1);
        bool started = q.active || !q.items.empty();
        if (!started) st.buildAllPart = 0;
        if (!started)
        {
            // which games need it (found on a worker thread: reading big libraries takes a moment)
            if (st.buildAllFinding)
                ImGui::TextUnformatted("Looking at the installed games...");
            else if (st.buildAllFound.empty())
                ImGui::TextUnformatted("Every installed game's code is built and up to date, and no game in your game "
                                       "folders is left to install.");
            else
            {
                if (!Updater_JustInstalled().empty())
                    ImGui::TextColored(green, "Updated to %s: games built by the older version are built again for it.",
                                       Updater_JustInstalled().c_str());
                ImGui::TextWrapped("These games' code needs building on this PC. They are built one after another from "
                                   "your installed discs (most take a few minutes each, the largest can take an hour; nothing is "
                                   "downloaded). One that fails doesn't stop the others.");
                // one console's games or all: only what is shown here is built
                const std::set<std::string> consoles(st.buildAllConsoles.begin(), st.buildAllConsoles.end());
                if (consoles.size() > 1 || !st.buildAllConsole.empty())
                {
                    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14);
                    if (ImGui::BeginCombo("Console", st.buildAllConsole.empty() ? "All consoles" : st.buildAllConsole.c_str()))
                    {
                        if (ImGui::Selectable("All consoles", st.buildAllConsole.empty())) st.buildAllConsole.clear();
                        for (const std::string& c : consoles)
                            if (!c.empty() && ImGui::Selectable(c.c_str(), st.buildAllConsole == c)) st.buildAllConsole = c;
                        ImGui::EndCombo();
                    }
                    if (!st.buildAllConsole.empty() && !consoles.count(st.buildAllConsole))
                        ImGui::Text("No %s game needs building.", st.buildAllConsole.c_str());
                }
                auto shown = [&](size_t i) { return st.buildAllConsole.empty() || st.buildAllConsoles[i] == st.buildAllConsole; };
                // the installed games first, then the ones in the game folders not installed yet
                size_t notInstalled = 0;
                for (size_t i = 0; i < st.buildAllFound.size(); i++) notInstalled += shown(i) && !st.buildAllFound[i].image.empty();
                for (int pass = 0; pass < 2; pass++)
                {
                    if (pass == 1 && notInstalled)
                    {
                        ImGui::SeparatorText("Not installed yet");
                        ImGui::TextWrapped("In your game folders: ticked ones are installed from their files first "
                                           "(as Install does), then built if they need it.");
                        if (ImGui::SmallButton("Tick all"))
                            for (size_t i = 0; i < st.buildAllFound.size(); i++)
                                if (shown(i) && !st.buildAllFound[i].image.empty()) st.buildAllPick[i] = 1;
                        ImGui::SameLine();
                        if (ImGui::SmallButton("Tick none"))
                            for (size_t i = 0; i < st.buildAllFound.size(); i++)
                                if (shown(i) && !st.buildAllFound[i].image.empty()) st.buildAllPick[i] = 0;
                    }
                    for (size_t i = 0; i < st.buildAllFound.size(); i++)
                    {
                        const BuildQueueItem& it = st.buildAllFound[i];
                        if (it.image.empty() != (pass == 0) || !shown(i)) continue;
                        bool pick = st.buildAllPick[i];
                        std::string label = std::format("{}##ba{}", it.title, i);
                        if (ImGui::Checkbox(label.c_str(), &pick)) st.buildAllPick[i] = pick;
                        ImGui::SameLine();
                        std::u8string file = it.image.filename().u8string();   // (UTF-8 for ImGui)
                        // (checked after an update: how much of its code changed)
                        auto ch = st.buildAllChangedFiles.find(it.releaseId);
                        std::string reason = pass == 0 && ch != st.buildAllChangedFiles.end()
                                                 ? std::format("its code changed: {} files to compile", ch->second)
                                                 : it.reason;
                        if (pass == 1) reason.assign(file.begin(), file.end());
                        if (consoles.size() > 1 && !st.buildAllConsoles[i].empty()) reason = st.buildAllConsoles[i] + ", " + reason;
                        ImGui::TextDisabled("(%s)", reason.c_str());
                    }
                }
                std::string why;
                bool can = GameBuild_Available(why) && !Building(st) && !st.verifying;
                ImGui::BeginDisabled(!can);
                if (ImGui::Button("Build them"))
                {
                    std::vector<BuildQueueItem> items;
                    for (size_t i = 0; i < st.buildAllFound.size(); i++)
                        if (st.buildAllPick[i] && shown(i)) items.push_back(st.buildAllFound[i]);
                    st.buildAllError.clear();
                    if (!items.empty() && !BuildQueue_Start(items, st.buildAllError)) LOG_WARN("build all: {}", st.buildAllError);
                }
                ImGui::EndDisabled();
                if (!why.empty() && !GameBuild_Available(why)) ImGui::TextColored(red, "Games can't be built here: %s.", why.c_str());
                // the queue couldn't start (BuildQueue_Start said why), as one game's build shows its error
                if (!st.buildAllError.empty()) ImGui::TextColored(red, "The build didn't start: %s", st.buildAllError.c_str());
            }
        }
        else
        {
            // the queue: each game's state, the one building with its progress
            int left = 0;
            for (auto& it : q.items) left += it.state == BuildQueueItem::State::Waiting;
            if (st.buildAllChecking)
            {
                ImGui::TextWrapped("%s%sChecking which games' code this version changes (each game's code is made "
                                   "again and compared, nothing is compiled); the others stay as they are.",
                                   Updater_JustInstalled().empty() ? "" : "Updated to ",
                                   Updater_JustInstalled().empty() ? "" : (Updater_JustInstalled() + ". ").c_str());
                ImGui::Text("Checking %d of %zu", q.built + q.failed + 1, q.items.size());
            }
            else if (q.active)
                ImGui::Text("%s %d of %zu%s",
                            q.current >= 0 && q.items[q.current].state == BuildQueueItem::State::Installing ? "Installing" : "Building",
                            q.built + q.failed + 1, q.items.size(), q.paused ? " (pausing after this one)" : "");
            else
            {
                if (q.installed) ImGui::Text("Done: %d installed, %d built, %d failed.", q.installed, q.built, q.failed);
                else if (q.unchanged)
                    ImGui::Text("Done: %d built, %d already up to date (code unchanged), %d failed.", q.built - q.unchanged,
                                q.unchanged, q.failed);
                else ImGui::Text("Done: %d built, %d failed.", q.built, q.failed);
            }
            if (ImGui::BeginTable("buildall", 2, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_RowBg))
            {
                for (size_t i = 0; i < q.items.size(); i++)
                {
                    const BuildQueueItem& it = q.items[i];
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    ImGui::TextUnformatted(it.title.c_str());
                    ImGui::TableNextColumn();
                    switch (it.state)
                    {
                    case BuildQueueItem::State::Waiting: ImGui::TextDisabled(it.image.empty() ? "waiting" : "waiting (to install)"); break;
                    case BuildQueueItem::State::Installing:
                    {
                        ImGui::TextColored(amber, "installing from its disc image");
                        float frac = q.installTotal ? (float)q.installDone / q.installTotal : -1.0f * (float)ImGui::GetTime();
                        ImGui::ProgressBar(frac, ImVec2(-1, 0), q.installTotal ? nullptr : "");
                        break;
                    }
                    case BuildQueueItem::State::Cancelled: ImGui::TextDisabled("cancelled"); break;
                    case BuildQueueItem::State::Built:
                        if (it.installedOnly) ImGui::TextColored(green, "installed: it plays without a build");
                        else if (it.unchanged) ImGui::TextColored(green, "up to date: its code didn't change");
                        else if (it.mode == GameBuildMode::Check)
                            ImGui::TextColored(amber, "%d code files changed", it.changedFiles);
                        else ImGui::TextColored(green, "built");
                        break;
                    case BuildQueueItem::State::Failed:
                        // shown in the window itself, as one game's own build shows its failure
                        // (the red "The build didn't work" line and "Its log: <path>"): before,
                        // the reason and the log were only in a tooltip over "failed"
                        ImGui::PushTextWrapPos(0.0f);   // (long reasons and paths wrap inside the column)
                        ImGui::PushStyleColor(ImGuiCol_Text, red);
                        ImGui::TextWrapped("failed: %s", it.message.c_str());
                        ImGui::PopStyleColor();
                        if (it.game)
                            ImGui::TextDisabled("%s", FoundGame_BuildFailedHint(PlayerKey_IsMissingError(it.message), GameBuild_Log(*it.game).string()).c_str());
                        ImGui::PopTextWrapPos();
                        break;
                    case BuildQueueItem::State::Building:
                    {
                        const GameBuildState& b = st.build;
                        std::string label = std::format("step {} of {}: {}", b.step, b.steps, b.text);
                        if (b.total) label += std::format(" ({} / {})", b.done, b.total);
                        ImGui::TextColored(amber, "%s", label.c_str());
                        float frac = b.total ? (float)b.done / b.total : -1.0f * (float)ImGui::GetTime();
                        ImGui::ProgressBar(frac, ImVec2(-1, 0), b.total ? nullptr : "");
                        break;
                    }
                    }
                    if (!it.note.empty())   // (what installing it left to say: a disc that is missing)
                    {
                        ImGui::PushTextWrapPos(0.0f);
                        ImGui::TextWrapped("%s", it.note.c_str());
                        ImGui::PopTextWrapPos();
                    }
                }
                ImGui::EndTable();
            }
            // "Build them" is gone when the queue starts, and Pause and Cancel when it ends. ImGui looks for the next
            // control from where the old one was, below it for Down, and there is none: so the keyboard's and
            // controller's cursor is put on the first button that takes their place
            auto cursorOn = [&](int part) {
                if (std::exchange(st.buildAllPart, part) == part || !ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows)) return;
                ImGui::SetFocusID(ImGui::GetItemID(), ImGui::GetCurrentWindow());
                ImGui::ScrollToItem();
            };
            if (q.active)
            {
                if (ImGui::Button(q.paused ? "Go on###pause" : "Pause after this one###pause")) BuildQueue_Pause(!q.paused);
                cursorOn(1);
                ImGui::SameLine();
                if (ImGui::Button("Cancel")) BuildQueue_Cancel();
            }
            else
            {
                if (q.built > 0 && kGameCount <= 1)
                    ImGui::TextWrapped("The program starts again to load the new builds when this window closes.");
                if (ImGui::Button("Close")) open = false;
                cursorOn(2);
                // the failed games' reports (PollBuild made them): opened only when asked, so the
                // reasons above stay readable
                if (q.failed > 0 && !st.reports.empty() && !st.reportsOpen)
                {
                    ImGui::SameLine();
                    if (ImGui::Button("Send a report...")) st.reportsOpen = true;
                }
            }
        }
    }
    ImGui::End();
    if (!open && !BuildQueue_Active())
    {
        st.buildAllOpen = false;
        BuildQueueState done = BuildQueue_Peek();
        if (done.built > 0 && kGameCount <= 1) AfterBuilds(st);   // (the hub read its games when the queue ended)
    }
    else if (!open)
        st.buildAllOpen = false;   // (it goes on: Tools > Build all games shows it again)
}

// console: shows only its games ("": all). only: just these images of games not installed are ticked
void OpenBuildAll(State& st, const std::string& console, const std::vector<fs::path>* only)
{
    st.buildAllOpen = true;
    if (BuildQueue_Active() || st.buildAllFinding) return;
    // (asked for these games: the results of a queue that has ended make room)
    if (only || !console.empty()) BuildQueue_Clear();
    st.buildAllConsole = console;
    if (st.buildAllFind.joinable()) st.buildAllFind.join();
    st.buildAllFound.clear();
    st.buildAllFinding = true;
    // (the settings part here, on the thread that owns them; reading the libraries' stamps on a worker)
    std::vector<BuildQueueItem> found = BuildQueue_Find(st.installs);
    // and the GameCube and Wii games in the game folders that aren't installed: installed from
    // their disc images first, then built (offered unticked: each takes room and time); the
    // Xbox and Xbox 360 ones a recipe here knows too (their libraries are built the same way;
    // batch 10)
    for (const GameListEntry& e : st.list)
        if (const ConsoleInfo* c = Console_ByName(e.console);
            c && e.data.empty() && !e.image.empty() && !e.id.empty() && e.needsKey.empty() && (!*c->family || Rom_IsId(e.id) || e.release))
            found.push_back(BuildQueue_NotInstalled(e.image, e.id, e.title, GameFolder_InstallDir(e.id, st.gameDir, e.title)));
    std::map<fs::path, std::string> consoles;   // by install folder or disc image
    for (const GameListEntry& e : st.list) consoles[e.data.empty() ? e.image : e.data] = e.console;
    st.buildAllFind = std::thread([&st, found, consoles, some = only != nullptr, only = only ? *only : std::vector<fs::path>()]() mutable {
        BuildQueue_CheckStamps(found);
        st.buildAllPick.clear();
        st.buildAllConsoles.clear();
        for (const BuildQueueItem& it : found)
        {
            const bool wanted = std::find(only.begin(), only.end(), it.image) != only.end();
            st.buildAllPick.push_back(it.image.empty() ? !some : wanted);
            st.buildAllConsoles.push_back(consoles[it.image.empty() ? it.data : it.image]);
        }
        st.buildAllFound = found;
        st.buildAllFinding = false;
    });
}

// The status bar: how many games, what is running in the background, the version
void DrawStatusBar(State& st)
{
    ImGui::Separator();
    // the game being played, as Dolphin's status bar shows its speed
    if (HubGame_Running())
    {
        std::string title = HubGame_Data().filename().string();
        for (const GameListEntry& e : st.list)
            if (!e.data.empty() && e.data == HubGame_Data()) title = e.title;
        ImGui::TextColored(ImGui::GetStyleColorVec4(ImGuiCol_CheckMark), "%s %s", HubGame_Ending() ? "Saving and ending:" : HubGame_Paused() ? "Paused:" : "Playing:",
                           title.c_str());
        if (!HubGame_StatusLine().empty())
        {
            ImGui::SameLine();
            ImGui::TextDisabled("(%s)", HubGame_StatusLine().c_str());
        }
        ImGui::SameLine();
        ImGui::TextDisabled("  |");
        ImGui::SameLine();
    }
    else if (!HubGame_LastEnd().empty() && HubGame_LastEnd() != "stopped")
    {
        ImGui::TextColored(ImVec4(0.95f, 0.75f, 0.30f, 1), "The game %s.", HubGame_LastEnd().c_str());
        ImGui::SameLine();
        ImGui::TextDisabled("  |");
        ImGui::SameLine();
    }
    // a game hung in its end and was closed: said until the player has seen it, also while the next one plays
    if (!HubGame_Forced().empty())
    {
        std::string title = HubGame_Forced().filename().string();
        for (const GameListEntry& e : st.list)
            if (!e.data.empty() && e.data == HubGame_Forced()) title = e.title;
        ImGui::TextColored(ImVec4(0.95f, 0.75f, 0.30f, 1), "%s didn't end in time, so it was closed. What it hadn't saved is lost.", title.c_str());
        ImGui::SameLine();
        if (ImGui::SmallButton("OK##forced")) HubGame_ForcedSeen();
        ImGui::SameLine();
        ImGui::TextDisabled("  |");
        ImGui::SameLine();
    }
    if (kGameCount > 1)
    {
        int installed = 0, ready = 0;
        for (auto& e : st.list)
        {
            installed += !e.data.empty();
            ready += e.ready;
        }
        ImGui::TextDisabled("%d games installed, %d ready to play", installed, ready);
        if (installed < (int)st.list.size())
        {
            ImGui::SameLine();
            ImGui::TextDisabled("  |  %d more in your game folders", (int)st.list.size() - installed);
        }
    }
    else
        ImGui::TextDisabled("%s", st.release.c_str());
    if (!SettingsUI_NotSaved().empty())
    {
        ImGui::SameLine();
        ImGui::TextColored(ImVec4(0.95f, 0.5f, 0.4f, 1), "  |  The last change of a setting wasn't saved");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s can't be written. Is it read-only, or the disk full?", SettingsUI_NotSaved().c_str());
    }
    if (Library_Scanning())
    {
        ImGui::SameLine();
        ImGui::TextDisabled("  |  looking through your game folders...");
    }
    // disc images skipped because reading one crashed the program before (library.h)
    if (kGameCount > 1)
        if (std::vector<fs::path> crashed = Library_Crashed(); !crashed.empty())
        {
            ImGui::SameLine();
            ImGui::TextColored(ImVec4(0.95f, 0.7f, 0.25f, 1), "  |  %d disc image%s skipped", (int)crashed.size(),
                               crashed.size() == 1 ? "" : "s");
            if (ImGui::IsItemHovered())
            {
                std::string tip = "Reading these crashed the program, so they are left out (a crash report was made "
                                  "for each: Help > Reports). They are tried again if the file changes:";
                for (const fs::path& p : crashed)
                {
                    std::u8string u = p.u8string();
                    tip += "\n  " + std::string(u.begin(), u.end());
                }
                ImGui::SetTooltip("%s", tip.c_str());
            }
        }
    // a newer release (updater.h)
    if (kGameCount > 1)
    {
        UpdateState us = Updater_State();
        if (std::string v = Updater_JustInstalled(); !v.empty())
        {
            ImGui::SameLine();
            ImGui::TextColored(ImVec4(0.5f, 0.9f, 0.5f, 1), "  |  Updated to %s%s", v.c_str(),
                               Updater_WasCutOff() ? " (the update had been cut off and was finished now)" : "");
        }
        if (us == UpdateState::Available || us == UpdateState::Downloading || us == UpdateState::Preparing || us == UpdateState::Ready)
        {
            UpdateInfo u = Updater_Info();
            ImGui::SameLine();
            const char* what = us == UpdateState::Ready         ? "  |  Update ready:"
                               : us == UpdateState::Available   ? "  |  Update available:"
                                                                : "  |  Updating to";
            ImGui::TextColored(ImVec4(0.45f, 0.8f, 1.0f, 1), "%s %s%s", what, u.version.c_str(), u.sameVersion ? " (updated build)" : "");
            ImGui::SameLine();
            if (ImGui::SmallButton(us == UpdateState::Ready ? "Restart" : "Update...")) st.updateOpen = true;
        }
        else if (Updater_NeedsAttention())   // (update information that can't be trusted, or old ones only)
        {
            ImGui::SameLine();
            ImGui::TextColored(ImVec4(0.95f, 0.75f, 0.30f, 1), "  |  Problem with updates:");
            ImGui::SameLine();
            if (ImGui::SmallButton("Details...")) st.updateOpen = true;
        }
    }
    // a report just sent (PollReportSend: dismissed by itself)
    if (kGameCount > 1 && std::chrono::steady_clock::now() < st.sentNoticeUntil)
    {
        ImGui::SameLine();
        ImGui::TextColored(ImVec4(0.5f, 0.9f, 0.5f, 1), "  |  Report sent. Thank you!%s%s", st.sentId.empty() ? "" : " Report ID ",
                           st.sentId.c_str());
        if (!st.sentId.empty())
        {
            ImGui::SameLine();
            if (ImGui::SmallButton("Copy ID")) ImGui::SetClipboardText(st.sentId.c_str());
        }
    }
    // a crash report waiting for the player's answer (the one-game program says so on Play)
    if (kGameCount > 1 && st.reportsRead && !st.reports.empty() && st.reports.front().kind != "report")
    {
        ImGui::SameLine();
        const std::string& k = st.reports.front().kind;
        // which game it is about (report.txt's "Title (ID ...)"), so it isn't read as the picked game's
        const std::string& g = st.reports.front().game;
        size_t open = g.rfind(" (");
        std::string title = open == std::string::npos || g.starts_with("(") ? std::string() : g.substr(0, open);
        std::string text = k == "build" || k == "version" ? "  |  A report is ready to send"
                           : title.empty()               ? "  |  The last session had a problem"
                                                         : "  |  " + title + " had a problem";
        if (!title.empty() && (k == "build" || k == "version")) text += " (" + title + ")";
        ImGui::TextColored(ImVec4(0.95f, 0.75f, 0.30f, 1), "%s:", text.c_str());
        ImGui::SameLine();
        if (ImGui::SmallButton("Reports")) st.reportsOpen = true;
    }
    if (Building(st))
    {
        ImGui::SameLine();
        ImGui::TextDisabled("  |  building the game's code...");
    }
    else if (st.verifying)
    {
        ImGui::SameLine();
        ImGui::TextDisabled("  |  checking game files...");
    }
    // a webcam open (the game's or the settings preview): always shown while it is, with its off
    // button (ui/camera_ui.h; the camera rules, motion/camera_gate.h)
    CameraUI_StatusBar();
    SettingsUI_DrawVersion();   // (on the same line, at the right)
}
}   // namespace

// The hub closes and waits for its game to save: one picture that says so, in place of the last one of the hub, which no longer takes
// a click. Drawn once and then left there, so that nothing more waits for the desktop. False: not now, ask again
bool DrawClosing()
{
#ifdef RECOMP_UI_SDL
    if (!s_graphicsDevice || !UiGfx_Seen(s_graphicsDevice)) return true;   // (for a window nobody sees, drawing could wait: Launcher_Run)
    UiGfx_NewFrame();
#else
    if (!s_backBufferRTV || !s_windowSwapChain) return true;
#ifdef _WIN32
    if (s_frameWait && !UiWait(s_frameWait, 20)) return false;   // (Present would wait for the desktop to take a picture)
#endif
    ImGui_ImplDX11_NewFrame();
#endif
    UiBackend_NewFrame();
    ImGui::NewFrame();
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->Pos);
    ImGui::SetNextWindowSize(vp->Size);
    ImGui::SetNextWindowViewport(vp->ID);
    ImGui::Begin("closing", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
    const char* text = "Waiting for the game to save and end. This window closes by itself after that.";
    const ImVec2 size = ImGui::CalcTextSize(text), room = ImGui::GetWindowSize();
    ImGui::SetCursorPos(ImVec2(std::max(0.0f, (room.x - size.x) / 2), std::max(0.0f, (room.y - size.y) / 2)));
    ImGui::TextUnformatted(text);
    ImGui::End();
    ImGui::Render();
    const float clear[4] = { 0.035f, 0.04f, 0.05f, 1.0f };
#ifdef RECOMP_UI_SDL
    UiGfx_Draw(s_graphicsDevice, clear);
    if (const char* base = getenv("RECOMP_UI_HUBTEST_SHOT")) UiGfx_Save(s_graphicsDevice, (std::string(base) + "closing.bmp").c_str());
    UiGfx_Present(s_graphicsDevice);
#else
    s_deviceContext->OMSetRenderTargets(1, &s_backBufferRTV, nullptr);
    s_deviceContext->ClearRenderTargetView(s_backBufferRTV, clear);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
    if (ImGui::GetIO().ConfigFlags & ImGuiConfigFlags_ViewportsEnable) ImGui::UpdatePlatformWindows();   // (the hub's other windows close)
    // (test aid, as in the loop: what the player sees)
    if (const char* base = getenv("RECOMP_UI_HUBTEST_SHOT")) UI_SaveBoundTarget(s_graphicsDevice, s_deviceContext, (std::string(base) + "closing.bmp").c_str());
    s_windowSwapChain->Present(0, 0);
#endif
    LOG_INFO("launcher: closing; the window says that the game saves");
    return true;
}

// Launcher_Run (main.cpp) shows the launcher until the player leaves it. True means: start the
// game now, from the install dataDir names; false: the player quit.
// --play (with --data <install>): the hub starts that game as soon as it opens and closes when
// the game ends, so a shortcut to it plays one game (Add to Steam, Game > Add to Steam; a
// desktop shortcut), as Dolphin's `-b -e <game>` does. A game that can't play yet (not built,
// built by another version, damaged) leaves the hub open at it, where it says why.
// (defined in main.cpp, which every platform builds; the Android app has no launcher)
extern bool g_hubPlay;
static bool s_quitWhenGameEnds = false;

bool Launcher_Run(std::string& dataDir, const std::string& isoPath, const fs::path& installDest)
{
    // the chosen game's details
    HWND hwnd = (HWND)UiWindow_Create(AppInfo::kTitle, kGameCount > 1 ? 1360 : 1060, kGameCount > 1 ? 820 : 740);
    // "Not responding": where this thread is stuck goes to the log and a report (crash.h)
    if (!hwnd)
    {
        LOG_WARN("launcher: its window couldn't be made; going straight to the game");
        return true;
    }
    Crash_WatchWindowThread(hwnd, "hub");
#ifdef RECOMP_UI_SDL
    s_graphicsDevice = UiGfx_Start(hwnd);
    if (!s_graphicsDevice)
    {
        UiWindow_Destroy();
        return true;
    }
#else
    // two back buffers in the flip model, drawn to as render targets
    DXGI_SWAP_CHAIN_DESC sd = {};
    sd.BufferCount = 2;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hwnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
#ifdef _WIN32
    {
        // (a flip-model swap chain shows a frame before the next vblank only with this flag,
        // where the card, driver and Windows allow it)
        IDXGIFactory5* f5 = nullptr;
        BOOL allow = FALSE;
        if (SUCCEEDED(CreateDXGIFactory1(__uuidof(IDXGIFactory5), (void**)&f5)) &&
            SUCCEEDED(f5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &allow, sizeof(allow))))
            s_tearing = allow != FALSE;
        if (f5) f5->Release();
    }
    // a frame latency waitable swap chain, which may tear when allowed (the same flags again
    // whenever the buffers are resized)
    s_swapFlags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT | (s_tearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0);
#endif
    sd.Flags = s_swapFlags;
    // no list of feature levels: the runtime's default one (11_0, 10_1, 10_0, 9_3, 9_2, 9_1), so
    // older GPUs still get the launcher
    D3D_FEATURE_LEVEL level;
    HRESULT made = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
                                                 &sd, &s_windowSwapChain, &s_graphicsDevice, &level, &s_deviceContext);
    if (FAILED(made))
    {
        LOG_WARN("launcher: no Direct3D 11 device for its window ({:08x}); going straight to the game", (uint32_t)made);
        UiWindow_Destroy();
        return true;
    }
    MakeTargetView();
#ifdef _WIN32
    // one frame queued at most, and its waitable object (the flag above)
    IDXGISwapChain2* swap2 = nullptr;
    if (SUCCEEDED(s_windowSwapChain->QueryInterface(__uuidof(IDXGISwapChain2), (void**)&swap2)))
    {
        swap2->SetMaximumFrameLatency(1);
        s_frameWait = swap2->GetFrameLatencyWaitableObject();
        swap2->Release();
    }
#endif
#endif   // RECOMP_UI_SDL
    UiWindow_Show();
    IMGUI_CHECKVERSION();   // (debug builds: the ImGui headers match the compiled library)
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;   // window places aren't kept between runs
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    // multi-viewports (ImGui's docking build): while a game renders inside this window, the
    // hub's dialogs, menus and pop-ups open as windows of their own over it (as Dolphin's
    // dialogs); otherwise they stay inside it as before. Not for the screenshot test aid,
    // which captures this window alone.
    // (nor in a test run on somebody's PC, RECOMP_TEST_WINDOW (platform/win32/test_window.h): a menu in a
    // window of its own would take the keyboard focus)
    const char* testWindow = getenv("RECOMP_TEST_WINDOW");
    const bool testRun = testWindow && *testWindow && strcmp(testWindow, "0") != 0;
    if (!getenv("RECOMP_UI_SHOT") && !testRun) io.ConfigFlags |= ImGuiConfigFlags_ViewportsEnable;
    io.ConfigViewportsNoTaskBarIcon = true;   // (the dialogs aren't programs of their own)
    // the system's UI font when it has one, the CJK fallbacks, the look, then both backends
    if (std::string font = Platform_UiFont(); !font.empty()) io.Fonts->AddFontFromFileTTF(font.c_str(), 18.0f);
    SettingsUI_AddFallbackFonts();
    SettingsUI_ApplyStyle();
    UiBackend_Init(hwnd);
#ifdef RECOMP_UI_SDL
    UiGfx_StartImGui(s_graphicsDevice);
#else
    ImGui_ImplDX11_Init(s_graphicsDevice, s_deviceContext);
    // the windows of their own get flip-model swap chains, as this window's. ImGui's default
    // for them is the old blit model (DXGI_SWAP_EFFECT_DISCARD), and on Windows 11 its
    // frames never reached the screen: the dialogs drew correctly (read back, they were all
    // there) but showed as black rectangles. Flip model hands each frame straight to the
    // desktop compositor, which is the path Microsoft recommends since Windows 10.
    {
        DXGI_SWAP_CHAIN_DESC vsd = {};
        vsd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        vsd.SampleDesc.Count = 1;
        vsd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        vsd.BufferCount = 2;
        vsd.Windowed = TRUE;
        vsd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        ImGui_ImplDX11_SetSwapChainDescs(&vsd, 1);
    }
#endif
    UiImage_SetDevice(s_graphicsDevice);   // (thumbnails and covers become textures of this device)
    State st;
    st.gameDir = installDest;
    st.data = dataDir.empty() ? installDest : fs::path(dataDir);   // --data / last game played, if any
    Rescan(st);
    if (kGameCount > 1) Library_StartScan();   // the game folders' games, found in the background
#ifndef __ANDROID__
    // what an update did last time (a failed one: its window says so), its folder removed;
    // then a newer release, looked for in the background (a release build, unless Help >
    // "Check for updates at start" is off; the status bar says when there is one).
    // Test aid: RECOMP_UI_UPDATE=check checks in any build; =install also downloads what it finds
    // and restarts through RecompArch-Updater, and the program it starts quits.
    static const char* updateTest = getenv("RECOMP_UI_UPDATE");
    if (kGameCount > 1)
    {
        std::string failed = Updater_CleanUp();
        if (updateTest && !strcmp(updateTest, "install") && (!failed.empty() || !Updater_JustInstalled().empty()))
        {
            LOG_INFO("launcher: update test ended: {}", failed.empty() ? "installed " + Updater_JustInstalled() : failed);
            s_quitAtStart = true;
        }
        else if (!failed.empty())
            st.updateOpen = true;
        else if (updateTest || (g_config.checkUpdates && Updater_IsReleaseBuild() && !getenv("RECOMP_UI_SHOT")))
            Updater_StartCheck(updateTest != nullptr);
        if (updateTest) st.updateOpen = true;
        // just updated: the games whose code the update made outdated are offered at once in
        // Build all games (it closes by itself if none), rather than each game asking on its
        // own page to be built again (test aid: RECOMP_UI_JUST_UPDATED=1 acts as if it was)
        if (failed.empty() && !s_quitAtStart && (!Updater_JustInstalled().empty() || getenv("RECOMP_UI_JUST_UPDATED")))
        {
            st.buildAllAuto = true;
            OpenBuildAll(st);
        }
    }
#endif
    // crash reports waiting for an answer: the hub's status bar says so (Help > Reports)
    st.reports = ReportSend_Pending();
    st.reportsRead = true;
    // Test aid: RECOMP_UI_SHOT=<file.bmp> saves a picture of the launcher window to that file and exits.
    // RECOMP_UI_SHOT_TAB=settings or mods opens that tab first. This mode never asks for a disc image.
    // RECOMP_UI_SHOT_WAIT=<seconds> delays the capture.
    const char* shot = getenv("RECOMP_UI_SHOT");
    uint64_t shotDeadlineMs = 0;   // when the shot may be taken
    if (shot)
    {
        const char* wait = getenv("RECOMP_UI_SHOT_WAIT");
        shotDeadlineMs = Platform_TickMs() + (uint64_t)((wait ? atof(wait) : 0.0) * 1000);
    }
    const char* screenshotTabName = getenv("RECOMP_UI_SHOT_TAB");
    // test aid: RECOMP_UI_VIEW=grid starts the hub's game list as a grid
    if (const char* v = getenv("RECOMP_UI_VIEW"); v && !strcmp(v, "grid")) st.view = GameListView::Grid;
    // test aid: RECOMP_UI_PROPS=1 opens the chosen game's Properties window
    if (getenv("RECOMP_UI_PROPS")) st.propsOpen = true;
    // test aid: RECOMP_UI_CREDITS=1 opens Help > Credits
    if (getenv("RECOMP_UI_CREDITS")) st.creditsOpen = true;
    // test aid: RECOMP_UI_CONFIG=1 opens Options > Settings
    if (getenv("RECOMP_UI_CONFIG")) OpenConfiguration(st);
    // (RECOMP_UI_SETTINGS=<0 to 6>: at that general page, settings_table.h SettingsPage)
    if (const char* c = getenv("RECOMP_UI_SETTINGS"))
    {
        OpenConfiguration(st);
        st.settingsPage = (SettingsPage)std::clamp(atoi(c), 0, (int)SettingsPage::Console - 1);
        // (RECOMP_UI_SHOT_SEARCH=<words>: with these typed in its search)
        if (const char* words = getenv("RECOMP_UI_SHOT_SEARCH")) std::snprintf(st.settingsSearch, sizeof(st.settingsSearch), "%s", words);
    }
    // test aid: RECOMP_UI_CONSOLES=<id> opens Options > Settings at that console
    if (const char* c = getenv("RECOMP_UI_CONSOLES")) OpenConsoles(st, c);
    // test aid: RECOMP_UI_SAVEMGR=gc|wii opens Tools > Save Manager at that console's tab
    if (getenv("RECOMP_UI_SAVEMGR")) OpenSaveManager(st);
    // test aid: RECOMP_UI_CONTROLLERS=1 opens Options > Controllers
    if (getenv("RECOMP_UI_CONTROLLERS")) st.controllersOpen = true;
    // test aids: RECOMP_UI_SKYLANDERS=1 / RECOMP_UI_INFINITY=1 open Tools > Skylanders Portal / Infinity Base
    if (getenv("RECOMP_UI_SKYLANDERS")) st.skylandersOpen = true;
    if (getenv("RECOMP_UI_INFINITY")) st.infinityOpen = true;
    // The hub's first start (nothing installed, no game folders): a welcome window that says
    // how it works and offers a whole folder of disc images first, rather than a file dialog
    // for one image with no explanation. A one-game program, or a damaged install, still asks
    // for the image straight away.
    bool firstHubStart = kGameCount > 1 && st.installs.empty() && Library_Folders().empty();
    // (test aid: RECOMP_UI_WELCOME=1 shows it in a screenshot run too)
    st.welcomeOpen = firstHubStart && (!shot || getenv("RECOMP_UI_WELCOME"));
    // ... with the key files first (step 1, skippable) when some console needs one that isn't in place
    // (KEYS-UI.md); the welcome window follows when it closes. (test aid: RECOMP_UI_KEYS=1 opens it
    // as on the first start, =2 as from Settings > Program > "Key files...")
    if (KeyConsoles())
    {
        const char* keysTest = getenv("RECOMP_UI_KEYS");
        if (st.welcomeOpen && KeySetup_AnyMissing(KeyFileRows()))
        {
            st.keyFilesOpen = st.keyFilesFirst = true;
            st.welcomeOpen = false;
        }
        else if (keysTest)
        {
            st.keyFilesOpen = true;
            st.keyFilesFirst = !strcmp(keysTest, "1");
        }
    }
    st.promptInstall = st.status != DataStatus::Ok && st.status != DataStatus::OtherVersion && !shot && !(kGameCount > 1 && st.installs.empty());

    // the hub plays games in their own process and stays open (hub_game.h): settings and
    // controller mappings it saves go to the playing game, and it holds the real Wii Remotes
    // only while no game plays (the game drives them meanwhile)
    WiimoteReal_SetHubMode();
    SettingsUI_SetLiveHook(HubGame_SettingsChanged);
    Mapping_SetSavedHook(HubGame_ControllersChanged);
    const ImGuiConfigFlags navFlags = io.ConfigFlags;
    // test aid: RECOMP_UI_HUBTEST="<seconds>:<action>,..." drives the hub's game from the
    // launcher: play, pause, resume, screenshot (the game's), fullscreen, reset, stop, quit,
    // config / controllers / close-dialogs (the hub's windows), add-to-steam (Game > Add to
    // Steam for the chosen game, its result in the log only), menu:<name> (a click on that
    // menu's title in the menu bar: menu:Options), cursor:<u>,<v> (the mouse to that point of
    // a game drawn here, 0..1 across its picture: cursor:0.25;0.5), set:<key>=<value> (a
    // setting of the chosen game, as its settings row sets it: set:x360.anisotropy=2,
    // set:xbox_profile1=<profile>), and shot (the hub's window to
    // RECOMP_UI_HUBTEST_SHOT<n>.bmp); seconds from the start
    struct HubStep { uint64_t at; std::string what; };
    std::vector<HubStep> hubSteps;
    if (const char* v = getenv("RECOMP_UI_HUBTEST"))
    {
        std::string all = v;
        uint64_t t0 = Platform_TickMs();
        for (size_t at = 0; at < all.size();)
        {
            size_t end = all.find(',', at);
            if (end == std::string::npos) end = all.size();
            std::string one = all.substr(at, end - at);
            size_t colon = one.find(':');
            if (colon != std::string::npos) hubSteps.push_back({ t0 + (uint64_t)(atof(one.c_str()) * 1000), one.substr(colon + 1) });
            at = end + 1;
        }
    }
    int hubShots = 0;
    bool hubShotNow = false;

    bool play = false;   // Play was pressed this frame
    s_quit = s_quitAtStart;
    int frames = 0;      // frames drawn so far
    bool gameWasOn = false;                  // (a game the hub plays just ended: its report)
    auto gameStarted = std::chrono::system_clock::now();
    while (!s_quit)
    {
        HubGame_Poll();
        if (HubGame_TakeLeftEmbed()) EmbedView_End();   // (it plays in its own window: Vulkan, OpenGL)
        // while a game plays, its controller is the game's: the hub doesn't move with it; and
        // a hub in the background draws a few times a second, not 60
        bool gameOn = HubGame_Running();
        if (gameOn && !gameWasOn) gameStarted = std::chrono::system_clock::now();
        if (!gameOn && gameWasOn)
        {
            EmbedView_End();   // (its shared textures and block)
            OfferGameReport(st, gameStarted);
            const bool refused = !HubGame_Refused().empty();
            if (refused) ShowRefused(st);
            if (UiRom()) Check(st);   // (it may have noted code to build in: cpu/rom_build.h)
            // started by --play: closed with the game, unless it wrote a crash report (the
            // hub stays open with it, for the player to send or not) or didn't start (its page says
            // why) or was ended by force (the status bar says so), or Play waits already
            if (HubGame_ClosesHub(s_quitWhenGameEnds, st.reportsOpen || refused || !HubGame_Forced().empty(), play)) s_quit = true;
            s_quitWhenGameEnds = false;
        }
        // --play: the game chosen by --data, once the hub has read it (Rescan, before the loop)
        if (g_hubPlay && !gameOn)
        {
            g_hubPlay = false;
            if (st.status == DataStatus::Ok && st.unplayableReason.empty() && !st.verifying && !Building(st))
            {
                LOG_INFO("hub: --play: starting {}", st.data.string());
                play = true;
                s_quitWhenGameEnds = true;
            }
            else
                LOG_WARN("hub: --play: {} can't be played yet ({}); the hub stays open at it", st.data.string(),
                         st.unplayableReason.empty() ? "not installed or damaged" : st.unplayableReason);
        }
        gameWasOn = gameOn;
        io.ConfigFlags = gameOn ? (navFlags & ~ImGuiConfigFlags_NavEnableGamepad) : navFlags;
        // (a game drawn here with the keyboard: its keys aren't the hub's, DrawSharedGame)
        if (HubGame_Embedded() && s_gameHadKeys) io.ConfigFlags &= ~ImGuiConfigFlags_NavEnableKeyboard;
        if (gameOn && io.AppFocusLost) UiWait(nullptr, 100);
        // the window's messages (closed: quit); a new size gets back buffers to match
        uint32_t newW = 0, newH = 0;
        if (!UiWindow_Pump(newW, newH)) s_quit = true;
        if (s_quit) break;
#ifndef RECOMP_UI_SDL   // (SDL's renderer follows the window by itself)
        if (newW && newH)
        {
            if (s_backBufferRTV)
            {
                s_backBufferRTV->Release();
                s_backBufferRTV = nullptr;
            }
            s_windowSwapChain->ResizeBuffers(0, newW, newH, DXGI_FORMAT_UNKNOWN, s_swapFlags);
            MakeTargetView();
        }
#endif
        // Never wait long to show a frame: a hub stuck in Present stops answering its window
        // ("Not responding"). That happened with a menu open and the player tabbing away: the
        // desktop stopped taking the hub's frames, so Present waited for a buffer to come back
        // and nothing else ran. So:
        // - while Windows says the window can't be seen (minimized, covered: Present answered
        //   DXGI_STATUS_OCCLUDED), it isn't drawn; only asked a few times a second whether it
        //   can be again (DXGI_PRESENT_TEST shows nothing), as Dear ImGui's DX11 example does;
        // - otherwise it draws only when the swap chain can take the frame (s_frameWait, at most
        //   a tenth of a second here), so Present has a buffer and returns at once. If none comes,
        //   this frame is skipped and the window's messages are answered again first.
        //   (Not while a game plays inside this window: its window covers this one's picture,
        //   but the hub's dialogs, windows of their own then, still have to be drawn.)
        // (macOS: where the frame is drawn, below)
#ifndef RECOMP_UI_SDL
        static bool occluded = false;
        if (occluded && !HubGame_Embedded())
        {
            if (s_windowSwapChain->Present(0, DXGI_PRESENT_TEST) == DXGI_STATUS_OCCLUDED)
            {
                UiWait(nullptr, 50);
                continue;
            }
            occluded = false;
        }
#endif
#ifdef _WIN32
        // a game drawn here through shared textures: draw when its next frame is ready (so it
        // is presented at once, not up to a refresh later), or after a frame's time without one
        // (paused, loading: the hub's own menus still move)
        if (HubGame_Embedded()) EmbedView_WaitFrame(17);
        if (s_frameWait)
        {
            // (logged once a second while none comes: the desktop isn't taking the frames)
            // (woken by a message instead: back to them first, then wait again; the buffer, if
            // it came at the same time, is still there)
            static int noBuffer = 0;
            static uint64_t waitStart = 0;
            if (!waitStart) waitStart = Platform_TickMs();
            if (!UiWait(s_frameWait, 100))
            {
                if (Platform_TickMs() - waitStart < 100) continue;
                waitStart = 0;
                if (++noBuffer % 10 == 0)
                    LOG_WARN("launcher: no frame buffer free for {} s (the desktop isn't taking the hub's frames; window {}{}{})", noBuffer / 10,
                             IsIconic((HWND)hwnd) ? "minimized" : "not minimized",
                             IsWindowVisible((HWND)hwnd) ? ", visible" : ", hidden",
                             GetForegroundWindow() == (HWND)hwnd ? ", in front" : "");
                continue;
            }
            if (noBuffer >= 10) LOG_INFO("launcher: frame buffers free again after {} s", noBuffer / 10);
            noBuffer = 0;
            waitStart = 0;
        }
#endif
        // test aid: RECOMP_UI_TEST_HANG=<seconds> stops this thread that long once (the "Not
        // responding" watch, Crash_WatchWindowThread)
        if (static const char* th = getenv("RECOMP_UI_TEST_HANG"); th && *th)
        {
            static int testFrames = 0;
            if (++testFrames == 60) Platform_SleepMs((uint32_t)(atof(th) * 1000));
        }
        // With no usable data, the disc image picker opens once a few frames have been rendered.
        if (st.promptInstall && frames > 2)
        {
            st.promptInstall = false;
            RunInstall(st, isoPath, st.status == DataStatus::Missing);
        }

        // files or a folder dropped on the window (the hub; a one-game program has its own game only)
        if (const std::vector<fs::path> dropped = UiWindow_TakeDropped(); kGameCount > 1) InstallGiven(st, isoPath, dropped);

        PollBuild(st);
        PollReportSend(st);
#ifndef __ANDROID__
        if (updateTest && !strcmp(updateTest, "install"))
        {
            // (test aid, above)
            static bool started = false;
            UpdateState us = Updater_State();
            if (us == UpdateState::Available && !started)
            {
                started = true;
                Updater_StartInstall();
            }
            else if (us == UpdateState::Ready)
            {
                std::string error;
                if (!Updater_FinishAndRestart(error)) LOG_ERROR("launcher: {}", error);
                s_quit = true;
            }
            else if (us == UpdateState::Failed || us == UpdateState::UpToDate)
            {
                LOG_INFO("launcher: update test ended: {} {}", (int)us, Updater_Error());
                s_quit = true;
            }
        }
#endif
        // a game folder scan finished: the list shows what it found
        const bool scanned = !Library_Scanning();   // (before the poll: then its result is the newest)
        if (Library_Poll(st.images))
        {
            // (a disc image that crashed the last run made a crash report: Help > Reports)
            if (!Library_Crashed().empty()) st.reports = ReportSend_Pending();
            st.list = GameList_Build(st.installs, st.images);
            GameList_AddMadeUp(st.list);
            Check(st);   // (the chosen game's line: what loading it found)
            // test aid: RECOMP_UI_BUILDALL=1 opens Tools > Build all games once the game folders
            // are read (it lists their games that aren't installed too)
            // (=<release ID>: also ticks only that game and starts, DrawBuildAll)
            static bool buildAllTest = getenv("RECOMP_UI_BUILDALL") != nullptr;
            if (buildAllTest && !Library_Scanning())
            {
                buildAllTest = false;
                OpenBuildAll(st);
            }
        }
        // test aid: RECOMP_UI_FOUND=1 shows what is in all the game folders as if just added
        static bool foundTest = getenv("RECOMP_UI_FOUND") != nullptr;
        if (foundTest && scanned)
        {
            foundTest = false;
            st.foundFolders = Library_Folders();
        }
        if (scanned && !st.foundFolders.empty() && !st.foundReady)
        {
            std::vector<FoundImage> images;
            for (const LibraryImage& i : st.images) images.push_back({ i.path, i.id, i.needsKey });
            std::vector<KnownGame> games;
            for (const GameListEntry& e : st.list) games.push_back({ e.id, e.title, e.console, e.image, !e.data.empty(), e.unplayable });
            const std::vector<fs::path> unknown = Library_Unknown();
            std::vector<FoundUnsupported> unsupported;
            for (const fs::path& p : unknown)
                if (const RomUnsupported u = Rom_Unsupported(p); !u.console.empty()) unsupported.push_back({ p, u.console, u.why });
            st.found = FoundGames_List(st.foundFolders, images, unknown, Library_Crashed(), Library_Locked(), games, unsupported);
            for (FoundGame& f : st.found)
                if (f.state == FoundGame::State::Unknown)
                    if (f.why = Rom_Instead(f.file); !f.why.empty())
                    {
                        f.why[0] = (char)std::toupper((unsigned char)f.why[0]);
                        if (f.why.back() != '.') f.why += '.';
                    }
            st.foundReady = st.foundCursor = true;
        }
        // the game inside this window: its fullscreen requests (the game is part of this window's
        // own picture, under its menus, so nothing the hub opens needs a window of its own)
        if (int fs = HubGame_TakeFullscreenRequest(); fs >= 0) UiWindow_SetFullscreen(fs == 1);
        if (!HubGame_Embedded() && UiWindow_Fullscreen()) UiWindow_SetFullscreen(false);   // (its game ended)
        // the game inside has Keep window on top: this window is, while it plays
        static bool onTop = false;
        if (HubGame_OnTop() != onTop) UiWindow_SetOnTop(onTop = HubGame_OnTop());
#ifdef RECOMP_UI_SDL
        UiGfx_NewFrame();
#else
        ImGui_ImplDX11_NewFrame();
#endif
        UiBackend_NewFrame();
        if (shot)
        {
            PressShotKeys();
#ifndef RECOMP_UI_SDL
            // Lay out by the back buffer's size, not the client area: a test may run with the window minimised.
            DXGI_SWAP_CHAIN_DESC now;
            if (SUCCEEDED(s_windowSwapChain->GetDesc(&now)))
                io.DisplaySize = ImVec2((float)now.BufferDesc.Width, (float)now.BufferDesc.Height);
#endif
        }
        ImGui::NewFrame();
        // the launcher's main window fills the whole main viewport
        const ImGuiViewport* mainVp = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(mainVp->Pos);
        ImGui::SetNextWindowSize(mainVp->Size);
        ImGui::SetNextWindowViewport(mainVp->ID);
        bool hub = kGameCount > 1;
        // the game in this window, fullscreen: the game fills the window, nothing of the hub
        // around it (as Dolphin's main window when it renders there)
        bool gameFull = HubGame_Embedded() && UiWindow_Fullscreen();
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, gameFull ? ImVec2(0, 0) : ImGui::GetStyle().WindowPadding);
        ImGui::Begin("launcher", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                              ImGuiWindowFlags_NoBringToFrontOnFocus | (gameFull ? 0 : ImGuiWindowFlags_MenuBar));
        ImGui::PopStyleVar();
        if (!gameFull) DrawMenuBar(st, play, isoPath, hub);
        float bottom = gameFull ? 0.0f : ImGui::GetFrameHeightWithSpacing();   // the status bar
        if (hub && HubGame_Embedded())
        {
            // Render to the main window: where the toolbar and game list are, the game's picture
            // (drawn through shared textures, DrawSharedGame)
            if (!gameFull) DrawToolbar(st, play, isoPath);
            ImVec2 at = ImGui::GetCursorScreenPos();
            ImVec2 size(ImGui::GetContentRegionAvail().x, ImGui::GetContentRegionAvail().y - bottom);
            DrawSharedGame(at, size, hwnd);
        }
        else if (hub)
        {
            // Dolphin's layout: toolbar and the game list across the whole window; a game's
            // details only in its Properties window (DrawProperties)
            DrawToolbar(st, play, isoPath);
            float h = ImGui::GetContentRegionAvail().y - bottom;
            ImGui::BeginChild("library", ImVec2(0, h), ImGuiChildFlags_NavFlattened);
            DrawLibrary(st, play);
            ImGui::EndChild();
        }
        else
        {
            ImGui::BeginChild("details", ImVec2(0, -bottom), ImGuiChildFlags_NavFlattened);
            DrawDetails(st, play, isoPath, screenshotTabName, frames);
            ImGui::EndChild();
        }
        if (!gameFull) DrawStatusBar(st);
        // the camera's off hotkey, Ctrl+Shift+C, whatever has it (the game's or the preview)
        if (CameraUI_AnyOn() && ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_C))
            CameraUI_TurnOff();
        if (hub)
        {
            DrawGameFolders(st);
            if (KeyConsoles()) DrawKeyFiles(st, play, isoPath);
            DrawWelcome(st, isoPath);
#ifndef __ANDROID__
            DrawUpdate(st);
#endif
            DrawSaveManager(st);
            // (in a one-game program these are on its Play tab: DrawHome)
            if (KeyConsoles()) DrawKeyPrompt(st, play, isoPath);
        }
        ImGui::End();
        if (hub)
        {
            DrawProperties(st, play, isoPath, screenshotTabName, frames);
            DrawBiosPrompt(st, play);
            DrawReportsWindow(st);
            DrawCredits(st);
            DrawFoundGames(st);
            DrawBuildAll(st);
            AchievementsUI_Draw(st.achievementsOpen);
            DrawSettings(st);
            // Options > Controllers sets every game's controllers, so it edits the global
            // settings, as Options > Settings does (and as Dolphin's controller settings
            // are global). Before, it edited the settings in use, which in the hub are the
            // chosen game's own: a port set there was saved in that game's config.ini only, and
            // every other game (and that one, once the setting was cleared) was back on Auto.
            static bool controllersWereOpen = false;
            if (st.controllersOpen && !controllersWereOpen)
            {
                st.propsOpen = st.consolesOpen = false;   // (one set of settings is edited at a time)
                Config_Switch((Platform_UserDir() / "config.ini").string());
            }
            ControllersUI_Draw(&st.controllersOpen);
            if (!st.controllersOpen && controllersWereOpen && !st.configOpen && !st.consolesOpen)
                Check(st);   // back to the chosen game's settings (its own on top of the global ones)
            controllersWereOpen = st.controllersOpen;
            FiguresUI_Draw(&st.skylandersOpen, &st.infinityOpen);
        }

        // (the camera preview closes when its settings page wasn't drawn this frame)
        CameraUI_Frame();
        // draw: the back buffer cleared to near black, then the UI over it
        ImGui::Render();
        const float clear[4] = { 0.035f, 0.04f, 0.05f, 1.0f };
#ifdef RECOMP_UI_SDL
        // A window nobody can see isn't drawn, so nothing waits for the screen and the hub goes on
        // answering ("Never wait long to show a frame", above); all else in this loop still runs, a
        // few times a second. The first frames are always drawn (the window is shown after one), and
        // those a test takes a picture of.
        const bool drawn = frames < 5 || shot || hubShotNow || UiGfx_Seen(s_graphicsDevice);
        if (drawn) UiGfx_Draw(s_graphicsDevice, clear);
        auto saveShot = [](const char* path) { return UiGfx_Save(s_graphicsDevice, path); };
#else
        auto saveShot = [](const char* path) { return UI_SaveBoundTarget(s_graphicsDevice, s_deviceContext, path); };
        s_deviceContext->OMSetRenderTargets(1, &s_backBufferRTV, nullptr);
        s_deviceContext->ClearRenderTargetView(s_backBufferRTV, clear);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        // the windows of their own (multi-viewports): their own swap chains, drawn here
        if (io.ConfigFlags & ImGuiConfigFlags_ViewportsEnable)
        {
            ImGui::UpdatePlatformWindows();
            ImGui::RenderPlatformWindowsDefault();
            s_deviceContext->OMSetRenderTargets(1, &s_backBufferRTV, nullptr);   // (they bound their own targets)
        }
#endif
        if (hubShotNow)
        {
            hubShotNow = false;
            const char* base = getenv("RECOMP_UI_HUBTEST_SHOT");
            if (base) saveShot((std::string(base) + std::to_string(++hubShots) + ".bmp").c_str());
        }
        frames++;
        // test aid: the screenshot, once a few frames are drawn and the wait is over; then quit
        if (shot && frames > 5 && Platform_TickMs() >= shotDeadlineMs)
        {
            bool saved = saveShot(shot);
            LOG_INFO("launcher: screenshot {} {}", shot, saved ? "saved" : "could not be saved");
            s_quit = true;
        }
#ifdef RECOMP_UI_SDL
        if (drawn) UiGfx_Present(s_graphicsDevice);
        else UiWait(nullptr, 50);
#else
        // (a game drawn here: its VSync setting, ui/embed_view.h; off shows the frame at once)
        int vsync = HubGame_Embedded() ? EmbedView_VSync() : 1;
        HRESULT presented = s_windowSwapChain->Present(vsync ? 1 : 0, !vsync && s_tearing ? DXGI_PRESENT_ALLOW_TEARING : 0);
        if (HubGame_Embedded()) EmbedView_Presented();
        occluded = presented == DXGI_STATUS_OCCLUDED;   // (above)
        // (each other answer than S_OK, once: what Present said when the hub stalls)
        if (static std::vector<HRESULT> seen; presented != S_OK && std::find(seen.begin(), seen.end(), presented) == seen.end())
        {
            seen.push_back(presented);
            LOG_INFO("launcher: Present answered {:08x}", (uint32_t)presented);
        }
#endif
        // Play while the last game still saves and ends: this one starts as soon as that is gone, if
        // it is still the chosen one then. (Play while a game plays: nothing, as before)
        // (a PlayStation disc without a BIOS file: the question first, then Play again. A scripted hub, RECOMP_UI_HUBTEST, never waits
        // for an answer, unless RECOMP_UI_BIOSASK=1 tests the question itself)
        if (static const bool ask = !getenv("RECOMP_UI_HUBTEST") || getenv("RECOMP_UI_BIOSASK"); play && ask && hub && !HubGame_Running() && AskForBios(st)) play = false;
        if (!play) HubGame_DropPlay();
        else play = HubGame_Play(st.data, st.status == DataStatus::Ok && st.unplayableReason.empty() && !st.verifying && !Building(st)) != HubPlay::Drop;
        // (an Xbox 360 game an older version installed: its program is stored decrypted first,
        // which needs the player's key once, install/xex_plain.h)
        if (play && !HubGame_Running())
        {
            std::string error;
            if (!Xex_PrepareInstall(st.data, error))
            {
                play = false;
                if (!AskForMissingKey(st, error, true))
                    Platform_ErrorBox(AppInfo::kTitle, "The game failed to launch. Reason: " + error);
            }
        }
        // Play: the chosen game in its own window (the hub stays)
        if (play && !HubGame_Running())
        {
            play = false;
            RememberChosen(st.data);
            std::string error;
            // Display > Render to the main window (the chosen game's setting): the game draws
            // inside this one through shared textures (ui/embed_view.h; Windows). Elsewhere, or
            // when the shared block can't be made, it plays in a window of its own.
            std::string embed;
#ifdef _WIN32
            // (its own, also while Configuration or Consoles has other settings in use)
            const GameRelease* rel = Release_Find(Release_InstalledId(st.data));
            const bool inMain = rel && rel->gameInfo ? GameFolder_SettingsOf(*rel->gameInfo).renderToMain : g_config.renderToMain;
            if (hub && inMain)
            {
                embed = EmbedView_Begin(s_graphicsDevice, s_deviceContext);
                if (embed.empty()) LOG_WARN("hub: cannot share the game's picture; it plays in its own window");
            }
#endif
            s_gameKeys = true;
            st.refused.erase(st.data);
            if (!HubGame_Start(st.data, error, embed))
            {
                EmbedView_End();
                Platform_ErrorBox(AppInfo::kTitle, "The game failed to launch. Reason: " + error);
            }
        }
        // a setting that needs the game restarted, and the player said so
        if (SettingsUI_TakeRestartRequest()) HubGame_Restart();   // (a new process: every setting is read again)
        if (!hubSteps.empty() && Platform_TickMs() >= hubSteps.front().at)
        {
            std::string w = hubSteps.front().what;
            hubSteps.erase(hubSteps.begin());
            LOG_INFO("hub test: {}", w);
            if (w == "play") play = true;
            else if (w == "stop") HubGame_Stop();
            else if (w.rfind("bios:", 0) == 0) st.biosTest = w.substr(5);   // (with RECOMP_UI_BIOSASK: the answer to its question)
            else if (w == "reset") HubGame_Reset();
            else if (w.rfind("drop:", 0) == 0) InstallGiven(st, isoPath, { fs::path(std::u8string(w.begin() + 5, w.end())) }, false);   // (as if dropped on the window)
            else if (w == "quit") s_quit = true;
            else if (w == "shot") hubShotNow = true;
            else if (w == "fullscreen") ToggleGameFullscreen();
            else if (w == "config") OpenConfiguration(st);
            else if (w == "controllers") st.controllersOpen = true;
            else if (w == "close-dialogs") { st.configOpen = st.consolesOpen = st.controllersOpen = false; }
            else if (w == "add-to-steam") AddToSteam(st, false);   // (Game > Add to Steam, no boxes)
            else if (w.rfind("set:", 0) == 0)
            {
                // a setting of the chosen game changed as its settings row changes it (saved into
                // the settings in use, then the playing game is told, as the settings pages do):
                // set:x360.anisotropy=2 (a console family's row), set:xbox_profile1=<profile>
                const std::string kv = w.substr(4);
                const size_t eq = kv.find('=');
                const std::string k = kv.substr(0, eq), v = eq == std::string::npos ? "" : kv.substr(eq + 1);
                bool ok = false;
                if (k.size() == 13 && k.rfind("xbox_profile", 0) == 0 && k[12] >= '1' && k[12] <= '4')
                {
                    Mapping_SetGameProfile(XboxPad_Kind(), k[12] - '1', v);
                    ok = true;
                }
                else ok = Config_SetFamily(k, v);
                LOG_INFO("hub test: set {} = {} {}", k, v, ok ? "(saved, the game told)" : "(refused)");
                if (ok && Config_Save()) HubGame_SettingsChanged();
            }
#ifdef _WIN32
            else if (w.rfind("cursor:", 0) == 0)
            {
                // the mouse to that point of the game's picture (u,v: 0..1 across it)
                float u = 0.5f, v = 0.5f;
                sscanf(w.c_str() + 7, "%f;%f", &u, &v);   // (";": the steps are separated by commas)
                SetCursorPos((int)(s_gameAt.x + u * s_gameSize.x), (int)(s_gameAt.y + v * s_gameSize.y));
            }
            else if (w.rfind("menu:", 0) == 0 && s_menuAt.count(w.substr(5)))
            {
                // a real click on that menu's title (the cursor moved there; the input as the
                // mouse gives it, so the menu opens as for a player)
                ImVec2 at = s_menuAt[w.substr(5)];
                SetCursorPos((int)at.x, (int)at.y);
                INPUT in[2] = {};
                in[0].type = in[1].type = INPUT_MOUSE;
                in[0].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
                in[1].mi.dwFlags = MOUSEEVENTF_LEFTUP;
                SendInput(2, in, sizeof(INPUT));
            }
#endif
            else HubGame_Send(w);
        }
    }
    HubGame_Stop();   // (closing the hub stops the game it plays, as Dolphin's does)
    // (it saves first; the window goes on answering Windows meanwhile, or it would count as hung)
    bool told = false;
    for (const uint64_t from = Platform_TickMs(); HubGame_Running() && !HubGame_WontEnd();)
    {
        UiWindow_KeepResponding();
        HubGame_Poll();
        // (only when it takes a moment: a game that ends at once needs no words)
        if (!told && HubGame_Running() && Platform_TickMs() - from > 400) told = DrawClosing();
        Platform_SleepMs(20);
    }

    st.verifyProgress.cancel = true;   // (a file check still running stops early)
    Library_Stop();
    if (st.fullCheckThread.joinable()) st.fullCheckThread.join();
    if (st.sendThread.joinable()) st.sendThread.join();   // a report being sent finishes first
    if (st.buildAllFind.joinable()) st.buildAllFind.join();
    BuildQueue_Cancel();   // (Build all: the build under way stops with the hub)
    // tear down in the reverse order: textures, ImGui's backends and context, then D3D11
    UiImage_SetDevice(nullptr);
#ifdef RECOMP_UI_SDL
    UiGfx_StopImGui();
    UiBackend_Shutdown();
    ImGui::DestroyContext();
    UiGfx_Stop(s_graphicsDevice);
    s_graphicsDevice = nullptr;
#else
    ImGui_ImplDX11_Shutdown();
    UiBackend_Shutdown();
    ImGui::DestroyContext();
    if (s_backBufferRTV) s_backBufferRTV->Release();
#ifdef _WIN32
    if (s_frameWait) CloseHandle(s_frameWait);
    s_frameWait = nullptr;
#endif
    if (s_windowSwapChain) s_windowSwapChain->Release();
    if (s_deviceContext) s_deviceContext->Release();
    if (s_graphicsDevice) s_graphicsDevice->Release();
    s_windowSwapChain = nullptr;
    s_deviceContext = nullptr;
    s_graphicsDevice = nullptr;
    s_backBufferRTV = nullptr;
#endif
    UiWindow_Destroy();
    (void)dataDir;   // (the games play in their own process now: this one never becomes a game)
    LOG_INFO("launcher: quit");
    return false;
}
