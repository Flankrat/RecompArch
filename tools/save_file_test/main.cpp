// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_save_file_test: runtime/platform/save_file.h on made-up saves in a temporary folder of its own.
// - the program itself has the old save open for reading (and the new file too): replaced all the same, the reader reads on
// - a second program (this one, started again) has it open, for a moment and for good: tried again; then the old save is whole, the
//   new one is kept beside it and is the save at the next start, unless the save was changed or removed since
// - a full disk: the old save stays, nothing is left beside it
// - two programs save the same file at once: always a whole save, none refused
// - a drive without the POSIX rename (made up on Windows): the program's own reader is still in nobody's way
// - a program that saves all the time is ended by force at 24 moments: always a whole save, never an older one than before
// Usage: recomparch_save_file_test                    exit code 0 when every check passes
//        recomparch_save_file_test --hold <file> <kind> <milliseconds>   (its own helpers)
//        recomparch_save_file_test --save <file> <first number>
//        recomparch_save_file_test --many <file> <number> <times>
#include "platform/save_file.h"

#include <algorithm>
#include <cstdlib>
#include <functional>
#include <random>

#ifndef _WIN32
#include "platform/self_path.h"

#include <csignal>
#include <sys/stat.h>
#include <sys/resource.h>
#include <sys/wait.h>
#endif

namespace fs = std::filesystem;
typedef std::vector<uint8_t> Bytes;

