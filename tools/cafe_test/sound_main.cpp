// SPDX-License-Identifier: GPL-3.0-or-later
// Checks the Wii U's sound library (runtime/cafe/cemu/Cafe/OS/libs/snd_core, cafe_sound_libs.cpp) with the real threads
// (runtime/cafe) and without a game; the "guest" threads are C++ functions that count their instructions.
//   steal   all 96 voices are in use and one of a higher priority is asked for, again and again. The library then
//           takes a voice away and calls the game (its drop callback). That callback may lose its turn to the library's own
//           thread, which must not wait for a lock the callback's thread holds: the whole game would stand still.
//   free    the same, but the callback gives the voice back itself: it has to end up in one list, not in two
//   twice   two games, one after the other: the second one has to be heard as well
//   nested  the callback asks for voices itself, three deep
//   other   the callback waits while a thread on another core gives the same voice back, twice
//   storm   one core fills all voices with a low priority, two take them away from it at the same time
//   ends    the thread ends inside its callback; after AXQuit and AXInit every voice has to be there again
//   quit    the callback itself calls AXQuit and AXInit
//   mixer   a voice through the mixer (snd_user): left, right, in the middle, half as loud, silent; an effect gives back silence
//   wild    something that is no voice is given back: nothing happens
// Each taking turns (several seeds) and side by side. If nothing moves for a while the program says FROZEN and ends with 2.
// Usage: sound_main [--rounds=n] [--limit=seconds] [scenario]. Exit status 0: everything holds.
// Built and run by tools/tests/test_cafe_sound.py.
#include "cafe/cafe_base.h"
#include "cafe/cafe_loader.h"
#include "cafe/cafe_sound.h"
#include "cafe/coreinit/coreinit_Alarm.h"
#include "cafe/coreinit/coreinit_MessageQueue.h"
#include "cafe/coreinit/coreinit_Spinlock.h"
#include "cafe/coreinit/coreinit_Thread.h"
#include "Cafe/OS/libs/snd_core/ax.h"
#include "Cafe/OS/libs/snd_core/ax_internal.h"
#include "Cafe/OS/libs/snd_user/snd_user.h"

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
        for (sint32 left_ = (sint32)(n); left_ > 0; left_ -= 50) { ctx.ctr = (uint32)left_; ESPRESSO_SPEND(50); } \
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

