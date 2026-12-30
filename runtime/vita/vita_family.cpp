// SPDX-License-Identifier: GPL-3.0-or-later
// The PlayStation Vita as a console family (../family/family.h): a library beside the program. The console's system is ours
// (kernel/), its graphics are drawn by the PC's card (gpu/), and the game's code comes from the game's own library (vita_library.h),
// which tools/build_vita_game.py made from the player's file. There is no interpreter: without that library nothing can run, and a
// place in the program that wasn't compiled ends it. Such a place is written down (missed_code.txt), so the next build has it.
//
// Time. The console's clock counts what the program did (kernel/vita_kernel.h). At each beat of its screen the program waits here until
// the PC's clock is there too; the picture, the sound up to now and the buttons change hands at that moment. A PC that can't follow makes
// the game slower, never different.
//
// The end. "Stop" doesn't cut a save in two: the program goes on, unseen and as fast as it can, until it has written nothing for a while,
// for three seconds at most (Pace). Each file by itself is always whole (kernel/vita_files.cpp).
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <deque>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <process.h>
#else
#include <dlfcn.h>
#include <pthread.h>
#endif

#include "family/family.h"
#include "vita/gpu/vita_card.h"
#include "vita/kernel/vita_gxm.h"
#include "vita/kernel/vita_kernel.h"
#include "vita/kernel/vita_system.h"
#include "vita/vita_library.h"

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
using vita::VitaKernel;
using System = VitaKernel::System;

namespace
{
constexpr uint64_t kHz = VitaKernel::kCyclesPerUs * 1000000;
constexpr uint32_t kSoundRate = 48000;
constexpr auto kQuiet = 300 * 1000 * VitaKernel::kCyclesPerUs;      // no file touched for so long: nobody is saving

fs::path Utf8(const char* text) { return fs::path(reinterpret_cast<const char8_t*>(text)); }
std::string Text(const fs::path& p)
{
    const std::u8string t = p.u8string();
    return std::string(t.begin(), t.end());
}

// Waits until a moment, to a fraction of a millisecond (Windows' usual sleep ends only every 15)
class Alarm
{
public:
#ifdef _WIN32
    Alarm() : m_timer(CreateWaitableTimerExW(nullptr, nullptr, 0x00000002 /* high resolution */, TIMER_ALL_ACCESS)) {}
    ~Alarm() { if (m_timer) CloseHandle(m_timer); }
    void Until(Clock::time_point when)
    {
        const auto left = std::chrono::duration_cast<std::chrono::nanoseconds>(when - Clock::now()).count();
        LARGE_INTEGER due;
        due.QuadPart = -left / 100;
        if (left <= 0) return;
        if (m_timer && SetWaitableTimer(m_timer, &due, 0, nullptr, nullptr, FALSE)) WaitForSingleObject(m_timer, 1000);
        else std::this_thread::sleep_until(when);
    }

private:
    HANDLE m_timer;
#else
    void Until(Clock::time_point when) { std::this_thread::sleep_until(when); }
#endif
};

// The sound of all ports, on one line of time: the console's clock says when each block is heard
class Mixer
{
public:
    void Add(const System::Sound& s, const int16_t* samples)
    {
        const double begin = (double)s.begins * kSoundRate / (double)kHz, step = (double)s.rate / kSoundRate;
        const uint64_t first = (uint64_t)std::max(std::ceil(begin - 1e-6), (double)m_begin), last = (uint64_t)std::ceil(begin + s.frames / step - 1e-6);
        if (last <= first || last - m_begin > 10 * kSoundRate) return;
        if (m_mix.size() < 2 * (last - m_begin)) m_mix.resize(2 * (last - m_begin));
        for (uint64_t n = first; n < last; n++)
        {
            const double at = std::max(((double)n - begin) * step, 0.0);
            const uint32_t a = std::min((uint32_t)at, s.frames - 1), b = std::min(a + 1, s.frames - 1);
            const float part = (float)(at - a);
            for (int c = 0; c < 2; c++)
            {
                const int k = s.channels == 2 ? c : 0;
                const float v = (float)samples[a * (uint32_t)s.channels + k] * (1 - part) + (float)samples[b * (uint32_t)s.channels + k] * part;
                m_mix[2 * (n - m_begin) + c] += v * (float)s.volume[c] / 32768.0f;
            }
        }
    }
    // Everything heard up to this moment of the console's clock, silence too
    void Push(const RaHost* host, uint64_t clock)
    {
        const uint64_t end = clock / 1000 * kSoundRate / (kHz / 1000);
        if (end <= m_begin) return;
        const size_t frames = (size_t)std::min<uint64_t>(end - m_begin, kSoundRate);
        m_out.assign(2 * frames, 0);
        const size_t there = std::min(m_mix.size(), m_out.size());
        for (size_t i = 0; i < there; i++) m_out[i] = (int16_t)std::lround(std::clamp(m_mix[i], -32768.0f, 32767.0f));
        m_mix.erase(m_mix.begin(), m_mix.begin() + (ptrdiff_t)std::min<uint64_t>(m_mix.size(), 2 * (end - m_begin)));
        m_begin = end;
        if (!host) return;
        RaAudioBlock block{};
        block.struct_size = sizeof block;
        block.format = RA_SAMPLES_S16;
        block.samples = m_out.data();
        block.frames = (uint32_t)frames;
        block.channels = 2;
        block.rate = kSoundRate;
        host->audio_push(host, &block);
    }

private:
    std::deque<float> m_mix;            // from m_begin on, left and right
    uint64_t m_begin = 0;
    std::vector<int16_t> m_out;
};
}   // namespace

