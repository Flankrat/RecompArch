// SPDX-License-Identifier: GPL-3.0-or-later
// Checks the Wii U's sound library (runtime/cafe/cemu/Cafe/OS/libs/snd_core, cafe_sound_libs.cpp) with the real threads
// (runtime/cafe) and without a game; the "guest" threads are C++ functions that count their instructions.
//   steal   all 96 voices are in use and one of a higher priority is asked for, again and again. The library then
//           takes a voice away and calls the game (its drop callback). That callback may lose its turn to the library's own
//           thread, which must not wait for a lock the callback's thread holds: the whole game would stand still.
//   free    the same, but the callback gives the voice back itself: it has to end up in one list, not in two
//   twice   two games, one after the other: the second one has to be heard as well
// Each taking turns (several seeds) and side by side. If nothing moves for a while the program says FROZEN and ends with 2.
// Usage: sound_main [--rounds=n] [--limit=seconds] [steal | free | twice]. Exit status 0: everything holds.
// Built and run by tools/tests/test_cafe_sound.py.
#include "cafe/cafe_base.h"
#include "cafe/cafe_sound.h"
#include "cafe/coreinit/coreinit_Alarm.h"
#include "cafe/coreinit/coreinit_MessageQueue.h"
#include "cafe/coreinit/coreinit_Spinlock.h"
#include "cafe/coreinit/coreinit_Thread.h"
#include "Cafe/OS/libs/snd_core/ax.h"
#include "Cafe/OS/libs/snd_core/ax_internal.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#ifdef _WIN32
#undef GetTickCount     // (cemu_names/prelude.h has its own)
#include <windows.h>
#else
#include <sys/mman.h>
#endif

using namespace coreinit;
namespace snd_core { void sndcore1_AXInit(); void AXQuit(); }

// ---- what the files under test need from the rest of the program
void Log_Write(int level, const std::string& line) { if (level > 1) std::printf("    [log] %s\n", line.c_str()); }
[[noreturn]] void Fatal(const std::string& text)
{
    std::printf("FATAL: %s\n", text.c_str());
    std::fflush(stdout);
    std::_Exit(1);
}

static std::atomic<int> s_failures;
#define CHECK(condition) do { if (!(condition)) { s_failures++; std::printf("FAILED (line %d): %s\n", __LINE__, #condition); } } while (0)

#define GUEST(name) static void name(PPCContext& ctx, uint8_t* base)
#define WORK(n)                                                               \
    do {                                                                      \
        for (sint32 left_ = (sint32)(n); left_ > 0; left_ -= 50) ESPRESSO_SPEND(50); \
    } while (0)

static uint8_t* s_memory;
static constexpr uint32 kObjects = 0x10010000;      // the thread and its stack
static int s_rounds = 5000, s_limit = 30;
static std::atomic<uint64_t> s_steps;               // goes up while the game gets on (for the watch below)
static std::atomic<uint64_t> s_heard;               // television frames the sink got
static int s_dropped;                               // drop callbacks that ran to their end
static bool s_freeInCallback;

// The game's drop callback(voice, userParam, reason): long enough to lose its turn now and then
GUEST(Dropped)
{
    snd_core::AXVPB* const voice = (snd_core::AXVPB*)(s_memory + ctx.r[3]);
    WORK(1000);
    if (s_freeInCallback) snd_core::AXFreeVoice(voice);
    WORK(1000);
    s_dropped++;
}

// Every voice has to be in exactly one list: free, or of one priority
static bool EachVoiceOnce()
{
    int seen[snd_core::AX_MAX_VOICES]{};
    for (snd_core::AXVPB* voice : snd_core::AXVoiceList_GetFreeVoices()) seen[(uint32)voice->index]++;
    for (uint32 priority = snd_core::AX_PRIORITY_LOWEST; priority < (uint32)snd_core::AX_PRIORITY_MAX; priority++)
        for (snd_core::AXVPB* voice : snd_core::AXVoiceList_GetListByPriority(priority)) seen[(uint32)voice->index]++;
    for (const int times : seen)
        if (times != 1) return false;
    return true;
}

GUEST(Steal)
{
    snd_core::sndcore1_AXInit();
    const uint32 callback = cafe::MakeCallable(Dropped);
    bool all = true, once = true, taken = true;
    for (int round = 0; round < s_rounds; round++)
    {
        snd_core::AXVPB* voices[snd_core::AX_MAX_VOICES];
        for (auto& voice : voices) all &= (voice = snd_core::AXAcquireVoiceEx(1, callback, 0)) != nullptr;
        // the oldest of the 96 is taken away
        snd_core::AXVPB* const stolen = snd_core::AXAcquireVoiceEx(20, callback, 0);
        taken &= stolen == voices[0] && (uint32)stolen->priority == 20;
        once &= EachVoiceOnce();
        for (snd_core::AXVPB* voice : voices)
            if (voice) snd_core::AXFreeVoice(voice);
        once &= EachVoiceOnce();
        WORK(20000);
        s_steps++;
    }
    CHECK(all);
    CHECK(taken);
    CHECK(once);
    snd_core::AXQuit();
    cafe::StopThreads();
}