// ---- several threads and stranger callbacks (from the review of the pull request that brought the sound)
using snd_core::AXVPB;
static constexpr int kCaseRounds = 400;
static uint32 s_callback;
static int s_deep, s_deepest;
static bool Fill(PPCContext& ctx, uint32 callback) { for (int i = 0; i < 96; i++) if (!snd_core::AXAcquireVoiceEx(1, callback, 0)) return false; return true; }
static void FreeAll()
{
    for (uint32 p = snd_core::AX_PRIORITY_LOWEST; p < (uint32)snd_core::AX_PRIORITY_MAX; p++)
    {
        std::vector<AXVPB*> all = snd_core::AXVoiceList_GetListByPriority(p);
        for (AXVPB* v : all) snd_core::AXFreeVoice(v);
    }
}
static OSThread_t* Start(int k, PPCFunc f, int core)
{
    const uint32 at = kObjects + 0x20000u * k;
    std::memset(s_memory + at, 0, 0x5000);
    OSThread_t* t = (OSThread_t*)(s_memory + at);
    CHECK(OSCreateThread(t, cafe::MakeCallable(f), 0, nullptr, s_memory + at + 0x5000, 0x4000, 16, 1 << core));
    OSResumeThread(t);
    return t;
}
GUEST(NestedCb)
{
    AXVPB* const dropped = (AXVPB*)(s_memory + ctx.r[3]);      // (a nested callback has its own r3)
    WORK(500);
    if (s_deep < 3)
    {
        s_deep++;
        s_deepest = std::max(s_deepest, s_deep);
        AXVPB* v = snd_core::AXAcquireVoiceEx(20 - s_deep, s_callback, 0);
        CHECK(v && (uint32)v->priority == 20u - s_deep && v != dropped);
        s_deep--;
    }
    WORK(500);
    s_dropped++;
}
GUEST(Nested)
{
    snd_core::sndcore1_AXInit();
    s_callback = cafe::MakeCallable(NestedCb);
    bool once = true;
    for (int r = 0; r < kCaseRounds; r++)
    {
        CHECK(Fill(ctx, s_callback));
        CHECK(snd_core::AXAcquireVoiceEx(20, s_callback, 0) != nullptr);
        once &= EachVoiceOnce();
        FreeAll();
        once &= EachVoiceOnce() && snd_core::AXVoiceList_GetFreeVoices().size() == 96;
        WORK(3000);
        s_steps++;
    }
    CHECK(once); CHECK(s_deepest == 3);
    WORK(Espresso::CORE_CLOCK / 100);
    snd_core::AXQuit();
    cafe::StopThreads();
}
static std::atomic<AXVPB*> s_give;
static std::atomic<bool> s_over;
static std::atomic<int> s_ready;
GUEST(Giver)
{
    while (!s_over)
    {
        if (AXVPB* v = s_give) { snd_core::AXFreeVoice(v); WORK(100); snd_core::AXFreeVoice(v); s_give = nullptr; }
        WORK(200);
    }
    s_ready++;
}
GUEST(OtherCb)
{
    WORK(300);
    s_give = (AXVPB*)(s_memory + ctx.r[3]);
    while (s_give) WORK(100);
    s_dropped++;
}
GUEST(Other)
{
    snd_core::sndcore1_AXInit();
    s_over = false; s_ready = 0;
    Start(1, Giver, 2);
    s_callback = cafe::MakeCallable(OtherCb);
    bool once = true;
    for (int r = 0; r < kCaseRounds; r++)
    {
        CHECK(Fill(ctx, s_callback));
        AXVPB* v = snd_core::AXAcquireVoiceEx(20, s_callback, 0);
        CHECK(v && (uint32)v->priority == 20 && (uint32)v->callbackEx == s_callback);
        once &= EachVoiceOnce();
        FreeAll();
        once &= EachVoiceOnce();
        s_steps++;
    }
    CHECK(once);
    s_over = true;
    while (!s_ready) WORK(500);
    WORK(Espresso::CORE_CLOCK / 100);
    snd_core::AXQuit();
    cafe::StopThreads();
}
static std::atomic<int> s_given[96], s_lost[96], s_held[96];
static std::atomic<long> s_twice, s_stolen;
GUEST(LostCb)
{
    WORK(1500);
    s_lost[(uint32)((AXVPB*)(s_memory + ctx.r[3]))->index]++;
    WORK(300);
    s_stolen++;
}
GUEST(Low)
{
    while (!s_over)
    {
        if (AXVPB* v = snd_core::AXAcquireVoiceEx(1, s_callback, 0)) s_given[(uint32)v->index]++;
        WORK(150);
    }
    s_ready++;
}
GUEST(High)
{
    for (int r = 0; r < kCaseRounds * 4; r++)
    {
        AXVPB* mine[5];
        for (AXVPB*& v : mine)
        {
            v = snd_core::AXAcquireVoiceEx(20, 0, 0);
            if (v && s_held[(uint32)v->index].exchange(1)) s_twice++;
            WORK(200 + r % 7 * 90);
        }
        for (AXVPB* v : mine) if (v) { s_held[(uint32)v->index] = 0; snd_core::AXFreeVoice(v); WORK(100); }
        s_steps++;
    }
    s_ready++;
}
GUEST(Storm)
{
    snd_core::sndcore1_AXInit();
    s_over = false; s_ready = 0; s_twice = 0; s_stolen = 0;
    for (int i = 0; i < 96; i++) s_given[i] = s_lost[i] = s_held[i] = 0;
    s_callback = cafe::MakeCallable(LostCb);
    Start(1, Low, 0); Start(2, High, 1); Start(3, High, 2);
    while (s_ready < 2) { OSSleepTicks(1000); }
    s_over = true;
    while (s_ready < 3) { OSSleepTicks(1000); }
    CHECK(EachVoiceOnce());
    CHECK(s_twice == 0);
    int low[96]{};
    for (AXVPB* v : snd_core::AXVoiceList_GetListByPriority(1)) low[(uint32)v->index]++;
    bool right = snd_core::AXVoiceList_GetListByPriority(20).empty();
    for (int i = 0; i < 96; i++) right &= s_given[i] - s_lost[i] == low[i];
    CHECK(right);
    CHECK(s_stolen > 0);
    WORK(Espresso::CORE_CLOCK / 100);
    snd_core::AXQuit();
    cafe::StopThreads();
}
GUEST(EndCb) { WORK(500); s_ready++; OSExitThread(0); }
GUEST(Thief) { snd_core::AXAcquireVoiceEx(20, 0, 0); CHECK(!"came back"); }
GUEST(Ends)
{
    for (int r = 0; r < 20; r++)
    {
        snd_core::sndcore1_AXInit();
        CHECK(EachVoiceOnce());
        s_ready = 0;
        s_callback = cafe::MakeCallable(EndCb);
        CHECK(Fill(ctx, s_callback));
        OSThread_t* t = Start(1 + r, Thief, 2);
        while (!OSIsThreadTerminated(t)) WORK(500);
        CHECK(s_ready == 1);
        snd_core::AXQuit();
        snd_core::sndcore1_AXInit();
        CHECK(EachVoiceOnce());
        CHECK(Fill(ctx, 0));
        FreeAll();
        CHECK(EachVoiceOnce());         // a voice still marked as being dropped could not be given back
        CHECK(snd_core::AXVoiceList_GetFreeVoices().size() == 96);
        WORK(Espresso::CORE_CLOCK / 100);
        snd_core::AXQuit();
        s_steps++;
    }
    cafe::StopThreads();
}
GUEST(QuitCb) { WORK(300); snd_core::AXQuit(); snd_core::sndcore1_AXInit(); }
GUEST(Quit)
{
    snd_core::sndcore1_AXInit();
    Fill(ctx, cafe::MakeCallable(QuitCb));
    snd_core::AXAcquireVoiceEx(20, 0, 0);
    CHECK(EachVoiceOnce());
    WORK(Espresso::CORE_CLOCK / 100);
    snd_core::AXQuit();
    cafe::StopThreads();
}
GUEST(Wild)
{
    snd_core::sndcore1_AXInit();
    AXVPB* const none = (AXVPB*)(s_memory + kObjects + 0x20000u);
    std::memset(none, 0x7F, sizeof *none);
    snd_core::AXFreeVoice(none);
    CHECK(EachVoiceOnce() && snd_core::AXVoiceList_GetFreeVoices().size() == 96);
    WORK(Espresso::CORE_CLOCK / 100);
    snd_core::AXQuit();
    cafe::StopThreads();
}

