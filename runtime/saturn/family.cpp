// SPDX-License-Identifier: GPL-3.0-or-later
// The Saturn as a console family (runtime/family/family.h): a library beside the program, which gives the host finished
// pictures and sound and takes pads and settings from it. It plays discs (disc.h) and program files (saturn.h, ReadProgram).
#include "family/family.h"
#include "platform/library_check.h"
#include "platform/save_file.h"
#include "platform/save_rest.h"
#include "saturn.h"
#include "bios.h"
#include "saturn_settings.h"
#include "disc.h"
#include "sh2_code.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace fs = std::filesystem;

// One of the console's memories as a file.
struct SaveFile
{
    std::string kept;       // what the file held when the game was opened
    bool there = false;
    bool keep_first = false; // the file can't be used, and couldn't be renamed yet: nothing is written over it
    std::string due;        // what couldn't be written yet
    bool told = false;      // the player knows
    bool spoiled = false;   // the game itself destroyed the memory while it ran
    // While the game runs, its memory may be without a format: destroyed, or the game is formatting it itself and slowly. Nothing is
    // written then (WriteMemories)
    bool broken = false, told_broken = false;
    std::chrono::steady_clock::time_point broken_since{};
    bool anew = false;      // the memory has a format again, the file is from before that: it gets another name first
    std::vector<uint8_t> good; // the memory as it was last loaded or saved (not the clock's)
};

struct RaGame
{
    const RaHost* host = nullptr;
    saturn::Program program;
    fs::path saves, backups;
    SaveFile files[saturn::kSaveKinds];
    // When the memories are written: after half a second of quiet. One the game never leaves alone: after 20 seconds, then every five,
    // because a long save looks the same at first, and what is written earlier would be half of it. (As the small consoles')
    SaveWatch watch{ 1200, 300 };
    SavePatience patience; // how long a write may wait for another program that has the file open
    std::chrono::steady_clock::time_point next_try{};
    std::atomic<bool> stop{ false }, paused{ false }, reset{ false };
    std::atomic<int> state{ RA_STATE_STARTING };
    std::mutex lock;
    std::condition_variable changed; // paused, stop, ended
    bool ended = false;
    bool compiled = false; // compiled code is there
    uint64_t frames = 0;   // frames since the console last started (its instruction counts start again then too)
};

namespace saturn_family {
// When the log says how much of the game ran as compiled code: at frame 600 and each time the count doubles (1200, 2400,
// 4800, ...). The share is counted from the start, so one line at 600 frames (still the logos) says little about a game
// played for minutes; doubling keeps a long run's log short. The machine test checks the rule.
bool ShareDue(uint64_t frames);
// Whether a file holds a disc image, and not a program. An installed program is called rom.bin (runtime/install/rom_games.h), so
// the name says nothing about it, and with its symbols an ELF file can be larger than the console's memory: `first`, the
// file's first four bytes, decides. List files and packed images are known by their endings; plain code as a .bin has nothing that names
// it, but is never bigger than the two work RAMs.
bool IsDiscFile(const fs::path& file, uintmax_t size, const std::string& first);
bool IsDiscFile(const fs::path& file, uintmax_t size, const std::string& first)
{
    if (first == "\x7F" "ELF") return false;
    if (first == std::string("\0\xFF\xFF\xFF", 4)) return true;   // (a CD's whole sectors begin with this, however small the disc)
    std::string ext = file.extension().string();
    for (char& c : ext) if (c >= 'A' && c <= 'Z') c += 32;
    return ext == ".cue" || ext == ".chd" || ext == ".iso" || ((ext == ".bin" || ext == ".img") && size > (2u << 20) + 0x10000);
}
bool ShareDue(uint64_t frames) { return frames >= 600 && frames % 600 == 0 && ((frames / 600) & (frames / 600 - 1)) == 0; }
} // namespace saturn_family