GUEST(Listen)
{
    snd_core::sndcore1_AXInit();
    WORK(Espresso::CORE_CLOCK / 20);         // 50 ms: about 16 frames of 3 ms
    snd_core::AXQuit();
    cafe::StopThreads();
}

// One game from its start to its end, with one thread
static void Game(PPCFunc function, bool sideBySide, uint64_t seed)
{
    cafe::SchedulerSettings settings;
    settings.realTime = false;
    settings.sideBySide = sideBySide;
    settings.seed = seed;
    s_heard = 0;
    s_dropped = 0;
    const auto before = std::chrono::steady_clock::now();
    cafe::SetSoundSink([](int device, const int16_t*, uint32_t frames, uint32_t) { if (device == cafe::kTelevision) s_heard += frames; });
    cafe::StartThreads(s_memory, settings);
    InitializeSpinlock();
    InitializeMessageQueue();
    InitializeAlarm();
    cafe::InitializeSoundLibraries();
    constexpr uint32 kStack = 0x4000;
    std::memset(s_memory + kObjects, 0, 0x1000 + kStack);
    OSThread_t* const thread = (OSThread_t*)(s_memory + kObjects);
    CHECK(OSCreateThread(thread, cafe::MakeCallable(function), 0, nullptr, s_memory + kObjects + 0x1000 + kStack, kStack, 16, 2));
    OSResumeThread(thread);
    cafe::RunThreads();
    cafe::EndThreads();
    cafe::ReleaseSoundLibraries();
    CHECK(s_heard > 0);
    CHECK(s_heard == cafe::SoundFrames(cafe::kTelevision));      // what the library says it made is what arrived
    std::printf("  %s, seed %d: %d voices taken away, %llu frames, %.0f ms\n", sideBySide ? "side by side" : "taking turns", (int)seed, s_dropped, (unsigned long long)s_heard,
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - before).count());
    std::fflush(stdout);
    s_steps++;
}

// A frozen game can't end itself: this thread of the PC ends the program
static void Watch()
{
    uint64_t last = 0;
    for (int still = 0; still < s_limit;)
    {
        std::this_thread::sleep_for(std::chrono::seconds(1));
        const uint64_t now = s_steps;
        still = now == last ? still + 1 : 0;
        last = now;
    }
    std::printf("FROZEN: nothing moved for %d s; %d voices were taken away before\n", s_limit, s_dropped);
    std::fflush(stdout);
    std::_Exit(2);
}

int main(int argc, char** argv)
{
    std::string only;
    for (int i = 1; i < argc; i++)
    {
        const std::string option = argv[i];
        if (option.starts_with("--rounds=")) s_rounds = std::atoi(argv[i] + 9);
        else if (option.starts_with("--limit=")) s_limit = std::atoi(argv[i] + 8);
        else if (option == "steal" || option == "free" || option == "twice") only = option;
        else return std::printf("usage: sound_main [--rounds=n] [--limit=seconds] [steal | free | twice]\n"), 1;
    }
#ifdef _WIN32
    s_memory = (uint8_t*)VirtualAlloc(nullptr, 0x100000000ull, MEM_RESERVE, PAGE_NOACCESS);
    if (!s_memory || !VirtualAlloc(s_memory + cafe::kSystemArea, cafe::kSystemAreaEnd - cafe::kSystemArea, MEM_COMMIT, PAGE_READWRITE) ||
        !VirtualAlloc(s_memory + kObjects, 0x100000, MEM_COMMIT, PAGE_READWRITE))
        return std::printf("cannot reserve guest memory\n"), 1;
#else
    void* const memory = mmap(nullptr, 0x100000000ull, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (memory == MAP_FAILED) return std::printf("cannot reserve guest memory\n"), 1;
    s_memory = (uint8_t*)memory;
#endif
    std::thread(Watch).detach();
    for (const std::string scenario : { "twice", "free", "steal" })
    {
        if (!only.empty() && only != scenario) continue;
        std::printf("%s\n", scenario.c_str());
        s_freeInCallback = scenario == "free";
        for (int way = 0; way < 4; way++)                // taking turns with three seeds, then side by side
            for (int game = 0; game < (scenario == "twice" ? 2 : 1); game++)
            {
                Game(scenario == "twice" ? Listen : Steal, way == 3, (uint64_t)way);
                if (scenario != "twice") CHECK(s_dropped == s_rounds);
            }
    }
    std::printf("%d failed\n", (int)s_failures);
    std::fflush(stdout);
    std::_Exit(s_failures ? 1 : 0);                      // (the watching thread still runs)
}
