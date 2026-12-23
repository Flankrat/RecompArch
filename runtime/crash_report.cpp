// SPDX-License-Identifier: GPL-3.0-or-later
// Crash reports (crash_report.h): a folder per abnormal end with what helps to find out why.
#include "crash_report.h"
#include "app_info.h"
#include "game.h"
#include "game_folder.h"
#include "log.h"
#include "minidump_private.h"
#include "version.h"
#include "cpu/cpu.h"
#include "cpu/game_build.h"
#include "install/local_games.h"
#include "install/verify.h"
#include "kernel/crash.h"
#include "kernel/memory.h"
#include "kernel/threads.h"
#include "platform/modules.h"
#include "platform/platform.h"

#ifdef _WIN32
#include <windows.h>   // (GetShortPathNameW)
#endif

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <mutex>
#include <regex>
#include <sstream>
#include <vector>

namespace fs = std::filesystem;

// platform/<os>/: the computer in a few lines, process ids, and the minidump (Windows)
std::string Platform_HostSummary();
uint32_t Platform_ProcessId();
bool Platform_ProcessAlive(uint32_t pid);
bool Platform_WriteMiniDump(const fs::path& path, void* exceptionInfo);

extern uint32_t g_framesPresented;
std::string g_gpuDescription;       // the graphics card, set by the renderer when it starts

static fs::path s_userDir;          // where the log, config.ini and crash_reports/ are
static fs::path s_marker;           // crash_reports/<program>.<pid>.running
static uint64_t s_startMs = 0;      // Platform_TickMs() at the start
static std::string s_started;       // start time, for the marker and the reports
static std::string s_game = "(none yet: launcher)";
static std::string s_dataDir;
static std::string s_gameId;        // the reported game's ID (GMSE01), for LogOfOtherGame
static bool s_appOnly = false;      // CrashReport_SetUserDir: no game session in this process
static fs::path s_recipeDir;        // an experimental game's recipe (CrashReport_SetGame)
static fs::path s_buildLog;         // the game's build log (cpu/game_build.h), for "build" reports
static fs::path s_gameSettings, s_consoleSettings;   // what the game and its console set for themselves (game_folder.h)
static fs::path s_layout;           // <game>-layout.txt next to it (tools/build_game_code.py)
static std::vector<uintptr_t> s_frames;   // CrashReport_SetHostFrames: pc first
static std::mutex s_mutex;

// ---------------------------------------------------------------- helpers
static std::string Now(const char* fmt)
{
    std::time_t t = std::time(nullptr);
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    char buf[64];
    std::strftime(buf, sizeof(buf), fmt, &tm);
    return buf;
}

// The user's home folder in paths becomes "~", so a report can be shared without the
// account name (C:\Users\<name>\..., /home/<name>/...). Every spelling of it the logs can
// hold: the Unicode one (getenv's ANSI copy differs for a name with accents or another
// script), with either separator, its 8.3 short form (C:\Users\JOHNDO~1), and in any
// letter case (Windows paths are case-insensitive, so logs mix them). Whatever still names a
// folder under Users after that is hidden too.
static const std::vector<std::string>& HomeSpellings()
{
    static const std::vector<std::string> homes = [] {
        std::vector<std::string> v;
        auto add = [&](const fs::path& p) {
            std::u8string a = p.u8string(), b = p.generic_u8string();
            for (const std::u8string& u : { a, b })
                if (u.size() >= 4) v.emplace_back(u.begin(), u.end());
        };
#ifdef _WIN32
        if (const wchar_t* w = _wgetenv(L"USERPROFILE"))
        {
            add(fs::path(w));
            wchar_t shortPath[MAX_PATH];
            DWORD n = GetShortPathNameW(w, shortPath, MAX_PATH);
            if (n && n < MAX_PATH) add(fs::path(shortPath));
        }
#endif
        if (const char* h = std::getenv("HOME")) add(fs::path(h));
        // (longest first: a short form can be the start of the long one's other spelling)
        std::sort(v.begin(), v.end(), [](const std::string& x, const std::string& y) { return x.size() > y.size(); });
        return v;
    }();
    return homes;
}

