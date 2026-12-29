// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_n3ds_saves_test: a program that saves all the time is killed, or stopped, at random moments, and each of its
// files must be there afterwards, whole. It writes through the memory card and the save as a game does (Azahar's file
// archives over its core/recomparch/saving.h), in a process of its own.
//
//   recomparch_n3ds_saves_test [KILLS]          default 24 kills and 48 stops
//   recomparch_n3ds_saves_test --write FOLDER STEPS
//       (the program: STEPS of its steps, then the console is stopped there; 0: until it is killed)
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "common/file_util.h"
#include "core/file_sys/archive_sdmc.h"
#include "core/file_sys/directory_backend.h"
#include "core/file_sys/disk_archive.h"
#include "core/file_sys/file_backend.h"
#include "core/file_sys/savedata_archive.h"
#include "core/recomparch/saving.h"
#include "n3ds/system/console_end.h"
#include "n3ds/system/unfinished_folder.h"

#ifdef _WIN32
#include <windows.h>
// (the archives have functions of these names)
#undef CreateFile
#undef DeleteFile
#undef CreateDirectory
#else
#include <csignal>
#include <spawn.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
extern char** environ;
#endif

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
using FileSys::Mode;
using FileSys::Path;

namespace
{
int s_checks = 0, s_failed = 0;
void Check(bool right, const std::string& what)
{
    s_checks++;
    if (right) return;
    s_failed++;
    std::printf("FAIL: %s\n", what.c_str());
}

// A part that can't run here is named, and counted in the last line: fewer checks than elsewhere would show nobody why
int s_leftOut = 0;
[[maybe_unused]] void LeftOut(const std::string& what)   // (Windows has none)
{
    s_leftOut++;
    std::printf("LEFT OUT: %s\n", what.c_str());
}
int LastLine()
{
    std::printf("%d checks, %d failed", s_checks, s_failed);
    if (s_leftOut) std::printf(", %d parts LEFT OUT (named above)", s_leftOut);
    std::printf("\n");
    return s_failed ? 1 : 0;
}

template <class F> bool Within(std::chrono::seconds time, F right)
{
    for (const auto began = Clock::now(); Clock::now() - began < time; std::this_thread::sleep_for(5ms))
        if (right()) return true;
    return right();
}

// ------------------------------------------------------------------ a save: its number, numbers made from it, its number
constexpr size_t kWords = 12 * 1024, kPiece = 1024;
std::vector<u32> Contents(u32 number)
{
    std::vector<u32> all(kWords);
    for (size_t i = 0; i < kWords; i++) all[i] = number * 2654435761u + (u32)i;
    all.front() = all.back() = number;
    return all;
}
// 0: not there or not whole
u32 NumberIn(const fs::path& file, std::string* why = nullptr)
{
    std::ifstream in(file, std::ios::binary);
    std::vector<u32> all(kWords + 1);
    in.read((char*)all.data(), (std::streamsize)all.size() * 4);
    if (in.gcount() == kWords * 4)
    {
        all.pop_back();
        if (all[0] && all == Contents(all[0])) return all[0];
        if (why) *why = "mixed";
    }
    else if (why) *why = !in.is_open() ? "not there" : std::to_string(in.gcount()) + " bytes";
    return 0;
}

const Mode kRead = [] { Mode m{}; m.read_flag.Assign(1); return m; }();
const Mode kWrite = [] { Mode m{}; m.write_flag.Assign(1); return m; }();
const Mode kCreate = [] { Mode m{}; m.write_flag.Assign(1); m.create_flag.Assign(1); return m; }();

struct Console
{
    explicit Console(const fs::path& folder)
        : card(FileUtil::SanitizePath((folder / "sdmc").string() + "/"), nullptr), save(FileUtil::SanitizePath((folder / "save").string() + "/"))
    {
    }
    FileSys::SDMCArchive card;
    FileSys::SaveDataArchive save;
};

std::unique_ptr<FileSys::FileBackend> Open(FileSys::ArchiveBackend& archive, const char* path, const Mode& mode)
{
    auto file = archive.OpenFile(Path(path), mode, 0);
    if (!file.Succeeded()) { std::printf("%s can't be opened\n", path); std::exit(8); }
    return std::move(file).Unwrap();
}
bool WriteAt(FileSys::FileBackend& file, u64 at, const void* data, size_t bytes, bool flush = false)
{
    const auto written = file.Write(at, bytes, flush, false, (const u8*)data);
    return written.Succeeded() && written.Unwrap() == bytes;
}

// The ways in which programs save. `step` is called between any two things the program does with its files
template <class Step, class Done> void SaveOnce(Console& c, int way, u32 number, Step step, Done done)
{
    const auto all = Contents(number);
    const auto write = [&](FileSys::FileBackend& file) {
        for (size_t at = 0; at < kWords; at += kPiece)
        {
            step();
            if (!WriteAt(file, at * 4, &all[at], kPiece * 4, at % (4 * kPiece) == 0)) { std::printf("writing failed\n"); std::exit(9); }
        }
        step();
        file.Close();
        if (way != 2) done();
    };
    switch (way)
    {
    case 0:     // the usual one of homebrew: opened, emptied, written
    {
        const auto file = Open(c.card, "/emptied.bin", kCreate);
        step();
        file->SetSize(0);
        write(*file);
        break;
    }
    case 1:     // deleted, made anew with its size, written
        c.save.DeleteFile(Path("/deleted.bin"));
        step();
        c.save.CreateFile(Path("/deleted.bin"), kWords * 4, 0);
        step();
        write(*Open(c.save, "/deleted.bin", kWrite));
        break;
    case 2:     // under another name first
        c.save.DeleteFile(Path("/new.tmp"));
        step();
        c.save.CreateFile(Path("/new.tmp"), kWords * 4, 0);
        step();
        write(*Open(c.save, "/new.tmp", kWrite));
        step();
        c.save.DeleteFile(Path("/renamed.bin"));
        step();
        c.save.RenameFile(Path("/new.tmp"), Path("/renamed.bin"));
        done();
        break;
    default:    // over the old contents
        write(*Open(c.card, "/over.bin", kCreate));
        break;
    }
    step();
}
const char* const kFiles[] = { "sdmc/emptied.bin", "save/deleted.bin", "save/renamed.bin", "sdmc/over.bin" };

// The program. Stopped after `steps`, it writes down which save of each file was finished
int Write(const fs::path& folder, long long steps)
{
    const n3ds::UnfinishedFolder unfinished(folder);
    RecompArch::StartSaves(unfinished.Path().string(), [](const std::string& text) { std::printf("%s\n", text.c_str()); });
    Console console(folder);
    u32 finished[4];
    for (int way = 0; way < 4; way++) finished[way] = NumberIn(folder / kFiles[way]);
    long long step = 0;
    // (the console stops with the program's files open, and then the process ends: nothing is tidied up)
    const auto stop = [&] {
        if (!steps || ++step <= steps) return;
        RecompArch::EndSaves(true);
        std::ofstream(folder / "finished.txt") << finished[0] << ' ' << finished[1] << ' ' << finished[2] << ' ' << finished[3] << '\n';
        std::_Exit(0);
    };
    for (u32 n = 0;; n++)
    {
        const int way = n % 4;
        SaveOnce(console, way, finished[way] + 1, stop, [&] { finished[way]++; });
    }
}

// ------------------------------------------------------------------ a process of its own
fs::path s_me;
struct Process
{
#ifdef _WIN32
    HANDLE handle = nullptr;
    Process(const fs::path& folder, long long steps)
    {
        std::wstring line = L"\"" + s_me.wstring() + L"\" --write \"" + folder.wstring() + L"\" " + std::to_wstring(steps);
        STARTUPINFOW start{ sizeof start };
        PROCESS_INFORMATION info{};
        if (CreateProcessW(s_me.c_str(), line.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &start, &info)) handle = info.hProcess, CloseHandle(info.hThread);
    }
    void Kill() { TerminateProcess(handle, 1); }
    bool Runs() const { return WaitForSingleObject(handle, 0) == WAIT_TIMEOUT; }
    int Wait()
    {
        DWORD code = 99;
        WaitForSingleObject(handle, INFINITE);
        GetExitCodeProcess(handle, &code);
        CloseHandle(handle);
        return (int)code;
    }
#else
    pid_t id = 0;
    Process(const fs::path& folder, long long steps)
    {
        std::string me = s_me.string(), where = folder.string(), many = std::to_string(steps), mode = "--write";
        char* arguments[] = { me.data(), mode.data(), where.data(), many.data(), nullptr };
        posix_spawn(&id, me.c_str(), nullptr, nullptr, arguments, environ);
    }
    void Kill() { kill(id, SIGKILL); }
    bool Runs() const { siginfo_t i{}; return waitid(P_PID, id, &i, WEXITED | WNOHANG | WNOWAIT) == 0 && !i.si_pid; }
    int Wait()
    {
        int status = 0;
        waitpid(id, &status, 0);
        return WIFEXITED(status) ? WEXITSTATUS(status) : 99;
    }
#endif
};

fs::path Fresh(const fs::path& root, const char* name)
{
    const fs::path folder = root / name;
    fs::remove_all(folder);
    fs::create_directories(folder / "sdmc");
    fs::create_directories(folder / "save");
    return folder;
}

void Kills(const fs::path& root, int times, std::mt19937& random)
{
    const fs::path folder = Fresh(root, "kills");
    u32 before[4]{};
    for (int i = 0; i < times; i++)
    {
        Process program(folder, 0);
        // all four have a newer save than after the last kill; then at any moment
        const bool saved = Within(60s, [&] {
            for (int way = 0; way < 4; way++)
                if (NumberIn(folder / kFiles[way]) <= before[way]) return false;
            return true;
        });
        std::this_thread::sleep_for(std::chrono::microseconds(random() % 400000));
        const bool ran = program.Runs();
        program.Kill();
        program.Wait();
        Check(saved && ran, "the program saves until it is killed (" + std::to_string(i) + ")");
        for (int way = 0; way < 4; way++)
        {
            std::string why;
            const u32 now = NumberIn(folder / kFiles[way], &why);
            Check(now > 0 && now >= before[way], std::string("whole after a kill: ") + kFiles[way] + ", " + why);
            if (now) before[way] = now;
        }
    }
    std::printf("%d kills, last saves %u %u %u %u\n", times, before[0], before[1], before[2], before[3]);
}

void Stops(const fs::path& root, int times, std::mt19937& random)
{
    const fs::path folder = Fresh(root, "stops");
    for (int i = 0; i < times; i++)
    {
        // (from 1: the first ones stop before there is a save at all)
        const long long steps = i < 4 ? 1 + i * 20 : 100 + random() % 1500;
        fs::remove(folder / "finished.txt");
        const int code = Process(folder, steps).Wait();
        u32 finished[4]{ 99, 99, 99, 99 };
        std::ifstream(folder / "finished.txt") >> finished[0] >> finished[1] >> finished[2] >> finished[3];
        Check(code == 0, "the program ends by itself, " + std::to_string(code));
        for (int way = 0; way < 4; way++)
        {
            std::string why;
            const u32 now = NumberIn(folder / kFiles[way], &why);
            Check(now == finished[way], "after a stop at step " + std::to_string(steps) + " " + kFiles[way] + " is the last finished save, " + std::to_string(finished[way]) +
                                            ": " + std::to_string(now) + " " + why);
        }
        Check(!fs::exists(folder / "unfinished"), "nothing is left behind");
    }
    std::printf("%d stops\n", times);
}

// ------------------------------------------------------------------ in this process
std::atomic<int> s_told{ 0 };
void Begin(const fs::path& folder)
{
    s_told = 0;
    RecompArch::StartSaves((folder / "unfinished").string(), [](const std::string&) { s_told++; });
}
void Save(Console& c, int way, u32 number) { SaveOnce(c, way, number, [] {}, [] {}); }

int Listed(Console& c, const std::string& name)     // its size, -1: not in the list
{
    auto list = c.card.OpenDirectory(Path("/"));
    FileSys::Entry entries[16];
    const u32 n = list.Unwrap()->Read(16, entries);
    for (u32 i = 0; i < n; i++)
    {
        std::string has;
        for (size_t k = 0; entries[i].filename[k]; k++) has += (char)entries[i].filename[k];
        if (has == name) return (int)entries[i].file_size;
    }
    return -1;
}

// The program sees what it did, before the disk has it
void Views(const fs::path& root)
{
    const fs::path folder = Fresh(root, "views");
    Begin(folder);
    Console c(folder);
    Save(c, 0, 1);
    Check(Listed(c, "emptied.bin") == kWords * 4, "a new file is in the list, with its size");
    const auto reader = Open(c.card, "/emptied.bin", kRead);
    u32 number = 0;
    const auto read = [&] { number = 0; (void)reader->Read(0, 4, (u8*)&number); return number; };
    Check(read() == 1, "it can be read at once");
    Save(c, 0, 2);
    Check(read() == 2, "and by who had it open while it was written again");
    Check(!c.card.CreateFile(Path("/emptied.bin"), 4, 0).IsSuccess(), "it can't be made a second time");
    reader->Close();
    Check(Within(20s, [&] { return NumberIn(folder / kFiles[0]) == 2; }), "it gets its place while the program runs");
    Check(c.card.DeleteFile(Path("/emptied.bin")).IsSuccess() && Listed(c, "emptied.bin") == -1, "a deleted one isn't in the list");
    Check(!c.card.OpenFile(Path("/emptied.bin"), kRead, 0).Succeeded(), "nor can it be opened");
    Check(!c.card.DeleteFile(Path("/emptied.bin")).IsSuccess(), "nor deleted again");
    Check(Within(20s, [&] { return !fs::exists(folder / kFiles[0]); }), "and then it is gone");
    // the old save under another name, a new one in its place
    Save(c, 0, 3);
    Check(c.card.RenameFile(Path("/emptied.bin"), Path("/old.bin")).IsSuccess(), "renamed");
    Check(Listed(c, "emptied.bin") == -1 && Listed(c, "old.bin") == kWords * 4, "a renamed file has only the new name");
    Save(c, 0, 4);
    Check(!c.card.RenameFile(Path("/nothing.bin"), Path("/old.bin")).IsSuccess() && Listed(c, "old.bin") == kWords * 4, "renaming what isn't there does nothing");
    // folders
    Check(c.card.CreateDirectory(Path("/a"), 0).IsSuccess() && c.card.CreateFile(Path("/a/x"), 4, 0).IsSuccess(), "a file in a folder");
    Check(!c.card.DeleteDirectory(Path("/a")).IsSuccess(), "a folder with a new file in it isn't empty");
    Check(c.card.RenameDirectory(Path("/a"), Path("/b")).IsSuccess() && c.card.OpenFile(Path("/b/x"), kRead, 0).Succeeded(), "a file goes along with its folder");
    Check(c.card.DeleteFile(Path("/b/x")).IsSuccess() && c.card.DeleteDirectory(Path("/b")).IsSuccess(), "a folder whose files are deleted is empty");
    // a folder never takes a file's place, whether the file is in its own already or not; a deleted file's name is free
    Check(c.card.CreateDirectory(Path("/f"), 0).IsSuccess() && c.card.CreateFile(Path("/f/x"), 4, 0).IsSuccess(), "a folder");
    for (const bool onDisk : { false, true })
    {
        Save(c, 3, 9);
        if (onDisk) Check(Within(20s, [&] { return NumberIn(folder / kFiles[3]) == 9; }), "saved");
        Check(!c.card.RenameDirectory(Path("/f"), Path("/over.bin")).IsSuccess(), "a folder isn't renamed onto a file");
        Check(fs::exists(folder / "sdmc/f/x") && Listed(c, "over.bin") == kWords * 4 && NumberIn(folder / kFiles[3]) == 9, "both stay");
        Check(c.card.DeleteFile(Path("/over.bin")).IsSuccess() && c.card.CreateDirectory(Path("/over.bin"), 0).IsSuccess() && c.card.DeleteDirectory(Path("/over.bin")).IsSuccess(),
              "a folder of a deleted file's name");
    }
    Check(c.card.DeleteDirectoryRecursively(Path("/f")).IsSuccess(), "deleted");
    RecompArch::EndSaves(false);
    Check(NumberIn(folder / "sdmc/old.bin") == 3 && NumberIn(folder / kFiles[0]) == 4, "a program that ended by itself has everything as it left it");
    // what comes after the end doesn't count
    Check(!c.card.OpenFile(Path("/late.bin"), kCreate, 0).Succeeded() && !fs::exists(folder / "sdmc/late.bin"), "nothing is written after the end");
    Check(s_told == 0, "no message to the player");
}

// The same game twice at once: each has its own folder for unfinished files, and a killed one's is free again
void Twice(const fs::path& root)
{
    const fs::path folder = Fresh(root, "twice");
    const fs::path first = folder / "unfinished", second = folder / "unfinished-2";
    Process program(folder, 0);
    Check(Within(60s, [&] { return NumberIn(folder / kFiles[0]) > 0; }), "the first one saves");
    {
        const n3ds::UnfinishedFolder mine(folder);
        Check(mine.Path() == second, "the second one gets another folder: " + mine.Path().string());
        Check(n3ds::UnfinishedFolder(folder).Path() == folder / "unfinished-3", "and a third one a third");
        RecompArch::StartSaves(mine.Path().string(), [](const std::string&) {});
        const u32 now = NumberIn(folder / kFiles[0]);
        Check(program.Runs() && Within(20s, [&] { return NumberIn(folder / kFiles[0]) > now; }), "the first one goes on saving");
        RecompArch::EndSaves(true);
    }
    Check(fs::exists(first) && !fs::exists(second), "only the second one's folder is gone");
    program.Kill();
    program.Wait();
    Check(n3ds::UnfinishedFolder(folder).Path() == first, "a killed one's folder is free");
}

// Deleted and not written again, and a stop: the old one stays. Without a stop it goes
void Deleted(const fs::path& root)
{
    const fs::path folder = Fresh(root, "deleted");
    Console c(folder);
    for (const bool onDisk : { true, false })
    {
        Begin(folder);
        Save(c, 1, 5);
        if (onDisk) Check(Within(20s, [&] { return NumberIn(folder / kFiles[1]) == 5; }), "saved");
        c.save.DeleteFile(Path("/deleted.bin"));
        Check(RecompArch::IsSaving(), "a deleted file is the first half of a save");
        c.save.CreateFile(Path("/deleted.bin"), kWords * 4, 0);
        Check(RecompArch::IsSaving(), "so is a new one");
        RecompArch::EndSaves(true);
        Check(NumberIn(folder / kFiles[1]) == 5, onDisk ? "the old one stays" : "a finished one that wasn't in its place yet stays");
        fs::remove(folder / kFiles[1]);
    }
}

// The player pauses, or the computer is slow: the console's time counts. And a save of several files stays together
void Paused(const fs::path& root)
{
    const fs::path folder = Fresh(root, "paused");
    Console c(folder);
    Begin(folder);
    Save(c, 0, 1);
    Save(c, 1, 1);
    Check(Within(20s, [&] { return NumberIn(folder / kFiles[0]) == 1 && NumberIn(folder / kFiles[1]) == 1; }), "saved");
    auto time = std::chrono::microseconds(5'000'000);
    const auto runs = [&](std::chrono::milliseconds more) { RecompArch::ConsoleTime(time += more); };
    runs(0ms);
    runs(1000ms);
    Check(!RecompArch::IsSaving() && RecompArch::MayStop(0s), "nothing under way");
    const auto all = Contents(2);
    {
        const auto file = Open(c.card, "/emptied.bin", kCreate);
        file->SetSize(0);
        Check(WriteAt(*file, 0, all.data(), kPiece * 4), "written");
        c.save.DeleteFile(Path("/deleted.bin"));
        // a pause of 1.5 s: longer than all times that count
        std::this_thread::sleep_for(1500ms);
        Check(RecompArch::IsSaving() && !RecompArch::MayStop(1600ms), "a pause in the middle of a save doesn't finish it");
        Check(RecompArch::MayStop(2100ms), "but nobody waits for it for ever");
        Check(NumberIn(folder / kFiles[1]) == 1, "a file deleted before the pause is still there");
        Save(c, 1, 2);
        runs(200ms);
        Check(RecompArch::IsSaving(), "200 ms between two writes");
        Check(WriteAt(*file, kPiece * 4, &all[kPiece], (kWords - kPiece) * 4), "written");
        file->Close();
    }
    Check(!RecompArch::IsSaving() && !RecompArch::MayStop(1000ms), "a file is finished, the next one may follow");
    runs(100ms);
    Check(!RecompArch::MayStop(1000ms), "still");
    Check(RecompArch::MayStop(1300ms), "a program that saves all the time stops between two files");
    Save(c, 3, 2);
    runs(399ms);
    Check(!RecompArch::MayStop(0s), "the time counts from the last file");
    // (the console starts again: its time begins at 0)
    RecompArch::ConsoleTime(time = 0ms);
    runs(1ms);
    Check(RecompArch::MayStop(0s), "all files of the save are finished");
    RecompArch::EndSaves(true);
    Check(NumberIn(folder / kFiles[0]) == 2 && NumberIn(folder / kFiles[1]) == 2 && NumberIn(folder / kFiles[3]) == 2, "and in their places");
}

// A file that is kept open and written all the time
void KeptOpen(const fs::path& root)
{
    const fs::path folder = Fresh(root, "open");
    Begin(folder);
    Console c(folder);
    Save(c, 3, 1);
    Check(Within(20s, [&] { return NumberIn(folder / kFiles[3]) == 1; }), "saved");
    const auto file = Open(c.card, "/over.bin", kWrite);
    u32 number = 1;
    // (one check for all of them: how many there is time for depends on the disk, and the number of checks this test prints doesn't)
    bool written = true;
    const auto more = [&] { const auto all = Contents(++number); written &= WriteAt(*file, 0, all.data(), kWords * 4, true); };
    Check(Within(30s, [&] { more(); return NumberIn(folder / kFiles[3]) > 1; }), "a file that stays open gets its place too");
    more();
    RecompArch::EndSaves(true);
    Check(NumberIn(folder / kFiles[3]) == number, "and once more at the end");
    Check(written, "all of them were written");
    std::printf("%u saves into a file that stays open\n", number - 1);
}

// A program that crashes in the middle of a save: the old one stays. One that ends by itself has it as it left it
void Crashed(const fs::path& root)
{
    using enum Core::System::ResultStatus;
    Check(n3ds::OldSavesStay(true, Success) && n3ds::OldSavesStay(false, ErrorUnknown) && n3ds::OldSavesStay(false, ErrorSystemFiles), "stopped or crashed: old saves stay");
    Check(!n3ds::OldSavesStay(false, Success) && !n3ds::OldSavesStay(false, ShutdownRequested), "ended by itself: as it left them");
    const fs::path folder = Fresh(root, "crashed");
    Console c(folder);
    const auto all = Contents(8);
    for (const bool crash : { true, false })
    {
        Begin(folder);
        for (int way = 0; way < 4; way++) Save(c, way, 7);
        Check(Within(20s, [&] { return NumberIn(folder / kFiles[0]) == 7 && NumberIn(folder / kFiles[1]) == 7 && NumberIn(folder / kFiles[2]) == 7 && NumberIn(folder / kFiles[3]) == 7; }), "saved");
        const auto fresh = Open(c.card, "/emptied.bin", kCreate), over = Open(c.card, "/over.bin", kWrite);
        fresh->SetSize(0);
        Check(WriteAt(*fresh, 0, all.data(), 1000) && WriteAt(*over, 0, all.data(), 1000), "written");
        c.save.DeleteFile(Path("/deleted.bin"));
        RecompArch::EndSaves(n3ds::OldSavesStay(false, crash ? ErrorUnknown : Success));
        if (crash)
            for (int way = 0; way < 4; way++) Check(NumberIn(folder / kFiles[way]) == 7, std::string("after a crash the old save is whole: ") + kFiles[way]);
        else
            Check(fs::file_size(folder / kFiles[0]) == 1000 && !fs::exists(folder / kFiles[1]) && NumberIn(folder / kFiles[2]) == 7, "ended by itself: as it left them");
    }
}

// Files that aren't closed: a program that hangs in the middle of a save, a slow save, one save after the other into the
// same open file, a log
void LeftOpen(const fs::path& root)
{
    const fs::path folder = Fresh(root, "leftopen");
    Begin(folder);
    Console c(folder);
    for (const int way : { 0, 1, 3 }) Save(c, way, 1);
    Check(Within(20s, [&] { return NumberIn(folder / kFiles[0]) == 1 && NumberIn(folder / kFiles[1]) == 1 && NumberIn(folder / kFiles[3]) == 1; }), "saved");
    std::ofstream(folder / "sdmc/short.bin") << "old";
    auto time = std::chrono::microseconds(0);
    const auto runs = [&](int ms) { RecompArch::ConsoleTime(time += std::chrono::milliseconds(ms)); };
    const auto size = [&](const char* name) { std::error_code e; return (size_t)fs::file_size(folder / "sdmc" / name, e); };
    const auto piece = [&](FileSys::FileBackend& file, u32 number, size_t from, size_t to) {
        const auto all = Contents(number);
        Check(WriteAt(file, from * kPiece * 4, &all[from * kPiece], (to - from) * kPiece * 4), "written");
    };
    // (3 s of ours too: the layer puts a file that stays open in its place no more often than that)
    const auto stays = [&](const char* what, auto wrong) { Check(!Within(4s, wrong), what); };
    constexpr size_t kPieces = kWords / kPiece;
    runs(0);
    const auto fresh = Open(c.card, "/emptied.bin", kCreate), over = Open(c.card, "/over.bin", kWrite), log = Open(c.card, "/log.txt", kCreate), longer = Open(c.card, "/short.bin", kCreate);
    fresh->SetSize(0);
    longer->SetSize(0);
    piece(*fresh, 2, 0, 1);
    piece(*over, 2, 0, 1);
    runs(20000);
    stays("a hanging program's half files don't go over the old ones", [&] { return NumberIn(folder / kFiles[0]) != 1 || NumberIn(folder / kFiles[3]) != 1; });
    over->Close();      // (it went on after all)
    // written for 12 s
    for (size_t i = 0; i < 12; i++) piece(*log, 1, i, i + 1), piece(*longer, 1, i, i + 1), runs(1000);
    Check(Within(20s, [&] { return size("log.txt") == 12 * kPiece * 4; }), "a new file that stays open and grows gets its place");
    Check(size("short.bin") == 3, "a slow save doesn't go over an older one while it is open, also when it is longer");
    runs(31000);
    Check(Within(20s, [&] { return size("short.bin") == 12 * kPiece * 4; }), "but when it was left open for half a minute");
    Check(NumberIn(folder / kFiles[0]) == 1, "a shorter one not even then");
    piece(*fresh, 2, 1, kPieces);
    fresh->Close();
    Check(Within(20s, [&] { return NumberIn(folder / kFiles[0]) == 2; }), "when it is finished it does");
    // a file that is kept open: a save, a rest, a save in pieces
    const auto kept = Open(c.save, "/deleted.bin", kWrite);
    piece(*kept, 3, 0, kPieces);
    runs(6000);
    piece(*kept, 4, 0, 1);
    Check(Within(20s, [&] { return NumberIn(folder / kFiles[1]) == 3; }), "when the next save begins, the one before gets its place");
    runs(1000);
    stays("and not the first piece of the next one", [&] { return NumberIn(folder / kFiles[1]) != 3; });
    for (size_t i = 1; i < kPieces; i++) piece(*kept, 4, i, i + 1), runs(400);
    Check(Within(20s, [&] { return NumberIn(folder / kFiles[1]) == 4; }), "after three seconds of writing it does");
    // Stop: the console's time may race from now on
    const auto last = Open(c.card, "/emptied.bin", kCreate);
    last->SetSize(0);
    piece(*last, 9, 0, kPieces - 1);
    Check(WriteAt(*last, kWords * 4, "longer than the old one", 24), "written");
    c.card.DeleteFile(Path("/over.bin"));
    Check(!RecompArch::MayStop(0s), "in the middle of a save");
    runs(100000);
    stays("nothing goes over an older one, and nothing is deleted, once Stop has begun", [&] { return NumberIn(folder / kFiles[0]) != 2 || !fs::exists(folder / kFiles[3]); });
    RecompArch::EndSaves(true);
    Check(NumberIn(folder / kFiles[0]) == 2 && NumberIn(folder / kFiles[1]) == 4 && fs::exists(folder / kFiles[3]), "nor at the end");
}

// As RecompArch stops a program that does nothing more
void Stop()
{
    const auto began = Clock::now();
    while (!RecompArch::MayStop(Clock::now() - began)) std::this_thread::sleep_for(5ms);
    RecompArch::EndSaves(true);
}

// A file that was moved away doesn't come back
void MovedAway(const fs::path& root)
{
    const fs::path folder = Fresh(root, "moved"), sd = folder / "sdmc";
    Console c(folder);
    const auto again = [&] {
        Begin(folder);
        fs::remove_all(sd);
        fs::create_directories(sd / "d");
        Save(c, 0, 1);
        c.card.RenameFile(Path("/emptied.bin"), Path("/d/a"));
        Check(Within(20s, [&] { return NumberIn(sd / "d/a") == 1 && !fs::exists(sd / "emptied.bin"); }), "saved");
    };
    const auto files = [&] { int n = 0; for (const auto& e : fs::recursive_directory_iterator(sd)) n += e.is_regular_file(); return n; };
    again();
    c.card.RenameFile(Path("/d/a"), Path("/x"));
    c.card.DeleteFile(Path("/x"));
    Check(c.card.DeleteDirectory(Path("/d")).IsSuccess(), "moved out and deleted: the folder is empty");
    RecompArch::EndSaves(false);
    Check(files() == 0, "and nothing is left");
    again();
    c.card.RenameFile(Path("/d/a"), Path("/x"));
    c.card.DeleteFile(Path("/x"));
    Check(c.card.RenameDirectory(Path("/d"), Path("/e")).IsSuccess() && !c.card.OpenFile(Path("/e/a"), kRead, 0).Succeeded(), "nor in the renamed folder");
    RecompArch::EndSaves(false);
    Check(files() == 0, "nothing is left");
    again();
    c.card.RenameFile(Path("/d/a"), Path("/x"));
    c.card.RenameFile(Path("/x"), Path("/y"));
    RecompArch::EndSaves(false);
    Check(files() == 1 && NumberIn(sd / "y") == 1, "renamed twice, and the program ends: only the last name");
    again();
    c.card.RenameFile(Path("/d/a"), Path("/emptied.bin"));
    Save(c, 0, 2);
    RecompArch::EndSaves(false);
    Check(files() == 1 && NumberIn(sd / "emptied.bin") == 2, "renamed and written again: only the new one");
    again();
    Save(c, 0, 2);
    Check(Within(20s, [&] { return NumberIn(sd / "emptied.bin") == 2; }), "saved");
    c.card.RenameFile(Path("/d/a"), Path("/emptied.bin"));
    c.card.DeleteFile(Path("/emptied.bin"));
    RecompArch::EndSaves(false);
    Check(files() == 0, "moved over a saved one and deleted, and the program ends: nothing is left");
    again();
    c.card.DeleteFile(Path("/d/a"));
    c.card.CreateFile(Path("/d/a"), 0, 0);
    c.card.RenameFile(Path("/d/a"), Path("/t"));
    c.card.DeleteFile(Path("/t"));
    Check(Within(20s, [&] { return !fs::exists(sd / "d/a") && !RecompArch::IsSaving(); }), "deleted, made anew, renamed, deleted: gone, and nobody waits for it");
    RecompArch::EndSaves(true);
    // (the usual "write save.tmp, rename it" ends with a rename)
    for (const int ms : { 0, 300, 600, 900, 1300 })
    {
        again();
        c.card.RenameFile(Path("/d/a"), Path("/x"));
        std::this_thread::sleep_for(std::chrono::milliseconds(ms));
        Stop();
        Check(files() == 1 && NumberIn(sd / "x") == 1, "stopped " + std::to_string(ms) + " ms after a rename: only the new name");
    }
    again();
    c.card.RenameFile(Path("/d/a"), Path("/x"));
    c.card.CreateFile(Path("/d/a"), 0, 0);
    c.card.DeleteFile(Path("/d/a"));
    Stop();
    Check(files() == 1 && NumberIn(sd / "x") == 1, "nor when the old name was made anew and deleted");
    again();
    c.card.RenameFile(Path("/d/a"), Path("/x"));
    c.card.CreateFile(Path("/d/a"), 0, 0);
    Stop();
    Check(NumberIn(sd / "x") == 1 && NumberIn(sd / "d/a") == 1, "moved to a second copy, and the new one only begun: both are the old one");
}

// All the waiting at Stop is two seconds together, also when a save can't be put in its place and the program saves on
void StopInTime(const fs::path& root)
{
    const fs::path folder = Fresh(root, "stop");
    Begin(folder);
    Console c(folder);
    Save(c, 0, 1);
    Save(c, 1, 1);
    Check(Within(20s, [&] { return NumberIn(folder / kFiles[0]) == 1 && NumberIn(folder / kFiles[1]) == 1; }), "saved");
#ifdef _WIN32
    HANDLE other = CreateFileW((folder / kFiles[0]).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    const auto free = [&] { CloseHandle(other); };
#else
    if (geteuid() == 0)
    {
        LeftOut("Stop while a save can't be put in its place (root may change every folder: run this as another user)");
        return RecompArch::EndSaves(true);
    }
    fs::permissions(folder / "sdmc", fs::perms::owner_read | fs::perms::owner_exec);
    const auto free = [&] { fs::permissions(folder / "sdmc", fs::perms::owner_all); };
#endif
    Save(c, 0, 2);
    const auto file = Open(c.save, "/deleted.bin", kWrite);
    const auto began = Clock::now();
    for (u32 i = 0; !RecompArch::MayStop(Clock::now() - began); i++)
    {
        (void)WriteAt(*file, i % 100 * 100, &i, 4);
        std::this_thread::sleep_for(20ms);
    }
    RecompArch::EndSaves(true);
    const double took = std::chrono::duration<double>(Clock::now() - began).count();
    free();
    // (2 s, and one more try on a busy computer)
    Check(took < 2.6, "stopped within two seconds: " + std::to_string(took));
    Check(NumberIn(folder / kFiles[0]) == 1 && NumberIn(folder / kFiles[1]) == 1, "the old ones are whole");
}

// Anything in any order (seconds long), against a simple model of what the program must see, and what is there at the end:
// the program ends by itself, or the player stops it. After a stop a file that was deleted or only made may be there as it
// was before, and nothing else
void Anything(const fs::path& root, int seconds, std::mt19937& random)
{
    const fs::path folder = Fresh(root, "anything"), sd = folder / "sdmc";
    fs::create_directories(sd / "d");
    Begin(folder);
    Console c(folder);
    std::map<std::string, std::string> files;
    std::set<std::string> folders{ "", "/d" }, half; // half: deleted, or made and nothing written into it
    std::vector<std::string> done;
    char next = 'A';
    bool right = true;
    const auto of = [](const std::string& path) { return path.substr(0, path.rfind('/')); };
    const auto name = [&] {
        static const char* const in[] = { "", "", "/d", "/e", "/f" };
        static const char* const names[] = { "/a", "/b", "/c" };
        return std::string(in[random() % 5]) + names[random() % 3];
    };
    const auto expect = [&](bool is, bool want) { right = right && is == want; };
    const auto began = Clock::now();
    while (right && Clock::now() - began < std::chrono::seconds(seconds))
    {
        const std::string a = name(), b = name();
        switch (random() % 11)
        {
        case 0: case 1: case 2:
        {
            done.push_back("write " + a);
            const std::string text(1 + random() % 60000, next);
            next = next == 'Z' ? 'A' : (char)(next + 1);
            auto file = c.card.OpenFile(Path(a.c_str()), kCreate, 0);
            expect(file.Succeeded(), folders.count(of(a)) > 0);
            if (!file.Succeeded()) break;
            const auto open = std::move(file).Unwrap();
            open->SetSize(0);
            expect(WriteAt(*open, 0, text.data(), text.size()), true);
            open->Close();
            files[a] = text;
            half.erase(a);
            break;
        }
        case 3:
            done.push_back("delete " + a);
            if (files.count(a)) half.insert(a);
            expect(c.card.DeleteFile(Path(a.c_str())).IsSuccess(), files.erase(a) > 0);
            break;
        case 4: case 5: case 6:
        {
            done.push_back("rename " + a + " " + b);
            const bool can = files.count(a) && folders.count(of(b));
            expect(c.card.RenameFile(Path(a.c_str()), Path(b.c_str())).IsSuccess(), can);
            if (can && a != b)
            {
                files[b] = files[a], files.erase(a);
                if (half.count(a)) half.insert(b); else half.erase(b);
            }
            break;
        }
        case 7:
            if (!folders.count(of(a))) break;
            done.push_back("create " + a);
            expect(c.card.CreateFile(Path(a.c_str()), 0, 0).IsSuccess(), !files.count(a));
            if (files.emplace(a, "").second) half.insert(a);
            break;
        case 8: case 9:
        {
            const std::string d = random() % 2 ? "/e" : "/f";
            if (random() % 2)
            {
                done.push_back("mkdir " + d);
                expect(c.card.CreateDirectory(Path(d.c_str()), 0).IsSuccess(), folders.insert(d).second);
                break;
            }
            const bool all = random() % 2, full = std::any_of(files.begin(), files.end(), [&](const auto& f) { return of(f.first) == d; });
            done.push_back((all ? "rmdir all " : "rmdir ") + d);
            const bool can = folders.count(d) && (all || !full);
            expect((all ? c.card.DeleteDirectoryRecursively(Path(d.c_str())) : c.card.DeleteDirectory(Path(d.c_str()))).IsSuccess(), can);
            if (can) folders.erase(d), std::erase_if(files, [&](const auto& f) { return of(f.first) == d; });
            break;
        }
        default:
        {
            const std::string x = random() % 2 ? "/e" : "/f", y = x == "/e" ? "/f" : "/e";
            if (folders.count(y)) break;
            done.push_back("mvdir " + x);
            const bool can = folders.erase(x) > 0;
            expect(c.card.RenameDirectory(Path(x.c_str()), Path(y.c_str())).IsSuccess(), can);
            if (!can) break;
            folders.insert(y);
            std::map<std::string, std::string> moved;
            for (auto& [path, text] : files) moved[of(path) == x ? y + path.substr(2) : path] = text;
            files = std::move(moved);
            for (const auto& path : std::set<std::string>(half)) if (of(path) == x) half.insert(y + path.substr(2));
        }
        }
        const std::string look = name();
        auto file = c.card.OpenFile(Path(look.c_str()), kRead, 0);
        expect(file.Succeeded(), files.count(look) > 0);
        if (file.Succeeded() && right)
        {
            const auto open = std::move(file).Unwrap();
            std::string text(open->GetSize(), 0);
            if (!text.empty()) (void)open->Read(0, text.size(), (u8*)text.data());
            expect(text == files[look], true);
        }
        if (random() % 12 == 0) std::this_thread::sleep_for(std::chrono::milliseconds(random() % (random() % 6 == 0 ? 2600 : 330)));
    }
    std::string before;
    for (size_t i = done.size() > 14 ? done.size() - 14 : 0; i < done.size(); i++) before += " [" + done[i] + "]";
    Check(right, "the program sees its files as it left them; before it:" + before);
    const bool stopped = random() % 2;
    if (stopped) Stop(); else RecompArch::EndSaves(false);
    std::map<std::string, std::string> disk;
    for (const auto& e : fs::recursive_directory_iterator(sd))
        if (e.is_regular_file())
        {
            std::ifstream in(e.path(), std::ios::binary);
            disk["/" + e.path().lexically_relative(sd).generic_string()] = { std::istreambuf_iterator<char>(in), {} };
        }
    std::string wrong;
    if (stopped) for (const auto& path : half) disk.erase(path), files.erase(path);
    for (const auto& [path, text] : files) if (!disk.count(path) || disk[path] != text) wrong += " " + path + (disk.count(path) ? " differs" : " is missing");
    for (const auto& [path, text] : disk) if (!files.count(path)) wrong += " " + path + " is too much";
    Check(!right || wrong.empty(), (stopped ? "stopped:" : "ended:") + wrong + ";" + before);
}

// Renamed: into a folder that isn't there, and while the new name can't be written
void Renamed(const fs::path& root)
{
    const fs::path folder = Fresh(root, "renamed"), old = folder / "sdmc/emptied.bin", place = folder / "sdmc/a/new.bin";
    Begin(folder);
    Console c(folder);
    Save(c, 0, 1);
    Check(!c.card.RenameFile(Path("/emptied.bin"), Path("/none/new.bin")).IsSuccess(), "into a folder that isn't there: refused, before it is in its place");
    Check(Within(20s, [&] { return NumberIn(old) == 1; }), "saved");
    Check(!c.card.RenameFile(Path("/emptied.bin"), Path("/none/new.bin")).IsSuccess() && Listed(c, "emptied.bin") == kWords * 4, "and after");
    c.card.CreateDirectory(Path("/a"), 0);
#ifdef _WIN32
    std::ofstream(place) << "held";
    HANDLE other = CreateFileW(place.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    const auto free = [&] { CloseHandle(other); };
#else
    if (geteuid() == 0)
    {
        LeftOut("a file moved into a folder that can't be changed (root may change every folder: run this as another user)");
        return RecompArch::EndSaves(true);
    }
    fs::permissions(folder / "sdmc/a", fs::perms::owner_read | fs::perms::owner_exec);
    const auto free = [&] { fs::permissions(folder / "sdmc/a", fs::perms::owner_all); };
#endif
    s_told = 0;
    Check(c.card.RenameFile(Path("/emptied.bin"), Path("/a/new.bin")).IsSuccess() && Listed(c, "emptied.bin") == -1, "renamed");
    // (the player hears after two seconds; the old name would be gone after one)
    Check(Within(20s, [&] { return s_told == 1; }) && NumberIn(old) == 1, "the old name stays on the disk while the new one can't be written");
    free();
    Check(Within(20s, [&] { return NumberIn(place) == 1 && !fs::exists(old); }), "then it has the new one only");
    // two files trade their names
    Save(c, 0, 5);
    Save(c, 3, 6);
    Check(Within(20s, [&] { return NumberIn(old) == 5 && NumberIn(folder / kFiles[3]) == 6; }), "saved");
    c.card.RenameFile(Path("/emptied.bin"), Path("/t"));
    c.card.RenameFile(Path("/over.bin"), Path("/emptied.bin"));
    c.card.RenameFile(Path("/t"), Path("/over.bin"));
    Check(Within(20s, [&] { return NumberIn(old) == 6 && NumberIn(folder / kFiles[3]) == 5; }), "two files have traded their names");
    RecompArch::EndSaves(true);
    Check(!fs::exists(folder / "sdmc/t") && s_told == 1, "nothing is left over");
}

// A disk that takes no more, and a file that another program holds
void Trouble(const fs::path& root)
{
    const fs::path folder = Fresh(root, "trouble");
    Begin(folder);
    Console c(folder);
    Save(c, 0, 1);
    Check(Within(20s, [&] { return NumberIn(folder / kFiles[0]) == 1; }), "saved");
#ifdef _WIN32
    {
        // (no disk has a file this long, so it answers as a full one does)
        const auto file = Open(c.card, "/emptied.bin", kWrite);
        file->SetSize(0);
        Check(!WriteAt(*file, 1ull << 62, "full", 4), "the program hears that writing failed");
        file->Close();
    }
#else
    {
        rlimit was{};
        getrlimit(RLIMIT_FSIZE, &was);
        std::signal(SIGXFSZ, SIG_IGN);
        const rlimit little{ 20000, was.rlim_max };
        setrlimit(RLIMIT_FSIZE, &little);
        const auto all = Contents(2);
        const auto file = Open(c.card, "/emptied.bin", kWrite);
        file->SetSize(0);
        size_t failed = 0;
        for (size_t at = 0; at < kWords; at += kPiece) failed += !WriteAt(*file, at * 4, &all[at], kPiece * 4);
        file->Close();
        setrlimit(RLIMIT_FSIZE, &was);
        Check(failed > 0, "the program hears that writing failed");
    }
#endif
    Check(s_told == 1, "so does the player, once for all of them");
    u32 number = 0;
    (void)Open(c.card, "/emptied.bin", kRead)->Read(0, 4, (u8*)&number);
    Check(number == 1, "the program finds the old save");
    Save(c, 0, 3);
    Check(Within(20s, [&] { return NumberIn(folder / kFiles[0]) == 3; }), "and can save again");

#ifdef _WIN32
    const auto hold = [&](DWORD share) { return CreateFileW((folder / kFiles[0]).c_str(), GENERIC_READ, share, nullptr, OPEN_EXISTING, 0, nullptr); };
    HANDLE other = hold(FILE_SHARE_READ | FILE_SHARE_DELETE);
    Save(c, 0, 4);
    Check(Within(20s, [&] { return NumberIn(folder / kFiles[0]) == 4; }), "a reader that allows it doesn't matter");
    CloseHandle(other);
    s_told = 0;
    other = hold(FILE_SHARE_READ);
    Save(c, 0, 5);
    Check(Within(20s, [&] { return s_told == 1; }), "the player hears of a file that is held");
    CloseHandle(other);
    Check(Within(20s, [&] { return NumberIn(folder / kFiles[0]) == 5; }), "and when it is free, it gets its place");
    other = hold(FILE_SHARE_READ);
    Save(c, 0, 6);
    RecompArch::EndSaves(true);
    CloseHandle(other);
#else
    // (nothing holds a file here: a folder that can't be changed. Root may change it all the same)
    if (geteuid() == 0)
    {
        LeftOut("a save into a folder that can't be changed (root may change every folder: run this as another user)");
        return RecompArch::EndSaves(true);
    }
    fs::permissions(folder / "sdmc", fs::perms::owner_read | fs::perms::owner_exec);
    s_told = 0;
    Save(c, 0, 5);
    Check(Within(20s, [&] { return s_told == 1; }), "the player hears of a save that can't be put in its place");
    fs::permissions(folder / "sdmc", fs::perms::owner_all);
    Check(Within(20s, [&] { return NumberIn(folder / kFiles[0]) == 5; }), "and when it can, it is");
    fs::permissions(folder / "sdmc", fs::perms::owner_read | fs::perms::owner_exec);
    Save(c, 0, 6);
    RecompArch::EndSaves(true);
    fs::permissions(folder / "sdmc", fs::perms::owner_all);
#endif
    Check(NumberIn(folder / kFiles[0]) == 5, "the old one is whole");
    bool kept = false;
    std::error_code e;
    for (const auto& file : fs::directory_iterator(folder / "unfinished-kept", e)) kept |= NumberIn(file.path()) == 6;
    Check(kept, "the new one is kept beside it");
}
}   // namespace

int main(int count, char** arguments)
{
    const std::string first = count > 1 ? arguments[1] : "";
    if (first == "--write" && count == 4) return Write(arguments[2], std::atoll(arguments[3]));
    if (first == "-h" || first == "--help") return std::printf("recomparch_n3ds_saves_test [KILLS | --anything SECONDS]\n"), 0;
    const bool only = first == "--anything" && count == 3;
    const int times = first.empty() || only ? 24 : std::atoi(first.c_str());
#ifdef _WIN32
    wchar_t name[32768];
    GetModuleFileNameW(nullptr, name, (DWORD)std::size(name));
    s_me = name;
#else
    s_me = fs::read_symlink("/proc/self/exe");
#endif
    std::random_device seed;
    const u32 number = seed();
    std::mt19937 random(number);
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const fs::path root = fs::temp_directory_path() / ("n3ds-saves-" + std::to_string(number));
    std::printf("in %s\n", root.string().c_str());
    if (only)
    {
        const auto began = Clock::now();
        while (Clock::now() - began < std::chrono::seconds(std::atoi(arguments[2]))) Anything(root, 5, random);
        std::error_code e;
        if (!s_failed) fs::remove_all(root, e);
        return LastLine();
    }
    Views(root);
    Twice(root);
    Deleted(root);
    Paused(root);
    KeptOpen(root);
    Crashed(root);
    LeftOpen(root);
    MovedAway(root);
    StopInTime(root);
    Anything(root, times < 24 ? 5 : 20, random);
    Renamed(root);
    Trouble(root);
    Stops(root, 2 * times, random);
    Kills(root, times, random);
    std::error_code e;
    if (!s_failed) fs::remove_all(root, e);
    return LastLine();
}
