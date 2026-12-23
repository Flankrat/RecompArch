// SPDX-License-Identifier: GPL-3.0-or-later
// RecompArch-Updater: finishes an update the hub prepared (runtime/ui/updater.h), the way
// Dolphin's Updater does: it runs while the hub is closed, so no program file is in use.
//
//   RecompArch-Updater --dir <program folder> --pid <the hub's process id>
//
// The hub has already downloaded and checked every changed file into <dir>/update/files/ and
// written <dir>/update/plan.txt; it starts this program (a copy of it in update/run/, so the
// real one can be replaced too) and quits. This program:
//   1. waits for the hub to end (at most a minute),
//   2. carries out the plan, one line at a time:
//        put <path>     update/files/<path> replaces <path> (the old file goes to update/backup/)
//        append <path>  update/files/<path> is added to the end of <path> (shader key lists,
//                       which grow as the player plays)
//        remove <path>  <path> is no longer in the release: it goes to update/backup/
//   3. if any step fails, undoes the ones done (from update/backup/), so the program is as it
//      was, never half updated,
//   4. writes update/result.txt ("ok<TAB>version" or "failed<TAB>why") for the hub to show,
//      and starts the hub again (the plan's "start" line).
// The hub removes the update folder at its next start. The log is update/updater.log.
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
#include <signal.h>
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

// Renames from -> to, retrying for 5 s (a virus scanner may hold a new file for a moment)
bool Move(const fs::path& from, const fs::path& to, std::string& error)
{
    std::error_code ec;
    for (int i = 0; i < 50; i++)
    {
        fs::create_directories(to.parent_path(), ec);
        fs::rename(from, to, ec);
        if (!ec) return true;
        error = "cannot move " + U8(from) + " to " + U8(to) + ": " + ec.message();
        Sleep100();
    }
    return false;
}

bool AppendFile(const fs::path& from, const fs::path& to, std::string& error)
{
    std::ifstream in(from, std::ios::binary);
    std::ofstream out(to, std::ios::binary | std::ios::app);
    if (!in || !out || !(out << in.rdbuf()))
    {
        error = "cannot add to " + U8(to);
        return false;
    }
    return true;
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

void Start(const fs::path& exe)
{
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
    bool backedUp = false;   // the old file is in update/backup/
    bool placed = false;     // the new one is in place
};

// Undoes the steps done, last first
void Undo(std::vector<Step>& done)
{
    fs::path files = g_dir / "update" / "files", backup = g_dir / "update" / "backup";
    std::string error;
    std::error_code ec;
    for (auto it = done.rbegin(); it != done.rend(); ++it)
    {
        fs::path target = g_dir / FromU8(it->path), old = backup / FromU8(it->path);
        if (it->op == "append" && it->backedUp)
        {
            fs::copy_file(old, target, fs::copy_options::overwrite_existing, ec);   // (a copy was kept)
            if (ec) Log("undo: " + ec.message());
            continue;
        }
        if (it->placed && !Move(target, files / FromU8(it->path), error)) Log("undo: " + error);
        if (it->backedUp && !Move(old, target, error)) Log("undo: " + error);
    }
}

int Run(long pid)
{
    fs::path work = g_dir / "update";
    std::error_code ec;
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
    std::ofstream result(work / "result.txt", std::ios::binary | std::ios::trunc);
    if (!header || start.empty())
    {
        Log("no plan (update/plan.txt)");
        result << "failed\tthe update's plan is missing or damaged\n";
        return 1;
    }

    fs::path files = work / "files", backup = work / "backup";
    std::vector<Step> done;
    std::string error;
    bool ok = true;
    for (Step& s : steps)
    {
        fs::path target = g_dir / FromU8(s.path), staged = files / FromU8(s.path), old = backup / FromU8(s.path);
        bool exists = fs::exists(target, ec);
        if (s.op == "remove")
        {
            if (exists && !(s.backedUp = Move(target, old, error))) ok = false;
        }
        else if (s.op == "append" && exists)
        {
            fs::create_directories(old.parent_path(), ec);
            fs::copy_file(target, old, fs::copy_options::overwrite_existing, ec);
            if (ec)
            {
                error = "cannot keep a copy of " + U8(target) + ": " + ec.message();
                ok = false;
            }
            else
            {
                s.backedUp = true;
                ok = s.placed = AppendFile(staged, target, error);
            }
        }
        else   // put (or append to a file that isn't there)
        {
            if (exists && !(s.backedUp = Move(target, old, error))) ok = false;
            else if (!(s.placed = Move(staged, target, error))) ok = false;
        }
        if (s.backedUp || s.placed) done.push_back(s);
        if (!ok) break;
        Log(s.op + " " + s.path);
    }
    if (ok)
    {
        Log("updated to " + version);
        result << "ok\t" << version << "\n";
    }
    else
    {
        Log("FAILED: " + error + "; putting everything back");
        Undo(done);
        result << "failed\t" << error << "\n";
    }
    result.close();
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
    return Run(pid);
}
#else
int main(int argc, char** argv)
{
    long pid = 0;
    for (int i = 1; i + 1 < argc; i++)
    {
        if (!strcmp(argv[i], "--dir")) g_dir = argv[++i];
        else if (!strcmp(argv[i], "--pid")) pid = strtol(argv[++i], nullptr, 10);
    }
    if (g_dir.empty() || !pid)
    {
        fprintf(stderr, "RecompArch-Updater --dir <program folder> --pid <hub process id>\n"
                        "(started by RecompArch when it installs an update)\n");
        return 2;
    }
    return Run(pid);
}
#endif