// ---- the mixer above AX (snd_user): where a voice is heard, and how loud
static int s_peak[2];
static int Loudest(int side) { return s_peak[side]; }
GUEST(Mixer)
{
    snd_core::sndcore1_AXInit();
    snd_user::MIXInit();
    // a sound that never changes, played round and round
    constexpr uint32 kSamples = 4800, kLevel = 0x2000;
    const uint32 at = kObjects + 0x40000u;
    for (uint32 i = 0; i < kSamples; i++) *(uint16be*)(s_memory + at + 0x100 + 2 * i) = kLevel;
    snd_core::AXPBOFFSET_t* const where = (snd_core::AXPBOFFSET_t*)(s_memory + at);
    where->format = _swapEndianU16(snd_core::AX_FORMAT_PCM16);
    where->loopFlag = _swapEndianU16(1);
    where->loopOffset = 0;
    where->endOffset = _swapEndianU32(kSamples - 1);
    where->currentOffset = 0;
    where->samples = _swapEndianU32(at + 0x100);
    AXVPB* const voice = snd_core::AXAcquireVoiceEx(16, 0, 0);
    CHECK(voice != nullptr);
    if (voice)
    {
        snd_core::AXSetVoiceOffsets(voice, where);
        snd_core::AXSetVoiceSrcType(voice, snd_core::AX_SRC_TYPE_NONE);
        snd_core::AXSetVoiceState(voice, 1);
        const auto heard = [&](sint16 pan, sint16 input) {
            snd_user::MIXInitChannel(voice, 0, input, -960, -960, -960, pan, 127, 0);
            for (int frame = 0; frame < 20; frame++)
            {
                snd_user::MIXUpdateSettings();
                WORK(Espresso::CORE_CLOCK / 1000 * 3);
                if (frame == 10) s_peak[0] = s_peak[1] = 0;       // (what was on its way before is over)
            }
            s_steps++;
        };
        heard(64, 0);
        const int middle = Loudest(0);
        CHECK(middle > (int)kLevel / 4 && std::abs(Loudest(0) - Loudest(1)) <= middle / 20);
        heard(0, 0);
        CHECK(Loudest(0) >= middle && Loudest(1) == 0);
        heard(127, 0);
        CHECK(Loudest(1) >= middle && Loudest(0) == 0);
        heard(64, -60);                                          // (tenths of a decibel: half as loud)
        CHECK(std::abs(2 * Loudest(0) - middle) <= middle / 20);
        heard(64, -904);
        CHECK(Loudest(0) == 0 && Loudest(1) == 0);
        snd_user::MIXReleaseChannel(voice);
        snd_core::AXFreeVoice(voice);
    }
    // an effect gives back silence: the sound itself is mixed in without it
    uint32be* const channels = (uint32be*)(s_memory + at);
    for (uint32 c = 0; c < 3; c++) { channels[c] = at + 0x1000 + 0x400 * c; std::memset(s_memory + at + 0x1000 + 0x400 * c, 0x11, 0x400); }
    ctx.r[3] = at;
    ctx.r[4] = 0;
    cafe::FindExport("snd_user", "AXFXReverbHiCallback")(ctx, base);
    bool quiet = true;
    for (uint32 c = 0; c < 3; c++) for (uint32 i = 0; i < 96 * 4; i++) quiet &= !s_memory[at + 0x1000 + 0x400 * c + i];
    CHECK(quiet);
    CHECK(s_memory[at + 0x1000 + 96 * 4] == 0x11);               // (and no more than it was given)
    snd_core::AXQuit();
    cafe::StopThreads();
}

