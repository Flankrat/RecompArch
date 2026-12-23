// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_nds_test: the Nintendo DS (runtime/nds) with small programs written for it (arm9.c,
// arm7.c, make_programs.py): right answers and pictures, the same run every time, several consoles
// at once, saves, damaged files, and the console family driven by a made-up host. No game is used.
#include "nds/nds_console.h"
#include "nds/nds_family.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "programs.inc"

namespace fs = std::filesystem;

static int s_failed = 0, s_checks = 0;
#define CHECK(ok, ...) \
    do { \
        s_checks++; \
        if (!(ok)) { s_failed++; std::printf("FAILED line %d: %s: ", __LINE__, #ok); std::printf(__VA_ARGS__); std::printf("\n"); } \
    } while (0)

static constexpr uint32_t kResults = 0x02200000, kDone = 0x4B4F5344;   // arm9.c

static void Put(std::vector<uint8_t>& d, size_t at, uint32_t v)
{
    for (int i = 0; i < 4; i++) d[at + i] = (uint8_t)(v >> (8 * i));
}

// A game file around a program, as make_programs.py's rom()
static std::vector<uint8_t> MakeRom(const char* name, uint32_t place = 0, uint32_t leastSize = 0)
{
    const Program& p = *std::find_if(std::begin(kPrograms), std::end(kPrograms), [&](const Program& q) { return !std::strcmp(q.name, name); });
    const bool game = !std::strcmp(name, "save");   // (only a cartridge game has save memory)
    const uint32_t at9 = place ? place : game ? 0x4000 : 0x200, start = game ? 0x800 : 0;
    const uint32_t size9 = std::max(leastSize, start + (uint32_t)p.words9 * 4), size7 = (uint32_t)p.words7 * 4, at7 = (at9 + size9 + 511) & ~511u;
    std::vector<uint8_t> d(0x20000);
    std::memcpy(d.data(), "RATEST", 6);
    std::memcpy(d.data() + 12, game ? "ZRAE" : "####", 4);
    const uint32_t h[8] = { at9, 0x02000000 + start, 0x02000000, size9, at7, 0x02380000, 0x02380000, size7 };
    for (int i = 0; i < 8; i++) Put(d, 0x20 + i * 4, h[i]);
    Put(d, 0x80, at7 + size7);
    Put(d, 0x84, 0x200);
    for (size_t i = 0; i < p.words9; i++) Put(d, at9 + start + i * 4, p.arm9[i]);
    for (size_t i = 0; i < p.words7; i++) Put(d, at7 + i * 4, p.arm7[i]);
    return d;
}

static std::unique_ptr<NdsConsole> Start(const char* name, const std::vector<uint8_t>& save = {})
{
    std::string error;
    auto c = NdsConsole::Open(MakeRom(name), save, {}, error);
    CHECK(c, "%s: %s", name, error.c_str());
    if (!c) std::exit(1);
    return c;
}
static bool RunUntilDone(NdsConsole& c, int most = 600)
{
    for (int i = 0; i < most; i++)
    {
        c.Run({});
        if (c.MemoryWord(kResults) == kDone) return true;
    }
    return false;
}
static uint32_t Result(const NdsConsole& c, int i) { return c.MemoryWord(kResults + 8 + i * 4); }
struct Color { int r, g, b; };
static Color At(const uint32_t* picture, int x, int y)   // 5 bits each, as the console has them
{
    const uint32_t p = picture[y * NdsConsole::kWidth + x];
    return { (int)(p >> 19 & 31), (int)(p >> 11 & 31), (int)(p >> 3 & 31) };
}

static void Answers()
{
    auto c = Start("cpu");
    CHECK(RunUntilDone(*c), "cpu");
    CHECK(Result(*c, 0) == kCpuAnswers[0] && Result(*c, 1) == kCpuAnswers[1], "cpu %08x %08x", Result(*c, 0), Result(*c, 1));
    c = Start("moves");
    CHECK(RunUntilDone(*c), "moves");
    CHECK(Result(*c, 0) == kMovesAnswer, "moves %08x", Result(*c, 0));
    c = Start("turns");
    CHECK(RunUntilDone(*c), "turns");
    CHECK(Result(*c, 0) == 0 && Result(*c, 1) == 0, "turns: %u and %u wrong", Result(*c, 0), Result(*c, 1));
}

static void Pictures()
{
    auto c = Start("pic2d");
    CHECK(RunUntilDone(*c), "pic2d");
    c->Run({});
    c->Run({});
    int wrong = 0;
    for (int y = 0; y < 192; y++)
        for (int x = 0; x < 256; x++)
        {
            const Color u = At(c->Picture(), x, y), l = At(c->Picture(), x, y + 192);
            wrong += u.r != x >> 3 || u.g != y >> 3 || u.b != (x ^ y) >> 3;
            wrong += l.r != (x + y) >> 4 || l.g != 31 - (x >> 3) || l.b != y >> 3;
        }
    CHECK(wrong == 0, "pic2d: %d of 98304 pixels", wrong);

    c = Start("pic3d");
    CHECK(RunUntilDone(*c), "pic3d");
    c->Run({});
    c->Run({});
    const uint32_t* p = c->Picture();
    const auto is = [&](int x, int y, Color want) {
        const Color got = At(p, x, y);
        CHECK(got.r == want.r && got.g == want.g && got.b == want.b, "pic3d at %d,%d: %d %d %d", x, y, got.r, got.g, got.b);
    };
    is(2, 2, { 8, 8, 8 });                                  // the empty colour
    is(253, 189, { 8, 8, 8 });
    is(40, 30, { 0, 16, 0 });                               // the square, behind
    is(215, 160, { 0, 16, 0 });
    const Color left = At(p, 72, 140), right = At(p, 184, 140), top = At(p, 128, 50), middle = At(p, 128, 110);
    CHECK(left.r > 20 && left.g < 10 && left.b < 10, "left corner %d %d %d", left.r, left.g, left.b);
    CHECK(right.g > 20 && right.r < 10 && right.b < 10, "right corner %d %d %d", right.r, right.g, right.b);
    CHECK(top.b > 20 && top.r < 10 && top.g < 10, "top corner %d %d %d", top.r, top.g, top.b);
    CHECK(middle.r > 3 && middle.g > 3 && middle.b > 3, "middle %d %d %d", middle.r, middle.g, middle.b);
}

static uint32_t Shown(uint32_t pixel)   // the colour as the 15 bits the program wrote
{
    return (pixel >> 19 & 31) | (pixel >> 11 & 31) << 5 | (pixel >> 3 & 31) << 10;
}

static void ButtonsAndTouch()
{
    auto c = Start("input");
    CHECK(RunUntilDone(*c), "input");
    const auto run = [&](const NdsConsole::Input& in) { for (int i = 0; i < 5; i++) c->Run(in); };
    run({});
    CHECK(Result(*c, 0) == 0x3FF && (Result(*c, 1) & 3) == 3, "nothing held: %03x %02x", Result(*c, 0), Result(*c, 1));
    for (int b = 0; b < 12; b++)
    {
        NdsConsole::Input in;
        in.buttons = 1u << b;
        run(in);
        const uint32_t want = b < 10 ? 0x3FF & ~(1u << b) : 0x3FF, wantXY = b < 10 ? 3 : 3 & ~(1u << (b - 10));
        CHECK(Result(*c, 0) == want && (Result(*c, 1) & 3) == wantXY, "button %d: %03x %02x", b, Result(*c, 0), Result(*c, 1));
        CHECK(Shown(c->Picture()[0]) == 1u << b, "button %d shows %04x", b, Shown(c->Picture()[0]));
    }
    uint32_t lastX = 0, lastY = 0;
    for (const auto& [x, y] : { std::pair{ 10, 10 }, { 100, 50 }, { 250, 185 } })
    {
        NdsConsole::Input in;
        in.touching = true;
        in.touchX = x, in.touchY = y;
        run(in);
        const uint32_t rx = Result(*c, 2), ry = Result(*c, 3);
        CHECK(!(Result(*c, 1) & 0x40), "touch not seen");
        CHECK(rx > lastX && ry > lastY && rx < 0x1000 && ry < 0x1000, "touch %d,%d reads %u,%u", x, y, rx, ry);
        lastX = rx, lastY = ry;
    }
    run({});
    CHECK(Result(*c, 1) & 0x40, "finger still there");
}

static void SoundTone()
{
    auto c = Start("tone");
    CHECK(RunUntilDone(*c), "tone");
    for (int i = 0; i < 10; i++) c->Run({});
    size_t pairs = 0;
    c->Sound(pairs);
    std::vector<int> all;
    for (int i = 0; i < 60; i++)
    {
        c->Run({});
        const int16_t* s = c->Sound(pairs);
        for (size_t k = 0; k < pairs; k++) all.push_back(s[k * 2]);
    }
    CHECK(all.size() > 47000 && all.size() < 49200, "%zu sound frames in 60 pictures", all.size());
    if (all.empty()) return;
    const auto [lo, hi] = std::minmax_element(all.begin(), all.end());
    CHECK(*hi - *lo > 1000, "loudness %d", *hi - *lo);
    const int middle = (*lo + *hi) / 2, gap = (*hi - *lo) / 4;
    int rises = 0;
    bool up = false;
    for (const int v : all)
        if (!up && v > middle + gap) up = true, rises++;
        else if (up && v < middle - gap) up = false;
    const double hz = rises * 48000.0 / (double)all.size();
    CHECK(hz > 435 && hz < 445, "%.1f Hz, not 440", hz);
}

static std::vector<uint64_t> Hashes(const char* name, int pictures, NdsConsole* other = nullptr)
{
    auto c = Start(name);
    std::vector<uint64_t> h;
    for (int i = 0; i < pictures; i++)
    {
        NdsConsole::Input in;
        in.buttons = (i / 7) & 0xF;
        in.touching = i % 5 == 0;
        in.touchX = i, in.touchY = i / 2;
        c->Run(in);
        if (other) other->Run({});
        h.push_back(c->MemoryHash());
        uint64_t p = 0;
        for (int k = 0; k < NdsConsole::kWidth * NdsConsole::kHeight; k++) p = p * 31 + c->Picture()[k];
        h.push_back(p);
    }
    return h;
}

static void SameEveryTime()
{
    for (const char* name : { "input", "turns", "pic3d" })
    {
        const auto alone = Hashes(name, 60);
        CHECK(alone == Hashes(name, 60), "%s: a second run differs", name);
        auto other = Start("moves");
        CHECK(alone == Hashes(name, 60, other.get()), "%s: differs beside another console", name);
        // two consoles on two threads, with every processor of this PC busy
        std::atomic<bool> stop{ false };
        std::vector<std::thread> load;
        for (unsigned i = 0; i < std::min(4u, std::max(1u, std::thread::hardware_concurrency())); i++)
            load.emplace_back([&] { while (!stop) {} });
        std::vector<uint64_t> a, b;
        std::thread t([&] { a = Hashes(name, 60); });
        b = Hashes(name, 60);
        t.join();
        stop = true;
        for (auto& l : load) l.join();
        CHECK(a == alone && b == alone, "%s: differs on a busy PC", name);
    }
    // off and on again
    auto c = Start("cpu");
    CHECK(RunUntilDone(*c), "cpu");
    c->Reset();
    CHECK(c->MemoryWord(kResults) != kDone, "memory kept over a reset");
    CHECK(RunUntilDone(*c) && Result(*c, 0) == kCpuAnswers[0], "after a reset");
}

static void Saves()
{
    auto c = Start("save");
    const uint64_t before = c->SaveMark();
    CHECK(RunUntilDone(*c), "save");
    CHECK(Result(*c, 0) == 0xFFFFFFFF && Result(*c, 1) == 0x1234, "new save %08x %08x", Result(*c, 0), Result(*c, 1));
    CHECK(c->SaveMark() != before, "the change wasn't told");
    // (what the console leaves of a cartridge's first 2 KB of code when they aren't valid)
    CHECK(c->MemoryWord(0x02000000) == 0xE7FFDEFF && c->MemoryWord(0x020007FC) == 0xE7FFDEFF, "the empty secure area became %08x", c->MemoryWord(0x02000000));
    const auto save = c->Save();
    CHECK(save.size() == 8192, "%zu bytes", save.size());
    c = Start("save", save);
    CHECK(RunUntilDone(*c), "save again");
    CHECK(Result(*c, 0) == 0x1234 && Result(*c, 1) == 0x1235, "old save %08x %08x", Result(*c, 0), Result(*c, 1));
    c->Reset();
    CHECK(RunUntilDone(*c) && Result(*c, 0) == 0x1235, "save after a reset %08x", Result(*c, 0));
    CHECK(Start("cpu")->Save().empty(), "a program without save memory has a save");
}

// A save from elsewhere is kept, whatever its size: a cartridge's sizes play, others are refused
static void SaveSizes()
{
    const auto rom = MakeRom("save");
    for (const size_t size : { 512, 8 << 10, 32 << 10, 64 << 10, 128 << 10, 256 << 10, 512 << 10, 1 << 20, 8 << 20 })
    {
        std::vector<uint8_t> old(size);
        for (size_t i = 0; i < size; i++) old[i] = (uint8_t)(i * 7 + i / 251);
        std::string error;
        auto c = NdsConsole::Open(rom, old, {}, error);
        CHECK(c && c->Save() == old && c->SaveKnown(), "%zu bytes: %s", size, error.c_str());
        if (!c) continue;
        for (int i = 0; i < 60; i++) c->Run({});
        const auto now = c->Save();
        CHECK(now.size() == size, "%zu bytes became %zu", size, now.size());
        // the program speaks with 2 bytes of address and says very little: enough for a save of that kind, not
        // enough against one that looks like another kind
        const bool own = size >= 8 << 10 && size <= 64 << 10;
        CHECK(c->SaveKnown() == own, "%zu bytes: known %d", size, c->SaveKnown());
        size_t changed = 0;
        for (size_t i = 0; i < size && i < now.size(); i++) changed += now[i] != old[i] && (i < 0x40 || i >= 0x44);
        CHECK(!own || (!changed && now[0x40] == (uint8_t)(old[0x40] + 1)), "%zu bytes: %zu changed elsewhere", size, changed);
    }
    for (const size_t size : { 1, 511, 513, 8191, 8193, 8192 + 122, 16 << 10, 2 << 20 })
    {
        std::string error;
        CHECK(!NdsConsole::Open(rom, std::vector<uint8_t>(size), {}, error) && error.find("left as it is") != std::string::npos, "%zu bytes: \"%s\"", size, error.c_str());
        CHECK(NdsConsole::Open(MakeRom("cpu"), std::vector<uint8_t>(size), {}, error), "a program without save memory cares about %zu bytes", size);
    }
}

int NdsSave_Test(int& checks);   // save_test.cpp
static void SaveChip() { s_failed += NdsSave_Test(s_checks); }

static void BadFiles()
{
    const auto refused = [](std::vector<uint8_t> d, const char* words, const char* what) {
        std::string error;
        const auto c = NdsConsole::Open(d, {}, {}, error);
        CHECK(!c && error.find(words) != std::string::npos, "%s: \"%s\"", what, error.c_str());
    };
    const auto rom = MakeRom("cpu"), game = MakeRom("save");
    const auto with = [](std::vector<uint8_t> d, size_t at, uint32_t v) { Put(d, at, v); return d; };
    refused({}, "isn't", "empty");
    refused(std::vector<uint8_t>(rom.begin(), rom.begin() + 0x800), "isn't", "short");
    refused(std::vector<uint8_t>(0x20000), "damaged", "zeros");
    refused(std::vector<uint8_t>(0x20000, 0xFF), "damaged", "ones");
    uint32_t seed = 12345;
    const auto spread = [&](std::vector<uint8_t> d, size_t from, size_t to) {
        for (size_t i = from; i < to; i++) seed = seed * 1664525 + 1013904223, d[i] = (uint8_t)(seed >> 24);
        return d;
    };
    const auto encrypted = spread(game, 0x4000, 0x4800);
    refused(encrypted, "encrypted", "encrypted");
    std::string error;
    CHECK(NdsConsole::Open(with(encrypted, 0x0C, 0x23232323), {}, {}, error), "homebrew's game code: %s", error.c_str());
    // homebrew may have its code right there, under its own game code or a made-up one, and be short
    for (const uint32_t gameCode : { 0x23232323u, 0x4541525Au })
        for (const uint32_t size : { 0x900u, 0u })
        {
            auto c = NdsConsole::Open(with(MakeRom("cpu", 0x4000, size), 0x0C, gameCode), {}, {}, error);
            CHECK(c && RunUntilDone(*c) && Result(*c, 0) == kCpuAnswers[0], "code at 0x4000, %08x, size %x: %s", gameCode, size, error.c_str());
        }
    refused(with(rom, 0x10, 0x00030000), "DSi", "DSi only");
    refused(with(rom, 0x20, 0xFFFFFE00), "damaged", "offset that wraps round");
    refused(with(rom, 0x20, 0x1FFFC), "damaged", "program past the end");
    refused(with(rom, 0x2C, 0xFFFFFFFF), "damaged", "huge program");
    refused(with(rom, 0x2C, 0x7FFFFFFF), "damaged", "large program");
    refused(with(rom, 0x28, 0x04000000), "damaged", "program over the hardware registers");
    refused(with(rom, 0x24, 0x08000000), "damaged", "start outside the program's memory");
    refused(with(rom, 0x30, 0x20001), "damaged", "second program's offset");
    refused(with(rom, 0x38, 0x03810000), "damaged", "second program's address");
    // a sound header around random code must not take the test down with it
    for (int n = 0; n < 40; n++)
    {
        const auto d = spread(rom, 0x200, rom.size());
        if (auto c = NdsConsole::Open(d, {}, {}, error))
            for (int i = 0; i < 3; i++) c->Run({});
    }
}

// ---- the family, with a made-up host
struct Host
{
    RaHost table = {};
    std::mutex lock;
    fs::path folder;
    int pictures = 0, soundFrames = 0, warnings = 0;
    bool shapeOk = true;
    uint32_t upper = 0, lower = 0;   // the last picture's first pixel on each screen
    std::atomic<uint32_t> buttons{ 0 };
    std::atomic<bool> finger{ false };
    float x = 0, y = 0;
};
static Host* s_host = nullptr;

static int HostPath(const RaHost*, RaPathKind, char* out, size_t size)
{
    const std::u8string p = s_host->folder.u8string();
    std::snprintf(out, size, "%s", (const char*)p.c_str());
    return RA_OK;
}
static int HostPresent(const RaHost*, const RaFrame* f)
{
    s_host->shapeOk &= f->struct_size == sizeof(RaFrame) && f->kind == RA_FRAME_CPU_BGRA8 && f->width == 256 && f->height == 384 && f->pitch == 1024 && f->pixels;
    s_host->upper = ((const uint32_t*)f->pixels)[0];
    s_host->lower = ((const uint32_t*)f->pixels)[256 * 192];
    s_host->pictures++;
    return RA_OK;
}
static int HostSound(const RaHost*, const RaAudioBlock* b)
{
    s_host->shapeOk &= b->format == RA_SAMPLES_S16 && b->channels == 2 && b->rate == 48000;
    s_host->soundFrames += (int)b->frames;
    return RA_OK;
}
static int HostPad(const RaHost*, uint32_t port, RaPad* p)
{
    p->connected = port == 0;
    p->buttons = (uint16_t)s_host->buttons;
    return RA_OK;
}
static int HostPointer(const RaHost*, uint32_t, RaPointer* p)
{
    p->valid = 1;
    p->x = s_host->x, p->y = s_host->y;
    p->buttons = s_host->finger ? 1 : 0;
    return RA_OK;
}
static void HostLog(const RaHost*, RaLogLevel level, const char*, const char* text)
{
    std::lock_guard g(s_host->lock);
    if (level >= RA_LOG_ERROR) std::printf("  log: %s\n", text);
}
static void HostNotice(const RaHost*, RaNoticeKind, const char*, const char*) { s_host->warnings++; }

static void SetEnv(const char* name, const char* value)
{
#ifdef _WIN32
    _putenv_s(name, value);
#else
    setenv(name, value, 1);
#endif
}

static void Family(const fs::path& folder)
{
    CHECK(!Nds_Family(RA_FAMILY_ABI + 1), "a newer host was accepted");
    const RaFamily* f = Nds_Family(RA_FAMILY_ABI);
    CHECK(f, "no family");
    if (!f) return;
    Host host;
    s_host = &host;
    host.folder = folder;
    host.table.struct_size = sizeof(RaHost);
    host.table.abi = RA_FAMILY_ABI;
    host.table.path = HostPath;
    host.table.present = HostPresent;
    host.table.audio_push = HostSound;
    host.table.pad = HostPad;
    host.table.pointer = HostPointer;
    host.table.log = HostLog;
    host.table.notice = HostNotice;

    const std::u8string dir = folder.u8string();
    RaGameInfo info = {};
    info.struct_size = sizeof(info);
    info.game_id = "ZRAE";
    info.console = "nds";
    info.core = "core_nds";
    info.install_dir = (const char*)dir.c_str();
    info.disc_image = info.game_code_lib = "";
    CHECK(f->probe(&host.table, &info) == 1, "not recognised");
    RaGameInfo wii = info;
    wii.console = "wii", wii.core = "core_gc_wii";
    CHECK(f->probe(&host.table, &wii) == 0, "took a Wii game");

    char err[256] = {};
    CHECK(!f->open(&host.table, &info, err, sizeof(err)) && err[0], "a missing file was opened");
    const auto put = [&](const char* name) {
        const auto rom = MakeRom(name);
        std::ofstream(folder / "game.nds", std::ios::binary).write((const char*)rom.data(), (std::streamsize)rom.size());
    };

    // at the console's own speed, with a pause
    SetEnv("RECOMP_NDS_CLOCK", "fixed");
    put("input");
    RaGame* g = f->open(&host.table, &info, err, sizeof(err));
    CHECK(g, "%s", err);
    if (!g) return;
    CHECK(f->state(g) == RA_STATE_STARTING, "state before the start");
    const auto t0 = std::chrono::steady_clock::now();
    std::thread run([&] { f->start(g); });
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    CHECK(f->state(g) == RA_STATE_RUNNING, "not running");
    f->pause(g, 1);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    const int held = host.pictures;
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    CHECK(host.pictures == held && f->state(g) == RA_STATE_PAUSED, "the pause doesn't hold");
    f->pause(g, 0);
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    f->reset(g);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    f->stop(g);
    run.join();
    const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    // (an upper limit only: a slow or busy PC may well make fewer)
    CHECK(host.pictures > 0 && host.pictures <= (int)(s * 60) + 2, "%d pictures in %.2f s: too fast", host.pictures, s);
    CHECK(host.soundFrames > 0 && host.shapeOk, "%d sound frames", host.soundFrames);

    // a save goes into its file, and the next start reads it
    SetEnv("RECOMP_NDS_FAST", "1");
    SetEnv("RECOMP_NDS_PICTURES", "120");
    put("save");
    for (const uint8_t want : { 0x34, 0x35 })
    {
        g = f->open(&host.table, &info, err, sizeof(err));
        CHECK(g, "%s", err);
        if (!g) return;
        f->start(g);
        std::ifstream in(folder / "ZRAE.sav", std::ios::binary);
        const std::vector<uint8_t> save{ std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
        CHECK(save.size() == 8192 && save[0x40] == want && save[0x41] == 0x12, "save file: %zu bytes, %02x", save.size(), save.size() > 0x40 ? save[0x40] : 0);
    }

    const auto onDisk = [&](const fs::path& p) {
        std::ifstream in(p, std::ios::binary);
        return std::vector<uint8_t>{ std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
    };
    const auto put2 = [&](const fs::path& p, const std::vector<uint8_t>& d) { std::ofstream(p, std::ios::binary).write((const char*)d.data(), (std::streamsize)d.size()); };
    const auto play = [&]() -> bool {
        g = f->open(&host.table, &info, err, sizeof(err));
        if (g) f->start(g);
        return g != nullptr;
    };
    const fs::path sav = folder / "ZRAE.sav", first = folder / "ZRAE.sav.first";
    // the save that was there before RecompArch wrote to it is kept, once
    CHECK(fs::file_size(first) == 8192 && onDisk(first)[0x40] == 0x34, "no copy of the first save");
    // a larger save stays that large; one of no known size, and one whose kind the program doesn't make clear, stay untouched
    for (const size_t size : { 64 << 10, 512 << 10, 70000 })
    {
        const std::vector<uint8_t> old(size, 0x5A);
        put2(sav, old);
        fs::remove(first);
        host.warnings = 0;
        CHECK(play() == (size != 70000), "a save of %zu bytes: %s", size, err);
        const auto now = onDisk(sav);
        CHECK(now.size() == size && now.back() == 0x5A && (now == old) == (size != 64 << 10), "a save of %zu bytes: %zu in the file", size, now.size());
        CHECK(size != 64 << 10 || onDisk(first) == old, "a save of %zu bytes: the copy", size);
        CHECK(host.warnings == (size == 512 << 10), "a save of %zu bytes: %d notices", size, host.warnings);
    }
    put2(sav, {});
    CHECK(!play() && std::strstr(err, "is empty"), "an empty save: \"%s\"", err);
    // a folder where a file should be is an answer, not the end of the program; what can't be written leaves nothing behind
    fs::remove(sav), fs::create_directory(sav);
    CHECK(!play() && std::strstr(err, "can't be read"), "a folder as the save: \"%s\"", err);
    fs::remove(sav), fs::remove(folder / "game.nds"), fs::create_directory(folder / "game.nds");
    CHECK(!play() && std::strstr(err, "can't be read"), "a folder as the game: \"%s\"", err);
    fs::remove(folder / "game.nds");
    put("save");
#ifndef _WIN32
    // a link stays a link, and the file it leads to gets the save
    fs::create_directory(folder / "far");
    put2(folder / "far" / "x.sav", std::vector<uint8_t>(8192, 0xFF));
    fs::create_symlink(fs::path("far") / "x.sav", sav);
    CHECK(play() && fs::is_symlink(sav) && onDisk(folder / "far" / "x.sav")[0x40] == 0x34, "a save that is a link");
    fs::remove(sav), fs::remove_all(folder / "far");
#endif
#ifndef _WIN32
    const std::string longId(300, 'x');   // (a name no file can have: the question itself fails)
    RaGameInfo odd = info;
    odd.game_id = longId.c_str();
    CHECK(!f->open(&host.table, &odd, err, sizeof(err)) && std::strstr(err, "can't be looked for"), "a failed question: \"%s\"", err);
#endif
    fs::remove(sav), fs::remove(first);

    // every button of the pad, and the finger where the pointer is, reach the program
    SetEnv("RECOMP_NDS_PICTURES", "10");
    put("input");
    const std::pair<uint32_t, uint32_t> kPad[] = {
        { 0x1000, NdsConsole::kA }, { 0x2000, NdsConsole::kB }, { 0x4000, NdsConsole::kX }, { 0x8000, NdsConsole::kY },
        { 0x0100, NdsConsole::kL }, { 0x0200, NdsConsole::kR }, { 0x0010, NdsConsole::kStart }, { 0x0020, NdsConsole::kSelect },
        { 0x0001, NdsConsole::kUp }, { 0x0002, NdsConsole::kDown }, { 0x0004, NdsConsole::kLeft }, { 0x0008, NdsConsole::kRight },
        { 0x000C, 0 }, { 0x0003, 0 },   // (both ways at once: neither)
    };
    for (const auto& [pad, want] : kPad)
    {
        host.buttons = pad;
        g = f->open(&host.table, &info, err, sizeof(err));
        CHECK(g, "%s", err);
        if (!g) return;
        f->start(g);
        CHECK(Shown(host.upper) == want && Shown(host.lower) == 0, "pad %04x shows %04x, %04x", pad, Shown(host.upper), Shown(host.lower));
    }
    host.buttons = 0;
    host.finger = true;
    for (const bool lowerHalf : { true, false })
    {
        host.x = (100.5f / 256) * 2 - 1, host.y = (lowerHalf ? -1.0f : 1.0f) * (50.5f / 192);
        auto direct = Start("input");
        NdsConsole::Input in;
        in.touching = lowerHalf;
        in.touchX = 100, in.touchY = 50;
        for (int i = 0; i < 10; i++) direct->Run(in);
        g = f->open(&host.table, &info, err, sizeof(err));
        CHECK(g, "%s", err);
        if (!g) return;
        f->start(g);
        CHECK(Shown(host.lower) == Shown(direct->Picture()[256 * 192]) && (Shown(host.lower) != 0) == lowerHalf, "the finger shows %04x", Shown(host.lower));
    }
    CHECK(host.warnings == 0, "%d notices", host.warnings);
    s_host = nullptr;   // (the games are left as they are: a family has no close, the program ends)
}

int main(int argc, char** argv)
{
    const fs::path folder = (argc > 1 ? fs::path(argv[1]) : fs::temp_directory_path()) / "recomparch_nds_test";
    std::error_code ec;
    fs::create_directories(folder, ec);
    for (const char* n : { "game.nds", "ZRAE.sav", "ZRAE.sav.new", "ZRAE.sav.first" }) fs::remove(folder / n, ec);
    const std::pair<const char*, std::function<void()>> parts[] = {
        { "answers", Answers }, { "pictures", Pictures }, { "buttons and touch", ButtonsAndTouch }, { "sound", SoundTone },
        { "same every time", SameEveryTime }, { "saves", Saves }, { "save chip", SaveChip }, { "save sizes", SaveSizes }, { "bad files", BadFiles },
        { "family", [&] { Family(folder); } },
    };
    for (const auto& [name, part] : parts)
    {
        const int before = s_failed;
        const auto t = std::chrono::steady_clock::now();
        part();
        std::printf("%-18s %s (%.1f s)\n", name, s_failed == before ? "ok" : "FAILED",
                    std::chrono::duration<double>(std::chrono::steady_clock::now() - t).count());
        std::fflush(stdout);
    }
    for (const char* n : { "game.nds", "ZRAE.sav", "ZRAE.sav.first" }) fs::remove(folder / n, ec);
    std::printf("%d checks, %d failed\n", s_checks, s_failed);
    return s_failed ? 1 : 0;
}
