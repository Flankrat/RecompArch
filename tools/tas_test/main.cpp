// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_tas_test: black-box checks of the TAS script runtime (runtime/tas/tas.cpp) from its
// behaviour specification (B7a spec: script language 2.x, behaviours B1-B42, messages 4.x).
//
// The runtime is linked against a stand-in for the rest of the program written here: a guest
// clock (Timebase_Now, TB_FREQ, g_tbBootValue), guest memory (g_base with MEM1/MEM2 and their
// 0xC/0xD views), the probe array (g_ppcGuest), call counters (GameDll_CallCounts), game options
// (GameOptions_*), game address names (g_gameAddrs, a fixed five-name game_addr_names.inc next to
// this file), Platform_UserDir, Platform_Terminate, Gamepad_StopRumble, Log_Write and Fatal.
//
// The runtime keeps its state for the whole process and ends it (quit, load errors), so every
// case runs in a child process of its own: the program starts itself again with --child NAME,
// the child writes "PASS <case>.<check>" / "FAIL <case>.<check>: <detail>" lines and an "END ..."
// line to a result file, and the parent prints those lines plus one "<case>.end" check of how the
// child ended (returned, Platform_Terminate(code) or the fatal path). Exit code 1 on any FAIL.
//
// Usage: recomparch_tas_test [--work DIR] [--case NAME] [--list] [--verbose] [--selfcheck]
//   --work DIR   where the cases' files go (default: tas_test_work in the current folder); each
//                run makes DIR/run-<n>/<case>/ (about 90 MB per run: one MEM1+MEM2 dump)
//   --case NAME  run only the cases whose name starts with NAME
//   --list       list the cases
//   --verbose    children echo every runtime log line to standard error
//   --selfcheck  checks of this program's own stand-in and helpers (calls no runtime function)
//
// Direct build without CMake (WSL, from the tree root, one line):
//   mkdir -p build-tas && g++ -std=c++20 -O1 -pthread -include runtime/platform/compat.h
//       -Itools/tas_test -Iruntime tools/tas_test/main.cpp runtime/tas/tas.cpp
//       -o build-tas/recomparch_tas_test
// (clang++ works the same. tools/tas_test/game_addr_names.inc ships with the test and must come
// first on the include path, so nothing is generated.)
// CMake target: recomparch_tas_test (CMakeLists.txt, next to recomparch_config_test).

#include "input/gamepad.h"
#include "tas/tas.h"
#include "cpu/cpu.h"
#include "cpu/game_dll.h"
#include "game_addrs.h"
#include "gecko/gecko.h"
#include "kernel/memory.h"
#include "log.h"
#include "platform/platform.h"
#ifndef _WIN32
#include "platform/self_path.h"
#endif

#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <exception>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;

// ============================================================ results
static FILE* s_out = nullptr;            // result file (child) or stdout
static std::string s_case;               // running case
static int s_fails = 0, s_passes = 0;
static bool s_verbose = false;

static void Emit(const std::string& line)
{
    FILE* f = s_out ? s_out : stdout;
    std::fprintf(f, "%s\n", line.c_str());
    std::fflush(f);
}

static std::string OneLine(std::string s)
{
    for (char& c : s)
        if (c == '\n') c = '/';
        else if (c == '\r') c = '~';
    if (s.size() > 900) s = s.substr(0, 900) + "...";
    return s;
}

static void Check(const std::string& name, bool ok, const std::string& detail = "")
{
    std::string full = s_case.empty() ? name : s_case + "." + name;
    if (ok)
    {
        s_passes++;
        Emit("PASS " + full);
    }
    else
    {
        s_fails++;
        Emit("FAIL " + full + ": " + OneLine(detail));
    }
}

// ============================================================ stand-in: log and fatal path
struct LogLine
{
    int level;
    std::string text;
};
static std::mutex s_logMutex;
static std::vector<LogLine> s_log;

void Log_Write(int level, const std::string& text)
{
    std::lock_guard<std::mutex> lock(s_logMutex);
    s_log.push_back({ level, text });
    if (s_verbose) std::fprintf(stderr, "  [log %d] %s\n", level, text.c_str());
}

static size_t LogCount()
{
    std::lock_guard<std::mutex> lock(s_logMutex);
    return s_log.size();
}
static std::vector<LogLine> LogsFrom(size_t from)
{
    std::lock_guard<std::mutex> lock(s_logMutex);
    if (from >= s_log.size()) return {};
    return std::vector<LogLine>(s_log.begin() + (long)from, s_log.end());
}
// index of the first log line at or after `from` containing sub (level -1: any), or -1
static int FindLog(const std::string& sub, size_t from = 0, int level = -1)
{
    std::lock_guard<std::mutex> lock(s_logMutex);
    for (size_t i = from; i < s_log.size(); i++)
        if (s_log[i].text.find(sub) != std::string::npos && (level < 0 || s_log[i].level == level))
            return (int)i;
    return -1;
}
static int FindExactLog(const std::string& text, size_t from = 0)
{
    std::lock_guard<std::mutex> lock(s_logMutex);
    for (size_t i = from; i < s_log.size(); i++)
        if (s_log[i].text == text) return (int)i;
    return -1;
}
static int CountExactLog(const std::string& text, size_t from = 0)
{
    std::lock_guard<std::mutex> lock(s_logMutex);
    int n = 0;
    for (size_t i = from; i < s_log.size(); i++)
        if (s_log[i].text == text) n++;
    return n;
}
static LogLine LogAt(int i)
{
    std::lock_guard<std::mutex> lock(s_logMutex);
    return (i >= 0 && (size_t)i < s_log.size()) ? s_log[(size_t)i] : LogLine{ -1, "" };
}
// the last few log lines from `from` on, for FAIL details
static std::string Recent(size_t from = 0, size_t max = 8)
{
    auto v = LogsFrom(from);
    size_t start = v.size() > max ? v.size() - max : 0;
    std::string r = "log since mark: ";
    if (v.empty()) r += "(none)";
    for (size_t i = start; i < v.size(); i++)
        r += "[" + std::to_string(v[i].level) + "] \"" + v[i].text + "\" ";
    return r;
}

static std::string s_fatalText;
static bool s_fatalCalled = false;
static std::function<void(const std::string&)> s_onFatal;   // case checks on the fatal path
static void FinishChecks();
static void EndChild(const std::string& marker, int code);

[[noreturn]] void Fatal(const std::string& text)
{
    s_fatalCalled = true;
    s_fatalText = text;
    if (s_verbose) std::fprintf(stderr, "  [fatal] %s\n", text.c_str());
    if (s_onFatal) s_onFatal(text);
    FinishChecks();
    EndChild("END FATAL", 1);
    std::_Exit(1);
}

// ============================================================ stand-in: process, folders, rumble
static int s_rumbleStops = 0;
static size_t s_logCountAtRumble = 0;
void Gamepad_StopRumble()
{
    s_rumbleStops++;
    s_logCountAtRumble = LogCount();
}

static fs::path s_caseDir;               // the child's current folder
std::filesystem::path Platform_UserDir() { return s_caseDir / "userdir"; }

static std::function<void(int)> s_onTerminate;   // case checks when the runtime ends the process
static void QuitSequenceChecks(int code);

[[noreturn]] void Platform_Terminate(int code)
{
    if (s_verbose) std::fprintf(stderr, "  [terminate] %d\n", code);
    QuitSequenceChecks(code);
    if (s_onTerminate) s_onTerminate(code);
    FinishChecks();
    EndChild("END TERMINATE " + std::to_string(code), code);
    std::_Exit(code);
}

// ============================================================ stand-in: guest clock
// 2^20 ticks per second and a boot value of 2^32: every time set with At() on a 2^-20 s grid is
// exact in double precision, so boundaries such as "elapsed >= 0.5" are tested exactly.
static const uint64_t kFreq = 1ull << 20;
static const uint64_t kBoot = 1ull << 32;
static std::atomic<uint64_t> s_tb{ kBoot };
uint64_t Timebase_Now() { return s_tb.load(); }
static void At(double seconds) { s_tb = kBoot + (uint64_t)std::llround(seconds * (double)kFreq); }

// ============================================================ stand-in: call counters, options
static uint32_t* s_callCounts = nullptr;
uint32_t* GameDll_CallCounts() { return s_callCounts; }

static std::vector<PPCGameOption> s_options;
struct OptCall
{
    uint32_t index;
    bool on, save;
};
static std::vector<OptCall> s_optCalls;
static int s_optOtherCalls = 0;
uint32_t GameOptions_Count() { return (uint32_t)s_options.size(); }
const PPCGameOption& GameOptions_Get(uint32_t i) { return s_options.at(i); }
void GameOptions_Set(uint32_t i, bool on, bool save) { s_optCalls.push_back({ i, on, save }); }
bool GameOptions_IsOn(uint32_t) { s_optOtherCalls++; return false; }   // (the runtime must not call it, B23)
static void AddOption(const char* id)
{
    PPCGameOption o;
    std::memset(&o, 0, sizeof o);
    o.id = id;
    o.name = id;
    o.group = o.about = o.credit = o.setting = o.codes = "";
    s_options.push_back(o);
}

// ============================================================ stand-in: addresses, probes, memory
static uint32_t s_addrValues[(size_t)GA::Count + 1];
const uint32_t* g_gameAddrs = s_addrValues;
static void SetAddr(GA a, uint32_t v) { s_addrValues[(size_t)a] = v; }

static uint32_t s_probes[16];
PPCGuestVars g_ppcGuest{};

uint8_t* g_base = nullptr;