namespace {

fs::path Utf8(const char* text) { return fs::path(reinterpret_cast<const char8_t*>(text)); }

void Say(RaGame* g, RaLogLevel level, const char* text) { g->host->log(g->host, level, "saturn", text); }

std::string Setting(const RaHost* host, const char* key)
{
    const char* v = host->setting(host, key);
    return v ? v : "";
}

const char* SaveName(saturn::SaveKind kind)
{
    switch (kind)
    {
    case saturn::SaveKind::Internal: return "backup.bkr";      // (Mednafen's endings: same contents)
    case saturn::SaveKind::Cartridge: return "cartridge.bcr";
    default: return "clock.smpc";
    }
}

void Tell(RaGame* g, const std::string& text)
{
    if (g->host->notice) g->host->notice(g->host, RA_NOTICE_WARNING, "Saves", text.c_str());
}

// Reads one memory's file before the console starts. False: it is there and can't be read, even after a moment. Then the
// game isn't started: it would find no saves, and write an empty memory over the player's.
bool ReadSave(RaGame* g, saturn::SaveKind kind)
{
    SaveFile& f = g->files[int(kind)];
    fs::path file = g->saves / SaveName(kind);
    // (a save that couldn't take its place last time, because another program had the old one open)
    bool waiting = false;
    for (const SaveFileFound& s : SaveFile_Recover(file))
    {
        const std::u8string name = s.file.filename().u8string();
        const std::string text = s.state == SaveFileFound::NotUsed
                                     ? std::string("A save couldn't be put in its place last time, and ") + SaveName(kind) + " was changed since. The changed file is used; the other is now " + std::string(name.begin(), name.end()) + "."
                                     : std::string("Another program had ") + SaveName(kind) + " open last time. The newer save it kept from its place is used now.";
        Say(g, RA_LOG_WARN, text.c_str());
        if (kind != saturn::SaveKind::Clock) Tell(g, text);
        if (s.state == SaveFileFound::Waiting) file = s.file, waiting = true;
    }
    for (int tries = 0; tries < 10; tries++)
    {
        if (tries) std::this_thread::sleep_for(std::chrono::milliseconds(100));
        std::error_code ec;
        const fs::file_status status = fs::status(file, ec);
        if (status.type() == fs::file_type::not_found)
        {
            if (fs::symlink_status(file, ec).type() == fs::file_type::symlink) continue; // (a link to a place that isn't there now)
            return true;
        }
        if (status.type() != fs::file_type::regular) continue;
        const auto size = fs::file_size(file, ec);
        if (ec) continue;
        // (a file far too big is no save of ours; its start is enough to see that)
        std::string bytes(size_t(std::min<uintmax_t>(size, 1u << 20)), '\0');
        std::FILE* in = SaveFile_Open(file, "rb");
        if (!in) continue;
        const bool whole = std::fread(bytes.data(), 1, bytes.size(), in) == bytes.size();
        std::fclose(in);
        if (!whole) continue;
        if (waiting) f.due = bytes; // (it still has to get to its place)
        f.kept = std::move(bytes);
        f.there = true;
        return true;
    }
    return false;
}

// Gives a file that can't be used another name, one that is free. It is the player's to repair or bring back. True: there is
// nothing in the way any more, also when somebody else took the file away.
bool SetAside(RaGame* g, saturn::SaveKind kind)
{
    SaveFile& f = g->files[int(kind)];
    const fs::path file = g->saves / SaveName(kind);
    std::error_code ec;
    if (fs::symlink_status(file, ec).type() == fs::file_type::not_found) { f.keep_first = false; return true; }
    for (int n = 1; n < 1000; n++)
    {
        const fs::path to = g->saves / (file.stem().string() + (f.anew ? ".before" : ".damaged") + std::to_string(n) + file.extension().string());
        const fs::file_type there = fs::symlink_status(to, ec).type();
        if (there == fs::file_type::none) return false; // (the folder can't be asked)
        if (there != fs::file_type::not_found) continue;
        if (!SaveFile_Rename(file, to, nullptr, g->patience.Wait(f.told))) return false;
        f.keep_first = false;
        const std::string text = f.anew ? std::string("The game's save memory was without a format for a while. The file with the saves from before that (") + SaveName(kind)
                                              + ") is kept as " + to.filename().string() + "."
                                 : f.spoiled ? std::string("The game has damaged its saves' memory, which is empty after the reset. The file with the saves (")
                                                 + SaveName(kind) + ") is kept as " + to.filename().string() + "."
                                           : std::string("The file with this game's saves (") + SaveName(kind) + ") is damaged and can't be used. It is kept as "
                                                 + to.filename().string() + "; the game starts with an empty memory.";
        f.anew = false;
        Say(g, RA_LOG_WARN, text.c_str());
        if (kind != saturn::SaveKind::Clock) Tell(g, text); // (the clock's holds nothing of the player's)
        return true;
    }
    return false;
}

// SetAside, and if it doesn't work, the player hears what that means.
void PutAway(RaGame* g, saturn::SaveKind kind)
{
    if (SetAside(g, kind)) return;
    const std::string text = std::string("The file with this game's saves (") + SaveName(kind) + ") can't be used, and it can't be renamed either. It stays as it is. "
                             "The game has an empty memory, and nothing it saves is written until that file can be renamed. Is the folder locked?";
    Say(g, RA_LOG_WARN, text.c_str());
    if (kind != saturn::SaveKind::Clock) Tell(g, text);
    g->files[int(kind)].told = true;
}

bool LoadSave(void* user, saturn::SaveKind kind, void* data, size_t size)
{
    RaGame* g = static_cast<RaGame*>(user);
    SaveFile& f = g->files[int(kind)];
    if (!f.there) return false;
    const std::string kept = std::move(f.kept);
    if (kept.size() == size && saturn::SaveUsable(kind, kept.data(), size))
    {
        std::memcpy(data, kept.data(), size);
        return true;
    }
    f.due.clear();
    f.keep_first = true;
    PutAway(g, kind);
    return false;
}

// Before a reset: the BIOS empties a memory that has lost its format, and that would go over what the disk still has of it.
void KeepSpoiled(RaGame* g)
{
    for (const saturn::SaveKind kind : { saturn::SaveKind::Internal, saturn::SaveKind::Cartridge })
    {
        if (saturn::MemoryFormatted(kind)) continue;
        SaveFile& f = g->files[int(kind)];
        f.spoiled = f.keep_first = true;
        f.broken = f.anew = false;
        PutAway(g, kind);
    }
}

// Writes what is due, whole or not at all (platform/save_file.h). What can't be written stays due; what another program blocks is also
// kept beside the old file, for the next start.
void WriteDue(RaGame* g, saturn::SaveKind kind)
{
    SaveFile& f = g->files[int(kind)];
    if (f.due.empty()) return;
    const SaveWriting writing;   // (the old file aside and the new one in its place belong together: platform/save_gate.h)
    std::string why = "the file from before can't be renamed";
    // (the game stands still while another program is waited for: only the first time for long)
    if ((!f.keep_first || SetAside(g, kind)) &&
        SaveFile_Replace(g->saves / SaveName(kind), f.due.data(), f.due.size(), &why, { .keep = true, .wait_ms = g->patience.Wait(f.told) }))
    {
        f.due.clear();
        if (f.told) Say(g, RA_LOG_INFO, (std::string(SaveName(kind)) + " is written now").c_str());
        const bool waited = f.told && kind != saturn::SaveKind::Clock;
        f.told = false;
        const auto waits = [&](saturn::SaveKind k) { return !g->files[int(k)].due.empty(); };
        if (waited && !waits(saturn::SaveKind::Internal) && !waits(saturn::SaveKind::Cartridge)) Tell(g, "The game's saves are written now.");
        return;
    }
    g->next_try = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    if (f.told) return;
    f.told = true;
    Say(g, RA_LOG_ERROR, (std::string("the console's memory could not be saved to ") + SaveName(kind) + " (tried again every second): " + why).c_str());
    if (kind != saturn::SaveKind::Clock)
        Tell(g, std::string("This game's saves can't be written to ") + SaveName(kind) + ": " + why + ". RecompArch keeps trying while the game runs.");
}

void WriteAllDue(RaGame* g)
{
    const SaveWriting writing;
    for (int k = 0; k < saturn::kSaveKinds; k++) WriteDue(g, saturn::SaveKind(k));
}

void StoreSave(void* user, saturn::SaveKind kind, const void* data, size_t size)
{
    RaGame* g = static_cast<RaGame*>(user);
    SaveFile& f = g->files[int(kind)];
    f.due.assign(static_cast<const char*>(data), size);
    if (kind != saturn::SaveKind::Clock) f.good.assign(static_cast<const uint8_t*>(data), static_cast<const uint8_t*>(data) + size);
    WriteDue(g, kind);
}

// The game is over: the last tries, in what is left of its two seconds.
void WriteLast(RaGame* g)
{
    const auto open = [&] { return std::any_of(std::begin(g->files), std::end(g->files), [](const SaveFile& f) { return !f.due.empty(); }); };
    while (open() && g->patience.Left())
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(std::min(100, g->patience.Left())));
        WriteAllDue(g);
    }
    for (int k = 0; k < saturn::kSaveKinds; k++)
        if (!g->files[k].due.empty()) Say(g, RA_LOG_ERROR, (std::string(SaveName(saturn::SaveKind(k))) + " could not be written: what the game saved last is lost").c_str());
}

