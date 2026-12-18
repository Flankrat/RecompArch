// SPDX-License-Identifier: GPL-2.0-or-later
// The program's log and the fatal-error exit (log.h).
#include "log.h"
#include "app_info.h"
#include "crash_report.h"
#include "platform/compat.h"
#include "platform/platform.h"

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
}

int g_logLevel = 1;            // lowest level that gets written (0 = everything)
bool g_noMessageBox = false;   // true: errors are only logged, no dialog is shown

void Log_Open(const char* path)
{
    std::lock_guard<std::mutex> lock(s_logWriteLock);
    if (s_logStream) fclose(s_logStream);
    // share mode: other programs may read the log while the game runs, but not write it
    s_logStream = _fsopen(path, "w", _SH_DENYWR);
}

void Log_Write(int level, const std::string& text)
{
    if (level < g_logLevel) return;
    const int idx = level & 3;   // levels outside 0-3 fold onto the four letters
    static const char kLetters[4] = { 'D', 'I', 'W', 'E' };
    std::lock_guard<std::mutex> lock(s_logWriteLock);
#ifdef __ANDROID__
    static const int kPriorities[4] = { ANDROID_LOG_DEBUG, ANDROID_LOG_INFO, ANDROID_LOG_WARN, ANDROID_LOG_ERROR };
    __android_log_write(kPriorities[idx], AppInfo::kName, text.c_str());
#else
    std::printf("[%c] %s\n", kLetters[idx], text.c_str());
#endif
    if (s_logStream)
    {
        std::fprintf(s_logStream, "[%c] %s\n", kLetters[idx], text.c_str());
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
