// SPDX-License-Identifier: GPL-3.0-or-later
// The program's log and the fatal-error exit (log.h).
#include "log.h"
#include "app_info.h"
#include "crash_report.h"
#include "platform/bt_address.h"
#include "platform/compat.h"
#include "platform/platform.h"

#include <cstdint>
#include <cstdlib>
#include <mutex>
#ifdef __ANDROID__
#include <android/log.h>
#endif

// in input: silences every controller's rumble motors
void Gamepad_StopRumble();

namespace
{
std::mutex s_logWriteLock;         // one writer at a time, so lines never mix
FILE* s_logStream = nullptr;     // the log file, or null before Log_Open (or when it failed)
std::string s_logPath;           // its path (Log_Path)
uint64_t s_logBytes = 0;         // written to it so far
}

// The log file's end: a game that prints something in every picture would otherwise fill the disk in a long
// session, and with it the room its saves need. Errors are still written after it.
uint64_t g_logFileLimit = 200ull << 20;

int g_logLevel = 1;            // lowest level that gets written (0 = everything)
bool g_noMessageBox = false;   // true: errors are only logged, no dialog is shown

void Log_Open(const char* path)
{
    std::lock_guard<std::mutex> lock(s_logWriteLock);
    if (s_logStream) fclose(s_logStream);
    // share mode: other programs may read the log while the game runs, but not write it
    s_logStream = _fsopen(path, "w", _SH_DENYWR);
    s_logPath = path;
    s_logBytes = 0;
}

std::string Log_Path()
{
    std::lock_guard<std::mutex> lock(s_logWriteLock);
    return s_logPath;
}

bool Log_MoveTo(const std::string& path)
{
    std::lock_guard<std::mutex> lock(s_logWriteLock);
    if (path == s_logPath) return true;
    FILE* to = _fsopen(path.c_str(), "w", _SH_DENYWR);
    if (!to) return false;
    // what the old file holds so far, then the rest in the new one; the old one ends with a
    // line saying where the log went (a tool or a person reading it follows it there)
    if (s_logStream)
    {
        std::fflush(s_logStream);
        if (FILE* from = std::fopen(s_logPath.c_str(), "rb"))
        {
            char buf[16384];
            size_t n;
            while ((n = std::fread(buf, 1, sizeof(buf), from)) > 0) std::fwrite(buf, 1, n, to);
            std::fclose(from);
        }
        std::fprintf(s_logStream, "[I] log: continues in %s\n", path.c_str());
        std::fclose(s_logStream);
    }
    std::fprintf(to, "[I] log: moved here from %s\n", s_logPath.c_str());
    std::fflush(to);
    s_logStream = to;
    s_logPath = path;
    return true;
}

void Log_Write(int level, const std::string& line)
{
    if (level < g_logLevel) return;
    const std::string text = BtAddress_Shorten(line);   // (players send their logs)
    const int idx = level & 3;   // levels outside 0-3 fold onto the four letters
    static const char kLetters[4] = { 'D', 'I', 'W', 'E' };
    std::lock_guard<std::mutex> lock(s_logWriteLock);
#ifdef __ANDROID__
    static const int kPriorities[4] = { ANDROID_LOG_DEBUG, ANDROID_LOG_INFO, ANDROID_LOG_WARN, ANDROID_LOG_ERROR };
    __android_log_write(kPriorities[idx], AppInfo::kName, text.c_str());
#else
    // (the hub reads this output line by line, and one that starts with @@hub as a word from this program,
    // hub_link.h: a game's own text with a line break in it can't be one)
    std::string shown;
    if (text.find("\n@@") != std::string::npos)
    {
        shown = text;
        for (size_t at = 0; (at = shown.find("\n@@", at)) != std::string::npos; at += 2) shown.insert(at + 1, 1, ' ');
    }
    std::printf("[%c] %s\n", kLetters[idx], (shown.empty() ? text : shown).c_str());
#endif
    if (s_logStream && s_logBytes >= g_logFileLimit && level < 3) return;
    if (s_logStream)
    {
        s_logBytes += text.size() + 5;
        std::fprintf(s_logStream, "[%c] %s\n", kLetters[idx], text.c_str());
        if (s_logBytes >= g_logFileLimit && level < 3)
            std::fprintf(s_logStream, "[W] log: this file is full (%llu MB); only errors are written from here on\n",
                         (unsigned long long)(g_logFileLimit >> 20));
        std::fflush(s_logStream);   // keep the file complete even if the process dies next
    }
}

void Fatal(const std::string& text)
{
    Log_Write(3, "FATAL: " + text);
    std::fflush(stdout);
    // the crash report folder (empty path when none could be written)
    const std::filesystem::path report = CrashReport_Write("fatal", text);
    CrashReport_SessionEnd();
    if (!g_noMessageBox)
    {
        std::string body = text;
        if (!report.empty())
            body += std::format("\n\nA report about this error was saved in {}. It contains no game data, "
                                "so it is safe to share.", report.string());
        Platform_ErrorBox(std::string(AppInfo::kName) + ": cannot continue", body);
    }
    Gamepad_StopRumble();
    Platform_ExitProcess(1);
}