// The game's compiled code (tools/saturn_sh2.py --library), or nullptr with the reason. It stays loaded to the program's
// end. Whether it fits the program needs no check here: each piece is compared with memory before it runs (sh2_run.inc).
const saturn::SatLibrary* LoadCode(const char* file, std::string& why)
{
    using Get = const saturn::SatLibrary* (*)();
    // (Linux' loader takes a library cut short without a word: library_check.h)
    if (const std::string problem = LibraryFile_Problem(Utf8(file)); !problem.empty()) { why = "it is damaged (" + problem + "). Build it again"; return nullptr; }
#ifdef _WIN32
    const HMODULE module = LoadLibraryW(Utf8(file).wstring().c_str());
    if (!module) { why = "Windows error " + std::to_string(GetLastError()); return nullptr; }
    const Get get = reinterpret_cast<Get>(reinterpret_cast<void*>(GetProcAddress(module, "saturn_code")));
#else
    void* module = dlopen(file, RTLD_NOW | RTLD_LOCAL);
    if (!module) { const char* text = dlerror(); why = text ? text : "?"; return nullptr; }
    const Get get = reinterpret_cast<Get>(dlsym(module, "saturn_code"));
#endif
    if (!get) why = "it holds no Saturn code";
    return get ? get() : nullptr;
}

