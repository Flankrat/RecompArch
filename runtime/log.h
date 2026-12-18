// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
// The program's log: one line per message on standard output (logcat on Android) and in the
// log file once Log_Open has run, plus the fatal-error exit.
#include <cstdio>
#include <format>
#include <string>

// Writes text as one log line at a level: 0 debug, 1 info, 2 warning, 3 error. Lines below
// g_logLevel are dropped. Safe to call from any thread.
void Log_Write(int level, const std::string& text);

// Reports an unrecoverable error (log line, crash report, a dialog unless g_noMessageBox)
// and ends the process with exit code 1.
[[noreturn]] void Fatal(const std::string& text);

// std::format the arguments and log them at the macro's level
#define LOG_DEBUG(...) Log_Write(0, std::format(__VA_ARGS__))
#define LOG_INFO(...) Log_Write(1, std::format(__VA_ARGS__))
#define LOG_WARN(...) Log_Write(2, std::format(__VA_ARGS__))
#define LOG_ERROR(...) Log_Write(3, std::format(__VA_ARGS__))
// std::format the arguments and stop the program with them (Fatal)
#define FATAL(...) Fatal(std::format(__VA_ARGS__))