static std::string Private(std::string s)
{
    auto lower = [](std::string t) {
        for (char& c : t) c = (char)std::tolower((unsigned char)c);   // (ASCII letters; the rest as they are)
        return t;
    };
    for (const std::string& h : HomeSpellings())
    {
        std::string lh = lower(h);
        std::string ls = lower(s);
        for (size_t p = 0; (p = ls.find(lh, p)) != std::string::npos;)
        {
            s.replace(p, h.size(), "~");
            ls.replace(p, h.size(), "~");
            p += 1;
        }
    }
    // any other "<drive>:\Users\<name>" or "/home/<name>": the name hidden
    static const std::regex users(R"((\b[A-Za-z]:[\\/]+[Uu]sers[\\/]+)([^\\/\r\n"']+))", std::regex::icase);
    static const std::regex home(R"((/home/)([^/\r\n"']+))");
    s = std::regex_replace(s, users, "$1<user>");
    s = std::regex_replace(s, home, "$1<user>");
    return s;
}

static std::string ReadFile(const fs::path& p)
{
    std::ifstream f(p, std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

static void WriteFile(const fs::path& p, const std::string& s)
{
    std::ofstream f(p, std::ios::binary);
    f << s;
}

static std::vector<std::string> Lines(const std::string& s)
{
    std::vector<std::string> out;
    std::stringstream ss(s);
    for (std::string l; std::getline(ss, l);)
    {
        if (!l.empty() && l.back() == '\r') l.pop_back();
        out.push_back(l);
    }
    return out;
}

static fs::path s_logPath;   // CrashReport_SetLogPath (--log); empty: the usual one
static fs::path LogPath() { return !s_logPath.empty() ? s_logPath : s_userDir / (std::string(AppInfo::kName) + ".log"); }

static void WriteMarker();

void CrashReport_SetLogPath(const fs::path& path)
{
    s_logPath = path;
    WriteMarker();   // (the marker names this session's log)
}

// A guest code address with the function it is in, when the recipe's symbols name it
// (cpu.cpp): "8001a2c4  OSReport+0x1c"
static std::string GuestAddr(uint32_t addr)
{
    std::string name = Cpu_GuestFunctionLabel(addr);
    return name.empty() ? std::format("{:08x}", addr) : std::format("{:08x}  {}", addr, name);
}

// The guest call chain from the current guest thread's stack (back chain + saved lr), one
// return address per line
static std::string GuestBacktrace()
{
    if (!g_curThread || !g_base) return "  (no guest thread running)\n";
    const PPCContext& c = g_curThread->ctx;
    std::string s = std::format("  r1={:08x} r3={:08x} r4={:08x} r5={:08x} r31={:08x}\n  lr: {}\n  callers:\n", c.r[1], c.r[3],
                                c.r[4], c.r[5], c.r[31], GuestAddr(c.lr));
    uint32_t fp = c.r[1];
    for (int i = 0; i < 16 && fp >= 0x80000000 && fp < 0x93600000; i++)
    {
        uint32_t next = Read32(fp);
        if (next < 0x80000000 || next >= 0x93600000 || next <= fp) break;
        s += "    " + GuestAddr(Read32(next + 4)) + "\n";
        fp = next;
    }
    return s;
}

// report.txt: the summary first, then the start and end of the log
static std::string ReportText(const char* kind, const std::string& what, const std::string& log, bool live,
                              const std::string& extraFiles)
{
    std::string r;
    r += std::format("{} crash report ({})\n", AppInfo::kName, kind);
    r += std::string(60, '=') + "\n";
    r += std::format("What happened: {}\n", Private(what));
    r += std::format("When:          {}\n", Now("%Y-%m-%d %H:%M:%S"));
    if (live)
    {
        // (a report made from the Android app's menus has no session of its own to describe)
        if (!s_appOnly)
            r += std::format("Session:       started {}, ran {} s, {} frames shown\n", s_started,
                             (Platform_TickMs() - s_startMs) / 1000, g_framesPresented);
        r += std::format("Program:       {} {} ({})\n", AppInfo::kName, (const char*)g_version, AppInfo::kTitle);
        r += std::format("Game:          {}\n", s_game);
        if (!s_dataDir.empty()) r += std::format("Installed at:  {}\n", Private(s_dataDir));
        r += "Computer:\n" + Private(Platform_HostSummary());
        r += "Guest (game code) state:\n" + GuestBacktrace();
    }
    r += "\nFiles in this folder:\n  report.txt   this summary\n";
    r += std::format("  {}.log  the program's log{}\n", AppInfo::kName, log.empty() ? " (none)" : "");
    r += "  config.ini   the settings\n" + extraFiles;
    r += "Nothing here contains game data; paths under your user folder are shown as ~.\n";
    if (extraFiles.find("minidump.dmp") != std::string::npos)
        r += "(minidump.dmp names files without their folders, Windows' own excepted. The threads' stacks in\n"
             "it are copied as they were: your user folder and name are blanked there too, but a cut-off\n"
             "piece of them can remain.)\n";
    if (fs::exists(s_userDir / "hang_dump"))
        r += "Not included: hang_dump/ next to the program holds the game's memory (game data, keep it\n"
             "private: only for the person debugging this on their own copy of the game).\n";
    auto lines = Lines(Private(log));
    if (!lines.empty())
    {
        r += "\n--- start of the log ---\n";
        for (size_t i = 0; i < lines.size() && i < 40; i++) r += lines[i] + "\n";
        if (lines.size() > 40)
        {
            r += "\n--- end of the log ---\n";
            for (size_t i = lines.size() > 240 ? lines.size() - 200 : 40; i < lines.size(); i++) r += lines[i] + "\n";
        }
    }
    return r;
}

static fs::path NewReportDir(const char* kind)
{
    fs::path dir = s_userDir / "crash_reports" / std::format("{}_{}_{}", AppInfo::kName, Now("%Y-%m-%d_%H-%M-%S"), kind);
    std::error_code ec;
    for (int i = 2; fs::exists(dir, ec); i++)   // two in the same second
        dir = s_userDir / "crash_reports" / std::format("{}_{}_{}_{}", AppInfo::kName, Now("%Y-%m-%d_%H-%M-%S"), kind, i);
    fs::create_directories(dir, ec);
    return ec ? fs::path() : dir;
}

// A player's report about a game is made after the game has closed, so the newest game log
// may be another game's: on Android any installed game can be reported from its settings, and
// a Super Mario Sunshine report (Sentry RECOMPARCH-Z) arrived with a Kirby Air Ride session's
// log. Returns the other game's ID when the log's last "game release:" line (region.cpp)
// names a different game than the one reported, else "" (also when it names none).
static std::string LogOfOtherGame(const std::string& log)
{
    if (s_gameId.empty()) return {};
    size_t at = log.rfind("game release: ");
    if (at == std::string::npos) return {};
    std::string line = log.substr(at, log.find('\n', at) - at);
    size_t open = line.rfind('('), close = line.rfind(')');
    if (open == std::string::npos || close == std::string::npos || close < open) return {};
    std::string id = line.substr(open + 1, close - open - 1);
    return id == s_gameId ? std::string() : id;
}

static void CopyPrivate(const fs::path& from, const fs::path& to)
{
    std::error_code ec;
    if (fs::exists(from, ec)) WriteFile(to, Private(ReadFile(from)));
}

static void WriteMarker()
{
    if (s_marker.empty()) return;
    WriteFile(s_marker, std::format("started={}\nversion={}\ngame={}\ndata={}\nlog={}\n", s_started, (const char*)g_version,
                                    s_game, s_dataDir, LogPath().string()));
}

// stack.txt: the call chain of a crash, innermost first, with the file each address is in and,
// in the game's code (a library built on the player's PC, without symbols anywhere else), the
// game function it is (named from the recipe where known). Sentry gets it as a stack trace
// (report_send.cpp); the "image" lines are its debug_meta, which match the program's frames
// to the debug files uploaded for its release (tools/sentry_symbols.py).
//   image <type> <base> <size> <code id> <debug id> <debug file> <name>   ("-" when empty)
//   frame <address> <name>+<offset>[ = <game function>]
static std::string StackText()
{
    if (s_frames.empty()) return {};
    std::string images, frames;
    std::vector<uintptr_t> seen;
    uintptr_t first = Crash_FirstHostFunction(), last = Crash_LastHostFunction();
    auto dash = [](const std::string& v) { return v.empty() ? std::string("-") : v; };
    for (uintptr_t a : s_frames)
    {
        PlatformModule m;
        bool known = Platform_ModuleOf(a, m);
        if (known && std::find(seen.begin(), seen.end(), m.base) == seen.end())
        {
            seen.push_back(m.base);
            images += std::format("image {} {:x} {:x} {} {} {} {}\n", m.type, m.base, m.size, dash(m.codeId), dash(m.debugId),
                                  dash(m.debugFile), dash(m.name));
        }
        std::string guest = first && a >= first && a <= last + 0x100000 ? " = " + Crash_GuestLabelForHost(a) : "";
        frames += known ? std::format("frame {:x} {}+{:x}{}\n", a, m.name, a - m.base, guest) : std::format("frame {:x} ?{}\n", a, guest);
    }
    return "# the call chain at the crash, innermost first (crash_report.cpp StackText)\n" + images + frames;
}

void CrashReport_SetHostFrames(uintptr_t pc, void* const* frames, int count)
{
    s_frames.assign(1, pc);
    int from = 0;
    for (int i = 0; i < count; i++)
        if ((uintptr_t)frames[i] == pc) { from = i + 1; break; }
    for (int i = from; i < count; i++) s_frames.push_back((uintptr_t)frames[i]);
}

// ---------------------------------------------------------------- the API
void CrashReport_SetUserDir(const fs::path& userDir)
{
    std::lock_guard lk(s_mutex);
    if (!s_userDir.empty()) return;   // a session already set it
    s_userDir = userDir;
    s_appOnly = true;
    s_startMs = Platform_TickMs();
    s_started = Now("%Y-%m-%d %H:%M:%S");
}

void CrashReport_SessionStart(const fs::path& userDir)
{
    s_userDir = userDir;
    s_startMs = Platform_TickMs();
    s_started = Now("%Y-%m-%d %H:%M:%S");
    fs::path dir = userDir / "crash_reports";
    std::error_code ec;
    fs::create_directories(dir, ec);
    // markers of earlier sessions of this program whose process is gone: it ended without a
    // clean exit. Its log is still the last one (this session hasn't opened it yet).
    std::string prefix = std::string(AppInfo::kName) + ".";
    for (auto& e : fs::directory_iterator(dir, ec))
    {
        std::string n = e.path().filename().string();
        if (n.rfind(prefix, 0) != 0 || e.path().extension() != ".running") continue;
        uint32_t pid = (uint32_t)std::strtoul(n.substr(prefix.size()).c_str(), nullptr, 10);
        if (pid && Platform_ProcessAlive(pid)) continue;   // another copy still running
        std::string marker = ReadFile(e.path());
#ifdef __ANDROID__
        // Android ends an app's processes whenever it needs their memory or the player swipes
        // the app away: a session ending without a clean exit is normal there, not a sign of
        // a problem (a crash still makes its own report)
        fs::remove(e.path(), ec);
        continue;
#endif
        fs::path rep = NewReportDir("unclean");
        if (!rep.empty())
        {
            // its own log (the marker says which: the hub and the game it plays keep separate
            // ones), else the usual one
            fs::path logOf = LogPath();
            size_t at = marker.find("\nlog=");
            if (at != std::string::npos)
            {
                size_t end = marker.find('\n', at + 5);
                logOf = fs::path(marker.substr(at + 5, end == std::string::npos ? std::string::npos : end - at - 5));
            }
            std::string log = ReadFile(logOf);
            WriteFile(rep / (std::string(AppInfo::kName) + ".log"), Private(log));
            CopyPrivate(userDir / "config.ini", rep / "config.ini");
            std::string what = "the previous session ended without a clean exit (closed from the task manager, killed, "
                               "the computer turned off, or a crash the program could not catch)";
            std::string text = ReportText("unclean", what, log, false, "") + "\nThat session:\n" + Private(marker);
            WriteFile(rep / "report.txt", text);
        }
        fs::remove(e.path(), ec);
    }
    s_marker = dir / std::format("{}{}.running", prefix, Platform_ProcessId());
    WriteMarker();
}

void CrashReport_SetGame(const GameRelease& release, const std::string& dataDir)
{
    s_game = std::format("{} ({} {}, recipe {})", release.gameInfo ? release.gameInfo->title : "?", release.gameId, release.name,
                         release.gameInfo ? release.gameInfo->id : "?");
    s_dataDir = dataDir;
    s_gameId = release.gameId;
    // an experimental game: its recipe, made on this PC, goes into its reports (it is what we
    // need to add the game properly; install/local_games.h)
    s_recipeDir = release.gameInfo && release.gameInfo->experimental ? LocalGames_RecipeDir(*release.gameInfo) : fs::path();
    if (release.gameInfo && GameFolder_PerGame())
    {
        s_gameSettings = GameFolder_Of(*release.gameInfo) / "config.ini";
        s_consoleSettings = GameFolder_ConsoleSettings(release.gameInfo->console);
    }
    s_buildLog = release.gameInfo ? GameBuild_Log(*release.gameInfo) : fs::path();
    s_layout = release.gameInfo ? s_buildLog.parent_path() / (std::string(release.gameInfo->id) + "-layout.txt") : fs::path();
    WriteMarker();
}

void CrashReport_SessionEnd()
{
    if (s_marker.empty()) return;
    std::error_code ec;
    fs::remove(s_marker, ec);
    s_marker.clear();
}

fs::path CrashReport_Write(const char* kind, const std::string& what, void* exceptionInfo)
{
    std::lock_guard lk(s_mutex);
    static int written = 0;
    if (s_userDir.empty() || ++written > 5) return {};   // a crash loop writes a few, not hundreds
    fs::path dir = NewReportDir(kind);
    if (dir.empty()) return {};
    std::string extra;
    if (exceptionInfo && Platform_WriteMiniDump(dir / "minidump.dmp", exceptionInfo))
        extra = "  minidump.dmp the program's threads, their stacks and registers at the crash, and the\n"
                "               names of the loaded files (no other memory: no game data)\n";
    std::string log = ReadFile(LogPath());
    // a player's report: not another game's log (LogOfOtherGame)
    bool isReport = std::string(kind) == "report";
    if (std::string other = isReport ? LogOfOtherGame(log) : std::string(); !other.empty())
    {
        log.clear();
        extra += std::format("  (no log: the newest one is from another game, {}, so it was left out)\n", other);
    }
    if (!log.empty()) WriteFile(dir / (std::string(AppInfo::kName) + ".log"), Private(log));
    // Written by the hub (its log is <name>-hub.log): the last game session's own log too.
    // A player's report about a game ("Report a problem with this game...") is sent from the
    // hub after the game has closed, and the hub's log only says the game was started; what
    // the game did is in the game's <name>.log next to it (an Excite Truck report that said
    // "stuck on first screen" arrived with only the hub's log).
    fs::path gameLog = LogPath().parent_path() / (std::string(AppInfo::kName) + ".log");
    if (std::error_code ec; gameLog.filename() != LogPath().filename() && fs::exists(gameLog, ec) &&
                            !(isReport && !LogOfOtherGame(ReadFile(gameLog)).empty()))
    {
        CopyPrivate(gameLog, dir / "game.log");
        extra += "  game.log     the last game session's log (the game's own: what it did)\n";
    }
    CopyPrivate(s_userDir / "config.ini", dir / "config.ini");
    // what its console and the game itself set differently (small files: only the differences)
    if (std::error_code ec; !s_consoleSettings.empty() && fs::exists(s_consoleSettings, ec))
    {
        CopyPrivate(s_consoleSettings, dir / "console-config.ini");
        extra += "  console-config.ini  the settings of this console that differ from config.ini\n";
    }
    if (std::error_code ec; !s_gameSettings.empty() && fs::exists(s_gameSettings, ec))
    {
        CopyPrivate(s_gameSettings, dir / "game-config.ini");
        extra += "  game-config.ini     the settings of this game that differ from those\n";
    }
    // which version of the game's disc is installed (its code files' sizes and checksums)
    if (!s_dataDir.empty())
        if (std::string disc = Install_Fingerprint(s_dataDir); !disc.empty())
        {
            WriteFile(dir / "disc.txt", disc);
            extra += "  disc.txt     which version of the game disc is installed: its revision, and the sizes\n"
                     "               and SHA-1 checksums of its code files (no game data)\n";
        }
    // the layout of its code, when a build that failed noted it (tools/layout_report.py)
    if (std::error_code ec; !s_layout.empty() && fs::exists(s_layout, ec))
    {
        CopyPrivate(s_layout, dir / "layout.txt");
        extra += "  layout.txt   where this version of the game keeps its code: addresses, sizes and\n"
                 "               checksums of its functions, so it can be added (no game code)\n";
    }
    // a build that failed: its log. A player's own report about a game gets it too: "rebuilding
    // isn't working" sent from the game's menu (Sentry RECOMPARCH-H, after "build all" failed
    // on it) arrived without the build's log, and the reason was only in that log
    // (the Android app already sends it, MainActivity.kt)
    if (std::error_code ec; (std::string(kind) == "build" || std::string(kind) == "report") &&
                            !s_buildLog.empty() && fs::exists(s_buildLog, ec))
    {
        CopyPrivate(s_buildLog, dir / "build.log");
        extra += "  build.log    what building the game's code printed\n";
    }
    if (std::string stack = StackText(); !stack.empty())
    {
        WriteFile(dir / "stack.txt", stack);
        extra += "  stack.txt    the call chain at the crash: the program's and the game code's functions\n";
    }
    if (!s_recipeDir.empty())
    {
        // the recipe's own text files (names and addresses worked out from the disc; no game data)
        std::error_code ec;
        fs::create_directories(dir / "recipe", ec);
        // (another revision of a supported disc: what was carried over, and its code's layout)
        for (const char* f : { "recipe.json", "game_addrs.txt", "sdk_names.txt", "hooks.json", "variant.txt", "layout.txt" })
            CopyPrivate(s_recipeDir / f, dir / "recipe" / f);
        extra += "  recipe/      the game's recipe, made on this PC (it isn't supported yet: this is what\n"
                 "               we need to add it)\n";
    }
    WriteFile(dir / "report.txt", ReportText(kind, what, log, true, extra));
    // the account's name and paths out of the minidump: last, so that a program in a bad way has
    // everything else written by now (sending does it again, and leaves the file out if it can't:
    // report_send.cpp)
    if (std::error_code ec; fs::exists(dir / "minidump.dmp", ec))
        if (std::string why; !Minidump_MakePrivateFile(dir / "minidump.dmp", PrivateNames_Here(), why))
            LOG_WARN("crash report: paths couldn't be taken out of minidump.dmp ({}): it won't be sent", why);
    LOG_INFO("crash report saved to {}", Private(dir.string()));
    return dir;
}