// How much of what the game ran was compiled: for the log, to see what the finder missed.
void SayCompiled(RaGame* g)
{
    const saturn::Counts c = saturn::CountInstructions();
    char text[200];
    double share[2];
    for (int n = 0; n < 2; n++) share[n] = 100.0 * double(c.compiled[n]) / double(std::max<uint64_t>(1, c.compiled[n] + c.interpreted[n]));
    std::snprintf(text, sizeof text, "after %llu frames, compiled code did %.2f %% of the first processor's instructions and %.2f %% of the second's",
                  (unsigned long long)g->frames, share[0], share[1]);
    Say(g, RA_LOG_INFO, text);
}

// The host's pad (an Xbox 360 controller's layout) as the Saturn's six-button pad.
uint16_t Buttons(const RaPad& p)
{
    static const struct { uint16_t host, console; } kMap[] = {
        { 0x0001, saturn::kUp }, { 0x0002, saturn::kDown }, { 0x0004, saturn::kLeft }, { 0x0008, saturn::kRight }, { 0x0010, saturn::kStart },
        { 0x1000, saturn::kA }, { 0x2000, saturn::kB }, { 0x0200, saturn::kC }, { 0x4000, saturn::kX }, { 0x8000, saturn::kY }, { 0x0100, saturn::kZ },
    };
    uint16_t b = 0;
    for (const auto& m : kMap)
        if (p.buttons & m.host) b |= m.console;
    if (p.lt > 64) b |= saturn::kL;
    if (p.rt > 64) b |= saturn::kR;
    constexpr int kFar = 16000; // the stick as directions
    if (p.ly > kFar) b |= saturn::kUp;
    if (p.ly < -kFar) b |= saturn::kDown;
    if (p.lx < -kFar) b |= saturn::kLeft;
    if (p.lx > kFar) b |= saturn::kRight;
    for (const uint16_t both : { uint16_t(saturn::kUp | saturn::kDown), uint16_t(saturn::kLeft | saturn::kRight) })
        if ((b & both) == both) b &= uint16_t(~both); // (no real pad does it)
    return b;
}

// Both memories behind each other, for the watch: a game may use either
std::vector<uint8_t> Memories()
{
    std::vector<uint8_t> all = saturn::SaveMemory(saturn::SaveKind::Internal);
    const std::vector<uint8_t> cartridge = saturn::SaveMemory(saturn::SaveKind::Cartridge);
    all.insert(all.end(), cartridge.begin(), cartridge.end());
    return all;
}