struct RaGame
{
    const RaHost* host = nullptr;
    const VitaLibrary* library = nullptr;
    fs::path files, saves, missed;
    std::unique_ptr<VitaKernel> kernel;
    std::unique_ptr<vita::VitaCard> card;
    std::atomic<bool> paused{false}, running{false}, stopping{false}, over{false};
    std::atomic<uint32_t> percent{0};       // of the console's speed, over the last second
    std::mutex lock;
    std::condition_variable changed;

    // the console's thread's
    Alarm alarm;
    Mixer mixer;
    System::Pad pad;
    std::vector<System::Touch> touch[2];
    std::vector<uint32_t> picture;
    std::string line;                       // of the program's text, until it ends
    Clock::time_point origin, askedToStop, measured;        // origin: when the console's clock stood at 0
    uint64_t measuredAt = 0;
    bool begun = false, quiet = true;       // quiet: at the end nobody was writing a file
    bool lackTold = false;
};

namespace
{
int Stop(RaGame* game);
RaGame* s_game = nullptr;                   // one per process

void Say(RaLogLevel level, const std::string& text) { s_game->host->log(s_game->host, level, "vita", text.c_str()); }
void Tell(const char* title, const std::string& text)
{
    Say(RA_LOG_WARN, std::string(title) + ": " + text);
    s_game->host->notice(s_game->host, RA_NOTICE_WARNING, title, text.c_str());
}

// Once in a run; what it is, the log says
void Lacking(RaGame& g)
{
    if (!std::exchange(g.lackTold, true)) Tell("Not everything is there", "This game uses something RecompArch doesn't have for the Vita yet, so parts may be missing.");
}

// ------------------------------------------------------------------ the player's controls
void ReadControls(RaGame& g)
{
    const RaHost* const host = g.host;
    RaPad p{};
    p.struct_size = sizeof p;
    if (host->pad(host, 0, &p) != RA_OK || !p.connected) p = {};
    // by where they lie, not by their letters: the Vita's cross is the lowest one
    static constexpr struct { uint16_t host; uint32_t vita; } kButtons[] = {
        {0x0020, 0x1}, {0x0010, 0x8}, {0x0001, 0x10}, {0x0008, 0x20}, {0x0002, 0x40}, {0x0004, 0x80},
        {0x0100, 0x100}, {0x0200, 0x200}, {0x8000, 0x1000}, {0x2000, 0x2000}, {0x1000, 0x4000}, {0x4000, 0x8000}};
    System::Pad now;
    for (const auto& b : kButtons)
        if (p.buttons & b.host) now.buttons |= b.vita;
    const auto stick = [](int v) { return (uint8_t)std::clamp((v + 32768) * 255 / 65535, 0, 255); };
    now.lx = stick(p.lx), now.ly = stick(-p.ly), now.rx = stick(p.rx), now.ry = stick(-p.ry);
    for (uint8_t* v : {&now.lx, &now.ly, &now.rx, &now.ry})
        if (*v == 127) *v = 128;            // (at rest)
    // The screen: a finger or a mouse. Where the host has none, the right stick says where and pressing it touches
    std::vector<System::Touch> front;
    RaPointer pointer{};
    pointer.struct_size = sizeof pointer;
    const auto at = [](float x, float y) { return System::Touch{1, 128, (int16_t)std::clamp((x + 1) * 960, 0.0f, 1919.0f), (int16_t)std::clamp((1 - y) * 544, 0.0f, 1087.0f)}; };
    if (host->pointer(host, 0, &pointer) == RA_OK)
    {
        if (pointer.valid && pointer.buttons & 1) front.push_back(at(pointer.x, pointer.y));
    }
    else if (p.buttons & 0x0080)
    {
        front.push_back(at((float)p.rx / 32768, (float)p.ry / 32768));
        now.rx = now.ry = 128;
    }
    // The touch surface on the console's back: the two triggers, one half each
    std::vector<System::Touch> back;
    if (p.lt > 64) back.push_back({1, 128, 480, 544});
    if (p.rt > 64) back.push_back({2, 128, 1440, 544});
    g.pad = now;
    g.touch[0] = std::move(front), g.touch[1] = std::move(back);
}

// ------------------------------------------------------------------ pictures
void Present(RaGame& g)
{
    const System::Picture& p = g.kernel->Sys().picture;
    const uint32_t width = p.base ? p.width : 960, height = p.base ? p.height : 544;
    g.picture.assign((size_t)width * height, 0xFF000000);
    const uint32_t* const from = p.base ? static_cast<const uint32_t*>(g.kernel->memory.At(p.base, 4 * (p.pitch * (height - 1) + width))) : nullptr;
    if (from)
        for (uint32_t y = 0; y < height; y++)
        {
            const uint32_t* const row = from + (size_t)y * p.pitch;
            uint32_t* const out = g.picture.data() + (size_t)y * width;
            for (uint32_t x = 0; x < width; x++) out[x] = 0xFF000000 | (row[x] & 0xFF) << 16 | (row[x] & 0xFF00) | (row[x] >> 16 & 0xFF);
        }
    RaFrame frame{};
    frame.struct_size = sizeof frame;
    frame.kind = RA_FRAME_CPU_BGRA8;
    frame.width = width, frame.height = height;
    frame.aspect = 960.0f / 544.0f;
    frame.pixels = g.picture.data();
    frame.pitch = width * 4;
    frame.done_us = (uint64_t)std::chrono::duration_cast<std::chrono::microseconds>(Clock::now().time_since_epoch()).count();
    g.host->present(g.host, &frame);
}

// ------------------------------------------------------------------ time
std::chrono::nanoseconds Real(uint64_t cycles) { return std::chrono::nanoseconds(cycles / VitaKernel::kCyclesPerUs * 1000); }

// Each beat of the console's screen. False: the program ends here
bool Pace(RaGame& g, uint64_t clock)
{
    System& sys = g.kernel->Sys();
    if (g.stopping)
    {
        const Clock::time_point now = Clock::now();
        if (g.askedToStop == Clock::time_point{}) g.askedToStop = now;
        sys.stopping = true;
        // (what is open and only half written keeps it waiting however long the program rests: its clock races now)
        g.quiet = (!sys.filesChanged || clock > sys.filesChanged + kQuiet) && !sys.Saving();
        const auto waited = now - g.askedToStop;
        return !(g.quiet || (waited > std::chrono::seconds(1) && !sys.Saving()) || waited > std::chrono::milliseconds(1600));     // (with EndFiles two seconds at most)
    }
    sys.KeepFiles(clock);
    Present(g);
    g.mixer.Push(g.host, clock);
    if (g.paused)
    {
        std::unique_lock lock(g.lock);
        g.changed.wait(lock, [&] { return !g.paused || g.stopping; });
        g.begun = false;
    }
    const Clock::time_point due = g.origin + Real(clock);
    Clock::time_point now = Clock::now();
    // (what is lost isn't caught up with: a game that was too slow for a moment doesn't race afterwards)
    if (!g.begun || now > due + std::chrono::milliseconds(100)) g.origin = now - Real(clock), g.begun = true;
    else g.alarm.Until(due);
    now = Clock::now();
    if (const double real = std::chrono::duration<double>(now - g.measured).count(); real >= 1)
    {
        if (g.measuredAt && real < 5) g.percent = (uint32_t)std::lround((double)(clock - g.measuredAt) / (double)kHz / real * 100);
        g.measured = now, g.measuredAt = clock;
    }
    ReadControls(g);
    return true;
}

// ------------------------------------------------------------------ the console's life
int MinutesFromUtc()
{
    const std::time_t now = std::time(nullptr);
    std::tm here{}, there{};
#ifdef _WIN32
    localtime_s(&here, &now), gmtime_s(&there, &now);
#else
    localtime_r(&now, &here), gmtime_r(&now, &there);
#endif
    const int days = here.tm_year != there.tm_year ? (here.tm_year > there.tm_year ? 1 : -1) : here.tm_yday - there.tm_yday;
    return days * 1440 + (here.tm_hour - there.tm_hour) * 60 + here.tm_min - there.tm_min;
}

// The program went to a place nobody compiled. True: it is new, and the next build will have it
bool WriteDown(const RaGame& g, uint32_t address)
{
    const bool code = std::any_of(g.library->game->segments, g.library->game->segments + g.library->game->segmentCount,
                                  [&](const VitaSegment& s) { return !s.writable && address - s.address < s.stored; });
    if (!code) return false;
    char text[16];
    std::snprintf(text, sizeof text, "%08x", address);
    std::ifstream in(g.missed);
    for (std::string line; std::getline(in, line);)
        if (line.rfind(text, 0) == 0) return false;
    in.close();
    std::ofstream out(g.missed, std::ios::app);
    out << text << "\n";
    return (bool)out;
}

// The free font that takes the place of the console's own: the Wii U's (cmake/cafe.cmake), which lies beside this library
std::string FontFile()
{
    if (const char* const other = std::getenv("RECOMP_VITA_FONT")) return other;        // (for tests)
    fs::path here;
#ifdef _WIN32
    HMODULE me = nullptr;
    std::vector<wchar_t> name(32768);
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<const wchar_t*>(&FontFile), &me);
    if (!GetModuleFileNameW(me, name.data(), (DWORD)name.size())) return "";
    here = name.data();
#else
    Dl_info me{};
    if (!dladdr(reinterpret_cast<const void*>(&FontFile), &me) || !me.dli_fname) return "";
    here = me.dli_fname;
#endif
    return Text(here.parent_path() / "console_files" / "wiiu" / "shared_font.ttf");
}