// One game from its start to its end, with one thread
// (what the mixer hands on to a host: every block of the television's, and no other)
static uint64_t s_mixed = 0;
static void Game(PPCFunc function, bool sideBySide, uint64_t seed)
{
    static cafe::SoundMixer mixer;
    mixer.Set(cafe::PadSound::Mixed);
    s_mixed = 0;
    cafe::SchedulerSettings settings;
    settings.realTime = false;
    settings.sideBySide = sideBySide;
    settings.seed = seed;
    s_heard = 0;
    s_dropped = 0;
    const auto before = std::chrono::steady_clock::now();
    cafe::SetSoundSink([](int device, const int16_t* samples, uint32_t frames, uint32_t channels) {
        mixer.Take(device, samples, frames, channels, [&](int, const int16_t*, uint32_t count, uint32_t) { s_mixed += count; });
        if (device != cafe::kTelevision) return;
        s_heard += frames;
        for (uint32_t i = 0; i < frames; i++)
            for (uint32_t side = 0; side < 2 && side < channels; side++) s_peak[side] = std::max(s_peak[side], std::abs((int)samples[i * channels + side]));
    });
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
    CHECK(s_mixed <= s_heard && s_mixed + 144 >= s_heard);       // (the last block may still wait for the GamePad's)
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
        else if (!option.starts_with("-")) only = option;
        else return std::printf("usage: sound_main [--rounds=n] [--limit=seconds] [scenario]\n"), 1;
    }
#ifdef _WIN32
    s_memory = (uint8_t*)VirtualAlloc(nullptr, 0x100000000ull, MEM_RESERVE, PAGE_NOACCESS);
    if (!s_memory || !VirtualAlloc(s_memory + cafe::kSystemArea, cafe::kSystemAreaEnd - cafe::kSystemArea, MEM_COMMIT, PAGE_READWRITE) ||
        !VirtualAlloc(s_memory + kObjects, 0x300000, MEM_COMMIT, PAGE_READWRITE))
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
    const struct { const char* name; PPCFunc function; } cases[] = { { "nested", Nested }, { "other", Other }, { "storm", Storm }, { "ends", Ends }, { "quit", Quit }, { "wild", Wild }, { "mixer", Mixer } };
    for (const auto& one : cases)
    {
        if (!only.empty() && only != one.name) continue;
        std::printf("%s\n", one.name);
        for (int way = 0; way < 6; way++)                // three seeds each way
        {
            s_deep = s_deepest = 0;
            Game(one.function, way >= 3, (uint64_t)way);
        }
    }
    CHECK(s_steps > 0);                                  // (a scenario of that name was there)
    std::printf("%d failed\n", (int)s_failures);
    std::fflush(stdout);
    std::_Exit(s_failures ? 1 : 0);                      // (the watching thread still runs)
}