// Is there anything behind the format's name in this memory?
bool HoldsSaves(saturn::SaveKind kind, const std::vector<uint8_t>& memory)
{
    const size_t block = kind == saturn::SaveKind::Internal ? saturn::kInternalBlock : saturn::kCartridgeBlock;
    return memory.size() > block && std::any_of(memory.begin() + ptrdiff_t(block), memory.end(), [](uint8_t b) { return b != 0; });
}

// Says that a memory without a format isn't written, once it has been so for a while: a game that formats it itself is soon through
void TellBroken(RaGame* g, std::chrono::seconds after)
{
    for (const saturn::SaveKind kind : { saturn::SaveKind::Internal, saturn::SaveKind::Cartridge })
    {
        SaveFile& f = g->files[int(kind)];
        if (!f.broken || f.told_broken || std::chrono::steady_clock::now() - f.broken_since < after || saturn::MemoryFormatted(kind)) continue;
        f.told_broken = true;
        std::string text = std::string("The game's save memory (") + SaveName(kind) + ") has no format that a later start could use, so it isn't written now.";
        if (HoldsSaves(kind, f.good)) text += " The file with the saves from before stays as it is.";
        Say(g, RA_LOG_WARN, text.c_str());
        Tell(g, text);
    }
}

// A memory without a format isn't written: no start could use it, and the file still holds the player's saves. When it has one again, the
// file from before gets another name first: the game may have formatted the memory, and then nothing in it is the player's.
void WriteMemories(RaGame* g)
{
    const SaveWriting writing;   // (the console's memory and the cartridge's)
    for (const saturn::SaveKind kind : { saturn::SaveKind::Internal, saturn::SaveKind::Cartridge })
    {
        SaveFile& f = g->files[int(kind)];
        if (!saturn::MemoryFormatted(kind))
        {
            saturn::DropChange(kind);
            if (!f.broken) f.broken_since = std::chrono::steady_clock::now();
            f.broken = true;
        }
        else if (f.broken)
        {
            f.broken = f.told_broken = false;
            if (HoldsSaves(kind, f.good) && saturn::SaveMemory(kind) != f.good) f.keep_first = f.anew = true;
        }
    }
    saturn::SaveChanges();
    g->watch.Written(saturn::SaveMark());
}

// The game ends or is reset, maybe in the middle of a save: the console runs on, unseen and silent, until that is through, for two seconds
// at most. What isn't through then is not put over the good file but kept beside the backups, and the memory is again what the file holds.
// run_on: false after an error, when the console can't. reset: the player isn't told here of a memory without a format, KeepSpoiled comes
// next and says what becomes of the file.
void Settle(RaGame* g, bool run_on, bool reset)
{
    g->patience.Ending();
    for (uint32_t port = 0; port < 2; port++) // (connected as they are, but no button held)
    {
        RaPad pad{};
        pad.struct_size = sizeof(pad);
        saturn::SetPad(port, g->host->pad(g->host, port, &pad) == RA_OK && pad.connected, 0);
    }
    const SaveWatch::End end = g->watch.Rest(saturn::SaveMark, Memories, [] { saturn::Frame f; saturn::RunFrame(f); }, run_on ? g->patience.Left() : 0);
    if (end == SaveWatch::End::Unfinished)
        Say(g, RA_LOG_WARN, "the game was still changing its saves after two seconds: the last whole ones stay");
    const SaveWriting writing;   // (what is kept beside the backups, and the memories)
    for (const saturn::SaveKind kind : { saturn::SaveKind::Internal, saturn::SaveKind::Cartridge })
    {
        if (end != SaveWatch::End::Unfinished) continue;
        SaveFile& f = g->files[int(kind)];
        const std::vector<uint8_t> memory = saturn::SaveMemory(kind);
        if (memory != f.good) Tell(g, SaveUnfinished_Keep(g->backups, g->saves / SaveName(kind), memory));
        saturn::PutSaveMemory(kind, f.good);
    }
    WriteMemories(g);
    if (!reset) TellBroken(g, std::chrono::seconds(0));
    if (end == SaveWatch::End::Unfinished) g->watch.Begin(saturn::SaveMark());
}