// Reserves guest addresses 0x80000000-0xD3FFFFFF and makes MEM1 (0x80000000, and its view at
// 0xC0000000) and MEM2 (0x90000000, and 0xD0000000) usable; everything else stays inaccessible,
// so a runtime that reads an address the spec calls unreadable crashes the child (reported).
static bool MapGuest()
{
    const size_t span = 0x54000000;
#ifdef _WIN32
    uint8_t* r = (uint8_t*)VirtualAlloc(nullptr, span, MEM_RESERVE, PAGE_NOACCESS);
    if (!r) return false;
    auto commit = [&](uint32_t a, uint32_t len) {
        return VirtualAlloc(r + (a - 0x80000000u), len, MEM_COMMIT, PAGE_READWRITE) != nullptr;
    };
#else
    void* m = mmap(nullptr, span, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (m == MAP_FAILED) return false;
    uint8_t* r = (uint8_t*)m;
    auto commit = [&](uint32_t a, uint32_t len) {
        return mprotect(r + (a - 0x80000000u), len, PROT_READ | PROT_WRITE) == 0;
    };
#endif
    bool ok = commit(0x80000000u, MEM1_SIZE) && commit(0xC0000000u, MEM1_SIZE) &&
              commit(0x90000000u, MEM2_SIZE) && commit(0xD0000000u, MEM2_SIZE);
    g_base = (uint8_t*)((uintptr_t)r - (uintptr_t)0x80000000u);
    return ok;
}

// writes one guest byte in both views of its memory (0x8/0xC for MEM1, 0x9/0xD for MEM2)
static void PutByte(uint32_t a, uint8_t v)
{
    uint32_t top = a >> 28, off = a & 0x0FFFFFFFu;
    if ((top == 0x8 || top == 0xC) && off < MEM1_SIZE)
    {
        *GuestPtr(0x80000000u | off) = v;
        *GuestPtr(0xC0000000u | off) = v;
    }
    else if ((top == 0x9 || top == 0xD) && off < MEM2_SIZE)
    {
        *GuestPtr(0x90000000u | off) = v;
        *GuestPtr(0xD0000000u | off) = v;
    }
}
static void W8(uint32_t a, uint8_t v) { PutByte(a, v); }
static void W16(uint32_t a, uint16_t v)
{
    PutByte(a, (uint8_t)(v >> 8));
    PutByte(a + 1, (uint8_t)v);
}
static void W32(uint32_t a, uint32_t v)
{
    for (int i = 0; i < 4; i++) PutByte(a + (uint32_t)i, (uint8_t)(v >> (24 - 8 * i)));
}
static void WF(uint32_t a, float f)
{
    uint32_t u;
    std::memcpy(&u, &f, 4);
    W32(a, u);
}


// ============================================================ helpers
static std::string Lower(std::string s)
{
    for (char& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}
static bool StartsWith(const std::string& s, const std::string& p) { return s.rfind(p, 0) == 0; }
static bool Contains(const std::string& s, const std::string& p) { return s.find(p) != std::string::npos; }

// num appears in text as a number of its own (not part of a longer number)
static bool HasNumber(const std::string& text, const std::string& num)
{
    size_t p = 0;
    while ((p = text.find(num, p)) != std::string::npos)
    {
        bool left = p == 0 || !(std::isdigit((unsigned char)text[p - 1]) || text[p - 1] == '.');
        size_t e = p + num.size();
        bool right = e >= text.size() ||
                     !(std::isdigit((unsigned char)text[e]) ||
                       (text[e] == '.' && e + 1 < text.size() && std::isdigit((unsigned char)text[e + 1])));
        if (left && right) return true;
        p++;
    }
    return false;
}
static std::string Without(std::string s, const std::string& part)
{
    if (part.empty()) return s;
    size_t p;
    while ((p = s.find(part)) != std::string::npos) s.erase(p, part.size());
    return s;
}

static void WriteFile(const fs::path& p, const std::string& data)
{
    if (p.has_parent_path()) fs::create_directories(p.parent_path());
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    f.write(data.data(), (std::streamsize)data.size());
}
static bool ReadFile(const fs::path& p, std::string& out)
{
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    std::ostringstream ss;
    ss << f.rdbuf();
    out = ss.str();
    return true;
}
static uint64_t FileSize(const fs::path& p)
{
    std::error_code ec;
    auto n = fs::file_size(p, ec);
    return ec ? ~0ull : (uint64_t)n;
}
// bytes [off, off+n) of a file, or "" if it cannot be read
static std::string ReadAt(const fs::path& p, uint64_t off, size_t n)
{
    std::ifstream f(p, std::ios::binary);
    if (!f) return "";
    f.seekg((std::streamoff)off);
    std::string s(n, '\0');
    f.read(&s[0], (std::streamsize)n);
    if ((size_t)f.gcount() != n) return "";
    return s;
}
static std::string Hex(const std::string& bytes)
{
    static const char* d = "0123456789ABCDEF";
    std::string r;
    for (unsigned char c : bytes)
    {
        r += d[c >> 4];
        r += d[c & 15];
    }
    return r;
}
static std::string Bytes(std::initializer_list<int> v)
{
    std::string s;
    for (int b : v) s += (char)(unsigned char)b;
    return s;
}
static bool SamePath(const fs::path& a, const fs::path& b)
{
    std::error_code ec;
    if (fs::exists(a, ec) && fs::exists(b, ec)) return fs::equivalent(a, b, ec);
    return fs::weakly_canonical(a, ec) == fs::weakly_canonical(b, ec);
}
// the path as text in the native and in the generic (forward slash) form
static bool MentionsPath(const std::string& text, const fs::path& p)
{
    return Contains(text, p.string()) || Contains(text, p.generic_string());
}

// a script file in the case folder (binary: line endings exactly as written here)
static void Script(const std::string& rel, const std::string& text) { WriteFile(s_caseDir / rel, text); }
static void Load(const std::string& rel) { Tas_Load(rel.c_str()); }

// ---- polls and states
struct Want
{
    bool conn = true;
    uint16_t btn = 0;
    float lx = 0, ly = 0, rx = 0, ry = 0, lt = 0, rt = 0, px = -1, py = -1;
};
static Want Btn(uint16_t b)
{
    Want w;
    w.btn = b;
    return w;
}
static Want Off()   // a default GamepadState: not connected
{
    Want w;
    w.conn = false;
    return w;
}
static GamepadState Garbage()
{
    GamepadState g;
    g.connected = true;
    g.buttons = 0xFFFF;
    g.lx = g.ly = g.rx = g.ry = g.lt = g.rt = 9.0f;
    g.px = g.py = 9.0f;
    return g;
}
static GamepadState Poll(int index = 0, bool* ret = nullptr)
{
    GamepadState g = Garbage();
    bool r = Tas_Poll(index, g);
    if (ret) *ret = r;
    return g;
}
static bool FEq(float a, float b) { return (std::isnan(a) && std::isnan(b)) || a == b; }
static std::string F(float v)
{
    char b[48];
    std::snprintf(b, sizeof b, "%g", (double)v);
    return b;
}
static std::string Desc(bool conn, uint16_t btn, float lx, float ly, float rx, float ry, float lt, float rt,
                        float px, float py)
{
    char b[24];
    std::snprintf(b, sizeof b, "0x%04X", btn);
    return std::string("{connected=") + (conn ? "1" : "0") + " buttons=" + b + " lx=" + F(lx) + " ly=" + F(ly) +
           " rx=" + F(rx) + " ry=" + F(ry) + " lt=" + F(lt) + " rt=" + F(rt) + " px=" + F(px) + " py=" + F(py) + "}";
}
static std::string Desc(const GamepadState& g)
{
    return Desc(g.connected, g.buttons, g.lx, g.ly, g.rx, g.ry, g.lt, g.rt, g.px, g.py);
}
static std::string Desc(const Want& w) { return Desc(w.conn, w.btn, w.lx, w.ly, w.rx, w.ry, w.lt, w.rt, w.px, w.py); }
static bool Same(const GamepadState& g, const Want& w)
{
    return g.connected == w.conn && g.buttons == w.btn && FEq(g.lx, w.lx) && FEq(g.ly, w.ly) && FEq(g.rx, w.rx) &&
           FEq(g.ry, w.ry) && FEq(g.lt, w.lt) && FEq(g.rt, w.rt) && FEq(g.px, w.px) && FEq(g.py, w.py);
}
static void CheckState(const std::string& name, const GamepadState& g, bool ret, const Want& w, const std::string& ctx)
{
    Check(name, ret && Same(g, w),
          "expected " + Desc(w) + " and true, got " + Desc(g) + (ret ? " and true" : " and false") + " (" + ctx + ")");
}
// poll player 1 (index 0, advances the script) and check its state
static void P1(const std::string& name, const Want& w, const std::string& ctx)
{
    bool r;
    GamepadState g = Poll(0, &r);
    CheckState(name, g, r, w, ctx);
}
// poll index 0 and then index 1, check both
static void P12(const std::string& name, const Want& w1, const Want& w2, const std::string& ctx)
{
    bool r;
    GamepadState g = Poll(0, &r);
    CheckState(name + "_p1", g, r, w1, ctx);
    g = Poll(1, &r);
    CheckState(name + "_p2", g, r, w2, ctx + "; index 1 poll right after");
}

// ---- "check" results (the case's check lines carry "msg =TAG=")
static void ExpectCheckLine(const std::string& tag, bool pass, const std::string& scriptLine, size_t from = 0)
{
    std::string key = ": =" + tag + "=";
    int i = FindLog(key, from);
    if (i < 0)
    {
        Check("check_" + tag, false,
              "no log line containing '" + key + "' for script line `" + scriptLine + "`; " + Recent(from));
        return;
    }
    LogLine l = LogAt(i);
    bool isFail = StartsWith(l.text, "TAS: FAIL");
    bool isPass = !isFail && Contains(l.text, "PASS") && StartsWith(l.text, "TAS: ");
    bool ok = (pass ? isPass : isFail) && l.level == 1;
    Check("check_" + tag, ok,
          std::string("expected an info line ") + (pass ? "with PASS" : "starting with 'TAS: FAIL'") +
              " for script line `" + scriptLine + "`, got [" + std::to_string(l.level) + "] \"" + l.text + "\"");
}

// ---- shots
static std::vector<std::string> s_shots;
static void ShotCb(const std::filesystem::path& path) { s_shots.push_back(path.string()); }

// ---- checks every case makes on the runtime's log lines (spec 4.1, 4.2)
static bool s_skipMessageChecks = false;
static void FinishChecks()
{
    if (s_skipMessageChecks) return;
    auto v = LogsFrom(0);
    std::string badPrefix, badLevel, badWord;
    for (auto& l : v)
    {
        if (badPrefix.empty() && !StartsWith(l.text, "TAS: ")) badPrefix = l.text;
        if (badLevel.empty() && (l.level < 1 || l.level > 2)) badLevel = "[" + std::to_string(l.level) + "] " + l.text;
        if (badWord.empty() && !StartsWith(l.text, "TAS: FAIL"))
        {
            std::string low = Lower(l.text);
            for (const char* w : { "tas: fail", "[e]", "fatal", "ospanic" })
                if (Contains(low, w)) badWord = l.text;
        }
    }
    Check("messages_prefix", badPrefix.empty(), "a runtime log line does not start with 'TAS: ': \"" + badPrefix + "\"");
    Check("messages_level", badLevel.empty(), "a runtime log line is not info/warning level: " + badLevel);
    Check("messages_patterns", badWord.empty(),
          "a log line that is not a failure message contains TAS: FAIL/[E]/FATAL/OSPanic (any case): \"" + badWord + "\"");
}

// ---- the quit sequence (B37), checked whenever the runtime calls Platform_Terminate
static bool s_expectQuitLine = true;
static void QuitSequenceChecks(int code)
{
    if (!s_expectQuitLine) return;
    auto v = LogsFrom(0);
    int quitIdx = -1;
    for (int i = (int)v.size() - 1; i >= 0; i--)
        if (StartsWith(v[(size_t)i].text, "TAS: quit"))
        {
            quitIdx = i;
            break;
        }
    std::string line = quitIdx >= 0 ? v[(size_t)quitIdx].text : "";
    Check("quit_line", quitIdx >= 0 && v[(size_t)quitIdx].level == 1 && HasNumber(Without(line, "TAS: quit"), std::to_string(code)),
          "expected an info line starting 'TAS: quit' that shows the exit code " + std::to_string(code) +
              ", got \"" + line + "\"; " + Recent(0, 4));
    Check("quit_rumble_stopped", s_rumbleStops == 1,
          "Gamepad_StopRumble called " + std::to_string(s_rumbleStops) + " times before Platform_Terminate (expected 1)");
    Check("quit_order", quitIdx >= 0 && s_rumbleStops == 1 && (size_t)quitIdx < s_logCountAtRumble,
          "the quit line must be logged before the rumble stop and the terminate");
}

static void EndChild(const std::string& marker, int)
{
    Emit(marker);
    std::fflush(stdout);
    std::fflush(stderr);
}

// ============================================================ cases
// Each case is one child process. Names avoid the words the message checks look for, since the
// case folder's path appears in the runtime's load message.
enum class End { Return, Terminate, Fatal };
struct Case
{
    std::string name;
    End end;
    int code;
    std::function<void()> fn;
};
static std::vector<Case> s_cases;
static void Add(const std::string& name, End end, int code, std::function<void()> fn)
{
    s_cases.push_back({ name, end, code, std::move(fn) });
}
static bool Logged(const std::string& exact, size_t from = 0) { return FindExactLog(exact, from) >= 0; }
static void CheckLogged(const std::string& name, const std::string& exact, bool want, size_t from, const std::string& ctx)
{
    bool has = Logged(exact, from);
    Check(name, has == want,
          std::string(want ? "expected" : "did not expect") + " the log line \"" + exact + "\" (" + ctx + "); " + Recent(from));
}
static Want GarbageWant()
{
    Want w;
    w.conn = true;
    w.btn = 0xFFFF;
    w.lx = w.ly = w.rx = w.ry = w.lt = w.rt = 9.0f;
    w.px = w.py = 9.0f;
    return w;
}

// ---- 1.x, B12, B17, B41: before and after loading
static void CaseIfaceBeforeLoad()
{
    Check("active_false_before_load", !Tas_Active(), "Tas_Active() was true before any Tas_Load");
    Check("players_1_before_load", Tas_Players() == 1,
          "Tas_Players() = " + std::to_string(Tas_Players()) + " before any load (expected 1, B17)");
    for (int idx : { 0, 1, 2 })
    {
        GamepadState g = Garbage();
        bool r = Tas_Poll(idx, g);
        Check("poll_inactive_index" + std::to_string(idx), !r && Same(g, GarbageWant()),
              "with no script Tas_Poll must return false and leave out untouched (B12), got " + std::string(r ? "true " : "false ") + Desc(g));
    }
    Tas_SetTelemetry("tele.csv");
    Tas_OnPresent(ShotCb);
    Check("telemetry_needs_script", !fs::exists(s_caseDir / "tele.csv"), "tele.csv was created with no script active (B32/B33)");
    size_t m = LogCount();
    Tas_OnFileRead("/g/files/pre.bin");
    Check("file_read_ignored_inactive", LogCount() == m, "Tas_OnFileRead logged with no script active (B20); " + Recent(m));
    Script("s.tas", "wait 100\n");
    Load("s.tas");
    Check("active_after_load", Tas_Active(), "Tas_Active() false after a successful Tas_Load (B41)");
    Check("players_1_default", Tas_Players() == 1, "Tas_Players() = " + std::to_string(Tas_Players()) + " with no players line (B17)");
    At(0);
    bool r;
    GamepadState g = Poll(0, &r);
    CheckState("poll_true_active", g, r, Btn(0), "script `wait 100`, first poll");
    Check("no_shot_without_name", s_shots.empty(), "the screenshot callback was called with no shot pending");
    Check("still_active", Tas_Active(), "Tas_Active() turned false while the script runs");
}

// ---- B39: the load message counts commands and watches after includes are spliced in
static void CaseLoadMessage()
{
    Script("main.tas", "watch w1 u8 80001000\nplayers 2\nlog a\ninclude inc/sub.tas\nwait 1\nlog b\n");
    Script("inc/sub.tas", "watch w2 u8 80001000\nlog c\nfilemark\nwatch w3 u8 80001000\n");
    size_t m = LogCount();
    Load("main.tas");
    fs::path abs = fs::absolute("main.tas");
    bool found = false;
    for (auto& l : LogsFrom(m))
        if (MentionsPath(l.text, abs))
        {
            std::string rest = Without(Without(l.text, abs.string()), abs.generic_string());
            if (l.level == 1 && HasNumber(rest, "5") && HasNumber(rest, "3")) found = true;
        }
    Check("load_message", found,
          "expected an info line with the absolute script path " + abs.string() + ", 5 commands and 3 watches; " + Recent(m));
    Check("players_2", Tas_Players() == 2, "Tas_Players() = " + std::to_string(Tas_Players()) + " after `players 2`");
    At(0);
    Poll();
    int a = FindExactLog("TAS: a"), c = FindExactLog("TAS: c");
    Check("include_spliced", a >= 0 && c > a, "expected 'TAS: a' then 'TAS: c' (include spliced at its line); " + Recent(m));
    CheckLogged("wait_not_ended", "TAS: b", false, m, "poll at 0 s, `wait 1` pending");
    s_onTerminate = [m](int) { CheckLogged("after_wait", "TAS: b", true, m, "poll at 1 s"); };
    At(1);
    Poll();
}

// ---- 2.3 include: relative to the including file (with ..), absolute paths
static void CaseIncludePaths()
{
    fs::path absInc = s_caseDir / "absdir" / "x.tas";
    Script("scripts/main.tas", "include ../common/w.tas\ninclude " + absInc.string() + "\nlog m\n");
    Script("common/w.tas", "log w\n");
    Script("absdir/x.tas", "log x\n");
    Load("scripts/main.tas");
    s_onTerminate = [](int) {
        int w = FindExactLog("TAS: w"), x = FindExactLog("TAS: x"), m = FindExactLog("TAS: m");
        Check("order", w >= 0 && x > w && m > x,
              "expected logs w, x, m in that order (include ../common/w.tas, absolute include, log m); " + Recent(0));
    };
    At(0);
    Poll();
}

static void WriteIncludeChain(bool tooDeep)
{
    Script("main.tas", "include i1.tas\n");
    for (int k = 1; k <= 8; k++) Script("i" + std::to_string(k) + ".tas", "include i" + std::to_string(k + 1) + ".tas\n");
    Script("i9.tas", tooDeep ? "include i10.tas\n" : "log deep\n");
    Script("i10.tas", "log x\n");
}
static void CaseIncludeDepthOk()
{
    WriteIncludeChain(false);
    Load("main.tas");
    s_onTerminate = [](int) { CheckLogged("nine_levels", "TAS: deep", true, 0, "main -> i1 -> ... -> i9 (nine levels)"); };
    At(0);
    Poll();
}
static void CaseIncludeDepthOver()
{
    WriteIncludeChain(true);
    s_onFatal = [](const std::string& t) {
        Check("fatal_message", StartsWith(t, "TAS: ") && Contains(t, "i9.tas"),
              "expected a load error naming i9.tas (an include line in a level-9 file), got \"" + t + "\"");
    };
    Load("main.tas");
    Check("load_must_stop", false, "Tas_Load returned for an include nested ten levels deep");
}
static void CaseIncludeMissing()
{
    Script("main.tas", "log a\ninclude nothere.tas\n");
    std::string folder = s_caseDir.filename().string();
    s_onFatal = [folder](const std::string& t) {
        Check("fatal_message", StartsWith(t, "TAS: ") && Contains(t, "nothere.tas") && Contains(t, folder),
              "expected a load error with the full path tried (folder " + folder + ", nothere.tas), got \"" + t + "\"");
    };
    Load("main.tas");
    Check("load_must_stop", false, "Tas_Load returned although an included file is missing");
}
static void CaseIncludeNumbering()
{
    Script("main.tas", "log a\nlog b\nlog c\ninclude sub.tas\n");
    Script("sub.tas", "log s\nbogus 1\n");
    s_onFatal = [](const std::string& t) {
        std::string rest = Without(t, "sub.tas");
        Check("fatal_message",
              StartsWith(t, "TAS: ") && Contains(t, "sub.tas") && !Contains(t, "main.tas") && HasNumber(Without(rest, "bogus 1"), "2") &&
                  Contains(t, "bogus 1"),
              "expected a parse error naming sub.tas, its own line 2 and the text `bogus 1` (not main.tas), got \"" + t + "\"");
    };
    Load("main.tas");
    Check("load_must_stop", false, "Tas_Load returned for an unknown keyword in an included file");
}
static void CaseLoadMissing()
{
    s_onFatal = [](const std::string& t) {
        Check("fatal_message", StartsWith(t, "TAS: ") && Contains(t, "no_such.tas"),
              "expected a load error showing the path as given (no_such.tas), got \"" + t + "\"");
    };
    Load("no_such.tas");
    Check("load_must_stop", false, "Tas_Load returned for a script that does not exist");
}
static void CaseLoadEmpty()
{
    s_onFatal = [](const std::string& t) {
        Check("fatal_message", StartsWith(t, "TAS: "), "expected a 'TAS: ' load error for an empty path, got \"" + t + "\"");
    };
    Load("");
    Check("load_must_stop", false, "Tas_Load(\"\") returned");
}

// ---- B40 / Q5: a second Tas_Load appends commands and watches
static void CaseLoadTwice()
{
    Script("a.tas", "log A1\nwatch wa u8 80001000\n");
    Script("b.tas", "log B1\nwatch wb u8 80001000\n");
    Tas_SetTelemetry("t.csv");
    Load("a.tas");
    Load("b.tas");
    At(0);
    Tas_OnPresent(ShotCb);
    s_onTerminate = [](int) {
        int a = FindExactLog("TAS: A1"), b = FindExactLog("TAS: B1");
        Check("commands_appended", a >= 0 && b > a, "expected 'TAS: A1' then 'TAS: B1'; " + Recent(0));
        std::string csv;
        ReadFile(s_caseDir / "t.csv", csv);
        std::string first = csv.substr(0, csv.find_first_of("\r\n"));
        Check("watches_appended", first == "t,marker,wa,wb", "telemetry header expected \"t,marker,wa,wb\", got \"" + first + "\"");
    };
    Poll();
}

// ---- 2.1: comments, blank lines, CR LF, line numbers; 2.3 log text rules; B22
static void CaseCommentsCrlf()
{
    Script("c.tas", std::string("# comment line\r\n") + "\r\n" + "   \t  \r\n" + "log one # trailing comment\r\n" +
                        "log two#x\r\n" + "wait 1 # c\r\n" + "log three\r\n" + "check u8 80001000 == 0 msg =ln=\r\n" +
                        "log\tX\r\n" + "log    spaced  \r\n" + "log\r\n" + "log a,b \"q\"");
    Load("c.tas");
    At(0);
    size_t m = LogCount();
    Poll();
    CheckLogged("comment_cut_trailing_space_kept", "TAS: one ", true, m, "`log one # trailing comment`");
    CheckLogged("comment_inside_text", "TAS: two", true, m, "`log two#x`");
    CheckLogged("wait_with_comment", "TAS: three", false, m, "`wait 1 # c` still running at 0 s");
    s_onTerminate = [](int) {
        CheckLogged("crlf_removed", "TAS: three", true, 0, "`log three` with CR LF");
        int i = FindLog(": =ln=");
        LogLine l = LogAt(i);
        Check("line_numbers_count_blank_lines", i >= 0 && Contains(l.text, "PASS") && HasNumber(Without(l.text, "=ln="), "8"),
              "expected a PASS line showing line 8 (blank and comment lines counted), got \"" + l.text + "\"");
        CheckLogged("tab_after_keyword_kept", "TAS: \tX", true, 0, "`log<TAB>X`");
        CheckLogged("leading_spaces_removed", "TAS: spaced  ", true, 0, "`log    spaced  `");
        CheckLogged("empty_log", "TAS: ", true, 0, "`log` with no text");
        CheckLogged("last_line_without_newline", "TAS: a,b \"q\"", true, 0, "`log a,b \"q\"` at the end of the file");
    };
    At(1);
    Poll();
}

// ---- 2.2: extra words after complete commands are ignored; decimal integer prefixes
static void CaseExtraWords()
{
    AddOption("ucf");
    Script("e.tas", "players 2 junk\nwatch w u8 80001000 junk\nwait 0.5 junk\nfilemark junk\nrepeat 2x junk\nlog r\nend junk\n"
                    "option ucf on junk\ninclude extra_inc.tas junk\nquit 6 junk\n");
    Script("extra_inc.tas", "log inc\n");
    Load("e.tas");
    Check("players_2", Tas_Players() == 2, "`players 2 junk` gave Tas_Players() = " + std::to_string(Tas_Players()));
    At(0);
    Poll();
    At(0.25);
    Poll();
    Check("wait_runs", CountExactLog("TAS: r") == 0, "`wait 0.5 junk` ended before 0.5 s; " + Recent(0));
    s_onTerminate = [](int) {
        Check("repeat_prefix", CountExactLog("TAS: r") == 2,
              "`repeat 2x junk` body ran " + std::to_string(CountExactLog("TAS: r")) + " times (expected 2)");
        CheckLogged("include_extra", "TAS: inc", true, 0, "`include extra_inc.tas junk`");
        Check("option_extra", s_optCalls.size() == 1 && s_optCalls[0].index == 0 && s_optCalls[0].on && !s_optCalls[0].save,
              "`option ucf on junk` expected one GameOptions_Set(0, true, false), got " + std::to_string(s_optCalls.size()) + " calls");
    };
    At(0.5);
    Poll();
}

// ---- B1-B3, B6, B14 (other indexes do not advance)
static void CaseTimeWait()
{
    Script("w.tas", "wait 1\nlog w1\nwait 0.5\nlog w2\nwait 0\nwait -1\nlog w3\nwait 2\nlog w4\n");
    Load("w.tas");
    At(5);
    Poll();
    At(5.999);
    Poll();
    CheckLogged("start_is_first_poll", "TAS: w1", false, 0, "`wait 1` first polled at 5 s, now 5.999 s");
    At(6);
    Poll(1);
    Poll(2);
    CheckLogged("index1_does_not_advance", "TAS: w1", false, 0, "at 6 s only index 1 and 2 polled");
    Poll(0);
    CheckLogged("wait_ends_at_exact_time", "TAS: w1", true, 0, "`wait 1` from 5 s, index 0 poll at 6 s (elapsed >= S)");
    At(6.5 - 1.0 / (double)kFreq);
    Poll();
    CheckLogged("wait_before_end", "TAS: w2", false, 0, "`wait 0.5` from 6 s, one tick before 6.5 s");
    At(6.5);
    Poll();
    CheckLogged("wait_exact", "TAS: w2", true, 0, "`wait 0.5` from 6 s, poll at 6.5 s");
    CheckLogged("wait_zero_and_negative", "TAS: w3", true, 0, "`wait 0` and `wait -1` end at once");
    At(7.5);
    Poll();
    CheckLogged("wait_2_running", "TAS: w4", false, 0, "`wait 2` from 6.5 s, 7.5 s");
    s_onTerminate = [](int) {
        CheckLogged("tick_rate_now", "TAS: w4", true, 0,
                    "TB_FREQ halved at 7.5 s: guest time becomes 15 s, so `wait 2` from 6.5 s has ended (B1)");
    };
    TB_FREQ = kFreq / 2;
    Poll();
    Check("tick_rate_now", false, "the poll after halving TB_FREQ did not end the script (`wait 2` should have ended)");
}

// ---- B4: at most 10,000 command steps per poll
static void CaseTimeSteps()
{
    std::string s;
    for (int i = 0; i < 9999; i++) s += "log x\n";
    s += "log tenk\nlog next\nwait 5\n";
    Script("steps.tas", s);
    Load("steps.tas");
    At(0);
    Poll();
    int n = CountExactLog("TAS: x");
    Check("first_poll_10000_steps", n == 9999 && Logged("TAS: tenk") && !Logged("TAS: next"),
          "9,999 `log x` + `log tenk` + `log next`: the first poll should run exactly 10,000 commands; got " +
              std::to_string(n) + " x lines, tenk " + (Logged("TAS: tenk") ? "yes" : "no") + ", next " + (Logged("TAS: next") ? "yes" : "no"));
    Poll();
    CheckLogged("second_poll_continues", "TAS: next", true, 0, "second poll at the same time");
    At(5);
    Poll();
}

// ---- B7: hold
static void CaseHold()
{
    Script("h.tas", "hold 0.5 A\nhold 1 B 0.25\nhold 0.25 X 2 Y\nhold 0.5\nlog e\nwait 9\n");
    Load("h.tas");
    At(0);
    P1("hold_start", Btn(PAD_A), "`hold 0.5 A`, elapsed 0");
    At(0.25);
    P1("hold_mid", Btn(PAD_A), "`hold 0.5 A`, elapsed 0.25");
    At(0.5 - 1.0 / (double)kFreq);
    P1("hold_last_tick", Btn(PAD_A), "`hold 0.5 A`, one tick before 0.5");
    At(0.5);
    P1("hold_end_no_release_frame", Btn(PAD_B), "`hold 0.5 A` ends at elapsed 0.5; `hold 1 B 0.25` starts in the same poll");
    At(0.74);
    P1("number_replaces_duration", Btn(PAD_B), "`hold 1 B 0.25` from 0.5, at 0.74");
    At(0.75);
    P1("number_replaces_duration_end", Btn(PAD_X | PAD_Y), "`hold 1 B 0.25` ended at 0.75; `hold 0.25 X 2 Y` lasts 2 s");
    At(2.74);
    P1("last_number_wins", Btn(PAD_X | PAD_Y), "`hold 0.25 X 2 Y` from 0.75, at 2.74");
    At(2.75);
    P1("hold_without_input", Btn(0), "`hold 0.5` (no input words) from 2.75");
    CheckLogged("hold_without_input_waits", "TAS: e", false, 0, "`hold 0.5` running at 2.75");
    At(3.25);
    P1("after_holds", Btn(0), "3.25 s");
    CheckLogged("hold_without_input_ends", "TAS: e", true, 0, "`hold 0.5` from 2.75 ends at 3.25");
}

// ---- B8: tap (release gap), 2.2 free-standing numbers (strtod rules)
static void CaseTap()
{
    Script("t.tas", "tap A\nlog t1\ntap 0.5 B\nlog t2\ntap LX=-1 0.25\nlog t3\ntap 0.5\nlog t4\ntap A 0.5 0.3\nlog t5\n"
                    "tap A 0x10\nlog t6\ntap A 0x\nlog t7\ntap B 1.5abc\nlog t8\nwait 99\n");
    Load("t.tas");
    Want lxm1;
    lxm1.lx = -1;
    struct Step
    {
        double t;
        Want w;
        const char* logNow;    // log line that must have appeared by this poll ("" none)
        const char* notYet;    // log line that must not have appeared yet ("" none)
        const char* ctx;
    };
    const Step steps[] = {
        { 0.00, Btn(PAD_A), "", "TAS: t1", "`tap A` (0.1 s + 0.1 s gap), elapsed 0" },
        { 0.05, Btn(PAD_A), "", "TAS: t1", "`tap A`, elapsed 0.05" },
        { 0.15, Btn(0), "", "TAS: t1", "`tap A`, release gap at 0.15" },
        { 0.25, Btn(PAD_B), "TAS: t1", "TAS: t2", "`tap A` ended at 0.2; `tap 0.5 B` from 0.25" },
        { 0.74, Btn(PAD_B), "", "TAS: t2", "`tap 0.5 B`, elapsed 0.49" },
        { 0.76, Btn(0), "", "TAS: t2", "`tap 0.5 B`, gap at elapsed 0.51" },
        { 0.86, lxm1, "TAS: t2", "TAS: t3", "`tap 0.5 B` ended at elapsed 0.61; `tap LX=-1 0.25` from 0.86" },
        { 1.10, lxm1, "", "TAS: t3", "`tap LX=-1 0.25`, elapsed 0.24" },
        { 1.12, Btn(0), "", "TAS: t3", "`tap LX=-1 0.25`, gap at elapsed 0.26" },
        { 1.22, Btn(0), "TAS: t3", "TAS: t4", "`tap LX=-1 0.25` ended at elapsed 0.36; `tap 0.5` (no input) from 1.22" },
        { 1.80, Btn(0), "", "TAS: t4", "`tap 0.5` lasts 0.6 s: elapsed 0.58" },
        { 1.84, Btn(PAD_A), "TAS: t4", "TAS: t5", "`tap 0.5` ended at elapsed 0.62; `tap A 0.5 0.3` from 1.84" },
        { 2.30, Btn(PAD_A), "", "TAS: t5", "`tap A 0.5 0.3`: second number is the (unused) period, elapsed 0.46" },
        { 2.40, Btn(0), "", "TAS: t5", "`tap A 0.5 0.3` gap at elapsed 0.56" },
        { 2.46, Btn(PAD_A), "TAS: t5", "TAS: t6", "`tap A 0.5 0.3` ended at 0.62; `tap A 0x10` (16 s) from 2.46" },
        { 18.40, Btn(PAD_A), "", "TAS: t6", "`tap A 0x10` is 16 s (strtod hex): elapsed 15.94" },
        { 18.50, Btn(0), "", "TAS: t6", "`tap A 0x10` gap at elapsed 16.04" },
        { 18.60, Btn(PAD_A), "TAS: t6", "TAS: t7", "`tap A 0x10` ended at 16.14; `tap A 0x` (0 -> 0.1 s) from 18.60" },
        { 18.65, Btn(PAD_A), "", "TAS: t7", "`tap A 0x`, elapsed 0.05" },
        { 18.75, Btn(0), "", "TAS: t7", "`tap A 0x`, gap at elapsed 0.15" },
        { 18.85, Btn(PAD_B), "TAS: t7", "TAS: t8", "`tap A 0x` ended at 0.25; `tap B 1.5abc` (1.5 s) from 18.85" },
        { 20.30, Btn(PAD_B), "", "TAS: t8", "`tap B 1.5abc`, elapsed 1.45" },
        { 20.40, Btn(0), "", "TAS: t8", "`tap B 1.5abc`, gap at elapsed 1.55" },
        { 20.50, Btn(0), "TAS: t8", "", "`tap B 1.5abc` ended at elapsed 1.65" },
    };
    int k = 0;
    for (const Step& s : steps)
    {
        At(s.t);
        std::string n = "step" + std::to_string(k++);
        P1(n, s.w, std::string(s.ctx) + " (time " + std::to_string(s.t) + ")");
        if (*s.logNow) CheckLogged(n + "_ended", s.logNow, true, 0, s.ctx);
        if (*s.notYet) CheckLogged(n + "_running", s.notYet, false, 0, s.ctx);
    }
}

// ---- B9 / Q1: mash (player 1 pulsed, player 2 held), numbers and periods
static void CaseMash()
{
    Script("m.tas", "players 2\nmash A P2:B 2 0.5\nlog m1\nmash A 1\nlog m2\nmash A 0 1\nlog m3\nmash A 1 0.5 0.25\nlog m4\n"
                    "mash 0.5\nlog m5\nmash A 1e1\nlog m6\nwait 99\n");
    Load("m.tas");
    Want p2b = Btn(PAD_B), p2none = Btn(0);
    struct Step
    {
        double t;
        uint16_t p1, p2;
        const char* logNow;
        const char* notYet;
        const char* ctx;
    };
    const Step steps[] = {
        { 0.0, PAD_A, PAD_B, "", "TAS: m1", "`mash A P2:B 2 0.5`, elapsed 0 (pressed)" },
        { 0.125, PAD_A, PAD_B, "", "TAS: m1", "elapsed 0.125 (first half)" },
        { 0.25, 0, PAD_B, "", "TAS: m1", "elapsed 0.25 (mod 0.5 = 0.25, not < 0.25: released; P2 held)" },
        { 0.375, 0, PAD_B, "", "TAS: m1", "elapsed 0.375" },
        { 0.5, PAD_A, PAD_B, "", "TAS: m1", "elapsed 0.5 (new period)" },
        { 1.625, PAD_A, PAD_B, "", "TAS: m1", "elapsed 1.625" },
        { 1.75, 0, PAD_B, "", "TAS: m1", "elapsed 1.75" },
        { 1.9375, 0, PAD_B, "", "TAS: m1", "elapsed 1.9375" },
        { 2.0, PAD_A, 0, "TAS: m1", "TAS: m2", "ended at elapsed 2 (no gap); `mash A 1` (period 0.2) from 2.0" },
        { 2.15, 0, 0, "", "TAS: m2", "`mash A 1`, elapsed 0.15" },
        { 2.25, PAD_A, 0, "", "TAS: m2", "`mash A 1`, elapsed 0.25 (mod 0.2 = 0.05)" },
        { 2.99, 0, 0, "", "TAS: m2", "`mash A 1`, elapsed 0.99" },
        { 3.0, PAD_A, 0, "TAS: m2", "TAS: m3", "`mash A 0 1` (0 leaves the duration 0, then 1 s) from 3.0" },
        { 3.15, 0, 0, "", "TAS: m3", "`mash A 0 1`, elapsed 0.15 (period 0.2)" },
        { 3.25, PAD_A, 0, "", "TAS: m3", "`mash A 0 1`, elapsed 0.25" },
        { 3.99, 0, 0, "", "TAS: m3", "`mash A 0 1`, elapsed 0.99" },
        { 4.0, PAD_A, 0, "TAS: m3", "TAS: m4", "`mash A 1 0.5 0.25` (last period wins: 0.25) from 4.0" },
        { 4.0625, PAD_A, 0, "", "TAS: m4", "elapsed 0.0625" },
        { 4.125, 0, 0, "", "TAS: m4", "elapsed 0.125 (half of 0.25: released)" },
        { 4.25, PAD_A, 0, "", "TAS: m4", "elapsed 0.25" },
        { 4.99, 0, 0, "", "TAS: m4", "elapsed 0.99 (mod 0.25 = 0.24)" },
        { 5.0, 0, 0, "TAS: m4", "TAS: m5", "`mash 0.5` (no input) from 5.0" },
        { 5.49, 0, 0, "", "TAS: m5", "`mash 0.5`, elapsed 0.49" },
        { 5.5, PAD_A, 0, "TAS: m5", "TAS: m6", "`mash A 1e1` (10 s, strtod exponent) from 5.5" },
        { 15.45, 0, 0, "", "TAS: m6", "`mash A 1e1`, elapsed 9.95" },
        { 15.5, 0, 0, "TAS: m6", "", "`mash A 1e1` ended at elapsed 10" },
    };
    int k = 0;
    for (const Step& s : steps)
    {
        At(s.t);
        std::string n = "step" + std::to_string(k++);
        P12(n, Btn(s.p1), Btn(s.p2), std::string(s.ctx) + " (time " + std::to_string(s.t) + ")");
        if (*s.logNow) CheckLogged(n + "_ended", s.logNow, true, 0, s.ctx);
        if (*s.notYet) CheckLogged(n + "_running", s.notYet, false, 0, s.ctx);
    }
    (void)p2b;
    (void)p2none;
}

// ---- B10: until (conditions, and, mash, timeout replaced, success message)
static void CaseUntilOk()
{
    Script("u.tas", "players 2\n# comment\n\nuntil u32 80001000 == 5 and u8 80001010 == 1 mash A mash P2:B timeout 3 timeout 10\n"
                    "log u1\nwait 9\n");
    Load("u.tas");
    At(0);
    P12("mash_start", Btn(PAD_A), Btn(PAD_B), "until ... mash A mash P2:B, elapsed 0");
    At(0.15);
    P12("mash_off", Btn(0), Btn(PAD_B), "elapsed 0.15: P1 released (mod 0.2 >= 0.1), P2 held");
    At(0.25);
    P12("mash_on", Btn(PAD_A), Btn(PAD_B), "elapsed 0.25");
    W32(0x80001000, 5);
    At(5.05);
    P12("later_timeout_wins", Btn(PAD_A), Btn(PAD_B), "`timeout 3 timeout 10`: still waiting at 5.05 with one condition true");
    CheckLogged("needs_all_conditions", "TAS: u1", false, 0, "only the first of two conditions holds");
    W8(0x80001010, 1);
    At(6.25);
    size_t m = LogCount();
    P12("met_next_command_same_poll", Btn(0), Btn(0), "both conditions hold at 6.25: `log u1` and `wait 9` run in this poll");
    CheckLogged("met", "TAS: u1", true, m, "conditions met at 6.25");
    bool found = false;
    std::string seen;
    for (auto& l : LogsFrom(m))
        if (l.text != "TAS: u1")
        {
            seen += l.text + " | ";
            if (l.level == 1 && Contains(l.text, "6.25") && HasNumber(Without(l.text, "6.25"), "4") && !Contains(Lower(l.text), "fail"))
                found = true;
        }
    Check("success_message", found, "expected an info line with the line number 4 and the elapsed time 6.25; seen: " + seen);
    At(16);
    Poll();
}
static void CaseUntilTimeout()
{
    Script("u.tas", "# a\n# b\n\nuntil u32 80001000 == 5 timeout 2\nlog never\n");
    Load("u.tas");
    At(0);
    Poll();
    At(1.99);
    Poll();
    s_onTerminate = [](int) {
        int i = FindLog("TAS: FAIL");
        LogLine l = LogAt(i);
        std::string rest = Without(l.text, "TAS: FAIL");
        Check("timeout_message", i >= 0 && StartsWith(l.text, "TAS: FAIL") && l.level == 2 && HasNumber(rest, "4") && HasNumber(rest, "2"),
              "expected a warning starting 'TAS: FAIL' with line 4 and timeout 2, got [" + std::to_string(l.level) + "] \"" + l.text + "\"");
        int q = FindLog("TAS: quit");
        Check("fail_before_quit", i >= 0 && q > i, "the FAIL line must come before the quit line; " + Recent(0));
        CheckLogged("no_next_command", "TAS: never", false, 0, "after a timed-out until");
    };
    At(2);
    Poll();
}
static void CaseUntilEdges()
{
    Script("u.tas", "until u8 80001000 == 1 timeout 2\nlog e1\nuntil u8 80001000 == 1 timeout 0\nlog e2\n"
                    "until u8 80001000 == 1 timeout -1\nlog e3\nwait 1\n");
    Load("u.tas");
    At(0);
    Poll();
    W8(0x80001000, 1);
    At(2);
    Poll();
    CheckLogged("met_at_timeout_poll", "TAS: e1", true, 0, "condition true exactly at the time-out poll (checked first)");
    CheckLogged("timeout_0_met", "TAS: e2", true, 0, "`timeout 0` with the condition already true");
    CheckLogged("timeout_negative_met", "TAS: e3", true, 0, "`timeout -1` with the condition already true");
    Check("no_fail_line", FindLog("TAS: FAIL") < 0, "no until failed here; " + Recent(0));
    At(3);
    Poll();
}
static void CaseUntilZero()
{
    Script("u.tas", "until u8 80001000 == 1 timeout 0\nlog never\n");
    Load("u.tas");
    s_onTerminate = [](int) {
        Check("fails_first_poll", FindLog("TAS: FAIL", 0, 2) >= 0, "expected a 'TAS: FAIL' warning; " + Recent(0));
    };
    At(0);
    Poll();
}
static void CaseUntilDefault()
{
    Script("u.tas", "until u8 80001000 == 1\nlog never\n");
    Load("u.tas");
    At(0);
    Poll();
    At(59.99);
    Poll();
    s_onTerminate = [](int) {
        LogLine l = LogAt(FindLog("TAS: FAIL"));
        Check("default_60", StartsWith(l.text, "TAS: FAIL") && HasNumber(Without(l.text, "TAS: FAIL"), "60"),
              "expected 'TAS: FAIL' with the default timeout 60, got \"" + l.text + "\"");
    };
    At(60);
    Poll();
}
static void CaseUntilBadOp()
{
    Script("u.tas", "until u8 80001000 =~ 0 timeout 1\nlog never\n");
    Load("u.tas");
    At(0);
    Poll();
    CheckLogged("bad_op_false", "TAS: never", false, 0, "`=~` is accepted at load and always false");
    At(1);
    Poll();
}

// ---- B11: check (PASS/FAIL, msg text, continues, exit code unchanged)
static void CaseCheckBasic()
{
    W32(0x80001000, 5);
    Script("c.tas", "check u32 80001000 == 5 msg hello world\ncheck u32 80001000 == 6\n"
                    "check u32 80001000 == 5 and u16 80001000 == 0 msg =c3=\ncheck file abc msg  two  spaces\n"
                    "check u8 80001000 == 0 timeout 0 mash A msg =c5=\ncheck u8 80001003 == 5 msg x#y\nwait 1\n");
    Load("c.tas");
    At(0);
    size_t m = LogCount();
    P1("check_mash_ignored", Btn(0), "`check ... timeout 0 mash A` contributes nothing and does not stop");
    int i1 = FindLog(": hello world", m);
    LogLine l1 = LogAt(i1);
    Check("pass_with_msg", i1 >= 0 && l1.level == 1 && StartsWith(l1.text, "TAS: ") && Contains(l1.text, "PASS") &&
                               !Contains(Lower(l1.text), "fail") && HasNumber(Without(l1.text, ": hello world"), "1"),
          "expected an info PASS line with line 1 and ': hello world', got \"" + l1.text + "\"");
    bool failLine2 = false;
    for (auto& l : LogsFrom(m))
        if (StartsWith(l.text, "TAS: FAIL") && l.level == 1 && HasNumber(l.text, "2") && !Contains(l.text, "spaces")) failLine2 = true;
    Check("fail_line", failLine2, "expected an info line starting 'TAS: FAIL' with line 2; " + Recent(m));
    ExpectCheckLine("c3", true, "check u32 80001000 == 5 and u16 80001000 == 0 msg =c3=", m);
    int i4 = FindLog(":  two  spaces", m);
    LogLine l4 = LogAt(i4);
    Check("msg_keeps_whitespace", i4 >= 0 && StartsWith(l4.text, "TAS: FAIL"),
          "expected 'TAS: FAIL ... :  two  spaces' (msg keeps the whitespace after `msg`), got \"" + l4.text + "\"");
    ExpectCheckLine("c5", true, "check u8 80001000 == 0 timeout 0 mash A msg =c5=", m);
    bool x = false;
    for (auto& l : LogsFrom(m))
        if (l.text.size() >= 3 && l.text.compare(l.text.size() - 3, 3, ": x") == 0 && Contains(l.text, "PASS")) x = true;
    Check("msg_comment_removed", x, "`msg x#y`: expected a PASS line ending with ': x'; " + Recent(m));
    At(1);
    Poll();
}

// ---- 2.5 conditions: types, operators, NaN, value forms
static void RunCheckTable(const std::vector<std::pair<std::string, bool>>& rows, const std::string& extra,
                          std::function<void()> after = nullptr)
{
    std::string s;
    for (size_t i = 0; i < rows.size(); i++) s += "check " + rows[i].first + " msg =t" + std::to_string(i + 1) + "=\n";
    s += "wait 1\n" + extra;
    Script("c.tas", s);
    Load("c.tas");
    At(0);
    Poll();
    for (size_t i = 0; i < rows.size(); i++) ExpectCheckLine("t" + std::to_string(i + 1), rows[i].second, "check " + rows[i].first);
    if (after) after();
    At(100);
    Poll();
}
static void CaseCondTypes()
{
    W32(0x80001100, 0xFFFE0001u);
    W32(0x80001104, 0x3FC00000u);   // 1.5f
    W32(0x80001108, 0x7FC00000u);   // NaN
    WF(0x8000110C, 0.1f);
    RunCheckTable({ { "u8 80001100 == 255", true },
                    { "s8 80001100 == -1", true },
                    { "u16 80001100 == 65534", true },
                    { "s16 80001100 == -2", true },
                    { "u32 80001100 == 4294836225", true },
                    { "s32 80001100 == -131071", true },
                    { "f32 80001104 == 1.5", true },
                    { "f32 80001108 != 0", true },
                    { "f32 80001108 == 0", false },
                    { "f32 80001108 < 1", false },
                    { "f32 80001108 >= 0", false },
                    { "u8 80001100 < 256", true },
                    { "u8 80001100 <= 255", true },
                    { "u8 80001100 > 254", true },
                    { "u8 80001100 >= 256", false },
                    { "u8 80001100 != 255", false },
                    { "u8 80001100 > 255", false },
                    { "u8 80001100 =~ 255", false },
                    { "u8 80001100 === 255", false },
                    { "s32 80001100 < -131070.5", true },
                    { "f32 8000110C == 0.1", false },
                    { "f32 8000110C > 0.1", true },
                    { "u8 80001100 == 2.55e2", true },
                    { "s16 80001102 <= 1", true },
                    { "u8 80001100 == +255", true } },
                  "");
}
// readable addresses (2.6): 0x8/0xC up to MEM1_SIZE, 0x9/0xD up to MEM2_SIZE, by the read's size
static void CaseCondReadable()
{
    W32(0x80001000, 5);
    W32(0x90000100, 7);
    RunCheckTable({ { "u8 817FFFFF == 0", true },
                    { "u32 817FFFFC == 0", true },
                    { "u32 817FFFFD != 1", false },
                    { "u16 817FFFFF != 1", false },
                    { "u8 81800000 != 1", false },
                    { "u32 93FFFFFC == 0", true },
                    { "u32 93FFFFFD != 1", false },
                    { "u8 94000000 != 1", false },
                    { "u32 C0001000 == 5", true },
                    { "u32 D0000100 == 7", true },
                    { "u32 0 != 1", false },
                    { "u32 7E000000 != 1", false },
                    { "u32 CC008000 != 1", false },
                    { "u32 A0001000 != 1", false },
                    { "u32 E0000000 != 1", false },
                    { "u32 90000000 == 0", true },
                    { "u32 80001000 == 5", true },
                    { "f32 817FFFFD != 1", false } },
                  "");
}

// ---- 2.6 address expressions: names, pointers, probes, hex, + and -, evaluated afresh
static void CaseCondExpr()
{
    SetAddr(GA::PlayerPtr, 0x80002000);
    SetAddr(GA::TimeScale, 0x80002100);
    SetAddr(GA::KPADState, 0x90000100);
    SetAddr(GA::PlayerObjPtr, 0);
    SetAddr(GA::Abc1, 0);
    W32(0x80002000, 0x80003000);
    W32(0x80003380, 42);
    W32(0x80003004, 0x80005000);
    W32(0x80005000, 77);
    WF(0x80002100, 0.5f);
    W32(0x90000100, 7);
    W8(0x8000ABC1, 9);
    W8(0x80000ABC, 10);
    W8(0x8000FACE, 11);
    W32(0x80004000, 11);
    W32(0x80004010, 15);
    s_probes[0] = 0x80004000;
    s_probes[1] = 0x80004000;
    s_probes[15] = 0x80004010;
    s_probes[3] = 0;
    RunCheckTable({ { "u32 [PlayerPtr]+380 == 42", true },
                    { "u32 PlayerPtr == 2147495936", true },
                    { "u32 [[PlayerPtr]+4] == 77", true },
                    { "f32 TimeScale == 0.5", true },
                    { "u32 KPADState == 7", true },
                    { "u32 PlayerObjPtr != 1", false },
                    { "u8 Abc1+80000000 == 9", true },
                    { "u8 abc+80000000 == 10", true },
                    { "u8 Face+80000000 == 11", true },
                    { "u8 Zzz != 1", false },
                    { "u32 p0 == 11", true },
                    { "u32 P0 == 11", true },
                    { "u32 p00 == 11", true },
                    { "u32 p15 == 15", true },
                    { "u32 p16 != 1", false },
                    { "u32 p100 != 1", false },
                    { "u32 p3 != 1", false },
                    { "u8 p0+3 == 11", true },
                    { "u32 p != 1", false },
                    { "u32 0x80004000 == 11", true },
                    { "u32 0X80004000 == 11", true },
                    { "u32 0x != 1", false },
                    { "u32 80004010-10 == 11", true },
                    { "u32 FFFFFFFF+80004001 == 11", true },
                    { "u32 [PlayerPtr != 1", false },
                    { "u32 [0] != 1", false },
                    { "u32 [] != 1", false },
                    { "u32 80004000x != 1", false },
                    { "u32 playerptr != 1", false },
                    { "u32 PlayerPtr+0 == 2147495936", true },
                    { "u32 KPADState-100+100 == 7", true },
                    { "u32 80004000+ != 1", false },
                    { "u32 TimeScaleX != 1", false },
                    { "u32 _x != 1", false },
                    { "u32 0x80004000-0 == 11", true },
                    { "u32 p1+0 == 11", true },
                    { "u32 8000400a-A == 11", true } },
                  "check u32 [PlayerPtr]+380 == 99 msg =f1=\ncheck u32 p3 == 15 msg =f2=\ncheck u32 Abc1 != 1 msg =f3=\nwait 1\n",
                  [] {
                      // names, pointers and probes are evaluated afresh at every use (2.6)
                      SetAddr(GA::PlayerPtr, 0x80006000);
                      W32(0x80006000, 0x80007000);
                      W32(0x80007380, 99);
                      s_probes[3] = 0x80004010;
                      SetAddr(GA::Abc1, 0x80004000);   // now a known non-zero name: the name wins over hex
                      size_t m = LogCount();
                      At(1);
                      Poll();
                      ExpectCheckLine("f1", true, "check u32 [PlayerPtr]+380 == 99 (PlayerPtr changed to 0x80006000)", m);
                      ExpectCheckLine("f2", true, "check u32 p3 == 15 (probe 3 set after load)", m);
                      ExpectCheckLine("f3", true, "check u32 Abc1 != 1 (Abc1 now 0x80004000, which holds 11)", m);
                  });
}

// ---- 2.4 input words via set (background), B15, B16
static void CaseInputTokens()
{
    struct Tok
    {
        const char* word;
        Want w;
    };
    auto an = [](float lx, float ly, float rx, float ry, float lt, float rt) {
        Want w;
        w.lx = lx; w.ly = ly; w.rx = rx; w.ry = ry; w.lt = lt; w.rt = rt;
        return w;
    };
    Want inf = an(INFINITY, NAN, 0, 0, 0, 0);
    Want ptr;
    ptr.px = 0.25f;
    ptr.py = 0.75f;
    Want ab = Btn(PAD_A | PAD_B);
    Want ablx = ab;
    ablx.lx = 0.25f;
    Want trig = an(0, 0, 0, 0, 2, -3);
    std::vector<Tok> toks = {
        { "A", Btn(PAD_A) }, { "B", Btn(PAD_B) }, { "X", Btn(PAD_X) }, { "Y", Btn(PAD_Y) }, { "LB", Btn(PAD_LB) },
        { "RB", Btn(PAD_RB) }, { "START", Btn(PAD_START) }, { "BACK", Btn(PAD_BACK) }, { "UP", Btn(PAD_DPAD_UP) },
        { "DOWN", Btn(PAD_DPAD_DOWN) }, { "LEFT", Btn(PAD_DPAD_LEFT) }, { "RIGHT", Btn(PAD_DPAD_RIGHT) },
        { "HOME", Btn(PAD_HOME) }, { "LS", Btn(PAD_LTHUMB) }, { "RS", Btn(PAD_RTHUMB) }, { "NONE", Btn(0) },
        { "A+B+", ab }, { "A LX=0.5 B LX=0.25", ablx }, { "LX=0.5 LY=-0.25 RX=1 RY=-1 LT=0.75 RT=0.125", an(0.5f, -0.25f, 1, -1, 0.75f, 0.125f) },
        { "LX=0.5abc", an(0.5f, 0, 0, 0, 0, 0) }, { "LX=-1e-1", an(-0.1f, 0, 0, 0, 0, 0) }, { "LX=0x1p-1", an(0.5f, 0, 0, 0, 0, 0) },
        { "LX=inf LY=nan", inf }, { "PX=0.25 PY=0.75", ptr }, { "PX=-0.5", Btn(0) }, { "A 5 .5", Btn(PAD_A) }, { "", Btn(0) },
        { "P2:", Btn(0) }, { "NONE+A", Btn(PAD_A) }, { "LT=2 RT=-3", trig }, { "A+B+X+Y+LB+RB+START+BACK+UP+DOWN+LEFT+RIGHT+HOME+LS+RS", Btn(0xF7FF) },
    };
    std::string s;
    for (auto& t : toks) s += std::string("set ") + t.word + "\nwait 1\n";
    Script("in.tas", s);
    Load("in.tas");
    for (size_t k = 0; k < toks.size(); k++)
    {
        At((double)k);
        P12("set_" + std::to_string(k), toks[k].w, Off(), std::string("`set ") + toks[k].word + "` (no players line: index 1 is a default state)");
    }
    At((double)toks.size());
    Poll();
}

static void CaseInputLayers()
{
    Script("l.tas", "players 2\n"
                    "set PX=0.5\nhold 1 LX=1 A\n"                 // k0
                    "set LX=0.3\nhold 1 LX=1 RT=1 B\n"            // k1
                    "set RT=1\nhold 1 LX=1\n"                     // k2
                    "set A\nhold 1 LX=1 PX=0.25\n"                // k3
                    "set PX=-0.5\nhold 1 PX=0.25\n"               // k4
                    "set PX=0.75\nhold 1 PX=0.25\n"               // k5
                    "set A P2:B\nhold 1 X P2:Y\n"                 // k6
                    "set P2:X\nhold 1\n"                          // k7
                    "set LY=1.0 P2:LY=1.0\nhold 1\n"              // k8
                    "set LX=0.7 P2:LX=-0.7\nhold 1\n"             // k9
                    "set\nhold 6 A+RT=1.0\n"                      // k10 .. 16
                    "hold 1 P2:PX=0.25+PY=0.5\n"                  // k16
                    "set B\ntap A 0.5\nmash A 1 0.5\n");          // k17
    Load("l.tas");
    auto w = [](uint16_t b, float lx, float ly, float rt, float px, float py) {
        Want x;
        x.btn = b; x.lx = lx; x.ly = ly; x.rt = rt; x.px = px; x.py = py;
        return x;
    };
    Want p2none = Btn(0);
    struct Step
    {
        double t;
        Want p1, p2;
        const char* ctx;
    };
    const Step steps[] = {
        { 0, w(PAD_A, 1, 0, 0, 0.5f, -1), p2none, "background PX only (no analog mark) + command LX=1 A" },
        { 1, w(PAD_B, 0.3f, 0, 0, -1, -1), p2none, "background LX=0.3 replaces all six analog values after the command's LX=1 RT=1" },
        { 2, w(0, 0, 0, 1, -1, -1), p2none, "background RT=1: command LX=1 is replaced (lx 0)" },
        { 3, w(PAD_A, 1, 0, 0, 0.25f, -1), p2none, "background buttons OR-ed; command analog and pointer kept" },
        { 4, w(0, 0, 0, 0, 0.25f, -1), p2none, "background PX=-0.5 has no effect on the command's PX=0.25" },
        { 5, w(0, 0, 0, 0, 0.75f, -1), p2none, "background PX=0.75 overrides the command's PX=0.25" },
        { 6, w(PAD_A | PAD_X, 0, 0, 0, -1, -1), Btn(PAD_B | PAD_Y), "`set A P2:B` + `hold 1 X P2:Y`" },
        { 7, w(0, 0, 0, 0, -1, -1), Btn(PAD_X), "`set P2:X` clears player 1's background" },
        { 8, w(0, 0, 1, 0, -1, -1), w(0, 0, 1, 0, -1, -1), "`set LY=1.0 P2:LY=1.0`" },
        { 9, w(0, 0.7f, 0, 0, -1, -1), w(0, -0.7f, 0, 0, -1, -1), "`set LX=0.7 P2:LX=-0.7`" },
        { 10, w(PAD_A, 0, 0, 1, -1, -1), p2none, "bare `set` clears both; `hold 6 A+RT=1.0`" },
        { 15.5, w(PAD_A, 0, 0, 1, -1, -1), p2none, "`hold 6 A+RT=1.0` at elapsed 5.5" },
        { 16, w(0, 0, 0, 0, -1, -1), w(0, 0, 0, 0, 0.25f, 0.5f), "`hold 1 P2:PX=0.25+PY=0.5`" },
        { 17, Btn(PAD_A | PAD_B), p2none, "`set B` then `tap A 0.5` from 17, elapsed 0" },
        { 17.25, Btn(PAD_A | PAD_B), p2none, "`set B` then `tap A 0.5`, elapsed 0.25" },
        { 17.55, Btn(PAD_B), p2none, "background during the tap's release gap" },
        { 17.75, Btn(PAD_A | PAD_B), p2none, "`mash A 1 0.5` from 17.75, elapsed 0" },
        { 18.0, Btn(PAD_B), p2none, "background during the off half of a mash (elapsed 0.25)" },
    };
    int k = 0;
    for (const Step& s : steps)
    {
        At(s.t);
        P12("step" + std::to_string(k++), s.p1, s.p2, std::string(s.ctx) + " (time " + std::to_string(s.t) + ")");
    }
    At(19);
    Poll();
}

// ---- B13, B14, B17: players and indexes
static void CasePlayers()
{
    Script("p.tas", "players 2\nhold 0.5 P2:A\nwait 9\n");
    Load("p.tas");
    Check("players_2", Tas_Players() == 2, "Tas_Players() = " + std::to_string(Tas_Players()));
    bool r;
    GamepadState g = Poll(1, &r);
    CheckState("index1_before_first_poll", g, r, Off(), "index 1 before any index-0 poll: default state");
    At(0);
    P12("hold_p2", Btn(0), Btn(PAD_A), "`hold 0.5 P2:A`, elapsed 0");
    At(1);
    g = Poll(1, &r);
    CheckState("index1_keeps_last_state", g, r, Btn(PAD_A), "index 1 at 1 s without a new index-0 poll: the kept state");
    for (int idx : { 2, 3, -1, 100 })
    {
        g = Poll(idx, &r);
        CheckState("index_" + std::to_string(idx) + "_default", g, r, Off(), "index " + std::to_string(idx) + " returns a default state and true");
    }
    P12("after_hold", Btn(0), Btn(0), "index 0 at 1 s: hold ended");
    At(10);
    Poll();
}
static void CasePlayersLast()
{
    Script("p.tas", "players 2\nplayers 1\nset P2:A\nwait 5\n");
    Load("p.tas");
    Check("last_wins", Tas_Players() == 1, "`players 2` then `players 1`: Tas_Players() = " + std::to_string(Tas_Players()));
    At(0);
    P12("p2_absent", Btn(0), Off(), "players 1: index 1 is a default (not connected) state even with P2: input");
}
static void CasePlayersNone()
{
    Script("p.tas", "set P2:A\nwait 5\n");
    Load("p.tas");
    At(0);
    P12("p2_absent", Btn(0), Off(), "no players line: index 1 is a default state");
}

// ---- B18, B19: loops
static void CaseLoops()
{
    Script("r.tas", "repeat 3\nlog a\nend\nlog b\nrepeat 2\nlog o\nrepeat 3\nlog i\nend\nend\nrepeat 0\nlog z0\nend\n"
                    "repeat -2\nlog zn\nend\nend\nlog e1\nrepeat 2x\nlog q\nend\nrepeat 2\nhold 0.5 A\nend\nlog done\n");
    Load("r.tas");
    At(0);
    size_t m = LogCount();
    P1("loop_hold_first", Btn(PAD_A), "`repeat 2` / `hold 0.5 A` / `end`, first pass");
    std::string seq;
    for (auto& l : LogsFrom(m))
        if (l.text.size() > 5 && StartsWith(l.text, "TAS: ") && l.text.size() <= 7) seq += l.text.substr(5) + " ";
    const std::string want = "a a a b o i i i o i i i z0 zn e1 q q ";
    Check("loop_order", seq == want, "expected short log lines \"" + want + "\", got \"" + seq + "\"");
    At(0.5);
    P1("body_starts_fresh", Btn(PAD_A), "second pass of the loop: the hold starts fresh at 0.5");
    CheckLogged("not_done_yet", "TAS: done", false, 0, "loop body running again");
    At(0.75);
    P1("second_pass", Btn(PAD_A), "second pass, elapsed 0.25");
    s_onTerminate = [](int) { CheckLogged("done", "TAS: done", true, 0, "after two passes (1.0 s)"); };
    At(1.0);
    Poll();
}

// ---- B20, B21: disc file reads and filemark
static void CaseFiles()
{
    Tas_OnFileRead("/g/files/pre.bin");   // no script yet: ignored
    Script("f.tas", "check file pre.bin msg =f0=\nuntil file adv_title timeout 10\nlog got1\nfilemark\ncheck file adv_title msg =f1=\n"
                    "until file stg001 timeout 10\nlog got2\ncheck file stg001 msg =f2=\ncheck file STG001 msg =f3=\nfilemark\n"
                    "check file stg001 msg =f4=\nwait 1\n");
    Load("f.tas");
    At(0);
    Poll();
    ExpectCheckLine("f0", false, "check file pre.bin (read before the script was loaded)");
    size_t m = LogCount();
    std::string p1 = "/game/files/adv_title.arc";
    Tas_OnFileRead(p1);
    Check("read_logged", FindLog(p1, m, 1) >= 0, "expected an info line with the path " + p1 + "; " + Recent(m));
    Tas_OnFileRead("/game/files/a.bin");
    Tas_OnFileRead("/game/files/b.bin");
    At(0.5);
    m = LogCount();
    Poll();
    CheckLogged("until_file", "TAS: got1", true, m, "until file adv_title after the read");
    bool mark3 = false;
    for (auto& l : LogsFrom(m))
        if (l.level == 1 && HasNumber(Without(l.text, "0.50"), "3") && !Contains(l.text, "=f1=")) mark3 = true;
    Check("filemark_count", mark3, "expected the filemark line to show 3 (reads recorded so far); " + Recent(m));
    ExpectCheckLine("f1", false, "check file adv_title after a filemark", m);
    Tas_OnFileRead("/game/files/stage/stg001_obj.arc");
    At(1);
    m = LogCount();
    Poll();
    CheckLogged("until_after_mark", "TAS: got2", true, m, "until file stg001 after the second read");
    ExpectCheckLine("f2", true, "check file stg001", m);
    ExpectCheckLine("f3", false, "check file STG001 (case-sensitive)", m);
    ExpectCheckLine("f4", false, "check file stg001 after a second filemark", m);
    bool mark4 = false;
    for (auto& l : LogsFrom(m))
        if (l.level == 1 && HasNumber(Without(l.text, "0.50"), "4") && !Contains(l.text, "=f")) mark4 = true;
    Check("filemark_count_2", mark4, "expected the second filemark line to show 4; " + Recent(m));
    At(2);
    Poll();
}
static void CaseFilesThreads()
{
    Script("f.tas", "wait 1\nfilemark\nwait 9\n");
    Load("f.tas");
    At(0);
    Poll();
    std::thread t([] {
        for (int i = 0; i < 2000; i++) Tas_OnFileRead("/game/files/t/x" + std::to_string(i) + ".bin");
    });
    for (int i = 0; i < 2000; i++)
    {
        At(0.0001 * i);
        Poll();
        Poll(1);
    }
    t.join();
    At(1);
    size_t m = LogCount();
    Poll();
    bool found = false;
    for (auto& l : LogsFrom(m))
        if (HasNumber(l.text, "2000")) found = true;
    Check("concurrent_reads_counted", found, "2000 reads from another thread while polling: filemark should show 2000; " + Recent(m));
    At(10);
    Poll();
}

// ---- B23: option
static void CaseOptions()
{
    AddOption("ucf");
    AddOption("wide");
    AddOption("ucf");
    AddOption("x");
    Script("o.tas", "option ucf on\noption wide off\noption nope on\noption x off\noption ucf off\nwait 1\n");
    Load("o.tas");
    At(0);
    size_t m = LogCount();
    Poll();
    std::string got;
    for (auto& c : s_optCalls)
        got += "(" + std::to_string(c.index) + "," + (c.on ? "on" : "off") + "," + (c.save ? "save" : "nosave") + ")";
    const std::string want = "(0,on,nosave)(2,on,nosave)(1,off,nosave)(3,off,nosave)(0,off,nosave)(2,off,nosave)";
    Check("set_calls", got == want, "expected GameOptions_Set calls " + want + ", got " + got);
    Check("no_other_option_calls", s_optOtherCalls == 0, "GameOptions_IsOn was called " + std::to_string(s_optOtherCalls) + " times");
    Check("unknown_id_warning", FindLog("nope", m, 2) >= 0, "expected a warning naming `nope`; " + Recent(m));
    At(1);
    Poll();
}

// ---- B24-B27: output folder and screenshots
static void CheckShotPath(const std::string& name, size_t index, const fs::path& folder, const std::string& file,
                          const std::string& ctx)
{
    std::string got = index < s_shots.size() ? s_shots[index] : "(no call)";
    fs::path p = got;
    bool ok = index < s_shots.size() && p.filename().string() == file && SamePath(p.parent_path(), folder) &&
              fs::is_directory(folder);
    Check(name, ok, "expected the screenshot callback with <" + folder.string() + ">/" + file + " (folder created), got \"" + got +
                        "\" (" + ctx + ")");
}
static void CaseShots()
{
    Tas_SetOutDir("out");
    Script("s.tas", "shot first\nshot  second name  \nwait 0.5\nshot sub/x\nwait 0.5\nlog after\nwait 1\n");
    Load("s.tas");
    At(0);
    Poll();
    Check("no_shot_before_present", s_shots.empty(), "the callback ran before a presented frame");
    Tas_OnPresent(ShotCb);
    Check("one_call", s_shots.size() == 1, std::to_string(s_shots.size()) + " callback calls for two `shot` lines before one frame (expected 1, the last)");
    CheckShotPath("last_name_wins", 0, s_caseDir / "out" / "shots", "second name  .bmp", "`shot  second name  ` (spaces kept)");
    Tas_OnPresent(ShotCb);
    Check("name_cleared", s_shots.size() == 1, "a second frame repeated the screenshot");
    At(0.5);
    Poll();
    Tas_OnPresent(ShotCb);
    std::string got = s_shots.size() > 1 ? s_shots[1] : "(no call)";
    fs::path p = got;
    Check("sub_folder_name", s_shots.size() == 2 && p.filename().string() == "x.bmp" && p.parent_path().filename().string() == "sub" &&
                                 SamePath(p.parent_path().parent_path(), s_caseDir / "out" / "shots"),
          "`shot sub/x`: expected <out>/shots/sub/x.bmp, got \"" + got + "\"");
    Check("sub_folder_not_created", !fs::exists(s_caseDir / "out" / "shots" / "sub"), "`shot sub/x` created the sub-folder");
    At(1);
    Poll();
    At(2);
    Poll();
}
static void CaseShotsDefault()
{
    Script("s.tas", "shot a\nwait 1\n");
    Load("s.tas");
    Tas_OnPresent(ShotCb);
    Check("nothing_pending", s_shots.empty(), "callback called before any `shot` ran");
    At(0);
    Poll();
    Tas_OnPresent(ShotCb);
    CheckShotPath("user_dir", 0, s_caseDir / "userdir" / "shots", "a.bmp", "no --tas-out: Platform_UserDir()/shots");
    At(1);
    Poll();
}
static void CaseShotsLater()
{
    Script("s.tas", "shot b\nwait 1\n");
    Load("s.tas");
    Tas_SetOutDir("later/deep");
    At(0);
    Poll();
    Tas_OnPresent(ShotCb);
    CheckShotPath("later_out_dir", 0, s_caseDir / "later" / "deep" / "shots", "b.bmp",
                  "Tas_SetOutDir after Tas_Load replaces the default; missing parents created");
    At(1);
    Poll();
}
static void CaseShotsQuit()
{
    Tas_SetOutDir("o");
    Script("s.tas", "shot early\nwait 0.5\nshot last\nquit 5\n");
    Load("s.tas");
    Tas_OnPresent(ShotCb);
    At(0);
    Poll();
    Tas_OnPresent(ShotCb);
    s_onTerminate = [](int) {
        bool ok = s_shots.size() == 1 && fs::path(s_shots[0]).filename().string() == "early.bmp";
        Check("pending_shot_lost_at_quit", ok,
              "expected only early.bmp to be taken (a shot pending at quit is lost, B27); calls: " + std::to_string(s_shots.size()));
    };
    At(0.5);
    Poll();
}

// Names that would leave the output folder: nothing is written, one warning each, the run goes on
static void CaseShotsOutside()
{
    // (last, an address with far more brackets than any real one: not readable, so the wait times out)
    const std::string deep(200000, '[');
    Script("s.tas", "shot ../out\nwait 1\nshot sub/../../out\nwait 1\nshot /tmp/out\nwait 1\nshot fine\nwait 1\nuntil u8 " +
                        deep + " == 1 timeout 0.5\n");
    Load("s.tas");
    Tas_SetOutDir("o");
    for (int t = 0; t < 3; t++)
    {
        At(t);
        Poll();
        Tas_OnPresent(ShotCb);
    }
    Check("nothing_outside", s_shots.empty(), "a screenshot name outside the output folder was used");
    int warnings = 0;
    for (const auto& l : s_log) warnings += l.level == 2 && Contains(l.text, "outside the output folder");
    Check("one_warning_each", warnings == 3, std::to_string(warnings) + " warnings for three names");
    At(3);
    Poll();
    Tas_OnPresent(ShotCb);
    CheckShotPath("goes_on", 0, s_caseDir / "o" / "shots", "fine.bmp", "the run goes on after the refused names");
    At(4);
    Poll();
    At(5);
    Poll();
}

// ---- B28: memory dumps
static void CaseDumps()
{
    Tas_SetOutDir("o");
    fs::path d = s_caseDir / "o" / "dumps";
    WriteFile(d / "d1.mem1", "JUNKJUNK");
    fs::create_directories(d / "d2.mem1");   // a folder in the way: that file cannot be opened
    fs::create_directories(d / "d2.mem2");
    W32(0x80000000, 0x11223344);
    W32(0x817FFFFC, 0x55667788);
    W8(0x80400000, 0x5A);
    W32(0x90000000, 0x99AABBCC);
    W32(0x93FFFFFC, 0xDDEEFF01);
    Script("d.tas", "dump d1\ndump d2\nwait 1\n");
    Load("d.tas");
    At(0);
    size_t m = LogCount();
    Poll();
    fs::path m1 = d / "d1.mem1", m2 = d / "d1.mem2";
    Check("mem1_size", FileSize(m1) == MEM1_SIZE, "d1.mem1 size " + std::to_string(FileSize(m1)) + " (expected MEM1_SIZE, existing file replaced)");
    Check("mem1_start", ReadAt(m1, 0, 4) == Bytes({ 0x11, 0x22, 0x33, 0x44 }), "d1.mem1 first bytes " + Hex(ReadAt(m1, 0, 4)) + " (expected 11223344, big-endian as stored)");
    Check("mem1_middle", ReadAt(m1, 0x400000, 1) == Bytes({ 0x5A }), "d1.mem1 byte 0x400000 " + Hex(ReadAt(m1, 0x400000, 1)));
    Check("mem1_end", ReadAt(m1, MEM1_SIZE - 4, 4) == Bytes({ 0x55, 0x66, 0x77, 0x88 }), "d1.mem1 last bytes " + Hex(ReadAt(m1, MEM1_SIZE - 4, 4)));
    Check("mem2_size", FileSize(m2) == MEM2_SIZE, "d1.mem2 size " + std::to_string(FileSize(m2)));
    Check("mem2_start", ReadAt(m2, 0, 4) == Bytes({ 0x99, 0xAA, 0xBB, 0xCC }), "d1.mem2 first bytes " + Hex(ReadAt(m2, 0, 4)));
    Check("mem2_end", ReadAt(m2, MEM2_SIZE - 4, 4) == Bytes({ 0xDD, 0xEE, 0xFF, 0x01 }), "d1.mem2 last bytes " + Hex(ReadAt(m2, MEM2_SIZE - 4, 4)));
    Check("dump_logged", FindLog("d1", m, 1) >= 0, "expected an info line naming d1; " + Recent(m));
    // follow-up 88: a dump whose files could not be opened is a warning, never "saved as"
    int d2Said = -1;
    for (size_t i = m; i < LogCount(); i++)
        if (Contains(LogAt((int)i).text, "saved as d2")) d2Said = (int)i;
    Check("no_saved_line_for_unopenable", d2Said < 0, "\"saved as d2\" was logged although d2's files could not be opened; " + Recent(m));
    int d2Warn = FindLog("d2", m, 2);
    Check("unopenable_warns", d2Warn >= 0, "expected a warning naming d2 (its files could not be opened); " + Recent(m));
    Check("blocked_left_alone", fs::is_directory(d / "d2.mem1") && fs::is_directory(d / "d2.mem2"), "the folders in the way were changed");
    At(1);
    Poll();
}

// ---- B29-B31: call counts
static void CaseCalls()
{
    Tas_SetOutDir("o");
    Script("c.tas", "wait 1\ncalls c1\nwait 1\ncalls c2\nwait 0.5\ncalls -\nwait 1\ncalls c3\nwait 1\n");
    Load("c.tas");
    fs::path d = s_caseDir / "o" / "dumps";
    At(0);
    Poll();
    At(1);
    size_t m = LogCount();
    Poll();
    int w = FindLog("c1", m, 2);
    LogLine wl = LogAt(w);
    Check("no_counters_warning", w >= 0 && Contains(wl.text, "tools/build_game_dll.py") && Contains(wl.text, "--call-counts"),
          "expected a warning naming c1 and tools/build_game_dll.py --call-counts; " + Recent(m));
    Check("no_counters_no_file", !fs::exists(d / "c1.calls"), "c1.calls written although GameDll_CallCounts() is null");
    static std::vector<uint32_t> counts(PPC_CALL_COUNTS, 0);
    s_callCounts = counts.data();
    counts[0] = 5;
    counts[100] = 7;
    counts[PPC_CALL_COUNTS - 1] = 9;
    At(2);
    m = LogCount();
    Poll();
    fs::path c2 = d / "c2.calls";
    std::string data;
    ReadFile(c2, data);
    const size_t size = 8 + 4 * (size_t)PPC_CALL_COUNTS;
    double secs = -1;
    uint32_t v0 = 0, v100 = 0, vLast = 0;
    if (data.size() == size)
    {
        std::memcpy(&secs, data.data(), 8);
        std::memcpy(&v0, data.data() + 8, 4);
        std::memcpy(&v100, data.data() + 8 + 400, 4);
        std::memcpy(&vLast, data.data() + size - 4, 4);
    }
    Check("calls_file_size", data.size() == size, "c2.calls size " + std::to_string(data.size()) + " (expected " + std::to_string(size) + ")");
    Check("interval_from_boot", secs == 2.0,
          "c2.calls interval " + std::to_string(secs) + " (expected 2.0: the first interval starts at guest second 0, and the null-counter `calls c1` did not reset it)");
    Check("counters_written", v0 == 5 && v100 == 7 && vLast == 9,
          "c2.calls counters [0]=" + std::to_string(v0) + " [100]=" + std::to_string(v100) + " [last]=" + std::to_string(vLast) + " (expected 5, 7, 9)");
    uint64_t sum = 0;
    for (uint32_t c : counts) sum += c;
    Check("counters_reset", sum == 0, "the counters were not set to zero after `calls c2` (sum " + std::to_string(sum) + ")");
    int l2 = FindLog("c2", m, 1);
    Check("calls_logged", l2 >= 0 && Contains(LogAt(l2).text, "2.00"), "expected an info line with c2 and 2.00; " + Recent(m));
    counts[1] = 3;
    At(2.5);
    m = LogCount();
    Poll();
    Check("dash_no_file", !fs::exists(d / "-.calls"), "`calls -` wrote a file");
    Check("dash_no_log", LogCount() == m, "`calls -` logged: " + Recent(m));
    Check("dash_resets", counts[1] == 0, "`calls -` did not zero the counters");
    counts[2] = 4;
    At(3.5);
    m = LogCount();
    Poll();
    data.clear();
    ReadFile(d / "c3.calls", data);
    secs = -1;
    uint32_t v1 = 99, v2 = 0;
    if (data.size() == size)
    {
        std::memcpy(&secs, data.data(), 8);
        std::memcpy(&v1, data.data() + 8 + 4, 4);
        std::memcpy(&v2, data.data() + 8 + 8, 4);
    }
    Check("interval_from_dash", secs == 1.0, "c3.calls interval " + std::to_string(secs) + " (expected 1.0: `calls -` at 2.5 started it)");
    Check("counters_since_dash", v1 == 0 && v2 == 4, "c3.calls counters [1]=" + std::to_string(v1) + " [2]=" + std::to_string(v2) + " (expected 0, 4)");
    int l3 = FindLog("c3", m, 1);
    Check("calls_logged_2", l3 >= 0 && Contains(LogAt(l3).text, "1.00"), "expected an info line with c3 and 1.00; " + Recent(m));
    At(5);
    Poll();
}

// ---- B32-B36: telemetry
static std::vector<std::string> SplitLines(const std::string& s, std::string& eol)
{
    std::vector<std::string> v;
    eol.clear();
    size_t p = 0;
    while (p < s.size())
    {
        size_t n = s.find('\n', p);
        if (n == std::string::npos)
        {
            v.push_back(s.substr(p));
            break;
        }
        std::string line = s.substr(p, n - p);
        std::string e = "\n";
        if (!line.empty() && line.back() == '\r')
        {
            line.pop_back();
            e = "\r\n";
        }
        if (eol.empty()) eol = e;
        else if (eol != e) eol = "mixed";
        v.push_back(line);
        p = n + 1;
    }
    return v;
}
static void CaseTelemetry()
{
    SetAddr(GA::PlayerPtr, 0x80002000);
    SetAddr(GA::TimeScale, 0x80002100);
    W32(0x80002000, 0x80003000);
    W32(0x80003380, 42);
    WF(0x80002100, 0.5f);
    s_probes[0] = 0x80004000;
    W8(0x80004000, 200);
    W32(0x80001100, 0xFFFE0001u);
    W32(0x80001200, 1234567);
    WF(0x80001204, 0.1f);
    WriteFile(s_caseDir / "tele.csv", "OLDCONTENT\nOLDCONTENT\n");
    Script("tinc.tas", "watch incw s16 80001100\n");
    Script("t.tas", "watch ts f32 TimeScale\nwatch ptr u32 [PlayerPtr]+380\ninclude tinc.tas\nwatch bad u32 0\nwatch pr u8 p0\n"
                    "watch big u32 80001200\nwatch tenth f32 80001204\nwatch neg s8 80001100\nlog m1\nwait 1\nlog m3\nlog m,2\"x\n"
                    "wait 1\nlog keep\nlog\nwait 1\nquit 4\n");
    Tas_SetTelemetry("tele.csv");
    Load("t.tas");
    At(0);
    Tas_OnPresent(ShotCb);   // row 1 (creates the file)
    Poll();                  // log m1
    At(0.25);
    Tas_OnPresent(ShotCb);   // row 2: marker m1
    W32(0x80003380, 43);
    At(0.5);
    Tas_OnPresent(ShotCb);   // row 3: no marker, ptr 43
    At(1);
    Poll();                  // m3 then m,2"x
    s_probes[0] = 0;
    At(1.5);
    Tas_OnPresent(ShotCb);   // row 4: latest marker, escaped; probe 0 empty
    At(2);
    Poll();                  // keep, then an empty log
    At(2.25);
    Tas_OnPresent(ShotCb);   // row 5: the empty marker replaced keep
    Check("no_shots", s_shots.empty(), "telemetry alone called the screenshot callback");
    s_onTerminate = [](int) {
        std::string csv, eol;
        bool read = ReadFile(s_caseDir / "tele.csv", csv);
        auto lines = SplitLines(csv, eol);
        const std::vector<std::string> want = {
            "t,marker,ts,ptr,incw,bad,pr,big,tenth,neg",
            "0.0000,,0.5,42,-2,,200,1.23457e+06,0.1,-1",
            "0.2500,m1,0.5,42,-2,,200,1.23457e+06,0.1,-1",
            "0.5000,,0.5,43,-2,,200,1.23457e+06,0.1,-1",
            "1.5000,m 2 x,0.5,43,-2,,,1.23457e+06,0.1,-1",
            "2.2500,,0.5,43,-2,,,1.23457e+06,0.1,-1",
        };
        Check("file_flushed_at_quit", read && !lines.empty(), "tele.csv missing or empty at quit");
        Check("old_file_replaced", !Contains(csv, "OLDCONTENT"), "the existing tele.csv was not replaced");
        for (size_t i = 0; i < want.size(); i++)
        {
            std::string got = i < lines.size() ? lines[i] : "(missing)";
            Check(i == 0 ? "header" : "row" + std::to_string(i), got == want[i], "expected \"" + want[i] + "\", got \"" + got + "\"");
        }
        Check("row_count", lines.size() == want.size(), std::to_string(lines.size()) + " lines (expected header + 5 rows)");
#ifdef _WIN32
        const std::string nl = "\r\n";
#else
        const std::string nl = "\n";
#endif
        Check("line_endings", eol == nl, "rows must end with the text-mode newline");
    };
    At(3);
    Poll();   // quit 4
}
static void CaseTelemetryFlush()
{
    Tas_SetTelemetry("f.csv");
    Script("f.tas", "log x\nwait 100\n");
    Load("f.tas");
    At(0);
    Poll();
    for (int i = 0; i < 60; i++)
    {
        At(0.25 * i);
        Tas_OnPresent(ShotCb);
    }
    std::string csv, eol;
    ReadFile(s_caseDir / "f.csv", csv);
    auto lines = SplitLines(csv, eol);
    Check("flushed_after_60_rows", lines.size() == 61, std::to_string(lines.size()) + " lines in f.csv after 60 rows (expected header + 60: flush every 60th row)");
    Check("rows_t_column", lines.size() == 61 && lines[1] == "0.0000,x" && lines[60] == "14.7500,",
          "first/last rows \"" + (lines.size() > 1 ? lines[1] : "") + "\" / \"" + (lines.size() > 60 ? lines[60] : "") + "\"");
    s_onTerminate = [](int) {
        std::string c, e;
        ReadFile(s_caseDir / "f.csv", c);
        auto l = SplitLines(c, e);
        Check("end_marker_not_in_file", l.size() == 61, std::to_string(l.size()) + " lines at quit (expected 61: no row for the end-of-script marker)");
    };
    At(100);
    Poll();
}
static void CaseTelemetryNoScript()
{
    Tas_SetTelemetry("n.csv");
    Tas_OnPresent(ShotCb);
    Check("not_created", !fs::exists(s_caseDir / "n.csv"), "telemetry file created with no script loaded");
}
static void CaseTelemetryBadPath()
{
    Tas_SetTelemetry("nodir/x.csv");
    Script("t.tas", "wait 1\n");
    Load("t.tas");
    At(0);
    Poll();
    size_t m = LogCount();
    Tas_OnPresent(ShotCb);
    Tas_OnPresent(ShotCb);
    Check("silently_off", LogCount() == m && !fs::exists(s_caseDir / "nodir"),
          "a telemetry file that cannot be created: no message, nothing created; " + Recent(m));
    At(1);
    Poll();
}

// ---- B37, B38, 3.15: end of the run and exit codes
static void QuitCase(const std::string& script)
{
    Script("q.tas", script);
    Load("q.tas");
    At(0);
    Poll();
}
static void CaseEndOfScript()
{
    Script("e.tas", "# only declarations\nwatch w u8 80001000\nplayers 1\n");
    Load("e.tas");
    At(0);
    Poll(1);
    Check("index1_does_not_end", true, "");
    size_t m = LogCount();
    s_onTerminate = [m](int) {
        auto v = LogsFrom(m);
        bool marker = v.size() >= 2 && v[v.size() - 2].level == 1 && StartsWith(v[v.size() - 2].text, "TAS: ") &&
                      !StartsWith(v[v.size() - 2].text, "TAS: quit");
        Check("end_marker_logged", marker, "expected an end-of-script marker line (info, 'TAS: ...') before the quit line; " + Recent(m));
    };
    Poll(0);
}

// ---- 2.x / 4.1 / 4.3: load errors. 'P': parse error (file name, line 3, the line text);
// 'X': a number that cannot be converted (the main script's absolute path).
struct BadScript
{
    const char* name;
    const char* line;
    char kind;
};
static const BadScript kBad[] = {
    { "unknown_keyword", "foo 1", 'P' },
    { "upper_keyword", "WAIT 1", 'P' },
    { "mixed_case_keyword", "Log x", 'P' },
    { "wait_missing", "wait", 'P' },
    { "wait_word", "wait x", 'P' },
    { "hold_input_first", "hold A 1", 'P' },
    { "hold_missing", "hold", 'P' },
    { "tap_unknown_token", "tap Q", 'P' },
    { "tap_lower_token", "tap a", 'P' },
    { "tap_p1_prefix", "tap P1:A", 'P' },
    { "tap_leading_plus", "tap +A", 'P' },
    { "tap_double_plus", "tap A++B", 'P' },
    { "tap_signed_number", "tap A -1", 'P' },
    { "set_unknown_key", "set FOO=1", 'P' },
    { "mash_no_duration", "mash A", 'P' },
    { "mash_zero_duration", "mash A 0", 'P' },
    { "until_empty", "until", 'P' },
    { "until_short", "until u8 80000000", 'P' },
    { "until_msg", "until u8 80000000 == 1 msg x", 'P' },
    { "until_file_short", "until file", 'P' },
    { "until_no_condition", "until mash A timeout 5", 'P' },
    { "until_timeout_word", "until u8 80000000 == 1 timeout x", 'P' },
    { "check_empty", "check", 'P' },
    { "check_bad_type", "check u9 80000000 == 1", 'P' },
    { "check_bad_value", "check u8 80000000 == x", 'P' },
    { "check_bad_mash", "check u8 80000000 == 1 mash Q", 'P' },
    { "shot_empty", "shot", 'P' },
    { "shot_spaces", "shot   ", 'P' },
    { "dump_empty", "dump", 'P' },
    { "calls_empty", "calls", 'P' },
    { "option_short", "option ucf", 'P' },
    { "option_word", "option ucf yes", 'P' },
    { "option_upper", "option ucf ON", 'P' },
    { "option_empty", "option", 'P' },
    { "repeat_missing", "repeat", 'P' },
    { "repeat_word", "repeat x", 'P' },
    { "repeat_too_big", "repeat 99999999999", 'P' },
    { "players_3", "players 3", 'P' },
    { "players_0", "players 0", 'P' },
    { "players_missing", "players", 'P' },
    { "players_too_big", "players 99999999999", 'P' },
    { "watch_short", "watch a u8", 'P' },
    { "watch_bad_type", "watch a q8 80000000", 'P' },
    { "watch_empty", "watch", 'P' },
    { "number_lx_word", "set LX=abc", 'X' },
    { "number_lx_empty", "set LX=", 'X' },
    { "number_lx_range", "set LX=1e39", 'X' },
    { "number_key_and_value", "set FOO=x", 'X' },
    { "number_dot", "tap A .", 'X' },
    { "number_range", "tap A 1e999", 'X' },
    // addendum 3: a value too small to represent (the conversion reports a range error)
    { "number_tiny", "tap A 1e-999", 'X' },
    { "number_lx_tiny", "hold 1 LX=1e-50", 'X' },
    // addendum 4: every part of a word is read before an unknown key is reported
    { "number_after_unknown_key", "hold 1 FOO+LX=abc", 'X' },
    { "unknown_key_good_value", "hold 1 FOO+LX=0.5", 'P' },
};
static std::string TrimRight(std::string s)
{
    while (!s.empty() && std::isspace((unsigned char)s.back())) s.pop_back();
    return s;
}
static void ExpectLoadError(const std::string& content, char kind, int lineNo, const std::string& lineText, const std::string& label)
{
    Script("bad.tas", content);
    fs::path abs = fs::absolute("bad.tas");
    fs::path folder = s_caseDir;
    s_onFatal = [=](const std::string& t) {
        if (kind == 'P')
        {
            std::string rest = Without(Without(t, "bad.tas"), TrimRight(lineText));
            bool ok = StartsWith(t, "TAS: ") && Contains(t, "bad.tas") && HasNumber(rest, std::to_string(lineNo)) &&
                      Contains(t, TrimRight(lineText)) && !MentionsPath(t, folder);
            Check("parse_error_message", ok,
                  "expected a 'TAS: ' parse error with the file name bad.tas only (no folder), line " + std::to_string(lineNo) +
                      " and the text `" + TrimRight(lineText) + "`, got \"" + t + "\"");
        }
        else
        {
            bool ok = StartsWith(t, "TAS: ") && MentionsPath(t, abs);
            Check("number_error_message", ok,
                  "expected a 'TAS: ' load error with the absolute main script path " + abs.string() + ", got \"" + t + "\"");
        }
    };
    Load("bad.tas");
    Check("load_must_stop", false, "Tas_Load returned for " + label);
}
static void CaseBad(const BadScript& b)
{
    AddOption("ucf");
    ExpectLoadError(std::string("# parse check\n\n") + b.line + "\nwait 1\n", b.kind, 3, b.line, std::string("`") + b.line + "`");
}
static void CaseBom()
{
    ExpectLoadError("\xEF\xBB\xBFwait 1\nwait 1\n", 'P', 1, "wait 1", "a UTF-8 byte-order mark on line 1");
}
static void CaseBadWithComment()
{
    s_onFatal = [](const std::string& t) {
        Check("comment_removed_in_message", StartsWith(t, "TAS: ") && Contains(t, "bogus") && !Contains(t, "remark") && HasNumber(Without(t, "bad.tas"), "2"),
              "expected the parse error for line 2 to show `bogus` without its comment, got \"" + t + "\"");
    };
    Script("bad.tas", "wait 1\nbogus # remark\n");
    Load("bad.tas");
    Check("load_must_stop", false, "Tas_Load returned for an unknown keyword");
}
static void CaseNumberInInclude()
{
    Script("main.tas", "wait 1\ninclude xinc.tas\n");
    Script("xinc.tas", "set LX=abc\n");
    fs::path abs = fs::absolute("main.tas");
    s_onFatal = [abs](const std::string& t) {
        Check("main_path_shown", StartsWith(t, "TAS: ") && MentionsPath(t, abs),
              "a bad number in an included file: expected the main script's absolute path " + abs.string() + ", got \"" + t + "\"");
    };
    Load("main.tas");
    Check("load_must_stop", false, "Tas_Load returned for `set LX=abc`");
}

// ---- B39: a script path that exists but is a folder is a load error, reported like a missing
// script (the path as given), before any attempt to read it as a file
static void CaseLoadFolder()
{
    fs::create_directories(s_caseDir / "dirscript");
    WriteFile(s_caseDir / "dirscript" / "inner.tas", "log inside\n");
    fs::path folder = s_caseDir;
    s_onFatal = [folder](const std::string& t) {
        Check("fatal_message", StartsWith(t, "TAS: ") && Contains(t, "dirscript") && !MentionsPath(t, folder),
              "expected a 'TAS: ' load error showing the path as given (dirscript, without the case folder), got \"" + t + "\"");
    };
    Load("dirscript");
    Check("load_must_stop", false, "Tas_Load returned for a path that is a folder");
}

// ---- B24a (addendum 2): a plain file named `shots` in the out folder
static void CaseShotsBlocked()
{
    Tas_SetOutDir("o");
    fs::path blocker = s_caseDir / "o" / "shots";
    WriteFile(blocker, "not a folder");
    Script("s.tas", "shot one\nlog after shot\nwait 1\nshot two\nwait 1\n");
    Load("s.tas");
    At(0);
    Poll();
    CheckLogged("later_command_runs", "TAS: after shot", true, 0, "`log` after a `shot`, before the frame");
    size_t m = LogCount();
    Tas_OnPresent(ShotCb);
    Check("no_picture", s_shots.empty(),
          "the screenshot callback was called although `shots` is a plain file: \"" + (s_shots.empty() ? std::string() : s_shots[0]) + "\"");
    int w = FindLog("shots", m, 2);
    Check("warning_line", w >= 0 && StartsWith(LogAt(w).text, "TAS: "),
          "expected a warning-level 'TAS: ' line naming the shots folder; " + Recent(m));
    Check("blocker_kept", fs::is_regular_file(blocker), "the plain file `shots` was changed");
    // the next shot tries again: with the file out of the way the folder is made and used
    std::error_code ec;
    fs::rename(blocker, s_caseDir / "o" / "moved-away", ec);
    At(1);
    Poll();
    Tas_OnPresent(ShotCb);
    CheckShotPath("next_shot_retries", 0, s_caseDir / "o" / "shots", "two.bmp", "second `shot` after the blocker was moved away");
    At(2);
    Poll();
}

// ---- B24a (addendum 2): a plain file named `dumps` in the out folder, for `dump` and `calls`
static void CaseDumpsBlocked()
{
    Tas_SetOutDir("o");
    fs::path blocker = s_caseDir / "o" / "dumps";
    WriteFile(blocker, "not a folder");
    static std::vector<uint32_t> counts(PPC_CALL_COUNTS, 0);
    s_callCounts = counts.data();
    counts[0] = 5;
    Script("d.tas", "dump dd1\nlog after dump\ncalls cc1\nlog after calls\nwait 1\n");
    Load("d.tas");
    At(0);
    size_t m = LogCount();
    Poll();
    CheckLogged("after_dump_runs", "TAS: after dump", true, m, "`log` after a blocked `dump`");
    CheckLogged("after_calls_runs", "TAS: after calls", true, m, "`log` after a blocked `calls`");
    int dumpSaid = FindLog("dd1", m, 1), callsSaid = FindLog("cc1", m, 1);
    Check("no_dump_line", dumpSaid < 0, "the dump-written line was logged for a skipped dump: \"" + LogAt(dumpSaid).text + "\"");
    Check("no_calls_line", callsSaid < 0, "the calls-written line was logged for a skipped calls file: \"" + LogAt(callsSaid).text + "\"");
    int warnings = 0;
    for (auto& l : LogsFrom(m))
        if (l.level == 2 && StartsWith(l.text, "TAS: ") && Contains(l.text, "dumps")) warnings++;
    Check("warning_lines", warnings == 2,
          "expected two warning-level 'TAS: ' lines naming the dumps folder (one for `dump`, one for `calls`), got " +
              std::to_string(warnings) + "; " + Recent(m));
    Check("blocker_kept", fs::is_regular_file(blocker) && FileSize(blocker) == 12, "the plain file `dumps` was changed");
    // A written file would land in o/dumps/ (only possible if the blocker was swapped for a folder)
    // or somewhere else under o/; either way the blocker must be the only file in the out folder.
    std::error_code ec;
    std::string stray;
    for (fs::recursive_directory_iterator it(s_caseDir / "o", ec), end; !ec && it != end; it.increment(ec))
        if (it->path() != blocker) stray += " " + it->path().lexically_relative(s_caseDir).generic_string();
    Check("no_files", stray.empty(), "the out folder holds more than the blocker:" + stray);
    At(1);
    Poll();
}

// ---- follow-up 88: `calls` into a file that cannot be opened logs a warning, not "saved as"
static void CaseCallsUnopenable()
{
    Tas_SetOutDir("o");
    fs::path d = s_caseDir / "o" / "dumps";
    fs::create_directories(d / "k1.calls");   // a folder in the way: the file cannot be opened
    static std::vector<uint32_t> counts(PPC_CALL_COUNTS, 0);
    s_callCounts = counts.data();
    Script("k.tas", "calls k1\nwait 1\n");
    Load("k.tas");
    At(0);
    size_t m = LogCount();
    Poll();
    int saidSaved = -1;
    for (size_t i = m; i < LogCount(); i++)
        if (Contains(LogAt((int)i).text, "saved as k1")) saidSaved = (int)i;
    Check("no_saved_line", saidSaved < 0, "\"saved as k1\" was logged although k1.calls could not be opened; " + Recent(m));
    Check("warned", FindLog("k1", m, 2) >= 0, "expected a warning naming k1; " + Recent(m));
    Check("blocker_kept", fs::is_directory(d / "k1.calls"), "the folder in the way was changed");
    At(1);
    Poll();
}

// ---- follow-up 125: a screenshot into an out folder whose name has characters outside the ANSI
// code page reaches the picture writer as a path (it used to be skipped with a warning on Windows)
static std::vector<fs::path> s_shotPaths;
static void ShotPathCb(const fs::path& path) { s_shotPaths.push_back(path); }
static void CaseShotsWideFolder()
{
    const fs::path home = fs::current_path();
    const fs::path odd = home / fs::path(std::u16string(u"\u6F22\u5B57_\u03A9\u2603"));
    fs::create_directories(odd);
    fs::current_path(odd);
    Tas_SetOutDir("out");   // (the out folder is made absolute here, inside the odd folder)
    fs::current_path(home);
    Script("w.tas", "shot wide\nwait 1\n");
    Load("w.tas");
    At(0);
    size_t m = LogCount();
    Poll();
    Tas_OnPresent(ShotPathCb);
    Check("callback_called", s_shotPaths.size() == 1, "the picture writer was called " + std::to_string(s_shotPaths.size()) + " times (expected 1); " + Recent(m));
    if (s_shotPaths.size() == 1)
    {
        Check("path_kept_wide", s_shotPaths[0].parent_path().parent_path().parent_path().filename() == odd.filename() &&
                                    s_shotPaths[0].filename() == "wide.bmp",
              "the path handed over lost the folder name or the file name (expected <odd folder>/out/shots/wide.bmp)");
    }
    Check("no_skip_warning", FindLog("skipped", m, 2) < 0, "a skip warning was logged; " + Recent(m));
    At(1);
    Poll();
}

// ---- 4.1: `check` with a bare `msg` (last word) and with `msg` followed only by spaces
static void CaseCheckBareMsg()
{
    W8(0x80001000, 0);
    Script("c.tas", "check u8 80001000 == 0 msg\ncheck u8 80001000 == 0 msg   \ncheck u8 80001000 == 1 msg\nwait 1\n");
    Load("c.tas");
    At(0);
    size_t m = LogCount();
    Poll();
    auto v = LogsFrom(m);
    std::string l1 = v.size() > 0 ? v[0].text : "", l2 = v.size() > 1 ? v[1].text : "", l3 = v.size() > 2 ? v[2].text : "";
    Check("three_lines", v.size() == 3, "expected exactly the three check lines in the first poll; " + Recent(m));
    Check("bare_pass", v.size() > 0 && v[0].level == 1 && StartsWith(l1, "TAS: ") && Contains(l1, "PASS") && !l1.empty() &&
                           l1.back() != ':' && l1.back() != ' ' && HasNumber(l1, "1"),
          "`msg` as the last word: expected the bare PASS line for line 1 (no ':' added), got \"" + l1 + "\"");
    Check("spaces_pass", v.size() > 1 && v[1].level == 1 && StartsWith(l2, "TAS: ") && Contains(l2, "PASS") && l2.size() >= 4 &&
                             l2.compare(l2.size() - 4, 4, ":   ") == 0,
          "`msg` followed by three spaces: expected a PASS line ending with ':' and those three spaces, got \"" + l2 + "\"");
    Check("bare_fail", v.size() > 2 && v[2].level == 1 && StartsWith(l3, "TAS: FAIL") && !l3.empty() && l3.back() != ':' &&
                           l3.back() != ' ' && HasNumber(l3, "3"),
          "`msg` as the last word on a failing check: expected the bare 'TAS: FAIL' line for line 3, got \"" + l3 + "\"");
    At(1);
    Poll();
}

// ---- B38 + B4 (addendum 3): the 10,000th step of a poll moves past the last command
static void CaseEndAtStepLimit()
{
    std::string s;
    for (int i = 0; i < 9999; i++) s += "log x\n";
    s += "log last\n";
    Script("steps.tas", s);
    Load("steps.tas");
    At(0);
    bool returned = false;
    s_onTerminate = [&returned](int) {
        Check("ended_in_that_poll", !returned, "the script ended in a later poll, not in the poll that ran its 10,000th (last) step");
        CheckLogged("last_ran", "TAS: last", true, 0, "the last command");
    };
    Poll();
    returned = true;
    Poll();
}

// ---- 2.6: a pointer needs 4 readable bytes; a probe holding 0 fails even with an offset
static void CaseCondEdges()
{
    W32(0x80004000, 11);
    W32(0x817FFFFC, 0x80004000);
    W32(0x93FFFFFC, 0x80004000);
    s_probes[3] = 0;
    RunCheckTable({ { "u32 [817FFFFC] == 11", true },
                    { "u8 [817FFFFD] != 1", false },
                    { "u8 [817FFFFE] != 1", false },
                    { "u8 [817FFFFF] != 1", false },
                    { "u32 [93FFFFFC] == 11", true },
                    { "u8 [93FFFFFD] != 1", false },
                    { "u8 [93FFFFFF] != 1", false },
                    { "u32 p3+80004000 != 1", false },
                    { "u32 80004000+p3 != 1", false },
                    { "u32 p3-0 != 1", false } },
                  "");
}

// ============================================================ registry
static void RegisterCases()
{
    Add("iface_before_load", End::Return, 0, CaseIfaceBeforeLoad);
    Add("load_message", End::Terminate, 0, CaseLoadMessage);
    Add("include_paths", End::Terminate, 0, CaseIncludePaths);
    Add("include_depth_ok", End::Terminate, 0, CaseIncludeDepthOk);
    Add("include_depth_over", End::Fatal, 1, CaseIncludeDepthOver);
    Add("include_missing", End::Fatal, 1, CaseIncludeMissing);
    Add("include_numbering", End::Fatal, 1, CaseIncludeNumbering);
    Add("load_missing", End::Fatal, 1, CaseLoadMissing);
    Add("load_empty", End::Fatal, 1, CaseLoadEmpty);
    Add("load_twice", End::Terminate, 0, CaseLoadTwice);
    Add("comments_crlf", End::Terminate, 0, CaseCommentsCrlf);
    Add("extra_words", End::Terminate, 6, CaseExtraWords);
    Add("time_wait", End::Terminate, 0, CaseTimeWait);
    Add("time_steps", End::Terminate, 0, CaseTimeSteps);
    Add("hold", End::Return, 0, CaseHold);
    Add("tap", End::Return, 0, CaseTap);
    Add("mash", End::Return, 0, CaseMash);
    Add("until_ok", End::Terminate, 0, CaseUntilOk);
    Add("until_timeout", End::Terminate, 3, CaseUntilTimeout);
    Add("until_edges", End::Terminate, 0, CaseUntilEdges);
    Add("until_zero", End::Terminate, 3, CaseUntilZero);
    Add("until_default", End::Terminate, 3, CaseUntilDefault);
    Add("until_bad_op", End::Terminate, 3, CaseUntilBadOp);
    Add("check_basic", End::Terminate, 0, CaseCheckBasic);
    Add("cond_types", End::Terminate, 0, CaseCondTypes);
    Add("cond_readable", End::Terminate, 0, CaseCondReadable);
    Add("cond_expr", End::Terminate, 0, CaseCondExpr);
    Add("input_tokens", End::Terminate, 0, CaseInputTokens);
    Add("input_layers", End::Terminate, 0, CaseInputLayers);
    Add("players", End::Terminate, 0, CasePlayers);
    Add("players_last", End::Return, 0, CasePlayersLast);
    Add("players_none", End::Return, 0, CasePlayersNone);
    Add("loops", End::Terminate, 0, CaseLoops);
    Add("files", End::Terminate, 0, CaseFiles);
    Add("files_threads", End::Terminate, 0, CaseFilesThreads);
    Add("options", End::Terminate, 0, CaseOptions);
    Add("shots", End::Terminate, 0, CaseShots);
    Add("shots_default", End::Terminate, 0, CaseShotsDefault);
    Add("shots_later", End::Terminate, 0, CaseShotsLater);
    Add("shots_outside", End::Terminate, 3, CaseShotsOutside);
    Add("shots_quit", End::Terminate, 5, CaseShotsQuit);
    Add("dumps", End::Terminate, 0, CaseDumps);
    Add("calls", End::Terminate, 0, CaseCalls);
    Add("telemetry", End::Terminate, 4, CaseTelemetry);
    Add("telemetry_flush", End::Terminate, 0, CaseTelemetryFlush);
    Add("telemetry_no_script", End::Return, 0, CaseTelemetryNoScript);
    Add("telemetry_bad_path", End::Terminate, 0, CaseTelemetryBadPath);
    Add("quit_7", End::Terminate, 7, [] { QuitCase("quit 7\n"); });
    Add("quit_bare", End::Terminate, 0, [] { QuitCase("quit\n"); });
    Add("quit_0", End::Terminate, 0, [] { QuitCase("quit 0\nlog never\n"); });
    Add("quit_prefix", End::Terminate, 7, [] { QuitCase("quit 7x\n"); });
    Add("quit_word", End::Terminate, 0, [] { QuitCase("quit abc\n"); });
    Add("quit_after_wait", End::Terminate, 2, [] {
        Script("q.tas", "wait 1\nquit 2\nlog never\n");
        Load("q.tas");
        At(0);
        Poll();
        At(1);
        Poll();
    });
    Add("end_of_script", End::Terminate, 0, CaseEndOfScript);
    for (const BadScript& b : kBad)
    {
        const BadScript* p = &b;
        Add(std::string("bad_") + b.name, End::Fatal, 1, [p] { CaseBad(*p); });
    }
    Add("bad_bom", End::Fatal, 1, CaseBom);
    Add("bad_with_comment", End::Fatal, 1, CaseBadWithComment);
    Add("bad_number_in_include", End::Fatal, 1, CaseNumberInInclude);
    // follow-up batch 1 (Dec 17)
    Add("load_folder", End::Fatal, 1, CaseLoadFolder);
    Add("shots_blocked", End::Terminate, 0, CaseShotsBlocked);
    Add("dumps_blocked", End::Terminate, 0, CaseDumpsBlocked);
    Add("calls_unopenable", End::Terminate, 0, CaseCallsUnopenable);
    Add("shots_wide_folder", End::Terminate, 0, CaseShotsWideFolder);
    Add("check_bare_msg", End::Terminate, 0, CaseCheckBareMsg);
    Add("end_at_step_limit", End::Terminate, 0, CaseEndAtStepLimit);
    Add("cond_edges", End::Terminate, 0, CaseCondEdges);
}

// ============================================================ child and parent
static void InitStandIn()
{
    TB_FREQ = kFreq;
    g_tbBootValue = kBoot;
    s_tb = kBoot;
    g_tasProbe = s_probes;   // (ppc_context.h: the probe array as the program sees it, through g_ppcGuest)
}

static int ChildMain(const std::string& name, const fs::path& work, const fs::path& result)
{
    s_out = std::fopen(result.string().c_str(), "w");
    if (!s_out)
    {
        std::fprintf(stderr, "cannot write %s\n", result.string().c_str());
        return 2;
    }
    const Case* c = nullptr;
    for (auto& k : s_cases)
        if (k.name == name) c = &k;
    s_case = name;
    if (!c)
    {
        Emit("END NOCASE");
        return 2;
    }
    fs::path dir = work / name;
    fs::create_directories(dir);
    fs::current_path(dir);
    s_caseDir = fs::current_path();
    if (!MapGuest())
    {
        Emit("END NOMEMORY");
        return 2;
    }
    InitStandIn();
    try
    {
        c->fn();
    }
    catch (const std::exception& e)
    {
        Emit(std::string("END EXCEPTION ") + OneLine(e.what()));
        std::fflush(nullptr);
        std::_Exit(2);
    }
    catch (...)
    {
        Emit("END EXCEPTION (unknown)");
        std::fflush(nullptr);
        std::_Exit(2);
    }
    FinishChecks();
    Emit("END RETURN");
    std::fflush(nullptr);
    std::_Exit(0);
}

static std::string SelfExe(const char* argv0)
{
#ifdef _WIN32
    wchar_t buf[4096];
    DWORD n = GetModuleFileNameW(nullptr, buf, 4096);
    if (n == 0 || n >= 4096) return argv0;
    return fs::path(std::wstring(buf, n)).string();
#else
    const fs::path p = Platform_SelfPath();
    return p.empty() ? std::string(argv0) : p.string();
#endif
}
static std::string Quote(const std::string& s)
{
#ifdef _WIN32
    return "\"" + s + "\"";
#else
    std::string r = "'";
    for (char ch : s)
        r += ch == '\'' ? std::string("'\\''") : std::string(1, ch);
    return r + "'";
#endif
}
static int RunChild(const std::string& exe, const std::string& name, const fs::path& work, const fs::path& result)
{
    std::string cmd = Quote(exe) + " --child " + name + " --work " + Quote(work.string()) + " --result " + Quote(result.string());
    if (s_verbose) cmd += " --verbose";
#ifdef _WIN32
    cmd = "\"" + cmd + "\"";   // (cmd.exe /c strips one outer pair of quotes)
#endif
    std::fflush(nullptr);
    return std::system(cmd.c_str());
}

static std::string EndWanted(const Case& c)
{
    switch (c.end)
    {
    case End::Return: return "END RETURN";
    case End::Terminate: return "END TERMINATE " + std::to_string(c.code);
    default: return "END FATAL";
    }
}
static std::string EndMeaning(const Case& c)
{
    switch (c.end)
    {
    case End::Return: return "the case to return with the script still running";
    case End::Terminate: return "Platform_Terminate(" + std::to_string(c.code) + ")";
    default: return "a load error through the fatal path (exit code 1)";
    }
}

static int ParentMain(const char* argv0, const fs::path& workRoot, const std::string& only)
{
    std::string exe = SelfExe(argv0);
    fs::create_directories(workRoot);
    fs::path run;
    for (int n = 1;; n++)
    {
        run = fs::absolute(workRoot / ("run-" + std::to_string(n)));
        if (!fs::exists(run)) break;
    }
    fs::create_directories(run);
    std::printf("recomparch_tas_test: %zu cases, work folder %s\n", s_cases.size(), run.string().c_str());
    int pass = 0, fail = 0;
    for (auto& c : s_cases)
    {
        if (!only.empty() && !StartsWith(c.name, only)) continue;
        fs::path result = run / (c.name + ".result.txt");
        int status = RunChild(exe, c.name, run, result);
        std::ifstream f(result);
        std::string line, end;
        while (std::getline(f, line))
        {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (StartsWith(line, "PASS "))
            {
                pass++;
                std::printf("%s\n", line.c_str());
            }
            else if (StartsWith(line, "FAIL "))
            {
                fail++;
                std::printf("%s\n", line.c_str());
            }
            else if (StartsWith(line, "END ")) end = line;
        }
        std::string want = EndWanted(c);
        if (end == want)
        {
            pass++;
            std::printf("PASS %s.end\n", c.name.c_str());
        }
        else
        {
            fail++;
            std::printf("FAIL %s.end: expected %s, the child ended with \"%s\" (system() status %d)\n", c.name.c_str(),
                        EndMeaning(c).c_str(), end.empty() ? "no END line: crashed or exited elsewhere" : end.c_str(), status);
        }
        std::fflush(stdout);
    }
    std::printf("SUMMARY: %d passed, %d failed\n", pass, fail);
    return fail ? 1 : 0;
}

// ---- --selfcheck: the stand-in and helpers on their own (no runtime function is called)
static int SelfCheck()
{
    s_case = "selfcheck";
    Check("map_guest", MapGuest(), "could not reserve the guest address range");
    InitStandIn();
    W32(0x80001000, 0x11223344);
    Check("read32_mem1", Read32(0x80001000) == 0x11223344 && Read32(0xC0001000) == 0x11223344, "MEM1 views");
    W16(0x93FFFFFE, 0xBEEF);
    Check("read16_mem2_end", Read16(0x93FFFFFE) == 0xBEEF && Read16(0xD3FFFFFE) == 0xBEEF, "MEM2 views");
    Check("read8", Read8(0x80001003) == 0x44, "byte order");
    WF(0x80002000, 1.5f);
    Check("float", Read32(0x80002000) == 0x3FC00000u, "float store");
    At(2.5);
    Check("clock", (double)(Timebase_Now() - g_tbBootValue) / (double)TB_FREQ == 2.5, "guest seconds");
    Check("probe_macro", g_tasProbe == s_probes, "g_tasProbe does not reach the stand-in's probes");
    SetAddr(GA::PlayerPtr, 0x80002000);
    Check("addr_table", g_gameAddrs[(uint32_t)GA::PlayerPtr] == 0x80002000 && (uint32_t)GA::Count == 5, "address table");
    Check("has_number", HasNumber("line 3:", "3") && !HasNumber("x13", "3") && !HasNumber("3.5", "3") && HasNumber("a 60 b", "60") &&
                            !HasNumber("2.00", "2"),
          "HasNumber");
    std::string eol;
    auto l = SplitLines("a\r\nb\r\n", eol);
    Check("split_lines", l.size() == 2 && l[1] == "b" && eol == "\r\n", "SplitLines");
    Log_Write(1, "TAS: x");
    Check("log_capture", FindExactLog("TAS: x") == 0, "log capture");
    Check("cases_unique", [] {
        for (size_t i = 0; i < s_cases.size(); i++)
            for (size_t j = i + 1; j < s_cases.size(); j++)
                if (s_cases[i].name == s_cases[j].name) return false;
        return true;
    }(), "duplicate case names");
    bool clean = true;
    for (auto& c : s_cases)
        for (const char* w : { "fail", "fatal", "ospanic" })
            if (Contains(c.name, w)) clean = false;
    Check("case_names_clean", clean, "a case name contains a word the message checks look for");
    std::printf("SELFCHECK: %d passed, %d failed\n", s_passes, s_fails);
    return s_fails ? 1 : 0;
}

int main(int argc, char** argv)
{
    RegisterCases();
    std::string child, only;
    fs::path work = "tas_test_work", result;
    bool list = false, self = false;
    for (int i = 1; i < argc; i++)
    {
        std::string a = argv[i];
        auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : ""; };
        if (a == "--child") child = next();
        else if (a == "--work") work = next();
        else if (a == "--result") result = next();
        else if (a == "--case") only = next();
        else if (a == "--list") list = true;
        else if (a == "--verbose") s_verbose = true;
        else if (a == "--selfcheck") self = true;
        else if (a == "--help" || a == "-h")
        {
            std::printf("usage: recomparch_tas_test [--work DIR] [--case NAME] [--list] [--verbose] [--selfcheck]\n");
            return 0;
        }
    }
    if (self) return SelfCheck();
    if (list)
    {
        for (auto& c : s_cases) std::printf("%s\n", c.name.c_str());
        return 0;
    }
    if (!child.empty()) return ChildMain(child, fs::absolute(work), fs::absolute(result));
    return ParentMain(argv[0], work, only);
}