namespace
{
int s_checks = 0, s_failed = 0;
#define CHECK(cond)                                                                             \
    do {                                                                                        \
        s_checks++;                                                                             \
        if (!(cond)) { s_failed++; std::printf("FAILED line %d: %s\n", __LINE__, #cond); }      \
    } while (0)

constexpr size_t kSize = 300000;
// A save that says which one it is, in every four bytes: a mixture of two, or a cut one, is noticed
Bytes Save(uint32_t number)
{
    Bytes b(kSize);
    for (size_t i = 0; i + 4 <= b.size(); i += 4) std::memcpy(&b[i], &number, 4);
    return b;
}
int64_t Number(const fs::path& p)   // -1: no whole save
{
    Bytes b;
    uint32_t n = 0;
    if (!SaveFile_Read(p, b) || b.size() != kSize) return -1;
    std::memcpy(&n, b.data(), 4);
    return b == Save(n) ? (int64_t)n : -1;
}
int Files(const fs::path& dir)
{
    return (int)std::distance(fs::directory_iterator(dir), fs::directory_iterator());
}
fs::path Fresh(const fs::path& root, const char* name)
{
    fs::create_directory(root / name);
    return root / name;
}
void Rest(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

// ---- this program a second time
#ifdef _WIN32
typedef HANDLE Process;
Process Start(const std::vector<std::wstring>& args)
{
    wchar_t self[MAX_PATH * 4];
    GetModuleFileNameW(nullptr, self, MAX_PATH * 4);
    std::wstring line = L"\"" + std::wstring(self) + L"\"";
    for (const std::wstring& a : args) line += L" \"" + a + L"\"";
    STARTUPINFOW si = {};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi = {};
    if (!CreateProcessW(self, line.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) return nullptr;
    CloseHandle(pi.hThread);
    return pi.hProcess;
}
bool Runs(Process p) { return WaitForSingleObject(p, 0) == WAIT_TIMEOUT; }
void End(Process p)
{
    TerminateProcess(p, 9);
    WaitForSingleObject(p, INFINITE);
    CloseHandle(p);
}
int ExitCode(Process p)
{
    DWORD code = 1;
    GetExitCodeProcess(p, &code);
    CloseHandle(p);
    return (int)code;
}
std::wstring Arg(const fs::path& p) { return p.wstring(); }
std::wstring Arg(int64_t n) { return std::to_wstring(n); }
#else
typedef pid_t Process;
Process Start(const std::vector<std::string>& args)
{
    const fs::path self = Platform_SelfPath();
    const pid_t p = fork();
    if (p) return p;
    std::vector<char*> v{ const_cast<char*>("save_file_test") };
    for (const std::string& a : args) v.push_back(const_cast<char*>(a.c_str()));
    v.push_back(nullptr);
    execv(self.c_str(), v.data());
    _exit(127);
}
bool Runs(Process p)
{
    siginfo_t info{};
    return waitid(P_PID, (id_t)p, &info, WEXITED | WNOHANG | WNOWAIT) == 0 && info.si_pid == 0;
}
void End(Process p)
{
    kill(p, SIGKILL);
    waitpid(p, nullptr, 0);
}
int ExitCode(Process p)
{
    int status = 1;
    return waitpid(p, &status, 0) == p && WIFEXITED(status) ? WEXITSTATUS(status) : 1;
}
std::string Arg(const fs::path& p) { return p.string(); }
std::string Arg(int64_t n) { return std::to_string(n); }
#endif

// --hold: has the file open as other programs do, says so with a file beside it, and lets go after a time
int Hold(const fs::path& file, int kind, int ms)
{
#ifdef _WIN32
    // 0: as fopen (others may read and write); 1: nobody else may do anything; 2: for writing; 3: mapped into memory; 4: others may only read;
    // 5: others may read and rename
    HANDLE h = CreateFileW(file.c_str(), kind == 2 ? GENERIC_READ | GENERIC_WRITE : GENERIC_READ, kind == 1 ? 0 : kind == 4 ? FILE_SHARE_READ : kind == 5 ? FILE_SHARE_READ | FILE_SHARE_DELETE : FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return 1;
    if (kind == 3 && !MapViewOfFile(CreateFileMappingW(h, nullptr, PAGE_READONLY, 0, 0, nullptr), FILE_MAP_READ, 0, 0, 0)) return 1;
#else
    (void)kind;
    std::FILE* h = std::fopen(file.c_str(), "rb");
    if (!h) return 1;
#endif
    std::FILE* told = SaveFile_Open(file.parent_path() / "held", "wb");
    if (!told) return 1;
    std::fclose(told);
    Rest(ms);
    return 0;
}
Process Holder(const fs::path& file, int kind, int ms)
{
    const fs::path told = file.parent_path() / "held";
    const Process p = Start({ Arg(fs::path("--hold")), Arg(file), Arg((int64_t)kind), Arg((int64_t)ms) });
    for (int i = 0; i < 12000 && !fs::exists(told) && Runs(p); i++) Rest(5);   // (a minute against a hang)
    CHECK(fs::exists(told));
    // (its handle on this file may still be closing)
    for (int i = 0; i < 12000 && fs::exists(told); i++)
    {
        std::error_code ec;
        fs::remove(told, ec);
        if (ec) Rest(5);
    }
    return p;
}

// --save: one save after the other until it is ended
int SaveOn(const fs::path& file, uint32_t number)
{
    for (;; number++)
        if (!SaveFile_Replace(file, Save(number))) return 1;
}

// --many: saves of a length of its own, for TwoPrograms
Bytes Own(uint32_t number) { return Bytes(100000 + 70000 * (size_t)number, (uint8_t)number); }
int SaveMany(const fs::path& file, uint32_t number, int times)
{
    int refused = 0;
    for (int i = 0; i < times; i++)
        if (std::string why; !SaveFile_Replace(file, Own(number), &why, { .wait_ms = 60000 })) refused++, std::printf("program %u, save %d refused: %s\n", number, i + 1, why.c_str());
    return refused != 0;
}

// ---- the tests
void OwnReader(const fs::path& root)
{
    const fs::path dir = Fresh(root, "own"), save = dir / "own.sav";
    std::string why = "unchanged";
    CHECK(SaveFile_Replace(save, Save(1), &why) && Number(save) == 1 && why == "unchanged" && Files(dir) == 1);
    std::FILE* reader = SaveFile_Open(save, "rb");
    uint32_t first = 0, later = 0;
    CHECK(reader && std::fread(&first, 4, 1, reader) == 1 && first == 1);
    CHECK(SaveFile_Replace(save, Save(2), &why, { .wait_ms = 0 }));   // (at once: nobody is in the way)
    CHECK(Number(save) == 2 && Files(dir) == 1);
    CHECK(!std::fseek(reader, 200000, SEEK_SET) && std::fread(&later, 4, 1, reader) == 1 && later == 1);   // it reads on in the old one
    std::fclose(reader);

    // a console that writes its file itself and keeps readers on both
    const fs::path beside = dir / "own.sav.new";
    std::FILE* f = SaveFile_Open(beside, "w+b");
    const Bytes three = Save(3);
    CHECK(f && std::fwrite(three.data(), 1, three.size(), f) == three.size() && SaveFile_Flush(f));
    std::fclose(f);
    std::FILE *a = SaveFile_Open(save, "rb"), *b = SaveFile_Open(beside, "rb");
    CHECK(a && b && SaveFile_Commit(beside, save, &why, { .wait_ms = 0 }) && Number(save) == 3 && Files(dir) == 1);
    std::fclose(a), std::fclose(b);
    CHECK(!SaveFile_Commit(beside, save, &why) && !why.empty() && Number(save) == 3);   // there is no such file

    // how files are opened
    f = SaveFile_Open(save, "r+b");
    const uint32_t mark = 9;
    CHECK(f && std::fwrite(&mark, 4, 1, f) == 1 && !std::fclose(f) && fs::file_size(save) == kSize);
    f = SaveFile_Open(dir / "added", "ab");
    CHECK(f && std::fwrite("one", 1, 3, f) == 3 && !std::fclose(f));
    f = SaveFile_Open(dir / "added", "a+b");
    CHECK(f && std::fwrite("two", 1, 3, f) == 3 && !std::fclose(f));
    Bytes text;
    CHECK(SaveFile_Read(dir / "added", text) && std::string(text.begin(), text.end()) == "onetwo");
    f = SaveFile_Open(dir / "added", "wb");
    CHECK(f && !std::fclose(f) && fs::file_size(dir / "added") == 0 && SaveFile_Read(dir / "added", text) && text.empty());
    errno = 0;
    CHECK(!SaveFile_Open(dir / "none", "rb") && errno == ENOENT && !SaveFile_Open(dir / "none", "r+b") && !fs::exists(dir / "none"));
    bool there = true;
    CHECK(!SaveFile_Read(dir / "none", text, &there) && !there && !SaveFile_Read(dir, text, &there) && there);

    // a name with letters of many countries, an empty save, no folder
    const fs::path name = dir / fs::path(u8"Sav\u00e9 \u30dd\u30b1 \u00f1.sav");
    CHECK(SaveFile_Replace(name, Save(4)) && Number(name) == 4 && SaveFile_Replace(name, Bytes()) && fs::file_size(name) == 0);
    why.clear();
    CHECK(!SaveFile_Replace(dir / "nowhere" / "a.sav", Save(1), &why) && !why.empty());
    // a path of more than 260 letters
    fs::path deep = dir;
    for (int i = 0; i < 5; i++)
    {
        deep /= std::string(60, (char)('a' + i));
        std::error_code made;
        fs::create_directory(save_file_detail::Long(deep), made);
    }
    CHECK(SaveFile_Replace(deep / "a.sav", Save(1), &why) && SaveFile_Replace(deep / "a.sav", Save(2), &why) && Number(deep / "a.sav") == 2);
    CHECK(SaveFile_Recover(deep / "a.sav").empty());
    // (what is found there is spelled as it was asked for)
    g_saveFileFailRename = [](const fs::path&, const fs::path& to) { return to.extension() == ".sav"; };
    CHECK(!SaveFile_Replace(deep / "a.sav", Save(3), &why, { .keep = true, .wait_ms = 0 }));
    g_saveFileFailRename = nullptr;
    const auto found = SaveFile_RecoverFolder(deep);
    CHECK(found.size() == 1 && found[0].save == deep / "a.sav" && found[0].file.parent_path() == deep && Number(deep / "a.sav") == 3);
    // a folder that is just short enough, with a save whose name makes it too long
    fs::path shorter = dir;
    for (size_t left = fs::absolute(dir).native().size(); left < 165;)
    {
        const size_t n = std::min<size_t>(100, std::max<size_t>(1, 164 - left));
        shorter /= std::string(n, 's');
        left += n + 1;
    }
    std::error_code any;
    fs::create_directories(shorter, any);
    const fs::path named = shorter / (std::string(80, 'n') + ".sav");
    CHECK(SaveFile_Replace(named, Save(1), &why));
    g_saveFileFailRename = [](const fs::path&, const fs::path& to) { return to.extension() == ".sav"; };
    CHECK(!SaveFile_Replace(named, Save(2), &why, { .keep = true, .wait_ms = 0 }));
    g_saveFileFailRename = nullptr;
    const auto near_limit = SaveFile_RecoverFolder(shorter);
    CHECK(near_limit.size() == 1 && near_limit[0].state == SaveFileFound::Restored && near_limit[0].save == named && Number(named) == 2);
    CHECK(SaveFile_Rename(named, save_file_detail::With(named, ".old-save-1")) && SaveFile_RecoverFolder(shorter).empty() && Number(named) == 2);
    // a relative name
    const fs::path was = fs::current_path();
    fs::current_path(dir);
    CHECK(SaveFile_Replace("here.sav", Save(5)) && SaveFile_Replace("here.sav", Save(6)) && Number(dir / "here.sav") == 6);
    CHECK(SaveFile_Recover("here.sav").empty());
    fs::current_path(was);

    // a save that is a link stays one
    std::error_code ec;
    fs::create_symlink(dir / "here.sav", dir / "link.sav", ec);
    if (ec) std::printf("note: no links can be made here; that case was skipped\n");
    else
    {
        CHECK(SaveFile_Replace(dir / "link.sav", Save(7)) && fs::is_symlink(fs::symlink_status(dir / "link.sav")) && Number(dir / "here.sav") == 7);
        fs::create_symlink(fs::path("away") / "there.sav", dir / "gone.sav");   // (a drive that isn't there now)
        CHECK(!SaveFile_Replace(dir / "gone.sav", Save(8), &why) && fs::is_symlink(fs::symlink_status(dir / "gone.sav")));
        fs::create_directory(dir / "away");
        CHECK(SaveFile_Replace(dir / "gone.sav", Save(8)) && fs::is_symlink(fs::symlink_status(dir / "gone.sav")) && Number(dir / "away" / "there.sav") == 8);
    }
}

// What ended programs left is removed after ten minutes, and nothing else is
void LeftOvers(const fs::path& root)
{
    const fs::path dir = Fresh(root, "left"), save = dir / "a.sav";
    CHECK(SaveFile_Replace(save, Save(1)));
    const auto put = [&](const char* name, int minutes) {
        std::fclose(SaveFile_Open(dir / name, "wb"));
        fs::last_write_time(dir / name, fs::last_write_time(save) - std::chrono::minutes(minutes));
    };
    for (const char* name : { "a.sav.1f3c-0.tmp", "a.sav.12-ab.tmp" }) put(name, 60);
    for (const char* name : { "a.sav.txt", "a.sav.tmp", "a.sav.my.tmp", "a.sav.1-2.tmpx", "b.sav.1-2.tmp", "a.sav.-1.tmp", "xa.sav.1-2.tmp" }) put(name, 60);
    put("a.sav.77-1.tmp", 5);   // another program may be writing this one
    fs::create_directory(dir / "a.sav.99-1.tmp");
    fs::last_write_time(dir / "a.sav.99-1.tmp", fs::last_write_time(save) - std::chrono::hours(1));
    CHECK(SaveFile_Replace(save, Save(2)) && Number(save) == 2 && Files(dir) == 10);
    CHECK(!fs::exists(dir / "a.sav.1f3c-0.tmp") && fs::exists(dir / "a.sav.tmp") && !fs::exists(dir / "a.sav.12-ab.tmp"));
    // which names a console hides from the game
    for (const char* name : { "a.sav.1f3c-0.tmp", "a.sav.unsaved-new", "a.unsaved-12-ab", "a.sav.not-used-1", "a.sav.old-save-2" }) CHECK(SaveFile_IsHelper(dir / name));
    for (const char* name : { "a.sav", "a", "a.tmp", "a.sav.tmp", ".unsaved-1", "a.my.tmp", "a.sav.bak", "a.sav.unsaved-", "a.sav.unsaved-mine", "a.sav.unsaved-12",
                              "a.sav.unsaved-12-ab.1f-0.tmpx", "a.sav.not-used-", "a.sav.old-save-from-my-brother", "a.sav.old-save-2b" }) CHECK(!SaveFile_IsHelper(dir / name));
    // the same, whatever address the linker gives the text of the ending
    {
        const std::string mark = save_file_detail::kUnsaved;
        const fs::path::string_type name = fs::path("a.sav.unsaved-12-ab").native(), one = fs::path("a.sav.unsaved-new").native();
        size_t length = 0;
        fs::path::string_type rest;
        CHECK(mark.c_str() != save_file_detail::kUnsaved && save_file_detail::IsKept(name, mark.c_str(), length, rest) && length == 5);
        CHECK(save_file_detail::IsKept(one, mark.c_str(), length, rest) && length == 5);
    }
    // what a player calls nearly the same stays, also when there is no save
    const fs::path mine = Fresh(root, "mine");
    for (const char* name : { "a.sav.old-save-from-my-brother", "a.sav.unsaved-mine", "a.sav.unsaved-12-ab.1f-0.tmp" }) std::fclose(SaveFile_Open(mine / name, "wb"));
    CHECK(SaveFile_RecoverFolder(mine).empty() && !fs::exists(mine / "a.sav") && Files(mine) == 3);
    CHECK(SaveFile_Replace(mine / "a.sav", Save(1)));
    SaveFile_Forget(mine / "a.sav");
    CHECK(SaveFile_RecoverFolder(mine).empty() && Files(mine) == 4);
    // a folder that has the save's name isn't moved
    fs::create_directories(mine / "b.sav" / "inside");
    CHECK(!SaveFile_Replace(mine / "b.sav", Save(1), nullptr, { .keep = true, .wait_ms = 60 }) && fs::exists(mine / "b.sav" / "inside") && Files(mine) == 5);
#ifndef _WIN32
    struct stat st{};
    CHECK(!::chmod(save.c_str(), 0600) && SaveFile_Replace(save, Save(3)) && !::stat(save.c_str(), &st) && (st.st_mode & 0777) == 0600);
#endif
}

void TwoPrograms(const fs::path& root)
{
    const fs::path dir = Fresh(root, "two"), save = dir / "a.sav";
    CHECK(SaveFile_Replace(save, Own(1)));
    Process p[2];
    for (int i = 0; i < 2; i++) p[i] = Start({ Arg(fs::path("--many")), Arg(save), Arg((int64_t)i + 1), Arg((int64_t)150) });
    int looks = 0, wrong = 0;
    for (; Runs(p[0]) || Runs(p[1]); looks++)
    {
        Bytes b;
        wrong += !SaveFile_Read(save, b) || (b != Own(1) && b != Own(2));
    }
    for (const Process one : p) CHECK(ExitCode(one) == 0);   // (1: a save was refused)
    CHECK(looks > 0 && wrong == 0 && Files(dir) == 1);
}

// The file a write makes for itself: never one that is there already, and never the same for two threads
fs::path s_seen;
void OwnNames(const fs::path& root)
{
    const fs::path dir = Fresh(root, "names"), save = dir / "a.sav";
    g_saveFileFailClose = [](const fs::path& tmp) { return s_seen = tmp, false; };
    CHECK(SaveFile_Replace(save, Save(1)));
    // <save>.<process>-<count>.tmp: the next one is somebody else's file already
    const std::string name = s_seen.filename().string();
    const size_t line = name.rfind('-');
    char next[32];
    std::snprintf(next, sizeof next, "-%lx.tmp", std::strtoul(name.c_str() + line + 1, nullptr, 16) + 1);
    const fs::path taken = dir / (name.substr(0, line) + next);
    std::FILE* f = SaveFile_Open(taken, "wb");
    CHECK(f && std::fputs("mine", f) >= 0 && !std::fclose(f));
    CHECK(SaveFile_Replace(save, Save(2)) && Number(save) == 2 && s_seen != taken && fs::file_size(taken) == 4);
    g_saveFileFailClose = nullptr;
    fs::remove(taken);
    std::atomic<int> wrong{ 0 }, running{ 2 };
    std::thread threads[2];
    for (uint32_t t = 0; t < 2; t++)
        threads[t] = std::thread([&, t] {
            for (int i = 0; i < 100; i++) wrong += !SaveFile_Replace(save, Own(t + 1), nullptr, { .wait_ms = 60000 });
            running--;
        });
    while (running)
    {
        Bytes b;
        wrong += !SaveFile_Read(save, b) || (b != Own(1) && b != Own(2) && b != Save(2));
    }
    for (std::thread& t : threads) t.join();
    CHECK(wrong == 0 && Files(dir) == 1);
}

// The new file stays when it can't take the save's place, and a game renames its own saves
void TakePlace(const fs::path& root)
{
    const fs::path dir = Fresh(root, "place"), save = dir / "a.sav", written = dir / "a.new";
    std::string why;
    CHECK(SaveFile_Replace(save, Save(1)) && SaveFile_Replace(written, Save(2)));
    g_saveFileFailRename = [](const fs::path&, const fs::path& to) { return to.extension() == ".sav"; };
    CHECK(!SaveFile_TakePlace(written, save, &why, 60) && why.find("another program") != std::string::npos);
    CHECK(Number(save) == 1 && Number(written) == 2 && Files(dir) == 2);
    CHECK(!SaveFile_Rename(written, dir / "b.sav", &why, 60) && Number(written) == 2 && !fs::exists(dir / "b.sav"));
    g_saveFileFailRename = nullptr;
    std::FILE* reader = SaveFile_Open(save, "rb");
    CHECK(SaveFile_TakePlace(written, save, &why, 0) && Number(save) == 2 && Files(dir) == 1);
    std::fclose(reader);
    CHECK(!SaveFile_TakePlace(written, save, &why, 0) && Number(save) == 2);   // there is no such file
    // names: a file, over another one that is open, and a folder
    CHECK(SaveFile_Replace(dir / "b.sav", Save(3)));
    reader = SaveFile_Open(dir / "b.sav", "rb");
    CHECK(SaveFile_Rename(save, dir / "b.sav", &why, 0) && !fs::exists(save) && Number(dir / "b.sav") == 2);
    std::fclose(reader);
    fs::create_directory(dir / "slot");
    CHECK(SaveFile_Replace(dir / "slot" / "c.sav", Save(4)) && SaveFile_Rename(dir / "slot", dir / "slot2", &why, 0));
    CHECK(Number(dir / "slot2" / "c.sav") == 4 && !fs::exists(dir / "slot") && !SaveFile_Rename(dir / "slot", dir / "slot3", &why, 0) && !why.empty());
    // a folder never takes a file's place, nor a file a folder's
    CHECK(!SaveFile_Rename(dir / "slot2", dir / "b.sav", &why, 0) && Number(dir / "b.sav") == 2 && Number(dir / "slot2" / "c.sav") == 4);
    g_saveFileNoPosixRename = 87;
    CHECK(!SaveFile_Rename(dir / "slot2", dir / "b.sav", &why, 0) && Number(dir / "b.sav") == 2 && Number(dir / "slot2" / "c.sav") == 4);
    g_saveFileNoPosixRename = 0;
    CHECK(!SaveFile_Rename(dir / "b.sav", dir / "slot2", &why, 0) && Number(dir / "b.sav") == 2 && Number(dir / "slot2" / "c.sav") == 4);
    // what an ended program left is removed by these too
    for (int i = 0; i < 2; i++)
    {
        CHECK(SaveFile_Replace(save, Save(1)) && SaveFile_Replace(written, Save(2)));
        const fs::path left = dir / "a.sav.12-3.tmp";
        std::fclose(SaveFile_Open(left, "wb"));
        fs::last_write_time(left, fs::last_write_time(written) - std::chrono::hours(1));
        CHECK((i ? SaveFile_TakePlace(written, save) : SaveFile_Commit(written, save)) && !fs::exists(left) && Number(save) == 2);
    }
    fs::remove(save);
#ifndef _WIN32
    // a link that leads to another drive (memory, where the system has that)
    const fs::path away = fs::path("/dev/shm") / dir.parent_path().filename();
    std::error_code ec;
    struct stat here{}, there{};
    if (fs::create_directory(away, ec) && !::stat(dir.c_str(), &here) && !::stat(away.c_str(), &there) && here.st_dev != there.st_dev)
    {
        CHECK(SaveFile_Replace(away / "a.sav", Save(5)));
        fs::create_symlink(away / "a.sav", save);
        CHECK(SaveFile_Replace(written, Save(6)) && SaveFile_TakePlace(written, save, &why, 0) && Number(away / "a.sav") == 6 && !fs::exists(written));
        CHECK(SaveFile_Replace(written, Save(7)) && SaveFile_Commit(written, save, &why) && Number(away / "a.sav") == 7 && !fs::exists(written));
        CHECK(fs::is_symlink(fs::symlink_status(save)) && Files(away) == 1);
    }
    else std::printf("note: no second drive here; that case was skipped\n");
    fs::remove_all(away, ec);
#endif
}

// The order that protects against a power cut: the data is on the disk before any rename that could put it in a save's place, and the
// folder's names after it. (g_saveFileFailRename is asked before every rename)
int s_unflushed = 0, s_renames = 0, s_folders = 0;
void Order(const fs::path& root)
{
    const fs::path dir = Fresh(root, "order"), save = dir / "a.sav", written = dir / "a.new";
    const auto counted = [&](const std::function<bool()>& write, bool good, int renames) {
        g_saveFileFlushes = 0, g_saveFileFolderFlushes = 0, s_unflushed = s_renames = s_folders = 0;
        g_saveFileFailRename = [](const fs::path&, const fs::path&) {
            s_renames++, s_unflushed += g_saveFileFlushes == 0, s_folders += g_saveFileFolderFlushes;
            return false;
        };
        const bool done = write();
        g_saveFileFailRename = nullptr;
#ifdef _WIN32
        const int folders = 0;
#else
        const int folders = good ? 1 : 0;
#endif
        return done == good && s_renames == renames && !s_unflushed && !s_folders && g_saveFileFolderFlushes == folders;
    };
    const auto beside = [&](uint32_t n) {   // as a console writes it itself: not flushed
        const Bytes b = Save(n);
        std::FILE* f = SaveFile_Open(written, "wb");
        CHECK(f && std::fwrite(b.data(), 1, b.size(), f) == b.size() && !std::fclose(f));
    };
    CHECK(counted([&] { return SaveFile_Replace(save, Save(1)); }, true, 1));
    CHECK(counted([&] { return SaveFile_Replace(save, Save(2)); }, true, 1));
    beside(3);
    CHECK(counted([&] { return SaveFile_Commit(written, save); }, true, 1) && Number(save) == 3);
    beside(4);
    CHECK(counted([&] { return SaveFile_TakePlace(written, save); }, true, 1) && Number(save) == 4);
    g_saveFileFailClose = [](const fs::path&) { return true; };
    CHECK(counted([&] { return SaveFile_Replace(save, Save(5)); }, false, 0) && Number(save) == 4);
    g_saveFileFailClose = nullptr;
}

int Kept(const fs::path& dir)
{
    int n = 0;
    for (const auto& e : fs::directory_iterator(dir)) n += e.path().filename().string().find(".unsaved-") != std::string::npos;
    return n;
}

// What happens when the new save can't take the old one's place. `fail` and `free`: somebody gets in the way, and out of it
template <class Fail, class Free>
void NotReplaced(const fs::path& dir, Fail fail, Free free)
{
    const fs::path save = dir / "a.sav";
    const SaveFileOptions keep = { .keep = true, .wait_ms = 60 };
    std::string why;
    CHECK(SaveFile_Replace(save, Save(1)));
    fail(save);
    CHECK(!SaveFile_Replace(save, Save(2), &why, { .wait_ms = 60 }) && why.find("another program") != std::string::npos);
    CHECK(Kept(dir) == 0);
    CHECK(!SaveFile_Replace(save, Save(3), &why, keep) && why.find("next start") != std::string::npos && Kept(dir) == 1);
    CHECK(!SaveFile_Replace(save, Save(4), &why, keep) && Kept(dir) == 1);   // the newest one is kept
    // the next start, still in the way: the newer one can be read
    auto found = SaveFile_Recover(save, 60);
    CHECK(found.size() == 1 && found[0].state == SaveFileFound::Waiting && Number(found[0].file) == 4 && found[0].save == save);
    free();
    CHECK(Number(save) == 1 && Files(dir) == 2);
    CHECK(SaveFile_Recover(dir / "b.sav").empty() && Kept(dir) == 1);        // (another save's name)
    found = SaveFile_Recover(save);
    CHECK(found.size() == 1 && found[0].state == SaveFileFound::Restored && Number(save) == 4 && Files(dir) == 1);
    CHECK(SaveFile_Recover(save).empty());

    // a later write that works: the kept one is out of date
    fail(save);
    CHECK(!SaveFile_Replace(save, Save(5), &why, keep) && Kept(dir) == 1);
    free();
    CHECK(SaveFile_Replace(save, Save(6)) && Files(dir) == 1 && SaveFile_Recover(save).empty() && Number(save) == 6);

    // changed by somebody else since: that counts, and the kept one stays under another name
    fail(save);
    CHECK(!SaveFile_Replace(save, Save(7), &why, keep));
    free();
    CHECK(SaveFile_Replace(dir / "other", Save(8)));
    fs::last_write_time(dir / "other", fs::last_write_time(save) - std::chrono::hours(24));   // (an old copy put back: its time is older)
    fs::rename(dir / "other", save);
    found = SaveFile_RecoverFolder(dir);
    CHECK(found.size() == 1 && found[0].state == SaveFileFound::NotUsed && Number(save) == 8 && Number(found[0].file) == 7 && Kept(dir) == 0);
    CHECK(SaveFile_RecoverFolder(dir).empty());

    // removed by the player: it doesn't come back. Removed by the game: nothing is left
    fail(save);
    CHECK(!SaveFile_Replace(save, Save(9), &why, keep));
    free();
    fs::remove(save);
    found = SaveFile_Recover(save);
    CHECK(found.size() == 1 && found[0].state == SaveFileFound::NotUsed && !fs::exists(save) && Number(found[0].file) == 9);
    CHECK(SaveFile_Replace(save, Save(10)));
    fail(save);
    CHECK(!SaveFile_Replace(save, Save(11), &why, keep) && Kept(dir) == 1);
    free();
    SaveFile_Forget(save);
    CHECK(Kept(dir) == 0 && Number(save) == 10);
}

// Drives that don't know the POSIX rename, and what a program leaves that is ended in the middle of the way around it
void OtherDrives(const fs::path& root)
{
    const fs::path dir = Fresh(root, "drives"), save = dir / "a.sav";
    std::string why;
    CHECK(SaveFile_Replace(save, Save(0)));
#ifdef _WIN32
    uint32_t n = 0;
    for (const int error : { ERROR_INVALID_PARAMETER, ERROR_INVALID_FUNCTION, ERROR_NOT_SUPPORTED, ERROR_ACCESS_DENIED })
    {
        g_saveFileNoPosixRename = error;
        CHECK(SaveFile_Replace(save, Save(++n), &why, { .wait_ms = 0 }) && Number(save) == n && Files(dir) == 1);
        std::FILE* reader = SaveFile_Open(save, "rb");
        CHECK(!SaveFile_Replace(save, Save(90), &why, { .wait_ms = 60 }) && Number(save) == n && Files(dir) == 1);
        CHECK(SaveFile_Replace(save, Save(++n), &why, { .keep = true, .wait_ms = 0 }) && Number(save) == n);
        CHECK(SaveFile_Replace(save, Save(++n), &why, { .keep = true, .wait_ms = 0 }) && Number(save) == n);
        uint32_t first = 0;
        CHECK(reader && std::fread(&first, 4, 1, reader) == 1 && first == n - 2);
        std::fclose(reader);
        CHECK(SaveFile_Recover(save).empty() && Files(dir) == 1 && Number(save) == n);
        // write-protected: the way around it isn't a way around that
        SetFileAttributesW(save.c_str(), FILE_ATTRIBUTE_READONLY);
        CHECK(!SaveFile_Replace(save, Save(91), &why, { .keep = true }) && why.find("write-protected") != std::string::npos && Number(save) == n);
        SetFileAttributesW(save.c_str(), FILE_ATTRIBUTE_NORMAL);
        SaveFile_Forget(save);
        g_saveFileNoPosixRename = 0;
    }
    // another program holds it: refused, kept, and used later, as on every drive
    g_saveFileNoPosixRename = ERROR_INVALID_PARAMETER;
    Process held = nullptr;
    NotReplaced(Fresh(root, "drivesheld"), [&](const fs::path& file) { held = Holder(file, 0, 600000); }, [&] { End(held); });
    g_saveFileNoPosixRename = 0;
#endif
    // ended between the two renames: the old save is back, the newest of them
    CHECK(SaveFile_Replace(save, Save(20)));
    fs::rename(save, dir / "a.sav.old-save-2");
    CHECK(SaveFile_Replace(dir / "a.sav.old-save-1", Save(19)));
    fs::last_write_time(dir / "a.sav.old-save-1", fs::last_write_time(dir / "a.sav.old-save-2") - std::chrono::hours(1));
    CHECK(SaveFile_Recover(dir / "b.sav").empty() && Files(dir) == 2);
    CHECK(SaveFile_RecoverFolder(dir).empty() && Number(save) == 20 && Files(dir) == 1);
    // ended after them: the new one stays. Deleted by the game: nothing comes back
    CHECK(SaveFile_Replace(dir / "a.sav.old-save-1", Save(19)) && SaveFile_Recover(save).empty() && Number(save) == 20 && Files(dir) == 1);
    CHECK(SaveFile_Replace(dir / "a.sav.old-save-1", Save(19)));
    SaveFile_Forget(save);
    CHECK(Files(dir) == 1);
}

void OtherProgram(const fs::path& root)
{
#ifdef _WIN32
    for (int kind = 0; kind < 4; kind++)
    {
        const fs::path dir = Fresh(root, ("held" + std::to_string(kind)).c_str()), save = dir / "a.sav";
        CHECK(SaveFile_Replace(save, Save(1)));
        // for a moment, as a virus scanner: tried again until it lets go
        Process p = Holder(save, kind, 300);
        std::string why;
        CHECK(SaveFile_Replace(save, Save(2), &why, { .wait_ms = 20000 }) && Number(save) == 2);   // (long: this PC may be busy)
        End(p);
        // for good
        Process held = nullptr;
        NotReplaced(dir, [&](const fs::path& file) { held = Holder(file, kind, 600000); }, [&] { End(held); });
    }
    // somebody looks at the new file before it is renamed
    const fs::path dir = Fresh(root, "heldnew"), save = dir / "a.sav", beside = dir / "a.sav.new";
    CHECK(SaveFile_Replace(save, Save(1)) && SaveFile_Replace(beside, Save(2)));
    Process p = Holder(beside, 0, 300);
    CHECK(SaveFile_Commit(beside, save, nullptr, { .wait_ms = 20000 }) && Number(save) == 2);
    End(p);
    // and lets nobody write to it (the flush needs that): for a moment, and for good. Then a copy is kept
    CHECK(SaveFile_Replace(beside, Save(3)));
    p = Holder(beside, 4, 300);
    CHECK(SaveFile_Commit(beside, save, nullptr, { .keep = true, .wait_ms = 20000 }) && Number(save) == 3);
    End(p);
    for (const int kind : { 0, 4 })
    {
        CHECK(SaveFile_Replace(save, Save(2)) && SaveFile_Replace(beside, Save(4)));
        p = Holder(beside, kind, 600000);
        CHECK(!SaveFile_Commit(beside, save, nullptr, { .keep = true, .wait_ms = 60 }) && Number(save) == 2 && Kept(dir) == 1);
        End(p);
        const auto found = SaveFile_Recover(save);
        CHECK(found.size() == 1 && found[0].state == SaveFileFound::Restored && Number(save) == 4 && Kept(dir) == 0);
        std::error_code gone;
        fs::remove(beside, gone);
    }
    // one that lets it be renamed, but not flushed: a flushed copy is kept, not the file as it is
    CHECK(SaveFile_Replace(save, Save(2)) && SaveFile_Replace(beside, Save(5)));
    const auto file_number = [](const fs::path& f) {
        BY_HANDLE_FILE_INFORMATION info = {};
        const HANDLE h = CreateFileW(f.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
        GetFileInformationByHandle(h, &info);
        CloseHandle(h);
        return (uint64_t)info.nFileIndexHigh << 32 | info.nFileIndexLow;
    };
    const uint64_t as_it_is = file_number(beside);
    p = Holder(beside, 5, 600000);
    g_saveFileFlushes = 0;
    CHECK(g_saveFileFlushes == 0 && !SaveFile_Commit(beside, save, nullptr, { .keep = true, .wait_ms = 60 }) && Number(save) == 2 && Kept(dir) == 1 && g_saveFileFlushes == 1);
    for (const auto& e : fs::directory_iterator(dir))
        if (e.path().filename().string().find(".unsaved-") != std::string::npos) CHECK(file_number(e.path()) != as_it_is && Number(e.path()) == 5);
    End(p);
    CHECK(SaveFile_Recover(save).size() == 1 && Number(save) == 5 && SaveFile_Replace(save, Save(2)));
    // nobody may read the save: it isn't taken for none
    p = Holder(save, 1, 600000);
    Bytes b;
    bool there = false;
    CHECK(!SaveFile_Read(save, b, &there) && there);
    End(p);
    CHECK(SaveFile_Read(save, b, &there) && there && SaveFile_Replace(save, Save(2)));
    // write-protected: said at once, not after a long time of trying
    CHECK(SetFileAttributesW(save.c_str(), FILE_ATTRIBUTE_READONLY));
    std::string why;
    const auto t0 = std::chrono::steady_clock::now();
    CHECK(!SaveFile_Replace(save, Save(3), &why, { .wait_ms = 600000 }) && why.find("write-protected") != std::string::npos && Number(save) == 2);
    CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::minutes(5));
    SetFileAttributesW(save.c_str(), FILE_ATTRIBUTE_NORMAL);
#else
    // Linux lets nobody get in the way
    const fs::path dir = Fresh(root, "held"), save = dir / "a.sav";
    CHECK(SaveFile_Replace(save, Save(1)));
    const Process p = Holder(save, 0, 600000);
    CHECK(SaveFile_Replace(save, Save(2), nullptr, { .wait_ms = 0 }) && Number(save) == 2);
    End(p);
#endif
    // the same with a rename that fails on purpose, on every system
    NotReplaced(Fresh(root, "madeup"),
                [](const fs::path&) { g_saveFileFailRename = [](const fs::path&, const fs::path& to) { return to.extension() == ".sav"; }; },
                [] { g_saveFileFailRename = nullptr; });
    // in the way for the first tries only
    static int tries;
    tries = 5;
    const fs::path busy = Fresh(root, "busy") / "a.sav";
    g_saveFileFailRename = [](const fs::path&, const fs::path&) { return tries-- > 0; };
    CHECK(SaveFile_Replace(busy, Save(1), nullptr, { .wait_ms = 20000 }) && Number(busy) == 1 && tries == -1);
    g_saveFileFailRename = nullptr;
}

void FullDisk(const fs::path& root)
{
    const fs::path dir = Fresh(root, "full"), save = dir / "a.sav";
    std::string why;
    CHECK(SaveFile_Replace(save, Save(1)));
    g_saveFileFailClose = [](const fs::path&) { return true; };
    CHECK(!SaveFile_Replace(save, Save(2), &why, { .keep = true }) && why.find("full") != std::string::npos);
    g_saveFileFailClose = nullptr;
    CHECK(Number(save) == 1 && Files(dir) == 1);   // (a save that may be cut is never kept)
#ifndef _WIN32
    // the kernel takes no byte past a limit in a file: what is written is really cut. A small save stays in the stream's buffer
    // until the flush, a large one doesn't
    for (const size_t size : { (size_t)100, kSize })
    {
        rlimit before{};
        getrlimit(RLIMIT_FSIZE, &before);
        signal(SIGXFSZ, SIG_IGN);
        rlimit small = before;
        small.rlim_cur = size == kSize ? 4096 : 50;
        const bool set = !setrlimit(RLIMIT_FSIZE, &small), wrote = SaveFile_Replace(save, Bytes(size, 7), &why, { .keep = true });
        setrlimit(RLIMIT_FSIZE, &before);
        CHECK(set && !wrote && why.find("full") != std::string::npos && Number(save) == 1 && Files(dir) == 1);
    }
#endif
    CHECK(SaveFile_Replace(save, Save(4)) && Number(save) == 4);
}

void Ended(const fs::path& root)
{
    const fs::path dir = Fresh(root, "ended"), save = dir / "a.sav";
    CHECK(SaveFile_Replace(save, Save(0)));
    std::mt19937 random(std::random_device{}());
    int64_t last = 0;
    int whole = 0, forward = 0, running = 0, cut = 0;
    constexpr int kTimes = 24;
    for (int i = 0; i < kTimes; i++)
    {
        const Process p = Start({ Arg(fs::path("--save")), Arg(save), Arg(last + 1) });
        // it has saved at least once (a minute against a hang); this program reads the save meanwhile and is in nobody's way
        int64_t now = last;
        bool read = true;
        for (int t = 0; t < 60000 && now <= last && Runs(p); t++)
        {
            now = Number(save);
            read = read && now >= last;
            Rest(1);
        }
        std::this_thread::sleep_for(std::chrono::microseconds(random() % 60000));
        running += Runs(p);
        End(p);
        now = Number(save);
        whole += now >= 0 && read;
        forward += now > last;
        last = std::max(last, now);
        // (what it left is younger than ten minutes: made older, so that the next one removes it)
        std::error_code ec;
        for (const auto& e : fs::directory_iterator(dir))
            if (e.path() != save) cut++, fs::last_write_time(e.path(), fs::last_write_time(save) - std::chrono::hours(1), ec);
    }
    CHECK(whole == kTimes);
    CHECK(forward == kTimes);
    CHECK(running == kTimes);   // (none ended by itself: a save that failed)
    CHECK(SaveFile_Recover(save).empty() && SaveFile_Replace(save, Save(1)) && Number(save) == 1 && Files(dir) == 1);   // what was cut off is gone
    std::printf("ended %d times, %lld saves, %d times in the middle of one\n", kTimes, (long long)last, cut);
}
}   // namespace

#ifdef _WIN32
int wmain(int argc, wchar_t** argv)
#else
int main(int argc, char** argv)
#endif
{
    const auto is = [&](const char* what) { return fs::path(argv[1]) == fs::path(what); };
    const auto number = [&](int i) { return std::atoi(fs::path(argv[i]).string().c_str()); };
    if (argc == 5 && is("--hold")) return Hold(argv[2], number(3), number(4));
    if (argc == 4 && is("--save")) return SaveOn(argv[2], (uint32_t)number(3));
    if (argc == 5 && is("--many")) return SaveMany(argv[2], (uint32_t)number(3), number(4));
    if (argc != 1) return std::printf("this test takes no arguments\n"), 2;
    // a new folder for this run alone: other copies may be running
    std::random_device random;
    std::error_code ec;
    fs::path root;
    for (int i = 0; i < 100; i++)
    {
        root = fs::temp_directory_path() / fs::path(u8"recomparch_save_file_test_\u00e9_");
        root += std::to_string(random());
        if (fs::create_directory(root, ec)) break;
    }
    if (!fs::is_directory(root)) return std::printf("no folder of its own in the temporary folder\n"), 1;
    OwnReader(root);
    LeftOvers(root);
    TwoPrograms(root);
    OwnNames(root);
    TakePlace(root);
    Order(root);
    OtherProgram(root);
    OtherDrives(root);
    FullDisk(root);
    Ended(root);
    fs::remove_all(save_file_detail::Long(root), ec);
    std::printf("%d checks, %d failed\n", s_checks, s_failed);
    return s_failed != 0;
}