void Play(RaGame* g)
{
    using Clock = std::chrono::steady_clock;
    const RaHost* host = g->host;
    saturn::Start(g->program);
    g->state = RA_STATE_RUNNING;
    Clock::time_point due = Clock::now();
    g->frames = 0;
    while (!g->stop)
    {
        if (g->paused)
        {
            // (a paused program may be ended without a word: Android does. So what has rested is written now, and what hasn't when the
            // game goes on or ends: it isn't run on here, because the player is still in it)
            if (g->watch.Rest(saturn::SaveMark, Memories, [] {}, 0) == SaveWatch::End::Write) WriteMemories(g);
            std::unique_lock<std::mutex> l(g->lock);
            g->state = RA_STATE_PAUSED;
            g->changed.notify_all();
            while (!g->changed.wait_for(l, std::chrono::seconds(1), [&] { return !g->paused || g->stop; }))
            {
                l.unlock();
                WriteAllDue(g);
                l.lock();
            }
            g->state = RA_STATE_RUNNING;
            due = Clock::now();
            continue;
        }
        if (g->reset.exchange(false))
        {
            Settle(g, true, true);
            if (g->stop) break; // (with what is left of the two seconds)
            g->patience.GoesOn();
            KeepSpoiled(g);
            saturn::Start(g->program);
            g->frames = 0; // (Start counts the instructions from 0 again)
        }
        for (uint32_t port = 0; port < 2; port++) // (more with the multitap, once the host has more ports)
        {
            RaPad pad{};
            pad.struct_size = sizeof(pad);
            const bool there = host->pad(host, port, &pad) == RA_OK && pad.connected;
            saturn::SetPad(port, there, there ? Buttons(pad) : 0);
        }
        saturn::Frame f;
        saturn::RunFrame(f);
        if (g->compiled && saturn_family::ShareDue(++g->frames)) SayCompiled(g); // (closing the hub's window ends the program before Start can say it)
        if (Clock::now() >= g->next_try) WriteAllDue(g);
        const uint64_t mark = saturn::SaveMark();
        g->watch.Look(mark, Memories);
        if (g->watch.Due(mark)) WriteMemories(g);
        TellBroken(g, std::chrono::seconds(10));

        RaAudioBlock sound{};
        sound.struct_size = sizeof(sound);
        sound.format = RA_SAMPLES_S16;
        sound.samples = f.sound;
        sound.frames = f.sound_frames;
        sound.channels = 2;
        sound.rate = 44100;
        if (f.sound_frames) host->audio_push(host, &sound);

        RaFrame picture{};
        picture.struct_size = sizeof(picture);
        picture.kind = RA_FRAME_CPU_BGRA8;
        picture.width = f.width;
        picture.height = f.height;
        picture.aspect = f.aspect;
        picture.pixels = f.pixels;
        picture.pitch = f.pitch * 4;
        picture.done_us = uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(Clock::now().time_since_epoch()).count());
        host->present(host, &picture);

        // the console's own speed; after a long stop (the computer slept, say) it doesn't try to catch up
        due += std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(f.seconds));
        const Clock::time_point now = Clock::now();
        if (now > due + std::chrono::milliseconds(100)) due = now;
        if (due > now + std::chrono::milliseconds(2)) std::this_thread::sleep_until(due - std::chrono::milliseconds(2));
        while (Clock::now() < due) std::this_thread::yield();
    }
    Settle(g, true, false);
}

// ---- the table's functions ----------------------------------------------------------------------

std::atomic<bool> s_opened{ false }; // Mednafen's state is global: one game at a time

int Probe(const RaHost*, const RaGameInfo* game) { return game->console && !std::strcmp(game->console, "saturn") ? 1 : 0; }