void RunConsole()
{
    RaGame& g = *s_game;
    ArmModule const& program = *g.library->program;
    g.kernel = std::make_unique<VitaKernel>(*g.library->game, program);
    System& sys = g.kernel->Sys();
    sys.gameFolder = Text(g.files);
    sys.dataFolder = Text(g.saves);
    sys.fontFile = FontFile();
    sys.zone = MinutesFromUtc();
    sys.random = (uint64_t)std::chrono::system_clock::now().time_since_epoch().count();
    sys.clock = [] { return (uint64_t)std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::system_clock::now().time_since_epoch()).count(); };
    sys.say = [&g](const std::string& text)
    {
        for (const char c : text)
        {
            if (c != '\n' && g.line.size() < 1000) { g.line += c; continue; }
            Say(RA_LOG_INFO, g.line);
            g.line.clear();
        }
    };
    sys.tell = [](const std::string& text) { Tell("The game says", text); };
    sys.lost = [](const std::string& text) { Tell("The game's save", text); };
    sys.lacking = [&g] { Lacking(g); };
    sys.pad = [&g](uint64_t) { return g.pad; };
    sys.touch = [&g](int surface, uint64_t) { return g.touch[surface & 1]; };
    sys.play = [&g](int, const System::Sound& s, const int16_t* samples) { g.mixer.Add(s, samples); };
    sys.pace = [&g](uint64_t clock) { return Pace(g, clock); };
    // The card is only woken when a program draws with it
    sys.graphics->draw = [&g, tried = false](const vita::VitaGraphics::Scene& scene) mutable
    {
        if (!std::exchange(tried, true))
        {
            g.card = std::make_unique<vita::VitaCard>();
            g.card->missing = [&g](const std::string& what)
            {
                Say(RA_LOG_WARN, "graphics, not there yet: " + what);
                if (what.find("(drawn ") == std::string::npos) Lacking(g);          // (those are drawn, only not quite so)
            };
            std::string what;
            const bool there = g.card->Start(what);
            Say(there ? RA_LOG_INFO : RA_LOG_WARN, "graphics card: " + what);
            if (!there) g.card.reset(), Tell("No picture", "This game needs a graphics card with Vulkan: " + what + ".");
        }
        if (g.card) g.card->Draw(g.kernel->memory, *g.kernel->Sys().graphics, scene);
    };
    sys.RecoverFiles();
    if (!g.kernel->Load("")) return Tell("The game can't start", g.kernel->Problem());
    g.running = true;
    g.measured = Clock::now();
    const VitaKernel::End end = g.kernel->Run();
    if (!g.line.empty()) Say(RA_LOG_INFO, g.line);
    // (a program that stops by a fault may have been in the middle of a save: that isn't put over the good one)
    sys.EndFiles(end == VitaKernel::End::Exited || (end == VitaKernel::End::HostStop && g.quiet), end == VitaKernel::End::Exited);
    if (end == VitaKernel::End::HostStop) return Say(RA_LOG_INFO, g.quiet ? "stopped" : "stopped while the program was writing files: those it had not finished are as they were before");
    if (end == VitaKernel::End::Exited) return Say(RA_LOG_INFO, "the program ended with code " + std::to_string(g.kernel->ExitCode()));
    if (end == VitaKernel::End::NoCode && WriteDown(g, g.kernel->MissedCode()))
        return Tell("The game stopped", "It came to a part of its code that was not found when it was built. RecompArch has noted the place: build the game again, and it goes on from there. (" + g.kernel->Problem() + ")");
    Tell("The game stopped", g.kernel->Problem() + ".");
}

