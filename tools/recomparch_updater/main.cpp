// SPDX-License-Identifier: GPL-3.0-or-later
// RecompArch-Updater: finishes an update the hub prepared (runtime/ui/updater.h), the way
// Dolphin's Updater does: it runs while the hub is closed, so no program file is in use.
//
//   RecompArch-Updater --dir <program folder> --pid <the hub's process id> [--back]
//
// The hub has already downloaded and checked every changed file into <dir>/update/files/ and
// written <dir>/update/plan.txt; it starts this program (a copy of it in update/run/, so the
// real one can be replaced too) and quits. This program:
//   1. waits for the hub to end (at most a minute),
//   2. makes update/result.txt, empty: from now on an update has begun and hasn't ended,
//   3. carries out the plan, one line at a time:
//        put <path>     update/files/<path> replaces <path> (the old file is kept in update/backup/)
//        append <path>  update/files/<path> is added to the end of <path> (shader key lists,
//                       which grow as the player plays)
//        remove <path>  <path> is no longer in the release: it goes to update/backup/
//   4. if any step fails, undoes the ones done (from update/backup/), so the program is as it
//      was, never half updated,
//   5. fills update/result.txt ("ok<TAB>version" or "failed<TAB>why") for the hub to show,
//      and starts the hub again (the plan's "start" line).
// The hub removes the update folder at its next start. The log is update/updater.log.
//
// Cut off in the middle (this program ended, the PC switched off), result.txt stays empty. The hub
// sees that at its next start and starts this program again, which goes on where it was, as often
// as needed; with --back (a file it needs is damaged) it puts the old files back instead. Nothing has
// to be remembered for that: which files lie in update/files/ and update/backup/ says what is done.
//   put      not begun: new one in files/.  Done: no longer there.  In between, the old one is in backup/ too
//   append   the same; the added piece goes to update/added/ once it is in place
//   remove   done: in backup/
// The program itself (and what it needs to start) is there at every moment: the old file is kept by a
// second name, and the new one takes its place in one step. It is replaced first, because the new
// program is sure to know how to go on; the list of files is replaced last.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <signal.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace
{
fs::path g_dir;    // the program folder
std::ofstream g_log;

void Log(const std::string& s)
{
    if (g_log) g_log << s << std::endl;
}

std::string U8(const fs::path& p)
{
    std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}

fs::path FromU8(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }

void Sleep100() { std::this_thread::sleep_for(std::chrono::milliseconds(100)); }

// A plan path that stays inside the program's folder: relative ("a/b.dll"), '/' separated,
// every part a plain name. (Not only no ".." and no leading '/': "C:/x" and "\\x" are
// absolute on Windows and would replace the folder when joined to it.)
bool RelativeInside(const std::string& p)
{
    if (p.empty()) return false;
    for (size_t start = 0; start <= p.size();)
    {
        size_t end = p.find('/', start);
        if (end == std::string::npos) end = p.size();
        std::string part = p.substr(start, end - start);
        if (part.empty() || part == "." || part == ".." || part.find_first_of(":\\") != std::string::npos) return false;
        for (unsigned char c : part)
            if (c < 32) return false;
        start = end + 1;
    }
    return true;
}

// Test aids (tools/update_test): RECOMP_UPDATER_STOP=<n> ends this program after its n-th change on
// the disk, as if the PC had been switched off; RECOMP_UPDATER_FULL=1 acts as if the disk was full,
// RECOMP_UPDATER_COPY=1 as if the drive had no second names (exFAT)
bool TestAid(const char* name)
{
    const char* value = getenv(name);
    return value && *value;
}
void Changed()
{
    static const int stop = TestAid("RECOMP_UPDATER_STOP") ? atoi(getenv("RECOMP_UPDATER_STOP")) : 0;
    static int count = 0;
    if (++count == stop) std::_Exit(9);
}
bool DiskFull() { return TestAid("RECOMP_UPDATER_FULL"); }

bool There(const fs::path& p)
{
    std::error_code ec;
    return fs::exists(fs::symlink_status(p, ec));
}
bool IsFile(const fs::path& p)
{
    std::error_code ec;
    return fs::is_regular_file(fs::symlink_status(p, ec));
}

// A file's content is on the disk itself, not only on its way there. (A name can be there before the
// content is: after a power cut the new file would be empty.)
bool Flush(const fs::path& p, std::string& error)
{
#ifdef _WIN32
    HANDLE h = CreateFileW(p.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return true;   // (write-protected or held: what is there now can't be made safer)
    const bool ok = FlushFileBuffers(h) || GetLastError() == ERROR_INVALID_FUNCTION || GetLastError() == ERROR_NOT_SUPPORTED;
    const DWORD code = ok ? 0 : GetLastError();
    CloseHandle(h);
    if (!ok) error = "cannot write " + U8(p) + ": error " + std::to_string(code);
#else
    const int fd = open(p.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return true;
    const bool ok = fsync(fd) == 0 || errno == EINVAL || errno == ENOTSUP || errno == EINTR;
    if (!ok) error = "cannot write " + U8(p) + ": " + strerror(errno);
    close(fd);
#endif
    return ok;
}

// Renames from -> to, in one step also over a file that is there; tries for 5 s (a virus scanner may
// hold a new file for a moment)
bool Move(const fs::path& from, const fs::path& to, std::string& error)
{
    std::error_code ec, none;
    if (IsFile(from) && IsFile(to) && fs::equivalent(from, to, none))
    {
        // two names of one file (Keep), so it is in place: a rename wouldn't take the first name away
        fs::remove(from, ec);
        if (ec) error = "cannot remove " + U8(from) + ": " + ec.message();
        else Changed();
        return !ec;
    }
    for (int i = 0; i < 50; i++)
    {
        fs::create_directories(to.parent_path(), none);
        fs::rename(from, to, ec);
        if (!ec)
        {
            Changed();
            return true;
        }
        error = "cannot move " + U8(from) + " to " + U8(to) + ": " + ec.message();
#ifdef _WIN32
        // Windows replaces no file that is write-protected, and no program that still runs; that one
        // can only be renamed (this is the one case with a moment without it)
        if (i == 0 && IsFile(to)) fs::permissions(to, fs::perms::owner_write, fs::perm_options::add, none);
        if (i == 20 && IsFile(to))
        {
            fs::path aside = g_dir / "update" / "aside" / to.filename();
            for (int n = 1; There(aside); n++) aside = g_dir / "update" / "aside" / (std::to_wstring(n) + L"-" + to.filename().wstring());
            fs::create_directories(aside.parent_path(), none);
            fs::rename(to, aside, none);
            if (!none) Changed();
        }
#endif
        Sleep100();
    }
    return false;
}

// Writes one file, or two one after the other, into a new one
bool WriteTogether(const fs::path& first, const fs::path& second, const fs::path& to, std::string& error)
{
    std::error_code ec;
    fs::create_directories(to.parent_path(), ec);
    bool ok = !DiskFull();
    if (ok)
    {
        std::ofstream out(to, std::ios::binary | std::ios::trunc);
        for (const fs::path& from : { first, second })
        {
            if (from.empty() || !ok) continue;
            std::ifstream in(from, std::ios::binary);
            const auto size = fs::file_size(from, ec);
            // (operator<< of an empty file counts as failed)
            ok = in && !ec && (size == 0 || (out << in.rdbuf()));
        }
        out.close();
        ok = ok && out.good();
    }
    if (!ok)
    {
        error = "cannot write " + U8(to) + " (is the disk full?)";
        fs::remove(to, ec);
        return false;
    }
    Changed();
    return Flush(to, error);
}

// Gives a file a second name, so that it stays when another one takes its place. (Where the drive has
// no second names, a copy, which gets its name only once it is whole.)
bool Keep(const fs::path& from, const fs::path& to, std::string& error)
{
    if (There(to)) return true;   // (kept before this program was cut off)
    std::error_code ec;
    fs::create_directories(to.parent_path(), ec);
    if (!TestAid("RECOMP_UPDATER_COPY"))
    {
        fs::create_hard_link(from, to, ec);
        if (!ec)
        {
            Changed();
            return true;
        }
    }
    const fs::path part = g_dir / "update" / "copy.part";
    if (!WriteTogether(from, {}, part, error)) return false;
    fs::permissions(part, fs::status(from, ec).permissions(), ec);
    return Move(part, to, error);
}

// Waits (at most a minute) for the hub's process to end
void WaitForExit(long pid)
{
#ifdef _WIN32
    if (HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, (DWORD)pid))
    {
        if (WaitForSingleObject(h, 60000) != WAIT_OBJECT_0) Log("the hub didn't end within a minute: going on");
        CloseHandle(h);
    }
#else
    // (the hub on Linux starts this program in its own place: the same process, already gone)
    if ((pid_t)pid == getpid()) return;
    for (int i = 0; i < 600 && kill((pid_t)pid, 0) == 0; i++) Sleep100();
#endif
}

// Only one updater works in a folder: held until this program ends, however it ends. (The hub asks for
// it too, runtime/ui/updater.cpp UpdaterAtWork.)
#ifdef _WIN32
HANDLE g_lock = INVALID_HANDLE_VALUE;
bool TakeLock(const fs::path& file)
{
    g_lock = CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    return g_lock != INVALID_HANDLE_VALUE;
}
void DropLock() { CloseHandle(g_lock); }
#else
int g_lock = -1;
bool TakeLock(const fs::path& file)
{
    g_lock = open(file.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    return g_lock >= 0 && flock(g_lock, LOCK_EX | LOCK_NB) == 0;
}
void DropLock() { close(g_lock); }
#endif

void Start(const fs::path& exe)
{
    DropLock();   // (the hub mustn't take this program for one that is still at work)
#ifdef _WIN32
    std::wstring cmd = L"\"" + exe.wstring() + L"\"";
    // (shown the way this program was asked to show: a hub started minimized comes back so)
    STARTUPINFOW own{ sizeof(own) };
    GetStartupInfoW(&own);
    STARTUPINFOW si{ sizeof(si) };
    si.dwFlags = own.dwFlags & STARTF_USESHOWWINDOW;
    si.wShowWindow = own.wShowWindow;
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, g_dir.c_str(), &si, &pi))
    {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    else
        Log("cannot start " + U8(exe) + ": error " + std::to_string(GetLastError()));
#else
    pid_t child = fork();
    if (child == 0)
    {
        setsid();   // (its own session: not ended with this program)
        if (chdir(g_dir.c_str()) != 0) _exit(1);
        execl(exe.c_str(), exe.c_str(), (char*)nullptr);
        _exit(1);
    }
    if (child < 0) Log("cannot start " + U8(exe));
#endif
}

struct Step
{
    std::string op, path;
};

struct Places
{
    fs::path target, staged, old, added;
    explicit Places(const Step& s)
        : target(g_dir / FromU8(s.path)), staged(g_dir / "update" / "files" / FromU8(s.path)),
          old(g_dir / "update" / "backup" / FromU8(s.path)), added(g_dir / "update" / "added" / FromU8(s.path))
    {
    }
};

// Does a step, or what is left of it
bool Do(const Step& s, std::string& error)
{
    const Places p(s);
    if (s.op == "remove") return There(p.old) || !There(p.target) || Move(p.target, p.old, error);
    if (!There(p.staged)) return true;   // (done before this program was cut off: Run looked that all were there at first)
    if (s.op == "append" && (IsFile(p.target) || There(p.old)))
    {
        // from the kept one, not from the one in place: that may have the new piece already
        const fs::path whole = g_dir / "update" / "whole.part";
        return Keep(p.target, p.old, error) && WriteTogether(p.old, p.staged, whole, error) && Move(whole, p.target, error) &&
               Move(p.staged, p.added, error);
    }
    if (!Flush(p.staged, error)) return false;
    if (There(p.target) && !There(p.old))
    {
        // (a folder where a file belongs can't be kept by a second name)
        if (!(IsFile(p.target) ? Keep(p.target, p.old, error) : Move(p.target, p.old, error))) return false;
    }
    return Move(p.staged, p.target, error);
}

// Undoes a step, or what was done of it: afterwards the new file is in update/files/ and nothing in update/backup/
bool Undo(const Step& s, std::string& error)
{
    const Places p(s);
    if (s.op == "append" && There(p.added) && !Move(p.added, p.staged, error)) return false;
    const bool placed = s.op != "remove" && !There(p.staged) && There(p.target);
    if (!There(p.old)) return !placed || Move(p.target, p.staged, error);   // (there was none before, or nothing was done)
    if (placed)
    {
        // (the new one is only given back its old name; with no room for a copy it is moved)
        std::string why;
        if (!(IsFile(p.old) && Keep(p.target, p.staged, why)) && !Move(p.target, p.staged, error)) return false;
    }
    return Move(p.old, p.target, error);
}

// The order of the steps: what the program needs to start, the program itself, the rest, and last the
// list of its files (which says of which version they are)
int Rank(const Step& s, const std::string& start)
{
    if (s.path == "update_files.json") return 3;
    if (s.op == "remove") return 2;
    if (s.path == start) return 1;
    const bool library = s.path.find('/') == std::string::npos &&
                         (s.path.find(".dll") != std::string::npos || s.path.find(".so") != std::string::npos || s.path.find(".dylib") != std::string::npos);
    return library ? 0 : 2;
}

// Fills update/result.txt, in one step. Every new file's content was flushed before it got its name, and
// a file system keeps the order of renames, so after a power cut a filled one means that all is in place.
bool Finish(const std::string& text)
{
    const fs::path work = g_dir / "update", part = work / "result.part";
    std::error_code ec;
    std::string error;
    fs::remove(work / "room", ec);   // (kept free for this on a full disk)
    {
        std::ofstream f(part, std::ios::binary | std::ios::trunc);
        f << text << '\n';
        f.close();
        if (!f) error = "cannot write " + U8(part);
    }
    if (error.empty() && Flush(part, error) && Move(part, work / "result.txt", error)) return true;
    Log(error);
    return false;
}

int Run(long pid, bool back)
{
    fs::path work = g_dir / "update";
    std::error_code ec;
    if (!TakeLock(work / "working"))
    {
        g_log.open(work / "updater.log", std::ios::app);
        Log("another RecompArch-Updater is at work here");
        return 3;
    }
    g_log.open(work / "updater.log", std::ios::app);
    Log("RecompArch-Updater: " + U8(g_dir) + ", waiting for process " + std::to_string(pid));
    WaitForExit(pid);

    std::ifstream planFile(work / "plan.txt", std::ios::binary);
    std::string line, version, start;
    std::vector<Step> steps;
    bool header = false;
    while (std::getline(planFile, line))
    {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        size_t tab = line.find('\t');
        if (line == "recomparch-update 1") header = true;
        if (tab == std::string::npos) continue;
        std::string key = line.substr(0, tab), value = line.substr(tab + 1);
        // (paths stay inside the folder: the hub wrote them, checked; checked again here)
        if ((key == "put" || key == "append" || key == "remove") && RelativeInside(value))
            steps.push_back({ key, value });
        else if (key == "version")
            version = value;
        else if (key == "start" && RelativeInside(value) && value.find('/') == std::string::npos)
            start = value;
    }
    const bool again = There(work / "result.txt");
    if (!header || start.empty())
    {
        Log("no plan (update/plan.txt)");
        if (!again) Finish("failed\tthe update's plan is missing or damaged");
        return 1;
    }
    std::stable_sort(steps.begin(), steps.end(), [&](const Step& x, const Step& y) { return Rank(x, start) < Rank(y, start); });

    std::string error;
    bool ok = true;
    if (again)
        Log(back ? "the update was cut off: putting the old files back" : "the update was cut off: going on");
    else
    {
        // nothing left from another update, and every new file is there
        for (const char* folder : { "backup", "added" })
        {
            fs::remove_all(work / folder, ec);
            if (There(work / folder)) error = "cannot remove " + U8(work / folder);
        }
        for (const Step& s : steps)
            if (s.op != "remove" && !There(Places(s).staged)) error = "the new " + s.path + " is missing";
        // what going on needs is on the disk before the update counts as begun
        for (const char* name : { "plan.txt", "files/update_files.json", "files/RecompArch-Updater", "files/RecompArch-Updater.exe" })
            if (error.empty()) Flush(work / name, error);
        if (error.empty())
        {
            std::ofstream(work / "room", std::ios::binary) << std::string(65536, ' ');
            std::ofstream marker(work / "result.txt", std::ios::binary | std::ios::trunc);
            marker.close();
            if (!marker) error = "cannot write " + U8(work / "result.txt");
            else if (Flush(work / "result.txt", error)) Changed();
        }
        if (!error.empty())
        {
            Log("FAILED: " + error + "; nothing was changed");
            Finish("failed\t" + error);
            Start(g_dir / FromU8(start));
            return 1;
        }
    }
    if (back)
    {
        ok = false;
        error = "it was cut off, and a file it needs is damaged or missing";
    }
    for (const Step& s : steps)
    {
        if (!ok) break;
        ok = Do(s, error);
        if (ok) Log(s.op + " " + s.path);
    }
    if (ok)
    {
        Log("updated to " + version);
        ok = Finish("ok\t" + version + (again ? "\tcut off" : ""));
    }
    else
    {
        Log("FAILED: " + error + "; putting everything back");
        bool undone = true;
        for (auto it = steps.rbegin(); it != steps.rend(); ++it)
        {
            std::string why;
            if (Undo(*it, why)) continue;
            Log("undo: " + why);
            undone = false;
        }
        // (not all of it could be put back: the marker stays empty, and the hub starts this program once more)
        if (undone) Finish("failed\t" + error);
    }
    Start(g_dir / FromU8(start));
    return ok ? 0 : 1;
}
}   // namespace

#ifdef _WIN32
int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    long pid = 0;
    bool back = false;
    for (int i = 1; i < argc; i++) back = back || !wcscmp(argv[i], L"--back");
    for (int i = 1; i + 1 < argc; i++)
    {
        if (!wcscmp(argv[i], L"--dir")) g_dir = argv[++i];
        else if (!wcscmp(argv[i], L"--pid")) pid = wcstol(argv[++i], nullptr, 10);
    }
    if (g_dir.empty() || !pid)
    {
        MessageBoxW(nullptr, L"RecompArch-Updater is started by RecompArch when it installs an update.", L"RecompArch-Updater",
                    MB_OK | MB_ICONINFORMATION);
        return 2;
    }
    return Run(pid, back);
}
#else
int main(int argc, char** argv)
{
    long pid = 0;
    bool back = false;
    for (int i = 1; i < argc; i++) back = back || !strcmp(argv[i], "--back");
    for (int i = 1; i + 1 < argc; i++)
    {
        if (!strcmp(argv[i], "--dir")) g_dir = argv[++i];
        else if (!strcmp(argv[i], "--pid")) pid = strtol(argv[++i], nullptr, 10);
    }
    if (g_dir.empty() || !pid)
    {
        fprintf(stderr, "RecompArch-Updater --dir <program folder> --pid <hub process id> [--back]\n"
                        "(started by RecompArch when it installs an update)\n");
        return 2;
    }
    return Run(pid, back);
}
#endif