// The console for this game: what the player set, and for a disc what it asks for. False: `error`.
bool Configure(RaGame* g, const saturn::DiscStart* disc, saturn::Config& config, std::string& error)
{
    const auto number = [](const std::string& s) { return std::atoi(s.c_str()); };
    const std::string region = Setting(g->host, "saturn.region"), television = Setting(g->host, "saturn.television"),
                      cartridge = Setting(g->host, "saturn.cartridge");
    config.area = region.size() == 1 && std::strchr("JTUBKAEL", region[0]) ? region[0] : disc ? saturn::PreferredArea(disc->areas) : 0;
    config.pal = television == "50" || (television != "60" && saturn::AreaIs50Hz(config.area));
    config.cartridge_mb = number(cartridge);
    const saturn::GameNeeds needs = disc ? saturn::NeedsOf(*disc) : saturn::GameNeeds{};
    config.cache = Setting(g->host, "saturn.full_cache") == "1" ? saturn::Config::Cache::Full : needs.cache;
    config.quirks = needs.quirks;
    if (!disc) return true;
    if (!needs.other_cartridge.empty())
    {
        error = "this game needs " + needs.other_cartridge + ", which RecompArch can't play with yet";
        return false;
    }
    if (needs.cartridge_mb && !config.cartridge_mb) config.cartridge_mb = needs.cartridge_mb; // (the player's choice stays, if it is one)
    config.master_stack = disc->master_stack;
    config.slave_stack = disc->slave_stack;
    std::string text = "disc: " + disc->title + " (" + disc->product + " " + disc->version + "), regions " + (disc->areas.empty() ? "?" : disc->areas) + ", disc "
                       + std::to_string(disc->number) + " of " + std::to_string(disc->count) + ", first program " + disc->file;
    Say(g, RA_LOG_INFO, text.c_str());
    text = std::string("console: region ") + (config.area ? config.area : '-') + (config.pal ? ", 50 Hz" : ", 60 Hz") + ", cartridge "
           + (config.cartridge_mb ? std::to_string(config.cartridge_mb) + " MB" : "for saves") + ", cache "
           + (config.cache == saturn::Config::Cache::Full ? "exact" : config.cache == saturn::Config::Cache::Bypass ? "bypassed" : "for data");
    Say(g, RA_LOG_INFO, text.c_str());
    if (config.area && !disc->areas.empty() && disc->areas.find(config.area) == std::string::npos)
        Say(g, RA_LOG_WARN, "the disc isn't made for the region that is set: the game may refuse to run");
    return true;
}

RaGame* Open(const RaHost* host, const RaGameInfo* game, char* err, size_t err_size)
{
    const auto fail = [&](const std::string& why) -> RaGame* {
        if (err && err_size) std::snprintf(err, err_size, "%s", why.c_str());
        return nullptr;
    };
    if (s_opened) return fail("a Saturn game is already open");
    fs::path file;
    std::error_code ec;
    if (game->disc_image && *game->disc_image) file = Utf8(game->disc_image);
    else if (game->install_dir)
        for (const char* name : { "program.elf", "program.bin" })
            if (file.empty() && fs::is_regular_file(Utf8(game->install_dir) / name, ec)) file = Utf8(game->install_dir) / name;
    if (file.empty()) return fail("there is no disc or program file to play");
    const auto size = fs::file_size(file, ec);
    if (ec) return fail("the file could not be opened");

    auto g = std::make_unique<RaGame>();
    g->host = host;
    std::string error;
    std::shared_ptr<saturn::DiscImage> disc;
    saturn::DiscStart start;
    std::string first(4, '\0');
    std::ifstream(file, std::ios::binary).read(first.data(), 4);
    if (saturn_family::IsDiscFile(file, size, first))
    {
        disc = saturn::OpenDiscFile(file, error);
        if (!disc || !saturn::ReadDiscStart(*disc, start, error)) return fail(error);
        g->program = std::move(start.program);
    }
    else
    {
        std::ifstream in(file, std::ios::binary);
        const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), {});
        if (!saturn::ReadProgram(bytes, g->program, error)) return fail(error);
    }
    char saves[4096];
    if (host->path(host, RA_PATH_SAVES, saves, sizeof saves) != RA_OK) return fail("there is no folder for saves");
    g->saves = Utf8(saves);
    g->backups = (host->path(host, RA_PATH_GAME, saves, sizeof saves) == RA_OK && *saves ? Utf8(saves) : g->saves) / "save_backups";

    saturn::Config config;
    if (!Configure(g.get(), disc ? &start : nullptr, config, error)) return fail(error);
    for (const saturn::SaveKind kind : { saturn::SaveKind::Internal, saturn::SaveKind::Cartridge, saturn::SaveKind::Clock })
    {
        if (kind == saturn::SaveKind::Cartridge && config.cartridge_mb) continue; // (another cartridge sits there)
        if (!ReadSave(g.get(), kind))
            return fail(std::string("the file with this game's saves (") + SaveName(kind) + ") can't be read. Close other programs that use it, then try again");
    }
    saturn::Callbacks calls{};
    calls.user = g.get();
    calls.log = [](void* user, bool warning, const char* text) { Say(static_cast<RaGame*>(user), warning ? RA_LOG_WARN : RA_LOG_INFO, text); };
    calls.load = LoadSave;
    calls.save = StoreSave;
    try { saturn::Open(config, calls); }
    catch (const std::exception& e) { return fail(e.what()); }
    s_opened = true;
    for (const saturn::SaveKind kind : { saturn::SaveKind::Internal, saturn::SaveKind::Cartridge }) g->files[int(kind)].good = saturn::SaveMemory(kind);
    g->watch.Begin(saturn::SaveMark());
    if (disc)
    {
        try { saturn::InsertDisc(disc); }
        catch (const std::exception& e)
        {
            saturn::Close();
            s_opened = false;
            return fail(e.what());
        }
    }
    if (Setting(host, "saturn.compiled") == "0") Say(g.get(), RA_LOG_INFO, "compiled code: switched off in the settings");
    else if (game->game_code_lib && *game->game_code_lib)
    {
        std::string why;
        const saturn::SatLibrary* code = LoadCode(game->game_code_lib, why);
        g->compiled = code && saturn::UseCode(code);
        if (code && !g->compiled) why = "it was built for another version of RecompArch. Build it again";
        if (!g->compiled) Say(g.get(), RA_LOG_WARN, ("the game's compiled code can't be used, it runs interpreted: " + why).c_str());
    }
    return g.release();
}