void Play()
{
    try
    {
        RunConsole();
    }
    catch (const std::exception& e)
    {
        Tell("The game stopped", std::string("RecompArch's Vita part failed: ") + e.what());
    }
    {
        std::lock_guard lock(s_game->lock);
        s_game->over = true;
        s_game->changed.notify_all();
    }
    // (only now: the saves are through, and on a full computer the driver can take seconds to put the card away. Stop doesn't wait for that)
#ifdef VITA_CHECKS
    if (const char* slow = std::getenv("RECOMP_TEST_SLOW_GRAPHICS")) std::this_thread::sleep_for(std::chrono::milliseconds(std::atoi(slow)));
#endif
    s_game->card.reset();
}

// The console's thread. Compiled functions call each other on the PC's stack, as deep as the program does on its own, so it gets a large one
class ConsoleThread
{
public:
    bool Begin()
    {
        constexpr size_t kStack = 256 << 20;
#ifdef _WIN32
        m_thread = (HANDLE)_beginthreadex(nullptr, (unsigned)kStack, [](void*) -> unsigned { Play(); return 0; }, nullptr, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
        return m_thread != nullptr;
#else
        pthread_attr_t attributes;
        pthread_attr_init(&attributes);
        pthread_attr_setstacksize(&attributes, kStack);
        const int error = pthread_create(&m_thread, &attributes, [](void*) -> void* { Play(); return nullptr; }, nullptr);
        pthread_attr_destroy(&attributes);
        return !error;
#endif
    }
    void Join()
    {
#ifdef _WIN32
        WaitForSingleObject(m_thread, INFINITE);
        CloseHandle(m_thread);
#else
        pthread_join(m_thread, nullptr);
#endif
    }

private:
#ifdef _WIN32
    HANDLE m_thread = nullptr;
#else
    pthread_t m_thread{};
#endif
};

// ------------------------------------------------------------------ the game's library
const VitaLibraryHost kHost = {vita::code::SystemFunction, [](ArmCtx* c, uint32_t instruction, uint32_t address) { vita::code::Undefined(c, instruction, address); }};

// Whether compiled code reads our lists the way we write them (vita_library.h VitaLayout)
bool ReadsOurLists(const VitaLibrary& library)
{
    if (!Vita_SameLayout(library.layout, Vita_LayoutHere())) return false;
    static const ArmEntry entries[] = {{0x81000000, 0, [](ArmCtx*, uint32_t) {}}, {0x81000011, 0x20, [](ArmCtx*, uint32_t) {}}};
    static const ArmModule module = {"look-up test", entries, 2, 0x20, -1};
    ArmCode code;
    code.Add(module);
    const ArmCode::Slot* const found = library.layout.find(&code, 0x81000011);
    return found && found == code.Find(0x81000011) && found->at == 0x20 && !library.layout.find(&code, 0x81000012);
}

// tools/build_vita_game.py, source_of
std::string SourceOf(const fs::path& file)
{
    std::ifstream in(file, std::ios::binary);
    if (!in) return "";
    std::vector<uint64_t> words(1 << 17);
    uint64_t size = 0, sum = 0xCBF29CE484222325;
    for (;;)
    {
        std::fill(words.begin(), words.end(), 0);
        in.read(reinterpret_cast<char*>(words.data()), (std::streamsize)(words.size() * 8));
        const uint64_t got = (uint64_t)in.gcount();
        if (!got) break;
        size += got;
        for (uint64_t i = 0; i < (got + 7) / 8; i++) sum = (sum ^ words[i]) * 0x100000001B3ull;
    }
    char text[48];
    std::snprintf(text, sizeof text, "%llu-%016llx", (unsigned long long)size, (unsigned long long)sum);
    return text;
}

// The game's library, or null and why not, for the player
const VitaLibrary* UseLibrary(const char* path, const fs::path& game, std::string& why)
{
    why = "The game's code isn't built yet. Build it, then play.";
    if (!path || !*path) return nullptr;
    const fs::path file = fs::absolute(Utf8(path));
    std::error_code error;
    if (!fs::exists(file, error)) return nullptr;
#ifdef _WIN32
    const HMODULE loaded = LoadLibraryW(file.c_str());
    const auto get = reinterpret_cast<VitaLibraryGetFn>(reinterpret_cast<void*>(loaded ? GetProcAddress(loaded, VITA_LIBRARY_GET_NAME) : nullptr));
#else
    void* const loaded = dlopen(file.c_str(), RTLD_NOW | RTLD_LOCAL);
    const auto get = reinterpret_cast<VitaLibraryGetFn>(loaded ? dlsym(loaded, VITA_LIBRARY_GET_NAME) : nullptr);
#endif
    why = "The game's code can't be opened. Build it again.";
    if (!get) return nullptr;
    const VitaLibrary* const library = get(kVitaLibraryAbi, &kHost);
    why = "The game's code was built for another version of RecompArch. Build it again.";
    if (!library || library->abi != kVitaLibraryAbi || !ReadsOurLists(*library)) return nullptr;
    why = "The game's code was built from another file. Build it again.";
    return SourceOf(game) == library->source ? library : nullptr;
}

// ------------------------------------------------------------------ the table's functions
int Probe(const RaHost*, const RaGameInfo* info) { return info->console && !std::strcmp(info->console, "vita"); }

RaGame* Open(const RaHost* host, const RaGameInfo* info, char* error, size_t errorSize)
{
    const auto fail = [&](const std::string& why) -> RaGame*
    {
        if (error && errorSize) std::snprintf(error, errorSize, "%s", why.c_str());
        return nullptr;
    };
    if (s_game) return fail("a PlayStation Vita game is open already");
    if (!info->disc_image || !*info->disc_image) return fail("there is no PlayStation Vita program to play");
    std::string why;
    const VitaLibrary* const library = UseLibrary(info->game_code_lib, Utf8(info->disc_image), why);
    if (!library) return fail(why);
    char saves[4096], own[4096];
    if (host->path(host, RA_PATH_SAVES, saves, sizeof saves) != RA_OK || host->path(host, RA_PATH_GAME, own, sizeof own) != RA_OK) return fail("there is no folder for its saves");
    s_game = new RaGame;
    s_game->host = host;
    s_game->library = library;
    s_game->files = Utf8((std::string(info->game_code_lib) + ".files").c_str());
    s_game->saves = Utf8(saves) / "vita";
    s_game->missed = Utf8(own) / "missed_code.txt";
    std::error_code e;
    fs::create_directories(s_game->saves, e);
    Say(RA_LOG_INFO, "the program's code is compiled: " + std::to_string(library->program->count) + " places");
    return s_game;
}

// Until the program's end. The console has a thread of its own; this one is the window's
int Start(RaGame* game)
{
    ConsoleThread console;
    if (!console.Begin()) return RA_ERR_FAILED;
    while (!game->over)
    {
#ifdef _WIN32
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 10, QS_ALLINPUT);
        for (MSG message; PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE);)
        {
            if (message.message == WM_QUIT)
            {
                const std::lock_guard lock(game->lock);
                game->stopping = true;
                game->changed.notify_all();
            }
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
#else
        std::unique_lock lock(game->lock);
        game->changed.wait(lock, [&] { return game->over.load(); });
#endif
    }
    console.Join();
    return RA_OK;
}
int Pause(RaGame* game, int paused)
{
    std::lock_guard lock(game->lock);
    game->paused = paused != 0;
    game->changed.notify_all();
    return RA_OK;
}
RaRunState State(RaGame* game)
{
    if (game->over || game->stopping) return RA_STATE_STOPPING;
    if (!game->running) return RA_STATE_STARTING;
    return game->paused ? RA_STATE_PAUSED : RA_STATE_RUNNING;
}
// (the host ends the process 5 seconds after its own request)
int Stop(RaGame* game)
{
    std::unique_lock lock(game->lock);
    game->stopping = true;
    game->changed.notify_all();
    return game->changed.wait_for(lock, std::chrono::milliseconds(4500), [&] { return game->over.load(); }) ? RA_OK : RA_ERR_FAILED;
}
int Status(RaGame* game, char* out, size_t size)
{
    std::snprintf(out, size, "speed %u %%", game->percent.load());
    return RA_OK;
}
}   // namespace

extern "C" RA_FAMILY_EXPORT const RaFamily* ra_family_get(uint32_t abi)
{
    static const RaFamily family = []
    {
        RaFamily f{};
        f.struct_size = sizeof f;
        f.abi = RA_FAMILY_ABI;
        f.id = "vita";
        f.name = "PlayStation Vita";
        f.probe = Probe, f.open = Open, f.start = Start, f.pause = Pause, f.state = State, f.stop = Stop, f.status = Status;
        return f;
    }();
    return abi == RA_FAMILY_ABI ? &family : nullptr;
}
