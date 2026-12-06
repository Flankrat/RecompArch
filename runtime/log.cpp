// SPDX-License-Identifier: GPL-2.0-only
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

static std::mutex s_logMutex;
static FILE* s_logFile = nullptr;
int g_logLevel = 1;
bool g_noMessageBox = false;

void Log_Open(const char* path)
{
    // shared so the log can be read while the game is running
    s_logFile = _fsopen(path, "w", _SH_DENYWR);
}

void Log_Write(int level, const std::string& s)
{
    if (level < g_logLevel)
        return;
    static const char* kTag[] = { "D", "I", "W", "E" };
    std::lock_guard<std::mutex> lk(s_logMutex);
#ifdef __ANDROID__
    // (logcat: an app's stdout goes nowhere)
    static const int kPrio[] = { ANDROID_LOG_DEBUG, ANDROID_LOG_INFO, ANDROID_LOG_WARN, ANDROID_LOG_ERROR };
    __android_log_write(kPrio[level & 3], AppInfo::kName, s.c_str());
#else
    fprintf(stdout, "[%s] %s\n", kTag[level & 3], s.c_str());
#endif
    if (s_logFile)
    {
        fprintf(s_logFile, "[%s] %s\n", kTag[level & 3], s.c_str());
        fflush(s_logFile);
    }
}

void Fatal(const std::string& s)
{
    Log_Write(3, "FATAL: " + s);
    fflush(stdout);
    // the crash report (crash_report.h): the error, the computer, the settings and the log
    std::filesystem::path report = CrashReport_Write("fatal", s);
    CrashReport_SessionEnd();
    std::string where = report.empty() ? "" : "\n\nA crash report was saved in " + report.string() +
                                                  " (nothing in it is game data, so it can be shared).";
    if (!g_noMessageBox) Platform_ErrorBox(std::string(AppInfo::kName) + " - fatal error", s + where);
    { void Gamepad_StopRumble(); Gamepad_StopRumble(); }
    Platform_ExitProcess(1);
}