// Runs the game to its end. The console has a thread of its own, so that a slow window never slows it.
int Start(RaGame* g)
{
    std::thread console([g] {
        try { Play(g); }
        catch (const std::exception& e)
        {
            Say(g, RA_LOG_ERROR, e.what());
            Settle(g, false, false); // (a save it was in the middle of isn't whole)
        }
        if (g->compiled) SayCompiled(g);
        saturn::Close();
        saturn::RemoveDisc();
        WriteLast(g);
        s_opened = false;
        std::lock_guard<std::mutex> l(g->lock);
        g->state = RA_STATE_STOPPING;
        g->ended = true;
        g->changed.notify_all();
    });
    for (std::unique_lock<std::mutex> l(g->lock); !g->ended;)
    {
#ifdef _WIN32
        l.unlock(); // the host's window lives on this thread
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 10, QS_ALLINPUT);
        for (MSG m; PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE);)
        {
            if (m.message == WM_QUIT) g->stop = true;
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
        l.lock();
#else
        g->changed.wait(l);
#endif
    }
    console.join();
    return RA_OK;
}

int Pause(RaGame* g, int paused)
{
    std::unique_lock<std::mutex> l(g->lock);
    g->paused = paused != 0;
    g->changed.notify_all();
    if (paused) g->changed.wait_for(l, std::chrono::seconds(1), [&] { return g->state == RA_STATE_PAUSED || g->ended; });
    return RA_OK;
}

RaRunState State(RaGame* g) { return RaRunState(g->state.load()); }

int Reset(RaGame* g) { g->reset = true; return RA_OK; }

// Returns once the console's memory is saved.
int Stop(RaGame* g)
{
    std::unique_lock<std::mutex> l(g->lock);
    g->stop = true;
    g->changed.notify_all();
    if (g->state == RA_STATE_STARTING) return RA_OK;
    return g->changed.wait_for(l, std::chrono::seconds(5), [&] { return g->ended; }) ? RA_OK : RA_ERR_FAILED;
}

} // namespace

extern "C" RA_FAMILY_EXPORT const RaFamily* ra_family_get(uint32_t host_abi)
{
    static const RaFamily family = [] {
        RaFamily f{};
        f.struct_size = sizeof(f);
        f.abi = RA_FAMILY_ABI;
        f.id = "saturn";
        f.name = "Sega Saturn";
        f.settings = kRaSaturnSettings;
        f.setting_count = uint32_t(RA_SATURN_SETTING_COUNT);
        f.probe = Probe;
        f.open = Open;
        f.start = Start;
        f.pause = Pause;
        f.state = State;
        f.reset = Reset;
        f.stop = Stop;
        return f;
    }();
    return host_abi == RA_FAMILY_ABI ? &family : nullptr;
}
